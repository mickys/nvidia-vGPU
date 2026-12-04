//! Rebase reviewed queue commits and publish only exact, gated trees.

use super::{Entry, Lifecycle, MIRROR, Result, Review, Verdict, WAIT};
use crate::job::{Job, Measurement};
use crate::result::{Bounds, Caller, Document, InfraEvent, Inputs, Pending, Role, Status, Tool};
use crate::state::{State, StateLock, utc_now};
use crate::work::{Error, GitDeadline, git, git_identity, git_ls_remote, git_push, git_text, git_with_input};
use serde::{Deserialize, Serialize};
use serde_json::json;
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::io::{self, Read};
use std::path::Path;
use std::process::Stdio;

const MAIN: &str = "refs/heads/main";

#[derive(Default, Deserialize)]
pub struct Settings {
    #[serde(rename = "merge", default)]
    publication: Publication,
    #[serde(default)]
    attribution: BTreeMap<String, String>,
}

#[derive(Deserialize)]
struct Publication {
    push_remote: String,
}

impl Default for Publication {
    fn default() -> Self {
        Self {
            push_remote: "origin".into(),
        }
    }
}

impl Settings {
    pub fn installed(executable: &Path, state: &State) -> Result<Self> {
        let config = fs::read_to_string(executable.with_file_name("config/rounds.toml"))?;
        let mut settings: Self = toml::from_str(&config).map_err(|error| Error::new(2, error.to_string()))?;
        let executable = executable.canonicalize()?;
        let mut parents = executable.ancestors().skip(2);
        if let (Some(tool), Some(tmp)) = (parents.next(), parents.next())
            && tool.ends_with("tmp/tool")
            && tmp != state.tmp()
        {
            settings.publication.push_remote.clear();
        }
        Ok(settings)
    }

    fn attribution(&self, agent: &str) -> Result<&str> {
        self.attribution
            .iter()
            .filter(|(model, _)| {
                agent == *model
                    || (!model.is_empty()
                        && agent
                            .strip_prefix(model.as_str())
                            .is_some_and(|suffix| suffix.starts_with(' ')))
            })
            .max_by_key(|(model, _)| model.len())
            .map(|(_, value)| value)
            .map(|value| value.strip_prefix("Co-Authored-By: ").unwrap_or(value))
            .filter(|value| !value.trim().is_empty() && !value.contains(['\n', '\r']))
            .ok_or_else(|| Error::new(2, format!("missing or invalid attribution for {agent}")))
    }
}

struct Accepted {
    entry: Entry,
    review: Review,
    title: String,
    attribution: String,
}

struct Candidate {
    tree: String,
    base_tree: String,
}

#[derive(Serialize)]
struct MergedRef {
    #[serde(rename = "ref")]
    reference: String,
    old_tree: String,
    new_tree: String,
    patch_id: String,
    review_id: String,
    carried_review: bool,
    gate_job: String,
    commit: String,
}

#[derive(Serialize)]
struct Report {
    refs: Vec<MergedRef>,
    main_before: String,
    main_after: String,
    pushed: bool,
}

#[derive(Deserialize, Serialize)]
struct Journal {
    #[serde(rename = "ref")]
    reference: String,
    new_commit: String,
    main_before: String,
    #[serde(default)]
    gated_tree: Option<String>,
    step: JournalStep,
}

#[derive(Clone, Copy, PartialEq, Deserialize, Serialize)]
#[serde(rename_all = "kebab-case")]
enum JournalStep {
    Prepared,
    Done,
}

pub fn require_coordinator(caller: &Caller) -> Result<()> {
    if caller.role != Role::Coordinator {
        return Err(Error::new(2, "only the coordinator may merge"));
    }
    Ok(())
}

pub fn execute(
    state: &State,
    caller: &Caller,
    references: &[String],
    settings: &Settings,
    tool: Tool,
    mut gate: impl FnMut(&str, &str, u32) -> Result<Document>,
) -> Result<Document> {
    require_coordinator(caller)?;
    if references.iter().collect::<BTreeSet<_>>().len() != references.len() {
        return Err(Error::new(2, "duplicate queue ref"));
    }
    let mirror = state.path(MIRROR)?;
    let (main, main_tree, accepted) = {
        let _mirror = state.lock("mirror", WAIT)?;
        recover_locked(state, &mirror, Some(settings))?;
        let main = git_text(&mirror, ["rev-parse", MAIN])?;
        let tree = tree_of(&mirror, &main)?;
        let accepted = references
            .iter()
            .map(|reference| accepted_ref(state, &mirror, reference, settings))
            .collect::<Result<Vec<_>>>()?;
        (main, tree, accepted)
    };
    let mut job = new_job(state, caller, references, tool, &main, main_tree)?;
    let mut report = Report {
        refs: vec![],
        main_before: main.clone(),
        main_after: main,
        pushed: false,
    };
    let outcome = if accepted.is_empty() {
        retry_push(state, &mirror, settings, &mut report)
    } else {
        train(state, &mut job, &mirror, &accepted, &mut report, settings, &mut gate)
    };
    job.result_mut()
        .block
        .insert("merge".into(), serde_json::to_value(report).map_err(io::Error::other)?);
    let (status, code, summary) = match outcome {
        Ok(()) => (Status::Pass, 0, "merge complete".to_owned()),
        Err(error) => {
            if error.reason.starts_with("push failed:") {
                job.result_mut().infra_events.push(InfraEvent {
                    kind: "push-failed".into(),
                    at_utc: utc_now(),
                    step: "push".into(),
                    detail: json!(error.reason),
                    evidence: None,
                });
            }
            let status = match error.code {
                1 | 2 | 6 => Status::Fail,
                _ => Status::Infra,
            };
            let summary = error.reason.replace(['\n', '\r'], " ").chars().take(200).collect();
            let code = if status == Status::Infra { 4 } else { error.code };
            (status, code, summary)
        }
    };
    job.result_mut().exit_code = code;
    let result = job.finish(status, &summary)?;
    Ok(result)
}

fn retry_push(state: &State, mirror: &Path, settings: &Settings, report: &mut Report) -> Result<()> {
    let _mirror = state.lock("mirror", WAIT)?;
    let src_lock = state.lock("src-main", WAIT)?;
    let src = state.tmp().with_file_name("src");
    let main = git_text(mirror, ["rev-parse", MAIN])?;
    if git_text(&src, ["rev-parse", MAIN])? != main {
        return Err(Error::new(2, "src main differs from mirror main"));
    }
    report.main_after = main;
    let remote = &settings.publication.push_remote;
    if remote.is_empty() {
        return Ok(());
    }

    let push_url = git_text(&src, ["remote", "get-url", "--push", "--all", "--", remote]).map_err(push_failure)?;
    if push_url.is_empty() || push_url.contains('\n') {
        return Err(Error::new(4, "push failed: retry requires one push URL"));
    }
    let advertised = git_ls_remote(&src, &push_url, MAIN).map_err(push_failure)?;
    let remote_tip = std::str::from_utf8(&advertised)
        .ok()
        .and_then(|output| output.strip_suffix("\trefs/heads/main\n"))
        .filter(|tip| tip.len() == report.main_after.len() && tip.bytes().all(|byte| byte.is_ascii_hexdigit()))
        .ok_or_else(|| Error::new(4, "push failed: invalid remote main advertisement"))?;
    if git(
        &src,
        [
            "--no-replace-objects",
            "merge-base",
            "--is-ancestor",
            remote_tip,
            &report.main_after,
        ],
    )
    .is_err()
    {
        return Err(Error::new(
            4,
            "push failed: remote main is not an ancestor of local main",
        ));
    }

    let mut journals = BTreeMap::new();
    for record in super::children(state, &state.path("state/merge")?)? {
        if record.extension().is_none_or(|ext| ext != "json") {
            continue;
        }
        let journal: Journal = super::read(&state.path(&record)?)?;
        if journal.step != JournalStep::Done {
            continue;
        }
        // Archived proofs are named <job>.<commit>.json. Legacy <job>.json
        // records still use only their payload for retry.
        let mut parts = record
            .file_stem()
            .unwrap_or_default()
            .as_encoded_bytes()
            .splitn(2, |&byte| byte == b'.');
        if let (Some(job), Some(commit)) = (parts.next(), parts.next()) {
            if commit != journal.new_commit.as_bytes() {
                return Err(Error::new(4, "push failed: proof filename does not match its commit"));
            }
            let entry = super::lookup(state, &journal.reference).map_err(push_failure)?;
            if entry.merge_job.as_deref().map(str::as_bytes) != Some(job) {
                return Err(Error::new(
                    4,
                    "push failed: proof filename does not match its merge job",
                ));
            }
        }
        if journals.insert(journal.new_commit.clone(), journal).is_some() {
            return Err(Error::new(4, "push failed: duplicate publication journal for a commit"));
        }
    }

    // Follow exact single-parent commits so no side history can bypass the journal.
    let mut commit = report.main_after.as_str();
    loop {
        let journal = journals
            .get(commit)
            .ok_or_else(|| Error::new(4, format!("push failed: {commit} has no completed gated publication")))?;
        let details =
            git_text(&src, ["--no-replace-objects", "show", "-s", "--format=%T%n%P", commit]).map_err(push_failure)?;
        let (tree, parent) = details.split_once('\n').unwrap_or_default();
        if journal.gated_tree.as_deref() != Some(tree)
            || parent.is_empty()
            || parent.contains(' ')
            || parent != journal.main_before
        {
            return Err(Error::new(4, "push failed: commit has no matching gated publication"));
        }
        // Keep requiring a gated local tip even when it has already been published.
        if commit == remote_tip || parent == remote_tip {
            break;
        }
        commit = &journal.main_before;
    }
    publish(&src, remote, &report.main_after, remote_tip, &src_lock)?;
    report.pushed = true;
    Ok(())
}

fn accepted_ref(state: &State, mirror: &Path, reference: &str, settings: &Settings) -> Result<Accepted> {
    let (entry, review) = reviewed_ref(state, mirror, reference)?;
    let title = git_text(mirror, ["show", "-s", "--format=%s", &entry.commit])?;
    if !title.contains(": ") || !title.ends_with(&format!(" (#{})", entry.card)) {
        return Err(Error::new(2, format!("{reference} has an invalid submit title")));
    }
    let attribution = settings.attribution(&entry.submitter)?.into();
    Ok(Accepted {
        entry,
        review,
        title,
        attribution,
    })
}

pub fn reviewed_ref(state: &State, mirror: &Path, reference: &str) -> Result<(Entry, Review)> {
    let entry = super::lookup(state, reference)?;
    let review = latest_review(state, &entry)?;
    if super::ref_commit(mirror, reference)?.as_ref() != Some(&entry.commit)
        || tree_of(mirror, &entry.commit)? != entry.tree
        || git_text(mirror, ["rev-parse", &format!("{}^", entry.commit)])? != entry.base_commit
        || super::patch_id(mirror, &entry.base_commit, &entry.commit)?.as_ref() != Some(&review.patch_id)
    {
        return Err(Error::new(2, format!("{reference} differs from its reviewed commit")));
    }
    Ok((entry, review))
}

fn latest_review(state: &State, entry: &Entry) -> Result<Review> {
    let review = super::reviews(state, &entry.tree)?.pop().map(|(_, review)| review);
    review
        .filter(|review| {
            entry.state == Lifecycle::Gated
                && review.verdict == Verdict::Accepted
                && review.reference == entry.reference
                && review.commit == entry.commit
        })
        .ok_or_else(|| {
            Error::new(
                2,
                format!("{} requires gated state and an accepted review", entry.reference),
            )
        })
}

fn new_job<'a>(
    state: &'a State,
    caller: &Caller,
    references: &[String],
    tool: Tool,
    main: &str,
    tree: String,
) -> Result<Job<'a>> {
    let mut random = [0; 4];
    fs::File::open("/dev/urandom")?.read_exact(&mut random)?;
    let now = utc_now();
    let stamp = now.replace(['-', ':'], "");
    let job_id = format!("merge-{stamp}-{:08x}", u32::from_be_bytes(random));
    let sample = Measurement::sample_cpu(state)?;
    let scheduler = state.scheduler()?;
    let (reason, admission) = scheduler.measure_admission(Bounds { cpus: 1, mem_gib: 1 }, &sample, 0)?;
    if let Some(reason) = reason {
        return Err(Error::new(4, format!("merge admission refused: {reason}")));
    }
    let spec = Pending {
        schema: "rounds.result/1".into(),
        kind: "merge".into(),
        job_id,
        created_utc: now,
        tool,
        caller: caller.clone(),
        request: json!({"refs":references,"push":references.is_empty()}),
        inputs: Inputs {
            tree,
            commit: Some(main.into()),
            base_tree: None,
            profile: None,
            toolchain: "none".into(),
        },
        admission: Some(admission.clone()),
    };
    Ok(scheduler.create_admitted(spec.result(admission))?)
}

fn tree_of(repo: &Path, commit: &str) -> Result<String> {
    git_text(repo, ["rev-parse", &format!("{commit}^{{tree}}")])
}

fn commit_tree(repo: &Path, identity: &(String, String), tree: &str, parent: &str, message: &str) -> Result<String> {
    commit_tree_before(repo, identity, tree, parent, message, GitDeadline::default())
}

fn commit_tree_before(
    repo: &Path,
    identity: &(String, String),
    tree: &str,
    parent: &str,
    message: &str,
    deadline: GitDeadline,
) -> Result<String> {
    let (name, email) = identity;
    let bytes = deadline.with_input(
        repo,
        [
            "-c",
            &format!("user.name={name}"),
            "-c",
            &format!("user.email={email}"),
            "-c",
            "commit.gpgSign=false",
            "commit-tree",
            tree,
            "-p",
            parent,
            "-F",
            "-",
        ],
        Some(message.as_bytes().to_vec()),
    )?;
    Ok(String::from_utf8(bytes).map_err(io::Error::other)?.trim_end().into())
}

fn import(mirror: &Path, repo: &Path, commit: &str) -> Result<()> {
    import_before(mirror, repo, commit, GitDeadline::default())
}

fn import_before(mirror: &Path, repo: &Path, commit: &str, deadline: GitDeadline) -> Result<()> {
    deadline.git(
        mirror,
        [
            "fetch".as_ref(),
            "--no-write-fetch-head".as_ref(),
            "--no-tags".as_ref(),
            "--".as_ref(),
            repo.as_os_str(),
            commit.as_ref(),
        ],
    )?;
    Ok(())
}

fn rebase(
    repo: &Path,
    parent: &str,
    entry: &Entry,
    review: &Review,
    identity: &(String, String),
    deadline: GitDeadline,
) -> Result<(Candidate, String)> {
    deadline.git(repo, ["checkout", "--detach", "--force", parent])?;
    if let Err(error) = deadline.git(repo, ["cherry-pick", "--no-commit", &entry.commit]) {
        if !deadline.git(repo, ["ls-files", "-u"])?.is_empty() {
            return Err(Error::new(6, "conflict"));
        }
        return Err(error);
    }
    let tree = deadline.text(repo, ["write-tree"])?;
    let base_tree = deadline.text(repo, ["rev-parse", &format!("{parent}^{{tree}}")])?;
    let commit = commit_tree_before(repo, identity, &tree, parent, "rounds merge candidate", deadline)?;
    if super::patch_id_before(repo, parent, &commit, deadline)?.as_ref() != Some(&review.patch_id) {
        return Err(Error::new(6, "changed diff"));
    }
    Ok((Candidate { tree, base_tree }, commit))
}

/// Combine exact reviewed commits on a pinned main in a private clone.
pub fn combine(state: &State, scratch: &Path, main: &str, candidates: &[&(Entry, Review)]) -> Result<(String, String)> {
    let mirror = state.path(MIRROR)?;
    let identity = git_identity(state)?;
    let deadline = GitDeadline::after(WAIT);
    let _mirror = state.lock("mirror", deadline.remaining())?;
    let repo = scratch.join("combine");
    let operation = || {
        deadline.git(
            scratch,
            [
                "clone".as_ref(),
                "--shared".as_ref(),
                "--no-checkout".as_ref(),
                "--".as_ref(),
                mirror.as_os_str(),
                repo.as_os_str(),
            ],
        )?;
        let mut parent = main.to_owned();
        for (index, (entry, review)) in candidates.iter().copied().enumerate() {
            match rebase(&repo, &parent, entry, review, &identity, deadline) {
                Ok((_, commit)) => parent = commit,
                Err(error) if error.code == 6 => {
                    // Replay pairs against the pinned base before naming a peer.
                    // A conflict against main or a multi-way interaction has no known pair.
                    match rebase(&repo, main, entry, review, &identity, deadline) {
                        Ok(_) => {}
                        Err(failure) if failure.code == 6 => {
                            return Err(Error::new(
                                2,
                                format!(
                                    "{} cannot be rebased onto mirror main: {}",
                                    entry.reference, failure.reason
                                ),
                            ));
                        }
                        Err(failure) => return Err(failure),
                    }
                    for (peer, peer_review) in candidates[..index].iter().copied() {
                        let (_, peer_commit) = rebase(&repo, main, peer, peer_review, &identity, deadline)?;
                        match rebase(&repo, &peer_commit, entry, review, &identity, deadline) {
                            Ok(_) => {}
                            Err(pair) if pair.code == 6 => {
                                return Err(Error::new(
                                    2,
                                    format!(
                                        "{} and {} cannot be combined: {}",
                                        peer.reference, entry.reference, pair.reason
                                    ),
                                ));
                            }
                            Err(failure) => return Err(failure),
                        }
                    }
                    return Err(Error::new(
                        2,
                        format!(
                            "{} cannot be rebased onto the batch prefix: {}",
                            entry.reference, error.reason
                        ),
                    ));
                }
                Err(error) => return Err(error),
            }
        }
        let tree = deadline.text(&repo, ["rev-parse", &format!("{parent}^{{tree}}")])?;
        import_before(&mirror, &repo, &parent, deadline)?;
        Ok((tree, parent))
    };
    let result = operation();
    if repo.try_exists()? {
        fs::remove_dir_all(&repo)?;
    }
    result
}

type Gate<'a> = dyn FnMut(&str, &str, u32) -> Result<Document> + 'a;

fn check_gate(gate: &mut Gate<'_>, candidate: &Candidate, accepted: &Accepted) -> Result<Document> {
    let doc = gate(&candidate.tree, &candidate.base_tree, accepted.entry.card)?;
    if doc.kind != "gate"
        || crate::result::job_id_kind(&doc.job_id) != Some("gate")
        || doc.inputs.tree != candidate.tree
        || doc.inputs.base_tree.as_ref() != Some(&candidate.base_tree)
        || doc.request["card"].as_u64() != Some(u64::from(accepted.entry.card))
        || doc.request["suite"].as_array().is_none_or(|suites| !suites.is_empty())
        || doc.exit_code != doc.status.exit_code()
    {
        return Err(Error::new(4, "gate result does not match merge candidate"));
    }
    Ok(doc)
}

fn gate_prefixes(
    candidates: &[Candidate],
    accepted: &[Accepted],
    gate: &mut Gate<'_>,
    infra_events: &mut Vec<InfraEvent>,
) -> Vec<Result<Document>> {
    let mut checks: Vec<_> = (0..candidates.len()).map(|_| None).collect();
    let mut probe = |i: usize| {
        let result = check_gate(gate, &candidates[i], &accepted[i]);
        let detail = match &result {
            Err(error) => Some(json!({"ref": accepted[i].entry.reference, "reason": error.reason, "exit_code": 4})),
            Ok(doc) if doc.status == Status::Infra => {
                Some(json!({"ref": accepted[i].entry.reference, "gate_job": doc.job_id, "exit_code": 4}))
            }
            Ok(_) => None,
        };
        if let Some(detail) = detail {
            infra_events.push(InfraEvent {
                kind: "host-command-failed".into(),
                at_utc: utc_now(),
                step: "gate".into(),
                detail,
                evidence: None,
            });
        }
        result
    };
    let passed = |check: &Result<Document>| check.as_ref().is_ok_and(|doc| doc.status == Status::Pass);
    if candidates.len() > 1 {
        let mut low = 0;
        let mut high = candidates.len() - 1;
        let tip = probe(high);
        let failed = !passed(&tip);
        checks[high] = Some(tip);
        if failed {
            while low < high {
                let mid = low + (high - low) / 2;
                let check = probe(mid);
                let pass = passed(&check);
                checks[mid] = Some(check);
                if pass {
                    low = mid + 1;
                } else {
                    high = mid;
                }
            }
        }
    }
    // A speculative failure (including infra) only narrows the search.
    // Verify every publishable prefix and stop at the first non-pass in order.
    let mut verified = Vec::new();
    for (i, check) in checks.into_iter().enumerate() {
        let check = check.unwrap_or_else(|| probe(i));
        let pass = passed(&check);
        verified.push(check);
        if !pass {
            break;
        }
    }
    verified
}

fn train(
    state: &State,
    job: &mut Job<'_>,
    mirror: &Path,
    accepted: &[Accepted],
    report: &mut Report,
    settings: &Settings,
    gate: &mut Gate<'_>,
) -> Result<()> {
    fs::create_dir(job.scratch())?;
    let identity = git_identity(state)?;
    let mut attempt = 1;
    let (_mirror, repo, candidates, rejected, checks) = loop {
        let repo = job.scratch().join(format!("merge-{attempt}"));
        git(
            job.scratch(),
            [
                "clone".as_ref(),
                "--shared".as_ref(),
                "--no-checkout".as_ref(),
                "--".as_ref(),
                mirror.as_os_str(),
                repo.as_os_str(),
            ],
        )?;
        let mut parent = report.main_after.clone();
        let mut candidates = Vec::new();
        let mut rejected = None;
        for item in accepted {
            let (candidate, commit) = match rebase(
                &repo,
                &parent,
                &item.entry,
                &item.review,
                &identity,
                GitDeadline::default(),
            ) {
                Ok(candidate) => candidate,
                Err(error) if error.code == 6 => {
                    rejected = Some((item, error));
                    break;
                }
                Err(error) => return Err(error),
            };
            {
                let _mirror = state.lock("mirror", WAIT)?;
                import(mirror, &repo, &commit)?;
            }
            parent = commit;
            candidates.push(candidate);
        }
        if job.check_cancel("merge")? {
            return Err(Error::new(4, "merge cancelled"));
        }
        let checks = gate_prefixes(&candidates, accepted, gate, &mut job.result_mut().infra_events);
        let mirror_lock = state.lock("mirror", WAIT)?;
        let main = git_text(mirror, ["rev-parse", MAIN])?;
        if main == report.main_after {
            break (mirror_lock, repo, candidates, rejected, checks);
        }
        if attempt == 3 {
            return Err(Error::new(4, "mirror main kept moving during the gate"));
        }
        report.main_after = main;
        attempt += 1;
    };
    let job_id = job.result_mut().job_id.clone();
    for ((item, candidate), check) in accepted.iter().zip(&candidates).zip(checks) {
        if job.check_cancel("merge")? {
            return Err(Error::new(4, "merge cancelled"));
        }
        let mut entry = current_entry(state, mirror, item, &report.main_after)?;
        let check = check.map_err(|error| {
            Error::new(
                4,
                format!("{} gate infrastructure error: {}", entry.reference, error.reason),
            )
        })?;
        if check.status != Status::Pass {
            entry.state_reason = Some(format!("merge-gate-failed: {}", check.job_id));
            super::save(state, &entry)?;
            let code = if check.status == Status::Infra { 4 } else { 1 };
            return Err(Error::new(
                code,
                format!("{} merge-gate-failed: {}", entry.reference, check.job_id),
            ));
        }
        let (mut review, changed) = carry_review(state, item, candidate, &check)?;
        let message = message(state, item, &review, candidate, &report.main_after, &check.job_id)?;
        let commit = commit_tree(&repo, &identity, &candidate.tree, &report.main_after, &message)?;
        import(mirror, &repo, &commit)?;
        if changed {
            review.commit.clone_from(&commit);
            state.json(format!("state/reviews/{}.json", review.review_id), &review)?;
        }
        let src_lock = state.lock("src-main", WAIT)?;
        let journal = Journal {
            reference: entry.reference.clone(),
            new_commit: commit.clone(),
            main_before: report.main_after.clone(),
            gated_tree: Some(check.inputs.tree.clone()),
            step: JournalStep::Prepared,
        };
        state.json(journal_path(&job_id), &journal)?;
        entry.merge_job = Some(job_id.clone());
        entry.state = Lifecycle::Merging;
        entry.state_reason = None;
        if changed {
            entry.reviews.push(review.review_id.clone());
        }
        super::save(state, &entry)?;
        crate::job::checkpoint("merge-prepared");
        git_with_input(
            mirror,
            ["update-ref", MAIN, &commit, &journal.main_before],
            Stdio::from(_mirror.inherited_file()?),
            None,
        )?;
        report.main_after.clone_from(&commit);
        report.pushed = false;
        report.refs.push(MergedRef {
            reference: entry.reference.clone(),
            old_tree: item.entry.tree.clone(),
            new_tree: candidate.tree.clone(),
            patch_id: review.patch_id,
            review_id: review.review_id,
            carried_review: changed,
            gate_job: check.job_id,
            commit,
        });
        crate::job::checkpoint("merge-mirror-updated");
        report.pushed = finish_publication(state, mirror, &job_id, journal, entry, settings, &src_lock)?;
    }
    if let Some((item, error)) = rejected {
        let mut entry = current_entry(state, mirror, item, &report.main_after)?;
        entry.state = Lifecycle::Returned;
        entry.state_reason = Some(error.reason.clone());
        super::save(state, &entry)?;
        return Err(Error::new(6, format!("{} returned: {}", entry.reference, error.reason)));
    }
    Ok(())
}

fn current_entry(state: &State, mirror: &Path, item: &Accepted, parent: &str) -> Result<Entry> {
    let entry = super::lookup(state, &item.entry.reference)?;
    if entry.commit != item.entry.commit
        || latest_review(state, &entry)?.review_id != item.review.review_id
        || super::ref_commit(mirror, &entry.reference)?.as_ref() != Some(&entry.commit)
        || git_text(mirror, ["rev-parse", MAIN])? != parent
    {
        return Err(Error::new(2, "main or the accepted queue ref changed during merge"));
    }
    Ok(entry)
}

fn carry_review(state: &State, item: &Accepted, candidate: &Candidate, check: &Document) -> Result<(Review, bool)> {
    let mut review = item.review.clone();
    if review.tree == candidate.tree {
        return Ok((review, false));
    }
    let n = super::next(super::reviews(state, &candidate.tree)?.last().map(|(n, _)| *n))?;
    review.carried_from = Some(review.review_id);
    review.tree.clone_from(&candidate.tree);
    review.review_id = format!("{}/{n}", candidate.tree);
    review.gate_job.clone_from(&check.job_id);
    review.created_utc = utc_now();
    // Native evidence is bound to the old tree.
    review.native_jobs.clear();
    Ok((review, true))
}

fn message(
    state: &State,
    item: &Accepted,
    review: &Review,
    candidate: &Candidate,
    parent: &str,
    gate: &str,
) -> Result<String> {
    let mut native = "offline only (needs-native)".to_owned();
    for id in item.entry.native_jobs.iter().rev() {
        if crate::result::job_id_kind(id) != Some("run") {
            continue;
        }
        let path = state.path(format!("runs/{id}/result.json"))?;
        let Ok(bytes) = fs::read(path) else {
            continue;
        };
        let doc = Document::decode(&bytes)?;
        if doc.job_id == *id
            && doc.inputs.tree == candidate.tree
            && let Some(slot) = doc.block["run"]["slot"].as_str()
        {
            native = format!(
                "{id} {} on {slot}",
                serde_json::to_value(doc.status)
                    .map_err(io::Error::other)?
                    .as_str()
                    .unwrap()
            );
            break;
        }
    }
    Ok(format!(
        "{}\n\nQueue: {} ({}), tree {} on {}.\nReview: {} accepted by {}.\nGate: {gate} pass.\nNative: {native}.\n\nCo-Authored-By: {}\n",
        item.title,
        item.entry.reference,
        &item.entry.commit[..12],
        &candidate.tree[..12],
        &parent[..12],
        review.review_id,
        review.reviewer.agent,
        item.attribution,
    ))
}

fn journal_path(job: &str) -> String {
    format!("state/merge/{job}.json")
}

fn proof_path(job: &str, commit: &str) -> String {
    format!("state/merge/{job}.{commit}.json")
}

fn push(src: &Path, settings: &Settings, journal: &Journal, lock: &StateLock) -> Result<bool> {
    let remote = &settings.publication.push_remote;
    if remote.is_empty() {
        return Ok(false);
    }
    let commit = &journal.new_commit;
    if journal.gated_tree.as_deref() != Some(&tree_of(src, commit)?)
        || git_text(src, ["rev-parse", &format!("{commit}^")])? != journal.main_before
    {
        return Err(Error::new(4, "push failed: commit has no matching gated publication"));
    }
    publish(src, remote, commit, &journal.main_before, lock)?;
    Ok(true)
}

fn push_failure(error: Error) -> Error {
    Error::new(4, format!("push failed: {}", error.reason))
}

fn publish(src: &Path, remote: &str, commit: &str, lease: &str, lock: &StateLock) -> Result<()> {
    git_push(src, remote, commit, lease, Stdio::from(lock.inherited_file()?)).map_err(push_failure)?;
    Ok(())
}

fn finish_publication(
    state: &State,
    mirror: &Path,
    job: &str,
    mut journal: Journal,
    mut entry: Entry,
    settings: &Settings,
    lock: &StateLock,
) -> Result<bool> {
    let src = state.tmp().with_file_name("src");
    if git_text(&src, ["symbolic-ref", "-q", "HEAD"]).as_deref().ok() != Some(MAIN) {
        return Err(Error::new(2, "src must be on main"));
    }
    git_with_input(
        &src,
        ["fetch".as_ref(), "--".as_ref(), mirror.as_os_str(), "main".as_ref()],
        Stdio::from(lock.inherited_file()?),
        None,
    )?;
    if let Err(error) = git_with_input(
        &src,
        ["merge", "--ff-only", "FETCH_HEAD"],
        Stdio::from(lock.inherited_file()?),
        None,
    ) {
        return Err(if error.reason.starts_with("git failed:") {
            Error::new(2, format!("src fast-forward refused: {}", error.reason))
        } else {
            error
        });
    }
    if git_text(&src, ["rev-parse", MAIN])? != journal.new_commit {
        return Err(Error::new(2, "src main differs from the gated commit"));
    }
    let pushed = push(&src, settings, &journal, lock);
    entry.state = Lifecycle::Merged;
    entry.state_reason = None;
    entry.merge_job = Some(job.into());
    super::save(state, &entry)?;
    journal.step = JournalStep::Done;
    // Retain each completed proof before clearing the job's recovery record.
    state.json(proof_path(job, &journal.new_commit), &journal)?;
    state.remove(journal_path(job))?;
    pushed
}

pub(super) fn recover(state: &State) -> Result<()> {
    let merge_state = state.path("state/merge")?;
    if !merge_state.try_exists()? {
        return Ok(());
    }
    let _mirror = state.lock("mirror", WAIT)?;
    recover_locked(state, &state.path(MIRROR)?, None)
}

fn recover_locked(state: &State, mirror: &Path, settings: Option<&Settings>) -> Result<()> {
    let directory = state.path("state/merge")?;
    if directory.try_exists()? {
        crate::job::clean_temps(state, &directory)?;
    }
    for record in super::children(state, &directory)? {
        let Some(job) = record.file_stem().and_then(|s| s.to_str()).filter(|job| {
            crate::result::job_id_kind(job) == Some("merge") && record.extension().is_some_and(|ext| ext == "json")
        }) else {
            continue;
        };
        let journal: Journal = super::read(&state.path(&record)?)?;
        if journal.step == JournalStep::Done {
            continue;
        }
        let main = git_text(mirror, ["rev-parse", MAIN])?;
        let mut entry = super::lookup(state, &journal.reference)?;
        if main == journal.main_before {
            if entry.state == Lifecycle::Merging {
                entry.state = Lifecycle::Gated;
                entry.merge_job = None;
                super::save(state, &entry)?;
            }
            state.remove(&record)?;
        } else if main == journal.new_commit {
            let src_lock = state.lock("src-main", WAIT)?;
            let installed;
            let settings = match settings {
                Some(settings) => settings,
                None => {
                    installed = Settings::installed(&std::env::current_exe()?, state)?;
                    &installed
                }
            };
            if let Err(error) = finish_publication(state, mirror, job, journal, entry, settings, &src_lock)
                && !error.reason.starts_with("push failed:")
            {
                return Err(error);
            }
        } else {
            return Err(Error::new(
                70,
                format!("interrupted merge {job} disagrees with mirror main"),
            ));
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests;
