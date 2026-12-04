use super::*;
use std::path::PathBuf;
use std::sync::atomic::{AtomicUsize, Ordering};

const GATE_JOB: &str = "gate-20261204T000000Z-00000001";

struct Fixture {
    root: PathBuf,
    state: State,
    src: PathBuf,
    mirror: PathBuf,
    remote: PathBuf,
    base: String,
    caller: Caller,
    settings: Settings,
}

fn tool() -> Tool {
    Tool {
        tool_id: "fixture".into(),
        commit: "a".repeat(40),
        binary_sha256: "b".repeat(64),
        rust_toolchain: "none".into(),
    }
}

fn command(repo: &Path, args: &[&str]) -> String {
    git_text(repo, args.iter().copied()).unwrap()
}

fn gate_result(tree: &str, base: &str, card: u32, status: Status) -> Document {
    let mut doc = Document::decode(include_bytes!("../../../../../tests/fixtures/results/gate.json")).unwrap();
    doc.job_id = GATE_JOB.into();
    doc.request = json!({"card":card,"suite":[]});
    doc.inputs.tree = tree.into();
    doc.inputs.base_tree = Some(base.into());
    doc.status = status;
    doc.exit_code = status.exit_code();
    doc
}

impl Fixture {
    fn new() -> Self {
        static NEXT: AtomicUsize = AtomicUsize::new(1);
        let root = std::env::temp_dir().join(format!(
            "rounds-merge-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        fs::create_dir(&root).unwrap();
        let src = root.join("src");
        let mirror = root.join("tmp").join(MIRROR);
        let remote = root.join("remote.git");
        fs::create_dir_all(&src).unwrap();
        fs::create_dir_all(&mirror).unwrap();
        command(&src, &["init", "-b", "main"]);
        command(&src, &["config", "user.name", "Test Coordinator"]);
        command(&src, &["config", "user.email", "test@example.test"]);
        fs::write(src.join("shared"), "original\n").unwrap();
        fs::write(src.join("dirty"), "tracked\n").unwrap();
        command(&src, &["add", "shared", "dirty"]);
        command(&src, &["commit", "-m", "Base"]);
        let base = command(&src, &["rev-parse", MAIN]);
        command(&mirror, &["init", "--bare", "-b", "main"]);
        command(&root, &["init", "--bare", "-b", "main", remote.to_str().unwrap()]);
        command(&src, &["remote", "add", "origin", remote.to_str().unwrap()]);
        command(&src, &["push", "origin", MAIN]);
        command(&mirror, &["fetch", src.to_str().unwrap(), "main:main"]);
        fs::write(root.join("tmp/test-admission-cpu"), "5\n").unwrap();
        let state = State::open(&root).unwrap();
        let caller = Caller {
            role: Role::Coordinator,
            agent: "coordinator".into(),
            card: None,
        };
        let settings = Settings {
            attribution: BTreeMap::from([("builder-model".into(), "Builder <builder@example.test>".into())]),
            ..Settings::default()
        };
        Self {
            root,
            state,
            src,
            mirror,
            remote,
            base,
            caller,
            settings,
        }
    }

    fn queue(&self, card: u32, path: &str, contents: &str) -> String {
        let repo = self.root.join(format!("author-{card}"));
        command(
            &self.root,
            &["clone", self.mirror.to_str().unwrap(), repo.to_str().unwrap()],
        );
        command(&repo, &["checkout", "--detach", &self.base]);
        fs::write(repo.join(path), contents).unwrap();
        command(&repo, &["add", path]);
        let tree = command(&repo, &["write-tree"]);
        let commit = commit_tree(
            &repo,
            &("Builder".into(), "builder@example.test".into()),
            &tree,
            &self.base,
            &format!("Tools: Update {path} (#{card})\n"),
        )
        .unwrap();
        import(&self.mirror, &repo, &commit).unwrap();
        let reference = format!("refs/queue/{card}/1");
        command(&self.mirror, &["update-ref", &reference, &commit]);
        super::super::save(
            &self.state,
            &Entry {
                schema: "rounds.queue-ref/1".into(),
                reference: reference.clone(),
                card,
                n: 1,
                commit,
                tree,
                base_commit: self.base.clone(),
                submitter: "builder-model G01".into(),
                state: Lifecycle::Gated,
                state_reason: None,
                gate_job: GATE_JOB.into(),
                reviews: vec![],
                native_jobs: vec![],
                merge_job: None,
            },
        )
        .unwrap();
        let findings = repo.join("findings");
        fs::write(&findings, "Accepted.").unwrap();
        let reviewer = Caller {
            role: Role::Reviewer,
            agent: "reviewer".into(),
            card: None,
        };
        super::super::review(&self.state, &reviewer, &reference, Verdict::Accepted, &findings).unwrap();
        reference
    }

    fn advance(&self, path: &str, contents: &str) -> String {
        fs::write(self.src.join(path), contents).unwrap();
        command(&self.src, &["add", path]);
        command(&self.src, &["commit", "-m", "Advance main"]);
        command(&self.src, &["push", "origin", MAIN]);
        command(&self.mirror, &["fetch", self.src.to_str().unwrap(), "main:main"]);
        command(&self.src, &["rev-parse", MAIN])
    }

    fn mains(&self, expected: &str) {
        for repo in [&self.src, &self.mirror, &self.remote] {
            assert_eq!(command(repo, &["rev-parse", MAIN]), expected, "{}", repo.display());
        }
    }

    fn run(&self, refs: &[String], gate: impl FnMut(&str, &str, u32) -> Result<Document>) -> (Document, u8) {
        let result = execute(&self.state, &self.caller, refs, &self.settings, tool(), gate).unwrap();
        let code = result.exit_code;
        (result, code)
    }

    fn entry(&self, reference: &str) -> Entry {
        super::super::lookup(&self.state, reference).unwrap()
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.root).unwrap();
    }
}

#[test]
fn clean_rebase_carries_review_and_pushes_only_after_exact_gate() {
    let f = Fixture::new();
    let reference = f.queue(459, "new-file", "queued\n");
    let old = f.entry(&reference);
    let main = f.advance("upstream", "upstream\n");
    fs::write(f.src.join("dirty"), "local edit\n").unwrap();
    let mut gates = Vec::new();
    let (result, code) = f.run(std::slice::from_ref(&reference), |tree, base, card| {
        f.mains(&main);
        assert_ne!(tree, old.tree);
        assert_eq!(base, tree_of(&f.mirror, &main).unwrap());
        assert_eq!(command(&f.mirror, &["show", &format!("{tree}:upstream")]), "upstream");
        gates.push(tree.to_owned());
        Ok(gate_result(tree, base, card, Status::Pass))
    });
    assert_eq!(code, 0, "{}", result.summary);
    assert_eq!(gates.len(), 1);
    let commit = command(&f.src, &["rev-parse", MAIN]);
    f.mains(&commit);
    assert_eq!(tree_of(&f.src, &commit).unwrap(), gates[0]);
    assert_eq!(command(&f.src, &["rev-parse", "HEAD^"]), main);
    assert_eq!(fs::read_to_string(f.src.join("dirty")).unwrap(), "local edit\n");
    let entry = f.entry(&reference);
    assert_eq!(entry.state, Lifecycle::Merged);
    let review = super::super::reviews(&f.state, &gates[0]).unwrap().pop().unwrap().1;
    assert_eq!(review.carried_from.as_ref(), old.reviews.last());
    assert_eq!(review.commit, commit);
    assert_eq!(result.block["merge"]["refs"][0]["review_id"], review.review_id);
    assert_eq!(result.block["merge"]["pushed"], true);
    assert_eq!(
        command(&f.src, &["show", "-s", "--format=%B", &commit]),
        format!(
            "Tools: Update new-file (#459)\n\nQueue: {reference} ({}), tree {} on {}.\nReview: {} accepted by reviewer.\nGate: {GATE_JOB} pass.\nNative: offline only (needs-native).\n\nCo-Authored-By: Builder <builder@example.test>",
            &old.commit[..12],
            &gates[0][..12],
            &main[..12],
            review.review_id,
        )
    );
}

#[test]
fn empty_rebased_diff_returns_to_author() {
    let f = Fixture::new();
    let reference = f.queue(459, "shared", "already upstream\n");
    let main = f.advance("shared", "already upstream\n");
    let (result, code) = f.run(std::slice::from_ref(&reference), |_, _, _| {
        panic!("changed diff reached gate")
    });
    assert_eq!(code, 6, "{}", result.summary);
    let entry = f.entry(&reference);
    assert_eq!(entry.state, Lifecycle::Returned);
    assert_eq!(entry.state_reason.as_deref(), Some("changed diff"));
    f.mains(&main);
}

#[test]
fn conflict_returns_to_author() {
    let f = Fixture::new();
    let reference = f.queue(459, "shared", "queue\n");
    let main = f.advance("shared", "other edit\n");
    let (result, code) = f.run(std::slice::from_ref(&reference), |_, _, _| {
        panic!("conflict reached gate")
    });
    assert_eq!(code, 6, "{}", result.summary);
    let entry = f.entry(&reference);
    assert_eq!(entry.state, Lifecycle::Returned);
    assert_eq!(entry.state_reason.as_deref(), Some("conflict"));
    f.mains(&main);
}

#[test]
fn gate_failure_keeps_main_and_ref() {
    let f = Fixture::new();
    let reference = f.queue(459, "change", "queue\n");
    let (result, code) = f.run(std::slice::from_ref(&reference), |tree, base, card| {
        Ok(gate_result(tree, base, card, Status::Fail))
    });
    assert_eq!(code, 1, "{}", result.summary);
    f.mains(&f.base);
    let entry = f.entry(&reference);
    assert_eq!(entry.state, Lifecycle::Gated);
    assert_eq!(entry.state_reason, Some(format!("merge-gate-failed: {GATE_JOB}")));
}

#[test]
fn gate_pass_from_another_tree_is_refused() {
    let f = Fixture::new();
    let reference = f.queue(459, "change", "queue\n");
    let (result, code) = f.run(&[reference], |_, base, card| {
        Ok(gate_result(base, base, card, Status::Pass))
    });
    assert_eq!(code, 4, "{}", result.summary);
    f.mains(&f.base);
}

#[test]
fn train_bisects_and_publishes_only_verified_prefix() {
    let f = Fixture::new();
    let refs = [
        f.queue(1, "first", "one"),
        f.queue(2, "second", "two"),
        f.queue(3, "third", "three"),
        f.queue(4, "fourth", "four"),
    ];
    let mut cards = Vec::new();
    let (result, code) = f.run(&refs, |tree, base, card| {
        cards.push(card);
        let contains_failure = git(&f.mirror, ["cat-file", "-e", &format!("{tree}:second")]).is_ok();
        Ok(gate_result(
            tree,
            base,
            card,
            if contains_failure { Status::Fail } else { Status::Pass },
        ))
    });
    assert_eq!(code, 1, "{}", result.summary);
    assert_eq!(cards, [4, 2, 1]);
    let commit = command(&f.src, &["rev-parse", MAIN]);
    f.mains(&commit);
    assert_eq!(command(&f.src, &["rev-parse", "HEAD^"]), f.base);
    assert_eq!(f.entry(&refs[0]).state, Lifecycle::Merged);
    assert_eq!(
        f.entry(&refs[1]).state_reason,
        Some(format!("merge-gate-failed: {GATE_JOB}"))
    );
    assert_eq!(f.entry(&refs[2]).state_reason, None);
    assert_eq!(f.entry(&refs[3]).state_reason, None);
    assert!(result.summary.contains(&refs[1]));
}

#[test]
fn role_refusal_has_no_repository_effect() {
    let mut f = Fixture::new();
    let reference = f.queue(459, "change", "queue");
    for role in [Role::Worker, Role::Fixer, Role::Reviewer, Role::Publisher, Role::Owner] {
        f.caller.role = role;
        let error = execute(
            &f.state,
            &f.caller,
            std::slice::from_ref(&reference),
            &f.settings,
            tool(),
            |_, _, _| panic!("unauthorized gate"),
        )
        .unwrap_err();
        assert_eq!(error.code, 2);
    }
    f.mains(&f.base);
}

#[test]
fn rejected_push_keeps_merge_and_retry_pushes_current_main() {
    let f = Fixture::new();
    let reference = f.queue(459, "change", "queue");
    let other = f.root.join("other");
    command(&f.root, &["clone", f.remote.to_str().unwrap(), other.to_str().unwrap()]);
    let tree = tree_of(&other, &f.base).unwrap();
    let divergent = commit_tree(
        &other,
        &("Other".into(), "other@example.test".into()),
        &tree,
        &f.base,
        "Diverge",
    )
    .unwrap();
    command(&other, &["push", "origin", &format!("{divergent}:{MAIN}")]);
    command(&f.src, &["config", "remote.origin.mirror", "true"]);
    let (result, code) = f.run(std::slice::from_ref(&reference), |tree, base, card| {
        Ok(gate_result(tree, base, card, Status::Pass))
    });
    assert_eq!(code, 4, "{}", result.summary);
    assert_eq!(result.infra_events[0].kind, "push-failed");
    let commit = command(&f.src, &["rev-parse", MAIN]);
    assert_eq!(command(&f.mirror, &["rev-parse", MAIN]), commit);
    assert_eq!(command(&f.remote, &["rev-parse", MAIN]), divergent);
    assert_eq!(f.entry(&reference).state, Lifecycle::Merged);
    let (retry, code) = f.run(&[], |_, _, _| panic!("retry ran a gate"));
    assert_eq!(code, 4, "{}", retry.summary);
    assert_eq!(command(&f.remote, &["rev-parse", MAIN]), divergent);
    command(&f.remote, &["update-ref", MAIN, &f.base, &divergent]);
    let (retried, code) = f.run(&[], |_, _, _| panic!("push retry ran a gate"));
    assert_eq!(code, 0, "{}", retried.summary);
    assert_eq!(retried.block["merge"]["pushed"], true);
    f.mains(&commit);
}

#[test]
fn push_retry_publishes_all_gated_commits_from_a_train_merged_without_push() {
    let mut f = Fixture::new();
    let refs = [f.queue(1, "first", "one"), f.queue(2, "second", "two")];
    let remote = std::mem::take(&mut f.settings.publication.push_remote);
    let mut gated_trees = BTreeSet::new();
    let (result, code) = f.run(&refs, |tree, base, card| {
        gated_trees.insert(tree.to_owned());
        Ok(gate_result(tree, base, card, Status::Pass))
    });
    assert_eq!(code, 0, "{}", result.summary);
    assert_eq!(result.block["merge"]["pushed"], false);
    let tip = command(&f.src, &["rev-parse", MAIN]);
    let first = command(&f.src, &["rev-parse", "main^"]);
    assert_eq!(command(&f.src, &["rev-parse", "main^^"]), f.base);
    assert_eq!(command(&f.mirror, &["rev-parse", MAIN]), tip);
    assert_eq!(command(&f.remote, &["rev-parse", MAIN]), f.base);
    assert_eq!(
        gated_trees,
        BTreeSet::from([tree_of(&f.src, &first).unwrap(), tree_of(&f.src, &tip).unwrap()])
    );
    for reference in &refs {
        assert_eq!(f.entry(reference).state, Lifecycle::Merged);
    }

    f.settings.publication.push_remote = remote;
    let (retry, code) = f.run(&[], |_, _, _| panic!("push retry ran a gate"));
    assert_eq!(code, 0, "{}", retry.summary);
    assert_eq!(retry.block["merge"]["pushed"], true);
    f.mains(&tip);
    assert_eq!(command(&f.remote, &["rev-parse", "main^"]), first);
}

#[test]
fn nonempty_changed_diff_returns_to_author() {
    let mut f = Fixture::new();
    let middle = "context\n".repeat(12);
    let initial = format!("first\n{middle}last\n");
    let base = f.advance("shared", &initial);
    f.base = base;
    let reference = f.queue(459, "shared", &format!("updated first\n{middle}updated last\n"));
    let main = f.advance("shared", &format!("updated first\n{middle}last\n"));
    let (result, code) = f.run(std::slice::from_ref(&reference), |_, _, _| {
        panic!("changed diff reached gate")
    });
    assert_eq!(code, 6, "{}", result.summary);
    assert_eq!(f.entry(&reference).state_reason.as_deref(), Some("changed diff"));
    f.mains(&main);
}

#[test]
fn recovery_before_and_after_mirror_update() {
    const MERGE_JOB: &str = "merge-20261204T000000Z-00000001";
    let f = Fixture::new();
    let reference = f.queue(459, "change", "reviewed change");
    let mut entry = f.entry(&reference);
    let journal = Journal {
        reference: reference.clone(),
        new_commit: entry.commit.clone(),
        main_before: f.base.clone(),
        gated_tree: Some(entry.tree.clone()),
        step: JournalStep::Prepared,
    };

    let _mirror = f.state.lock("mirror", WAIT).unwrap();
    let mark_merging = |entry: &mut Entry, journal: &Journal| {
        f.state.json(journal_path(MERGE_JOB), journal).unwrap();
        entry.state = Lifecycle::Merging;
        entry.merge_job = Some(MERGE_JOB.into());
        super::super::save(&f.state, entry).unwrap();
    };
    mark_merging(&mut entry, &journal);
    recover_locked(&f.state, &f.mirror, Some(&f.settings)).unwrap();
    f.mains(&f.base);
    let recovered = f.entry(&reference);
    assert_eq!(recovered.state, Lifecycle::Gated);
    assert_eq!(recovered.merge_job, None);
    assert!(!f.state.path(journal_path(MERGE_JOB)).unwrap().exists());

    // Simulate a crash after a gated candidate reached mirror main.
    mark_merging(&mut entry, &journal);
    command(&f.mirror, &["update-ref", MAIN, &entry.commit, &f.base]);
    recover_locked(&f.state, &f.mirror, Some(&f.settings)).unwrap();
    recover_locked(&f.state, &f.mirror, Some(&f.settings)).unwrap();
    f.mains(&entry.commit);
    assert_eq!(f.entry(&reference).state, Lifecycle::Merged);
    assert!(!f.state.path(journal_path(MERGE_JOB)).unwrap().exists());
    let proof: Journal = super::super::read(&f.state.path(proof_path(MERGE_JOB, &entry.commit)).unwrap()).unwrap();
    assert!(proof.step == JournalStep::Done);
}

#[test]
fn passing_train_tip_cannot_hide_a_failing_intermediate_tree() {
    let f = Fixture::new();
    let refs = [f.queue(1, "first", "one"), f.queue(2, "second", "two")];
    let (result, code) = f.run(&refs, |tree, base, card| {
        let status = if card == 1 { Status::Fail } else { Status::Pass };
        Ok(gate_result(tree, base, card, status))
    });
    assert_eq!(code, 1, "{}", result.summary);
    f.mains(&f.base);
    assert!(result.summary.contains(&refs[0]));
    assert_eq!(f.entry(&refs[1]).state_reason, None);
}

#[test]
fn retry_refuses_an_ungated_current_main() {
    let f = Fixture::new();
    let reference = f.queue(459, "change", "queue");
    command(&f.src, &["config", "remote.origin.pushurl", "missing-bare.git"]);
    let (result, code) = f.run(&[reference], |tree, base, card| {
        Ok(gate_result(tree, base, card, Status::Pass))
    });
    assert_eq!(code, 4, "{}", result.summary);
    command(&f.src, &["config", "--unset", "remote.origin.pushurl"]);
    fs::write(f.src.join("ungated"), "no gate").unwrap();
    command(&f.src, &["add", "ungated"]);
    command(&f.src, &["commit", "-m", "Ungated change"]);
    command(&f.mirror, &["fetch", f.src.to_str().unwrap(), "main:main"]);

    let (result, code) = f.run(&[], |_, _, _| panic!("retry gated an unreviewed commit"));
    assert_eq!(code, 4, "{}", result.summary);
    assert_eq!(command(&f.remote, &["rev-parse", MAIN]), f.base);
}

#[test]
fn push_requires_the_gated_parent_even_if_a_fast_forward_is_possible() {
    let f = Fixture::new();
    let reference = f.queue(459, "change", "queue");
    let main = f.advance("upstream", "upstream");
    let (result, code) = f.run(&[reference], |tree, base, card| {
        command(&f.remote, &["update-ref", MAIN, &f.base, &main]);
        Ok(gate_result(tree, base, card, Status::Pass))
    });
    assert_eq!(code, 4, "{}", result.summary);
    assert_eq!(command(&f.remote, &["rev-parse", MAIN]), f.base);
    let (result, code) = f.run(&[], |_, _, _| panic!("unchanged retry ran a gate"));
    assert_eq!(code, 4, "{}", result.summary);
    assert_eq!(command(&f.remote, &["rev-parse", MAIN]), f.base);
}

#[test]
fn main_move_during_gate_rebases_and_gates_again() {
    let f = Fixture::new();
    let reference = f.queue(459, "change", "queue");
    let mut trees = Vec::new();
    let mut moved: Option<String> = None;
    let (result, code) = f.run(&[reference], |tree, base, card| {
        if let Some(main) = &moved {
            assert_eq!(base, tree_of(&f.mirror, main).unwrap());
        } else {
            moved = Some(f.advance("upstream", "new parent"));
        }
        trees.push(tree.to_owned());
        Ok(gate_result(tree, base, card, Status::Pass))
    });
    assert_eq!(code, 0, "{}", result.summary);
    assert_eq!(trees.len(), 2);
    assert_ne!(trees[0], trees[1]);
    let published = command(&f.remote, &["rev-parse", MAIN]);
    assert_eq!(tree_of(&f.remote, &published).unwrap(), trees[1]);
    assert_eq!(command(&f.remote, &["rev-parse", "main^"]), moved.unwrap());
}

#[test]
fn later_infra_does_not_hide_failure_or_discard_passing_prefix() {
    let f = Fixture::new();
    let refs = [
        f.queue(1, "first", "one"),
        f.queue(2, "second", "two"),
        f.queue(3, "third", "three"),
    ];
    let (result, code) = f.run(&refs, |tree, base, card| match card {
        1 => Ok(gate_result(tree, base, card, Status::Pass)),
        2 => Ok(gate_result(tree, base, card, Status::Fail)),
        _ => Err(Error::new(4, "later gate could not start")),
    });
    assert_eq!(code, 1, "{}", result.summary);
    assert!(result.summary.contains(&refs[1]));
    assert_eq!(result.infra_events[0].detail["ref"], refs[2]);
    assert_eq!(result.infra_events[0].detail["exit_code"], 4);
    assert_eq!(result.block["merge"]["refs"][0]["ref"], refs[0]);
    assert_eq!(result.block["merge"]["refs"].as_array().unwrap().len(), 1);
    f.mains(result.block["merge"]["refs"][0]["commit"].as_str().unwrap());
    assert_eq!(f.entry(&refs[0]).state, Lifecycle::Merged);
    assert!(f.entry(&refs[1]).state_reason.unwrap().contains(GATE_JOB));
    assert_eq!(f.entry(&refs[2]).state_reason, None);
}

#[test]
fn first_candidate_infra_does_not_publish() {
    for completed in [false, true] {
        let f = Fixture::new();
        let reference = f.queue(459, "change", "queue");
        let (result, code) = f.run(std::slice::from_ref(&reference), |tree, base, card| {
            if completed {
                Ok(gate_result(tree, base, card, Status::Infra))
            } else {
                Err(Error::new(4, "gate could not start"))
            }
        });
        assert_eq!(code, 4, "{}", result.summary);
        assert!(result.summary.contains(&reference));
        assert_eq!(result.infra_events[0].detail["ref"], reference);
        assert_eq!(f.entry(&reference).state, Lifecycle::Gated);
        f.mains(&f.base);
    }
}

#[test]
fn retry_can_publish_pending_gated_chain_after_transport_recovers() {
    let f = Fixture::new();
    let first = f.queue(459, "first", "one");
    let second = f.queue(460, "second", "two");
    let pass = |tree: &str, base: &str, card| Ok(gate_result(tree, base, card, Status::Pass));
    command(&f.src, &["config", "remote.origin.pushurl", "missing-bare.git"]);
    let (_, code) = f.run(&[first], pass);
    assert_eq!(code, 4);
    let first_local = command(&f.src, &["rev-parse", MAIN]);
    command(&f.src, &["config", "--unset", "remote.origin.pushurl"]);

    let (result, code) = f.run(&[second], pass);
    assert_eq!(code, 4, "{}", result.summary);
    let tip = command(&f.src, &["rev-parse", MAIN]);
    assert_eq!(command(&f.src, &["rev-parse", "main^"]), first_local);
    assert_eq!(command(&f.mirror, &["rev-parse", MAIN]), tip);
    assert_eq!(command(&f.remote, &["rev-parse", MAIN]), f.base);

    let (retry, code) = f.run(&[], |_, _, _| panic!("retry ran a gate"));
    assert_eq!(code, 0, "{}", retry.summary);
    assert_eq!(retry.block["merge"]["pushed"], true);
    f.mains(&tip);
}

#[test]
fn retry_lease_refuses_remote_rollback_after_validation() {
    let f = Fixture::new();
    let refs = [f.queue(459, "first", "one"), f.queue(460, "second", "two")];
    let pass = |tree: &str, base: &str, card| Ok(gate_result(tree, base, card, Status::Pass));
    assert_eq!(f.run(&refs[..1], pass).1, 0);
    let first = command(&f.remote, &["rev-parse", MAIN]);
    command(&f.src, &["config", "remote.origin.pushurl", "missing-bare.git"]);
    assert_eq!(f.run(&refs[1..], pass).1, 4);
    command(&f.src, &["config", "--unset", "remote.origin.pushurl"]);

    // Change the remote after ls-remote, before receive-pack advertises its refs.
    let receive_pack = format!(
        "git --git-dir='{}' update-ref {MAIN} {} {first} && git-receive-pack",
        f.remote.display(),
        f.base
    );
    command(&f.src, &["config", "remote.origin.receivepack", &receive_pack]);
    let (retry, code) = f.run(&[], |_, _, _| panic!("retry ran a gate"));
    assert_eq!(code, 4, "{}", retry.summary);
    assert_eq!(command(&f.remote, &["rev-parse", MAIN]), f.base);
}

#[test]
fn batch_combines_independent_refs_and_names_the_conflicting_pair() {
    let f = Fixture::new();
    let independent = f.queue(470, "independent", "one\n");
    let left = f.queue(471, "shared", "left\n");
    let right = f.queue(472, "shared", "right\n");
    let a = reviewed_ref(&f.state, &f.mirror, &independent).unwrap();
    let b = reviewed_ref(&f.state, &f.mirror, &left).unwrap();
    let c = reviewed_ref(&f.state, &f.mirror, &right).unwrap();
    let (tree, _) = combine(&f.state, &f.root, &f.base, &[&a, &b]).unwrap();
    assert_eq!(command(&f.mirror, &["show", &format!("{tree}:independent")]), "one");
    assert_eq!(command(&f.mirror, &["show", &format!("{tree}:shared")]), "left");

    let failure = combine(&f.state, &f.root, &f.base, &[&a, &b, &c]).unwrap_err();
    assert_eq!(failure.code, 2);
    assert!(failure.reason.contains(&left));
    assert!(failure.reason.contains(&right));
    assert!(!failure.reason.contains(&independent));
    assert!(!f.root.join("combine").exists());
    f.mains(&f.base);
}

impl Fixture {
    fn merge_without_push(&mut self, refs: &[String]) -> String {
        let remote = std::mem::take(&mut self.settings.publication.push_remote);
        let (result, code) = self.run(refs, |tree, base, card| Ok(gate_result(tree, base, card, Status::Pass)));
        assert_eq!(code, 0, "{}", result.summary);
        self.settings.publication.push_remote = remote;
        assert_eq!(command(&self.remote, &["rev-parse", MAIN]), self.base);
        command(&self.src, &["rev-parse", MAIN])
    }

    fn proof(&self, reference: &str, commit: &str) -> PathBuf {
        let job = self.entry(reference).merge_job.unwrap();
        self.state.path(proof_path(&job, commit)).unwrap()
    }
}

#[test]
fn retry_refuses_swapped_proof_archives() {
    let mut f = Fixture::new();
    let refs = [f.queue(1, "first", "one"), f.queue(2, "second", "two")];
    let tip = f.merge_without_push(&refs);
    let first = command(&f.src, &["rev-parse", "main^"]);
    let first_path = f.proof(&refs[0], &first);
    let tip_path = f.proof(&refs[1], &tip);
    let first_proof = fs::read(&first_path).unwrap();
    let tip_proof = fs::read(&tip_path).unwrap();
    fs::write(first_path, tip_proof).unwrap();
    fs::write(tip_path, first_proof).unwrap();

    let (retry, code) = f.run(&[], |_, _, _| panic!("retry ran a gate"));
    assert_eq!(code, 4, "{}", retry.summary);
    assert_eq!(command(&f.remote, &["rev-parse", MAIN]), f.base);
}

#[test]
fn retry_refuses_proof_moved_to_another_train() {
    let mut f = Fixture::new();
    let refs = [f.queue(1, "first", "one"), f.queue(2, "second", "two")];
    let old_tip = f.merge_without_push(&refs);
    let next = f.queue(3, "third", "three");
    f.merge_without_push(std::slice::from_ref(&next));
    let old_proof = f.proof(&refs[1], &old_tip);
    let moved_proof = f.proof(&next, &old_tip);
    assert_ne!(old_proof, moved_proof);
    fs::rename(old_proof, moved_proof).unwrap();

    let (retry, code) = f.run(&[], |_, _, _| panic!("retry ran a gate"));
    assert_eq!(code, 4, "{}", retry.summary);
    assert_eq!(command(&f.remote, &["rev-parse", MAIN]), f.base);
}

#[test]
fn retry_publishes_pending_commits_from_distinct_trains() {
    let mut f = Fixture::new();
    let refs = [f.queue(1, "first", "one"), f.queue(2, "second", "two")];
    let old_tip = f.merge_without_push(&refs);
    let next = f.queue(3, "third", "three");
    let tip = f.merge_without_push(std::slice::from_ref(&next));
    assert_ne!(f.entry(&refs[1]).merge_job, f.entry(&next).merge_job);
    assert_eq!(command(&f.src, &["rev-parse", "main^"]), old_tip);
    assert_eq!(command(&f.src, &["rev-parse", "main~3"]), f.base);

    let (retry, code) = f.run(&[], |_, _, _| panic!("retry ran a gate"));
    assert_eq!(code, 0, "{}", retry.summary);
    assert_eq!(retry.block["merge"]["pushed"], true);
    f.mains(&tip);
}
