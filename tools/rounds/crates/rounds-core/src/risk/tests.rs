use super::*;
use std::path::PathBuf;
use std::sync::atomic::{AtomicUsize, Ordering};

const MAP: &str = include_str!("../../../../risk.toml");

struct Fixture {
    root: PathBuf,
    state: State,
    mirror: PathBuf,
}

impl Fixture {
    fn new() -> Self {
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let root = std::env::temp_dir().join(format!(
            "rounds-risk-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        fs::create_dir(&root).unwrap();
        fs::create_dir_all(root.join("src/.git")).unwrap();
        let mirror = root.join("tmp").join(MIRROR);
        fs::create_dir_all(&mirror).unwrap();
        git(&mirror, ["init", "-q"]).unwrap();
        let state = State::open(&root).unwrap();
        Self { root, state, mirror }
    }

    fn snapshot(&self, files: &[(&str, &str)]) -> String {
        git(&self.mirror, ["read-tree", "--empty"]).unwrap();
        for (path, text) in files {
            let path = self.mirror.join(path);
            fs::create_dir_all(path.parent().unwrap()).unwrap();
            fs::write(&path, text).unwrap();
            git(&self.mirror, [Path::new("add"), Path::new("--"), &path]).unwrap();
        }
        git_text(&self.mirror, ["write-tree"]).unwrap()
    }

    fn review(&self, tree: &str, record_tree: &str, verdict: &str) {
        self.state
            .json(
                format!("state/reviews/{tree}/1.json"),
                &serde_json::json!({
                    "schema": "rounds.review/1",
                    "review_id": format!("{tree}/1"),
                    "tree": record_tree,
                    "ref": "refs/queue/456/1",
                    "commit": "a".repeat(40),
                    "patch_id": "b".repeat(40),
                    "verdict": verdict,
                    "reviewer": {"role": "reviewer", "agent": "reviewer"},
                    "submitter": "submitter",
                    "findings_sha256": "c".repeat(64),
                    "findings": "review fixture",
                    "gate_job": "gate",
                    "native_jobs": [],
                    "created_utc": "2026-12-04T00:00:00Z",
                    "carried_from": null
                }),
            )
            .unwrap();
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.root).unwrap();
    }
}

#[test]
fn map_defaults_globs_and_profile_floor() {
    let rules = Map::parse(MAP).unwrap();
    let fixture = Fixture::new();
    let empty = fixture.snapshot(&[]);
    for (path, expected) in [
        ("other/unknown", TestOnly),
        ("windrivers2/tests/a/b/c.c", TestOnly),
        ("windrivers2/src/um/a/b.c", UserMode),
        ("windrivers2/src/kmd/osvgpu_wddm_gpuva_host.inc", MemoryManagement),
        ("windrivers2/src/kmd/unknown.c", KernelSubmit),
        ("windrivers2/src/kmd/subdir/osvgpu_wddm_gpuva_host.inc", KernelSubmit),
    ] {
        let candidate = fixture.snapshot(&[(path, "test")]);
        assert_eq!(
            classify(&fixture.mirror, &candidate, &empty, TestOnly, &rules).unwrap(),
            expected
        );
    }
    let candidate = fixture.snapshot(&[("tools/rounds/risk.toml", "schema = 0")]);
    for profile in [UserMode, MemoryManagement, Restart] {
        assert_eq!(
            classify(&fixture.mirror, &candidate, &empty, profile, &rules).unwrap(),
            profile
        );
    }
    assert!(Map::parse(&MAP.replace("schema = 1", "schema = 2")).is_err());
    let recursive = glob("a/**/b", true).unwrap();
    assert!(recursive.is_match("a/b"));
    assert!(recursive.is_match("a/x/y/b"));
}

#[test]
fn lexical_scan_finds_current_driver_definitions() {
    let kmd = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../../windrivers2/src/kmd");
    let mut names = Vec::new();
    for entry in fs::read_dir(kmd).unwrap() {
        let path = entry.unwrap().path();
        if path.extension().is_some_and(|ext| ext == "c" || ext == "inc") {
            let source = fs::read_to_string(path).unwrap();
            names.extend(definitions(&source).into_iter().map(|(name, _)| name.to_owned()));
        }
    }
    for name in [
        "osvgpu_wddm_start_device",
        "osvgpu_wddm_restart_from_timeout",
        "osvgpu_wddm_submit_command",
        "osvgpu_wddm_submit_command_virtual",
        "osvgpu_wddm_build_paging_buffer",
    ] {
        assert!(names.iter().any(|found| found == name), "missing {name}");
    }
    let source = "/* void fake(void) {} */\n#define FAKE { \\\n }\nvoid f(int (*fp)(int)) {\n const char *p = \"}\";\n if (fp(0)) {}\n}\nvoid declaration(void);\n";
    assert_eq!(definitions(source), vec![("f", 4..=7)]);
}

#[test]
fn function_classification_checks_both_sides_and_combines_classes() {
    let fixture = Fixture::new();
    let rules = Map::parse(MAP).unwrap();
    let path = "windrivers2/src/kmd/wddm.c";
    let restart = "void osvgpu_wddm_restart_from_timeout(void) {\n  restart();\n}\n";
    let submit = "void osvgpu_wddm_submit_command(void) {\n  submit();\n}\n";
    let old = fixture.snapshot(&[(path, &format!("{restart}\n{submit}"))]);
    let changed = fixture.snapshot(&[(
        path,
        &format!("{}\n{submit}", restart.replace("restart();", "again();")),
    )]);
    assert_eq!(
        classify(&fixture.mirror, &changed, &old, UserMode, &rules).unwrap(),
        Restart
    );
    let deleted = fixture.snapshot(&[(path, restart)]);
    assert_eq!(
        classify(&fixture.mirror, &deleted, &old, TestOnly, &rules).unwrap(),
        KernelSubmit
    );
    let both = fixture.snapshot(&[(path, ""), ("windrivers2/src/um/a.c", "edit")]);
    assert_eq!(
        classify(&fixture.mirror, &both, &old, TestOnly, &rules).unwrap(),
        KernelSubmit
    );
}

#[test]
fn high_risk_requires_an_accepted_review_for_the_exact_tree() {
    let fixture = Fixture::new();
    let old = fixture.snapshot(&[]);
    let candidate = fixture.snapshot(&[("driver.c", "change")]);
    fixture.review(&old, &old, "accepted");
    for risk in [MemoryManagement, Restart, KernelSubmit] {
        let refused = authorize(&fixture.state, &candidate, risk).unwrap_err();
        assert_eq!(refused.code, 2);
        assert!(refused.reason.contains(&candidate));
    }
    assert!(authorize(&fixture.state, &candidate, UserMode).is_ok());
    fixture.review(&candidate, &candidate, "changes");
    assert!(authorize(&fixture.state, &candidate, Restart).is_err());
    fixture.review(&candidate, &old, "accepted");
    assert!(authorize(&fixture.state, &candidate, Restart).is_err());
    fixture.review(&candidate, &candidate, "accepted");
    assert!(authorize(&fixture.state, &candidate, Restart).is_ok());
}

#[test]
fn only_owner_can_record_an_exact_tree_override() {
    let fixture = Fixture::new();
    let old = fixture.snapshot(&[]);
    let candidate = fixture.snapshot(&[("driver.c", "change")]);
    let mut caller = Caller {
        role: Role::Coordinator,
        agent: "test-owner".into(),
        card: None,
    };
    assert_eq!(
        record_override(&fixture.state, &caller, &candidate, "test")
            .unwrap_err()
            .code,
        2
    );
    assert!(!fixture.state.path(override_path(&candidate)).unwrap().exists());
    caller.role = Role::Owner;
    assert!(record_override(&fixture.state, &caller, &candidate, " ").is_err());
    for unknown in ["../bad", &"1".repeat(40)] {
        assert_eq!(
            record_override(&fixture.state, &caller, unknown, "test")
                .unwrap_err()
                .code,
            2
        );
    }
    record_override(&fixture.state, &caller, &old, "old decision").unwrap();
    assert!(authorize(&fixture.state, &candidate, KernelSubmit).is_err());
    record_override(&fixture.state, &caller, &candidate, "native diagnosis").unwrap();
    let path = fixture.state.path(override_path(&candidate)).unwrap();
    let record: Override = serde_json::from_slice(&fs::read(&path).unwrap()).unwrap();
    assert_eq!(record.owner, "test-owner");
    assert_eq!(record.reason, "native diagnosis");
    assert!(authorize(&fixture.state, &candidate, KernelSubmit).is_ok());
    assert!(handoff::reviews(&fixture.state, &candidate).unwrap().is_empty());
    fs::copy(fixture.state.path(override_path(&old)).unwrap(), &path).unwrap();
    assert!(authorize(&fixture.state, &candidate, KernelSubmit).is_err());
    fs::write(path, "{").unwrap();
    assert!(authorize(&fixture.state, &candidate, KernelSubmit).is_err());
}

#[test]
fn check_run_allowed_uses_installed_map_and_exact_review() {
    // Exercise the production lookup from a real installed binary path.
    const CHILD: &str = "ROUNDS_RISK_INSTALLED_TEST_CHILD";
    let fixture = Fixture::new();
    if std::env::var_os(CHILD).is_none() {
        let installed = fixture.state.tmp().join("tool/test");
        fs::create_dir_all(installed.join("config")).unwrap();
        fs::write(installed.join("config/risk.toml"), MAP).unwrap();
        let executable = installed.join("rounds-test");
        crate::tests::copy_executable(&std::env::current_exe().unwrap(), &executable);
        let output = std::process::Command::new(executable)
            .env(CHILD, "1")
            .args([
                "--exact",
                "risk::tests::check_run_allowed_uses_installed_map_and_exact_review",
            ])
            .output()
            .unwrap();
        assert!(
            output.status.success(),
            "{}\n{}",
            String::from_utf8_lossy(&output.stdout),
            String::from_utf8_lossy(&output.stderr)
        );
        return;
    }

    let base = fixture.snapshot(&[]);
    let candidate = fixture.snapshot(&[
        ("windrivers2/tests/driver.c", "trial"),
        ("tools/rounds/risk.toml", "invalid candidate config"),
    ]);
    assert_eq!(
        check_run_allowed(&fixture.state, &candidate, &base, TestOnly).unwrap(),
        TestOnly
    );
    fixture.review(&base, &base, "accepted");
    assert_eq!(
        check_run_allowed(&fixture.state, &candidate, &base, Restart)
            .unwrap_err()
            .code,
        2
    );
    fixture.review(&candidate, &candidate, "changes");
    assert_eq!(
        check_run_allowed(&fixture.state, &candidate, &base, Restart)
            .unwrap_err()
            .code,
        2
    );
    fixture.review(&candidate, &candidate, "accepted");
    assert_eq!(
        check_run_allowed(&fixture.state, &candidate, &base, Restart).unwrap(),
        Restart
    );
}
