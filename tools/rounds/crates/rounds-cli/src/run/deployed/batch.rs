use super::*;
use rounds_core::handoff::{Entry, Review, merge};
use rounds_core::profile::RiskClass;
use rounds_core::result::{Attribution, Batch, TestStatus};
use rounds_core::risk;
use rounds_core::work::valid_queue_ref;
use std::path::Path;

struct Candidate {
    reviewed: (Entry, Review),
    tests: BTreeSet<String>,
}

impl Candidate {
    fn reference(&self) -> &str {
        &self.reviewed.0.reference
    }
}

struct BatchRun<'a> {
    deployment: Deployment<'a>,
    caller: &'a Caller,
    main: String,
    base: String,
    repo: PathBuf,
    priority: Option<u8>,
    shutdown: &'a dyn Fn() -> bool,
}

pub(in super::super) fn execute(
    state: &State,
    caller: &Caller,
    refs: &[&str],
    values: &BTreeMap<&str, &str>,
    flags: &BTreeSet<&str>,
    json_mode: bool,
    job_ids: &mut Vec<String>,
) -> Result<(String, u8), Error> {
    let batch = BatchRun::load(
        state,
        caller,
        values.get("--priority").and_then(|value| value.parse().ok()),
        &|| false,
    )?;
    let candidates = batch.candidates(refs)?;
    if flags.contains("--no-wait") {
        let mut first = batch
            .prepare(&candidates, &candidates, 0, &BTreeSet::new())?
            .into_iter()
            .next()
            .ok_or_else(|| error(70, "batch prepared no runs"))?;
        first.request["no_wait"] = json!(true);
        let result =
            queue::submit_background(state, first, batch.priority).map_err(super::super::super::serve::queue_error)?;
        record_job_ids(std::slice::from_ref(&result), job_ids);
        return output(vec![result], json_mode);
    }
    let mut results = Vec::new();
    bisect(&candidates, |group, step, retry| {
        let documents = batch.probe(group, &candidates, step, retry)?;
        let verdict = verdict(&documents)?;
        for doc in documents {
            results.push(serde_json::to_value(doc).map_err(io::Error::other)?);
        }
        Ok(verdict)
    })?;
    record_job_ids(&results, job_ids);
    output(results, json_mode)
}

pub(super) fn resume(state: &State, first: &Document, shutdown: &dyn Fn() -> bool) -> Result<(), Error> {
    if first.kind != "run" || first.request["no_wait"] != true || !matches!(first.status, Status::Pass | Status::Fail) {
        return Ok(());
    }
    let Some(run) = first.run_block()?.batch else {
        return Ok(());
    };
    let mut reached = run.refs.clone();
    let mut step_reached = 0;
    let outcome = (|| {
        queue::check_shutdown(shutdown)?;
        let refs = run.refs.iter().map(String::as_str).collect::<Vec<_>>();
        let mut batch = BatchRun::load(
            state,
            &first.caller,
            first.request["priority"].as_u64().map(|value| value as u8),
            shutdown,
        )?;
        let commit = first
            .inputs
            .commit
            .as_deref()
            .ok_or_else(|| error(70, "missing combined commit"))?;
        // The full probe adds exactly one commit per ref atop its pinned base.
        let bytes = rounds_core::work::git(&batch.repo, ["rev-parse", &format!("{commit}~{}", refs.len())])?;
        batch.main = String::from_utf8(bytes).map_err(io::Error::other)?.trim_end().into();
        batch.base = first
            .inputs
            .base_tree
            .clone()
            .ok_or_else(|| error(70, "missing batch base tree"))?;
        let candidates = batch.candidates(&refs)?;
        bisect(&candidates, |group, step, retry| {
            reached = group.iter().map(|candidate| candidate.reference().to_owned()).collect();
            step_reached = step;
            queue::check_shutdown(shutdown)?;
            if step == 0 {
                let jobs = batch.prepare_tree(group, &candidates, step, &first.inputs.tree, commit, retry)?;
                let remaining = jobs
                    .into_iter()
                    .filter(|spec| spec.inputs.profile != first.inputs.profile);
                let mut documents = vec![first.clone()];
                documents.extend(batch.run_jobs(remaining)?);
                verdict(&documents)
            } else {
                verdict(&batch.probe(group, &candidates, step, retry)?)
            }
        })
    })();
    if let Err(failure) = &outcome
        && shutdown()
    {
        state.json(
            format!("runs/{}/logs/batch-interrupted.json", first.job_id),
            &json!({
                "status": "interrupted",
                "reason": failure.reason,
                "refs": reached,
                "bisect_steps": step_reached,
            }),
        )?;
        return Ok(());
    }
    outcome
}

#[derive(PartialEq, Eq)]
enum Verdict {
    Pass,
    Fail(BTreeSet<String>),
    Stop,
}

fn verdict(documents: &[Document]) -> Result<Verdict, Error> {
    let mut failures = BTreeSet::new();
    for doc in documents {
        if !matches!(doc.status, Status::Pass | Status::Fail) {
            return Ok(Verdict::Stop);
        }
        failures.extend(
            doc.run_block()?
                .tests
                .into_iter()
                .filter(|test| test.status == TestStatus::Fail)
                .map(|test| test.name),
        );
    }
    Ok(if failures.is_empty() {
        Verdict::Pass
    } else {
        Verdict::Fail(failures)
    })
}

fn bisect<T>(
    candidates: &[T],
    mut probe: impl FnMut(&[T], u32, &BTreeSet<String>) -> Result<Verdict, Error>,
) -> Result<(), Error> {
    fn visit<T>(
        candidates: &[T],
        step: &mut u32,
        retry: &mut BTreeSet<String>,
        probe: &mut impl FnMut(&[T], u32, &BTreeSet<String>) -> Result<Verdict, Error>,
    ) -> Result<Verdict, Error> {
        let verdict = probe(candidates, *step, retry)?;
        if let Verdict::Fail(tests) = &verdict {
            // Keep observed failures available to later probes, including the sibling branch.
            retry.extend(tests.iter().cloned());
            if candidates.len() > 1 {
                let (left, right) = candidates.split_at(candidates.len() / 2);
                *step += 1;
                if visit(left, step, retry, probe)? == Verdict::Stop {
                    return Ok(Verdict::Stop);
                }
                *step += 1;
                return visit(right, step, retry, probe);
            }
        }
        Ok(verdict)
    }

    visit(candidates, &mut 0, &mut BTreeSet::new(), &mut probe).map(|_| ())
}

impl<'a> BatchRun<'a> {
    fn load(
        state: &'a State,
        caller: &'a Caller,
        priority: Option<u8>,
        shutdown: &'a dyn Fn() -> bool,
    ) -> Result<Self, Error> {
        let deployment = Deployment::load(state)?;
        let (repo, base, main) = build::resolve_source(state, "refs/heads/main")?;
        Ok(Self {
            deployment,
            caller,
            main: main.ok_or_else(|| error(2, "mirror main has no commit"))?,
            base,
            repo,
            priority,
            shutdown,
        })
    }

    fn candidates(&self, refs: &[&str]) -> Result<Vec<Candidate>, Error> {
        let state = self.deployment.state;
        let mut seen = BTreeSet::new();
        let reviewed = {
            let _mirror = state.lock("mirror", Duration::from_secs(300))?;
            refs.iter()
                .map(|reference| {
                    if !valid_queue_ref(reference) || !seen.insert(reference) {
                        return Err(error(2, format!("invalid or repeated queue ref {reference}")));
                    }
                    merge::reviewed_ref(state, &self.repo, reference)
                })
                .collect::<Result<Vec<_>, _>>()?
        };
        reviewed
            .into_iter()
            .map(|reviewed| {
                queue::check_shutdown(self.shutdown)?;
                let entry = &reviewed.0;
                let base = crate::migration::resolve(&self.repo, &entry.base_commit)?;
                refuse_high(
                    &entry.reference,
                    risk::classify_for_run(state, &entry.tree, &base, RiskClass::TestOnly)?,
                )?;
                let plans =
                    run::plans_from_tree(state, &self.repo, &entry.tree, Selection::Card(entry.card), None, false)?;
                for plan in plans.values() {
                    refuse_high(&entry.reference, plan.profile.risk())?;
                }
                let tests = plans.values().flat_map(|plan| plan.tests().iter().cloned()).collect();
                Ok(Candidate { reviewed, tests })
            })
            .collect()
    }

    fn prepare(
        &self,
        candidates: &[Candidate],
        selectors: &[Candidate],
        step: u32,
        retry: &BTreeSet<String>,
    ) -> Result<Vec<Pending>, Error> {
        queue::check_shutdown(self.shutdown)?;
        let state = self.deployment.state;
        let scratch = state.path(format!("batch-{}", job_id("run")?))?;
        fs::create_dir(&scratch)?;
        let combined = self.combine(&scratch, candidates);
        state.remove(&scratch)?;
        let (tree, commit) = combined?;
        self.prepare_tree(candidates, selectors, step, &tree, &commit, retry)
    }

    fn prepare_tree(
        &self,
        candidates: &[Candidate],
        selectors: &[Candidate],
        step: u32,
        tree: &str,
        commit: &str,
        retry: &BTreeSet<String>,
    ) -> Result<Vec<Pending>, Error> {
        queue::check_shutdown(self.shutdown)?;
        let state = self.deployment.state;
        let refs: Vec<_> = candidates
            .iter()
            .map(|candidate| candidate.reference().to_owned())
            .collect();
        let plans = plans_for_probe(
            state,
            &self.repo,
            tree,
            candidates.iter().map(|candidate| &candidate.tests),
            retry,
        )?;
        for plan in plans.values() {
            refuse_high(
                &refs.join(", "),
                risk::classify_for_run(state, tree, &self.base, plan.profile.risk())?,
            )?;
        }
        let request = RunRequest {
            deployment: &self.deployment,
            caller: self.caller,
            reference: commit,
            tree,
            commit: Some(commit),
            base: &self.base,
            card: None,
            no_wait: false,
            priority: self.priority,
            values: &BTreeMap::new(),
            flags: &BTreeSet::new(),
        };
        let mut jobs = Vec::new();
        for (profile, plan) in &plans {
            let mut spec = request.pending(profile, plan)?;
            spec.request["batch"] = serde_json::to_value(batch_block(
                &refs,
                selectors
                    .iter()
                    .map(|candidate| (candidate.reference(), &candidate.tests)),
                plan.tests(),
                step,
            ))
            .map_err(io::Error::other)?;
            jobs.push((plan, spec));
        }
        if !self.deployment.gate_passed(&jobs[0].1)? {
            let gate = super::super::super::gate::run_until(
                state,
                self.caller,
                &[tree.into(), "--base".into(), self.base.clone().into()],
                self.shutdown,
            )?;
            if gate.status != Status::Pass {
                return Err(error(2, format!("batch tree {tree} failed gate {}", gate.job_id)));
            }
        }
        for (plan, spec) in &jobs {
            queue::check_shutdown(self.shutdown)?;
            Dispatcher {
                state,
                backend: &self.deployment,
                plan,
            }
            .preflight(spec)?;
        }
        Ok(jobs.into_iter().map(|(_, spec)| spec).collect())
    }

    fn probe(
        &self,
        candidates: &[Candidate],
        selectors: &[Candidate],
        step: u32,
        retry: &BTreeSet<String>,
    ) -> Result<Vec<Document>, Error> {
        self.run_jobs(self.prepare(candidates, selectors, step, retry)?)
    }

    fn run_jobs(&self, jobs: impl IntoIterator<Item = Pending>) -> Result<Vec<Document>, Error> {
        let mut documents = Vec::new();
        for spec in jobs {
            let doc = queue::run_local_until(
                self.deployment.state,
                &self.deployment,
                spec,
                self.priority,
                self.shutdown,
            )
            .map_err(super::super::super::serve::queue_error)?;
            let stop = !matches!(doc.status, Status::Pass | Status::Fail);
            documents.push(doc);
            if stop {
                break;
            }
        }
        Ok(documents)
    }

    fn combine(&self, scratch: &Path, candidates: &[Candidate]) -> Result<(String, String), Error> {
        let reviewed = candidates
            .iter()
            .map(|candidate| &candidate.reviewed)
            .collect::<Vec<_>>();
        merge::combine(self.deployment.state, scratch, &self.main, &reviewed)
    }
}

fn plans_for_probe<'a>(
    state: &State,
    repo: &Path,
    tree: &str,
    selections: impl IntoIterator<Item = &'a BTreeSet<String>>,
    retry: &BTreeSet<String>,
) -> Result<BTreeMap<String, Plan>, Error> {
    let selected = selections.into_iter().flatten().cloned().collect();
    run::plans_from_tree(
        state,
        repo,
        tree,
        Selection::Batch {
            selected: &selected,
            retry,
        },
        None,
        false,
    )
}

fn refuse_high(reference: &str, risk: RiskClass) -> Result<(), Error> {
    if risk.is_high() {
        return Err(error(
            2,
            format!("{reference} is high risk ({}) and cannot be batched", risk.as_str()),
        ));
    }
    Ok(())
}

fn batch_block<'a>(
    refs: &[String],
    selectors: impl IntoIterator<Item = (&'a str, &'a BTreeSet<String>)>,
    tests: &[String],
    step: u32,
) -> Batch {
    let selectors: Vec<_> = selectors.into_iter().collect();
    let in_probe = |reference: &str| refs.iter().any(|current| current == reference);
    let selected_here: BTreeSet<_> = selectors
        .iter()
        .filter(|(reference, _)| in_probe(reference))
        .flat_map(|(_, selected)| selected.iter())
        .collect();
    let mut attribution = Vec::new();
    for (reference, selected) in selectors {
        let local = in_probe(reference);
        attribution.extend(
            tests
                .iter()
                .filter(|test| selected.contains(*test) && (local || !selected_here.contains(*test)))
                .map(|test| Attribution {
                    test: test.clone(),
                    r#ref: reference.to_owned(),
                    carried: !local,
                }),
        );
    }
    Batch {
        refs: refs.to_vec(),
        attribution,
        bisect_steps: step,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn fake_runs(bad: &[&str]) -> (Vec<Vec<&'static str>>, Vec<&'static str>) {
        let mut runs = Vec::new();
        let mut isolated = Vec::new();
        bisect(&["a", "b", "c"], |group, step, _| {
            assert_eq!(step as usize, runs.len());
            runs.push(group.to_vec());
            let failed = group.iter().any(|reference| bad.contains(reference));
            if let [reference] = group
                && failed
            {
                isolated.push(*reference);
            }
            Ok(if failed {
                Verdict::Fail(BTreeSet::from(["test".into()]))
            } else {
                Verdict::Pass
            })
        })
        .unwrap();
        (runs, isolated)
    }

    #[test]
    fn passing_batch_uses_one_guest_run() {
        let (runs, isolated) = fake_runs(&[]);
        assert_eq!(runs, [vec!["a", "b", "c"]]);
        assert!(isolated.is_empty());
    }

    #[test]
    fn batch_isolates_one_bad_candidate() {
        let (runs, isolated) = fake_runs(&["b"]);
        assert_eq!(
            runs,
            [vec!["a", "b", "c"], vec!["a"], vec!["b", "c"], vec!["b"], vec!["c"]]
        );
        assert_eq!(isolated, ["b"]);
    }

    #[test]
    fn batch_carries_a_failed_test_after_its_selector_leaves() {
        let root = std::env::temp_dir().join(format!("rounds-batch-tests-{}", std::process::id()));
        let repo = root.join("src");
        let manifests = repo.join("windrivers2/tests");
        fs::create_dir_all(&manifests).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        let git = |args: &[&str]| {
            String::from_utf8(rounds_core::work::git(&repo, args.iter().copied()).unwrap())
                .unwrap()
                .trim()
                .to_owned()
        };
        git(&["init", "-q"]);
        fs::write(
            repo.join("windrivers2/profiles.toml"),
            r#"
schema = 1
[profile.default]
description = "Fixture"
risk = "user-mode"
switches = {}
"#,
        )
        .unwrap();
        for name in ["alpha", "beta", "gamma", "batch-only"] {
            fs::write(
                manifests.join(format!("{name}.test.toml")),
                format!(
                    r#"
schema = 1
name = "{name}"
program = "{name}.exe"
profile = "default"
session = "interactive"
reference = "warp"
reference_args = []
compare = ["^RESULT"]
legacy_exit_line = false
precondition = "desktop"
args = []
expected_exit = 0
timeout_s = 180
risk = "user-mode"
judged = ["^RESULT"]
cards = [470]
cold = false
steps = []
collectors = []
"#
                ),
            )
            .unwrap();
        }
        git(&["add", "windrivers2"]);
        let full = git(&["write-tree"]);
        git(&["rm", "-f", "windrivers2/tests/batch-only.test.toml"]);
        let subset = git(&["write-tree"]);
        let state = State::open(&root).unwrap();

        let a = BTreeSet::from(["alpha".into(), "batch-only".into()]);
        let b = BTreeSet::from(["beta".into()]);
        let c = BTreeSet::from(["gamma".into()]);
        let mut isolated = Vec::new();
        let selectors = [("a", &a), ("b", &b), ("c", &c)];
        bisect(&selectors, |group, step, retry| {
            let tree = if group.iter().any(|(reference, _)| *reference == "a") {
                &full
            } else {
                &subset
            };
            let plans = plans_for_probe(&state, &repo, tree, group.iter().map(|(_, tests)| *tests), retry)?;
            let tests = plans["default"].tests();

            // B breaks alpha even when A is absent. A's second test only exists when A is present.
            let has_b = group.iter().any(|(reference, _)| *reference == "b");
            let failed = tests
                .iter()
                .filter(|name| has_b && matches!(name.as_str(), "alpha" | "batch-only"))
                .cloned()
                .collect::<BTreeSet<_>>();
            if step > 0 && !group.iter().any(|(reference, _)| *reference == "a") {
                assert!(!tests.iter().any(|name| name == "batch-only"));
            }
            if failed.is_empty() {
                return Ok(Verdict::Pass);
            }
            if let [(reference, _)] = group {
                let refs = [(*reference).to_owned()];
                let result = batch_block(&refs, selectors, tests, step);
                assert_eq!(
                    serde_json::to_value(result).unwrap(),
                    json!({
                        "refs": ["b"],
                        "attribution": [
                            {"test": "alpha", "ref": "a", "carried": true},
                            {"test": "beta", "ref": "b"}
                        ],
                        "bisect_steps": step,
                    }),
                );
                isolated.push(*reference);
            }
            Ok(Verdict::Fail(failed))
        })
        .unwrap();
        fs::remove_dir_all(root).unwrap();
        assert_eq!(isolated, ["b"]);
    }

    #[test]
    fn background_shutdown_records_the_subset() {
        let root = std::env::temp_dir().join(format!("rounds-batch-shutdown-{}", std::process::id()));
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        let state = State::open(&root).unwrap();
        let mut first = Document::decode(include_bytes!("../../../../../tests/fixtures/results/run.json")).unwrap();
        let refs = ["refs/queue/470/1", "refs/queue/471/1"];
        first.request["no_wait"] = json!(true);
        first.block.get_mut("run").unwrap()["batch"] = json!({
            "refs": refs,
            "attribution": [],
            "bisect_steps": 0,
        });

        resume(&state, &first, &|| true).unwrap();

        let marker = state
            .path(format!("runs/{}/logs/batch-interrupted.json", first.job_id))
            .unwrap();
        let recorded: Value = serde_json::from_slice(&fs::read(marker).unwrap()).unwrap();
        fs::remove_dir_all(root).unwrap();
        assert_eq!(recorded["status"], "interrupted");
        assert_eq!(recorded["refs"], json!(refs));
        assert_eq!(recorded["bisect_steps"], 0);
    }

    #[test]
    fn batch_isolates_two_bad_candidates() {
        let (runs, isolated) = fake_runs(&["a", "c"]);
        assert_eq!(runs.len(), 5);
        assert_eq!(isolated, ["a", "c"]);
    }

    #[test]
    fn batch_infra_does_not_blame_candidates() {
        let mut count = 0;
        bisect(&["a", "b", "c"], |_, _, _| {
            count += 1;
            Ok(if count == 1 {
                Verdict::Fail(BTreeSet::from(["test".into()]))
            } else {
                Verdict::Stop
            })
        })
        .unwrap();
        assert_eq!(count, 2);
    }

    #[test]
    fn batch_refuses_all_pt14_high_risk_classes() {
        for class in [RiskClass::MemoryManagement, RiskClass::Restart, RiskClass::KernelSubmit] {
            let refusal = refuse_high("refs/queue/470/1", class).unwrap_err();
            assert_eq!(refusal.code, 2);
            assert!(refusal.reason.contains("refs/queue/470/1"));
        }
        for class in [RiskClass::UserMode, RiskClass::TestOnly] {
            refuse_high("refs/queue/470/1", class).unwrap();
        }
    }

    #[test]
    fn batch_attributes_shared_and_distinct_tests_to_candidates() {
        let a = BTreeSet::from(["shared".into(), "alpha".into()]);
        let b = BTreeSet::from(["shared".into(), "beta".into()]);
        let rows = batch_block(
            &["ref-a".into(), "ref-b".into()],
            [("ref-a", &a), ("ref-b", &b)],
            &["shared".into(), "beta".into()],
            0,
        )
        .attribution;
        assert_eq!(
            rows.iter()
                .map(|row| (row.test.as_str(), row.r#ref.as_str()))
                .collect::<Vec<_>>(),
            [("shared", "ref-a"), ("shared", "ref-b"), ("beta", "ref-b")]
        );
    }
}
