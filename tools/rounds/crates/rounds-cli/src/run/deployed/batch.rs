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
}

pub(in super::super) fn execute(
    state: &State,
    caller: &Caller,
    refs: &[&str],
    values: &BTreeMap<&str, &str>,
    flags: &BTreeSet<&str>,
    json_mode: bool,
) -> Result<(String, u8), Error> {
    let batch = BatchRun::load(
        state,
        caller,
        values.get("--priority").and_then(|value| value.parse().ok()),
    )?;
    let candidates = batch.candidates(refs)?;
    if flags.contains("--no-wait") {
        let mut first = batch
            .prepare(&candidates, 0)?
            .into_iter()
            .next()
            .ok_or_else(|| error(70, "batch prepared no runs"))?;
        first.request["no_wait"] = json!(true);
        let result =
            queue::submit_background(state, first, batch.priority).map_err(super::super::super::serve::queue_error)?;
        return output(vec![result], json_mode);
    }
    let mut results = Vec::new();
    bisect(&candidates, |group, step| {
        let documents = batch.probe(group, step)?;
        let verdict = verdict(&documents)?;
        for doc in documents {
            results.push(serde_json::to_value(doc).map_err(io::Error::other)?);
        }
        Ok(verdict)
    })?;
    output(results, json_mode)
}

pub(super) fn resume(state: &State, first: &Document) -> Result<(), Error> {
    if first.kind != "run" || first.request["no_wait"] != true || !matches!(first.status, Status::Pass | Status::Fail) {
        return Ok(());
    }
    let Some(run) = first.run_block()?.batch else {
        return Ok(());
    };
    let refs = run.refs.iter().map(String::as_str).collect::<Vec<_>>();
    let mut batch = BatchRun::load(
        state,
        &first.caller,
        first.request["priority"].as_u64().map(|value| value as u8),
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
    bisect(&candidates, |group, step| {
        if step == 0 {
            let jobs = batch.prepare_tree(group, step, &first.inputs.tree, commit)?;
            let remaining = jobs
                .into_iter()
                .filter(|spec| spec.inputs.profile != first.inputs.profile);
            let mut documents = vec![first.clone()];
            documents.extend(batch.run_jobs(remaining)?);
            verdict(&documents)
        } else {
            verdict(&batch.probe(group, step)?)
        }
    })
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Verdict {
    Pass,
    Fail,
    Stop,
}

fn verdict(documents: &[Document]) -> Result<Verdict, Error> {
    let mut verdict = Verdict::Pass;
    for doc in documents {
        if !matches!(doc.status, Status::Pass | Status::Fail) {
            return Ok(Verdict::Stop);
        }
        if doc
            .run_block()?
            .tests
            .iter()
            .any(|test| test.status == TestStatus::Fail)
        {
            verdict = Verdict::Fail;
        }
    }
    Ok(verdict)
}

fn bisect<T>(candidates: &[T], mut probe: impl FnMut(&[T], u32) -> Result<Verdict, Error>) -> Result<(), Error> {
    fn visit<T>(
        candidates: &[T],
        step: &mut u32,
        probe: &mut impl FnMut(&[T], u32) -> Result<Verdict, Error>,
    ) -> Result<Verdict, Error> {
        let verdict = probe(candidates, *step)?;
        if verdict == Verdict::Fail && candidates.len() > 1 {
            let (left, right) = candidates.split_at(candidates.len() / 2);
            *step += 1;
            if visit(left, step, probe)? == Verdict::Stop {
                return Ok(Verdict::Stop);
            }
            *step += 1;
            return visit(right, step, probe);
        }
        Ok(verdict)
    }

    visit(candidates, &mut 0, &mut probe).map(|_| ())
}

impl<'a> BatchRun<'a> {
    fn load(state: &'a State, caller: &'a Caller, priority: Option<u8>) -> Result<Self, Error> {
        let deployment = Deployment::load(state)?;
        let (repo, base, main) = build::resolve_source(state, "refs/heads/main")?;
        Ok(Self {
            deployment,
            caller,
            main: main.ok_or_else(|| error(2, "mirror main has no commit"))?,
            base,
            repo,
            priority,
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

    fn prepare(&self, candidates: &[Candidate], step: u32) -> Result<Vec<Pending>, Error> {
        let state = self.deployment.state;
        let scratch = state.path(format!("batch-{}", job_id("run")?))?;
        fs::create_dir(&scratch)?;
        let combined = self.combine(&scratch, candidates);
        fs::remove_dir(&scratch)?;
        let (tree, commit) = combined?;
        self.prepare_tree(candidates, step, &tree, &commit)
    }

    fn prepare_tree(
        &self,
        candidates: &[Candidate],
        step: u32,
        tree: &str,
        commit: &str,
    ) -> Result<Vec<Pending>, Error> {
        let state = self.deployment.state;
        let refs: Vec<_> = candidates
            .iter()
            .map(|candidate| candidate.reference().to_owned())
            .collect();
        let tests = candidates
            .iter()
            .flat_map(|candidate| candidate.tests.iter().cloned())
            .collect::<BTreeSet<_>>()
            .into_iter()
            .collect::<Vec<_>>()
            .join(",");
        let plans = run::plans_from_tree(state, &self.repo, tree, Selection::Tests(&tests), None, false)?;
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
            spec.request["batch"] = serde_json::to_value(Batch {
                refs: refs.clone(),
                attribution: attribution(
                    candidates
                        .iter()
                        .map(|candidate| (candidate.reference(), &candidate.tests)),
                    plan.tests(),
                ),
                bisect_steps: step,
            })
            .map_err(io::Error::other)?;
            jobs.push((plan, spec));
        }
        if !self.deployment.gate_passed(&jobs[0].1)? {
            let gate = super::super::super::gate::run(
                state,
                self.caller,
                &[tree.into(), "--base".into(), self.base.clone().into()],
            )?;
            if gate.status != Status::Pass {
                return Err(error(2, format!("batch tree {tree} failed gate {}", gate.job_id)));
            }
        }
        for (plan, spec) in &jobs {
            Dispatcher {
                state,
                backend: &self.deployment,
                plan,
            }
            .preflight(spec)?;
        }
        Ok(jobs.into_iter().map(|(_, spec)| spec).collect())
    }

    fn probe(&self, candidates: &[Candidate], step: u32) -> Result<Vec<Document>, Error> {
        self.run_jobs(self.prepare(candidates, step)?)
    }

    fn run_jobs(&self, jobs: impl IntoIterator<Item = Pending>) -> Result<Vec<Document>, Error> {
        let mut documents = Vec::new();
        for spec in jobs {
            let doc = queue::run_local(self.deployment.state, &self.deployment, spec, self.priority)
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

fn refuse_high(reference: &str, risk: RiskClass) -> Result<(), Error> {
    if risk.is_high() {
        return Err(error(
            2,
            format!("{reference} is high risk ({}) and cannot be batched", risk.as_str()),
        ));
    }
    Ok(())
}

fn attribution<'a>(
    candidates: impl IntoIterator<Item = (&'a str, &'a BTreeSet<String>)>,
    tests: &[String],
) -> Vec<Attribution> {
    let mut attribution = Vec::new();
    for (reference, owned) in candidates {
        attribution.extend(
            tests
                .iter()
                .filter(|test| owned.contains(*test))
                .map(|test| Attribution {
                    test: test.clone(),
                    r#ref: reference.to_owned(),
                }),
        );
    }
    attribution
}

#[cfg(test)]
mod tests {
    use super::*;

    fn fake_runs(bad: &[&str]) -> (Vec<Vec<&'static str>>, Vec<&'static str>) {
        let mut runs = Vec::new();
        let mut isolated = Vec::new();
        bisect(&["a", "b", "c"], |group, step| {
            assert_eq!(step as usize, runs.len());
            runs.push(group.to_vec());
            let failed = group.iter().any(|reference| bad.contains(reference));
            if let [reference] = group
                && failed
            {
                isolated.push(*reference);
            }
            Ok(if failed { Verdict::Fail } else { Verdict::Pass })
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
    fn batch_isolates_two_bad_candidates() {
        let (runs, isolated) = fake_runs(&["a", "c"]);
        assert_eq!(runs.len(), 5);
        assert_eq!(isolated, ["a", "c"]);
    }

    #[test]
    fn batch_infra_does_not_blame_candidates() {
        let mut count = 0;
        bisect(&["a", "b", "c"], |_, _| {
            count += 1;
            Ok(if count == 1 { Verdict::Fail } else { Verdict::Stop })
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
        let rows = attribution([("ref-a", &a), ("ref-b", &b)], &["shared".into(), "beta".into()]);
        assert_eq!(
            rows.iter()
                .map(|row| (row.test.as_str(), row.r#ref.as_str()))
                .collect::<Vec<_>>(),
            [("shared", "ref-a"), ("shared", "ref-b"), ("beta", "ref-b")]
        );
    }
}
