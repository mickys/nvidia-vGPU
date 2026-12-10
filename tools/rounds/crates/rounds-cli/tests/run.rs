#![cfg(target_os = "linux")]

mod fixture_executable;

use rounds_core::manifests::{Reference, load_plan_inputs};
use rounds_core::state::State;
use rounds_core::work::git;
use serde_json::{Value, json};
use std::fs;
use std::os::unix::fs::PermissionsExt;
use std::path::Path;
use std::process::Command;
use std::time::Duration;

#[test]
fn cli_enqueues_resolved_profiles_with_the_current_gate() {
    check_gate(None, "363");
}

#[test]
fn cli_refuses_a_gate_for_a_different_rust_toolchain() {
    check_gate(Some(&"d".repeat(64)), "363");
    check_gate(Some("rust-1.100.0"), "363");
}

#[test]
fn cli_selects_fu554_manifests() {
    check_gate(None, "554");
}

const FU554: [&str; 4] = [
    "d3d11-present-srgb-fullscreen",
    "d3d12-device",
    "d3d12-device-harness-warp",
    "d3d9-surface-ops",
];

fn check_gate(wrong_digest: Option<&str>, card: &str) {
    let name = if wrong_digest.is_some() { "stale" } else { card };
    let root = std::env::temp_dir().join(format!("rounds-run-cli-{name}-{}", std::process::id()));
    struct Cleanup<'a>(&'a Path);
    impl Drop for Cleanup<'_> {
        fn drop(&mut self) {
            fs::remove_dir_all(self.0).unwrap();
        }
    }
    fs::create_dir(&root).unwrap();
    let _cleanup = Cleanup(&root);
    fs::create_dir_all(root.join("src/.git")).unwrap();
    let installed = root.join("tmp/tool/fixture");
    fs::create_dir_all(installed.join("config")).unwrap();
    let binary = installed.join("rounds");
    fixture_executable::copy(&binary);
    let driver = "c".repeat(64);
    fs::write(
        installed.join("config/rounds.toml"),
        format!(
            "[edi]\nssh_host='unused.invalid'\ntool_dir='/usr/local/libexec/rounds'\n[toolchain]\ndriver='{driver}'\n[budget]\nbuild_jobs=2\n",
        ),
    )
    .unwrap();
    fs::write(installed.join("config/risk.toml"), include_str!("../../../risk.toml")).unwrap();
    fs::write(
        installed.join("MANIFEST.json"),
        json!({"schema":"rounds.tool/1", "tool_id":"fixture", "commit":"b".repeat(40)}).to_string(),
    )
    .unwrap();

    fs::write(root.join("tmp/test-admission-cpu"), "5\n").unwrap();
    let state = State::open(&root).unwrap();
    state.json("state/custody.json", &json!({})).unwrap();
    let mirror = state.path("mirror/vgpu-drivers.git").unwrap();
    fs::create_dir_all(&mirror).unwrap();
    git(&mirror, ["init", "-q"]).unwrap();
    let driver_src = mirror.join("windrivers2");
    fs::create_dir_all(driver_src.join("mk")).unwrap();
    fs::create_dir_all(driver_src.join("tests")).unwrap();
    fs::write(driver_src.join("Makefile"), "OSVGPU_INTERNAL_GPUMMU ?= 0\n").unwrap();
    fs::write(driver_src.join("mk/fixture.mk"), "").unwrap();
    fs::write(
        driver_src.join("profiles.toml"),
        "schema=1\n[profile.default]\ndescription='Default'\nrisk='user-mode'\nswitches={}\n         [profile.alternate]\ndescription='Alternate'\nrisk='user-mode'\nswitches={OSVGPU_INTERNAL_GPUMMU=0}\n",
    )
    .unwrap();
    let manifest = include_str!("../../../../../windrivers2/tests/d3d11-bgra-vertex.test.toml");
    fs::write(driver_src.join("tests/d3d11-bgra-vertex.test.toml"), manifest).unwrap();
    fs::write(
        driver_src.join("tests/alternate.test.toml"),
        manifest
            .replace("d3d11-bgra-vertex", "alternate")
            .replace("default", "alternate"),
    )
    .unwrap();
    if card == "554" {
        let source = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../../windrivers2");
        for name in ["profiles.toml", "mk/trial-switches.mk"] {
            fs::copy(source.join(name), driver_src.join(name)).unwrap();
        }
        // Profile switches may be declared in per-switch fragments
        // (mk/trial-switches/<switch>.mk); the profile check reads them too.
        fs::create_dir_all(driver_src.join("mk/trial-switches")).unwrap();
        for entry in fs::read_dir(source.join("mk/trial-switches")).unwrap() {
            let path = entry.unwrap().path();
            if path.extension().is_some_and(|extension| extension == "mk") {
                fs::copy(
                    &path,
                    driver_src.join("mk/trial-switches").join(path.file_name().unwrap()),
                )
                .unwrap();
            }
        }
        for name in FU554 {
            let filename = format!("{name}.test.toml");
            fs::copy(
                source.join("tests").join(&filename),
                driver_src.join("tests").join(filename),
            )
            .unwrap();
        }
        fs::remove_file(driver_src.join("tests/alternate.test.toml")).unwrap();
        let surface = load_plan_inputs(&driver_src)
            .unwrap()
            .into_iter()
            .find(|manifest| manifest.name == "d3d9-surface-ops")
            .expect("missing D3D9 surface-ops manifest");
        assert_eq!(surface.reference, Reference::None);
    }
    git(&mirror, ["add", "--", "windrivers2"]).unwrap();
    let tree = String::from_utf8(git(&mirror, ["write-tree"]).unwrap()).unwrap();
    let tree = tree.trim();
    if card == "554" {
        state
            .json(
                format!("state/overrides/{tree}.json"),
                &json!({
                    "tree":tree, "owner":"fixture", "reason":"Offline kernel-submit selection",
                    "created_utc":"2000-01-01T00:00:00Z",
                }),
            )
            .unwrap();
    }
    git(&mirror, ["symbolic-ref", "HEAD", "refs/heads/main"]).unwrap();
    git(
        &mirror,
        [
            "-c",
            "user.name=Fixture",
            "-c",
            "user.email=fixture@example.invalid",
            "commit",
            "-qm",
            "base",
        ],
    )
    .unwrap();

    // Use the installed binary's gate verifier to supply the identity that
    // the gate writer puts in its result after toolchain verification.
    let toolchains = state.path("toolchain").unwrap();
    let rust = toolchains.join("rust-1.100.0");
    fs::create_dir_all(&rust).unwrap();
    let compiler = rust.join("compiler");
    fs::write(&compiler, "fixture compiler").unwrap();
    fs::set_permissions(&compiler, fs::Permissions::from_mode(0o444)).unwrap();
    let inventory = format!("{}  444  compiler\n", rounds_core::sha256_file(&compiler).unwrap());
    let inventory_path = rust.join("MANIFEST");
    fs::write(&inventory_path, inventory).unwrap();
    fs::write(
        rust.join("MANIFEST.sha256"),
        rounds_core::sha256_file(&inventory_path).unwrap(),
    )
    .unwrap();
    for path in [inventory_path, rust.join("MANIFEST.sha256")] {
        fs::set_permissions(path, fs::Permissions::from_mode(0o444)).unwrap();
    }
    let request = root.join("verify.json");
    fs::write(
        &request,
        json!({"toolchains":toolchains, "driver":null, "needs_driver":false, "needs_rust":true}).to_string(),
    )
    .unwrap();
    let verified = Command::new(&binary)
        .arg("__rounds-gate-verify")
        .arg(&request)
        .output()
        .unwrap();
    let verification: Value = serde_json::from_slice(&fs::read(request.with_extension("result")).unwrap()).unwrap();
    assert!(verified.status.success(), "{verified:?}: {verification}");
    assert_eq!(verification["rust"]["status"], "verified");
    let digest = verification["rust_digest"].as_str().unwrap();

    let mut gate: Value = serde_json::from_str(include_str!("../../../tests/fixtures/results/gate.json")).unwrap();
    gate["tool"] = json!({
        "tool_id":"fixture", "commit":"b".repeat(40),
        "binary_sha256":rounds_core::sha256_file(&binary).unwrap(), "rust_toolchain":wrong_digest.unwrap_or(digest)
    });
    gate["inputs"]["tree"] = json!(tree);
    gate["inputs"]["toolchain"] = json!(driver);
    gate["request"]["suite"] = json!([]);
    let gate_path = format!("runs/{}/result.json", gate["job_id"].as_str().unwrap());
    state.json(&gate_path, &gate).unwrap();
    let token = "a".repeat(64);
    let digest_path = rounds_core::sha256(token.as_bytes()).unwrap();
    let token_path = format!("state/tokens/{digest_path}.json");
    state
        .json(
            &token_path,
            &json!({
                "role":"worker", "subject":"fixture",
                "issued_utc":"2000-01-01T00:00:00Z", "expires_utc":"9999-01-01T00:00:00Z",
            }),
        )
        .unwrap();
    fs::set_permissions(state.path(&token_path).unwrap(), fs::Permissions::from_mode(0o600)).unwrap();
    let invoke = |background: bool| {
        Command::new(&binary)
            .args(["--json", "run", tree, "--card", card])
            .args(background.then_some("--no-wait"))
            .env("ROUNDS_TOKEN", &token)
            .env_remove("ROUNDS_CARD")
            .output()
            .unwrap()
    };
    let refusal = invoke(true);
    assert_eq!(refusal.status.code(), Some(2), "{refusal:?}");
    assert!(
        String::from_utf8_lossy(&refusal.stdout).contains("no scheduler"),
        "{refusal:?}"
    );
    assert!(!state.path("state/queue").unwrap().exists());

    // Keep accepted runs queued, since the test exercises preflight and
    // profile resolution with no guest connections.
    state.json("state/host.json", &json!({"admission":"stopped"})).unwrap();
    struct Daemon(std::process::Child);
    impl Drop for Daemon {
        fn drop(&mut self) {
            let _ = self.0.kill();
            let _ = self.0.wait();
        }
    }
    let mut daemon = Daemon(Command::new(&binary).arg("serve").spawn().unwrap());
    let socket_path = state.path("state/rounds.sock").unwrap();
    let deadline = std::time::Instant::now() + Duration::from_secs(10);
    while !socket_path.exists() {
        assert!(std::time::Instant::now() < deadline);
        assert!(daemon.0.try_wait().unwrap().is_none());
        std::thread::sleep(Duration::from_millis(10));
    }
    if wrong_digest.is_some() {
        for background in [false, true] {
            let refusal = invoke(background);
            assert_eq!(refusal.status.code(), Some(2), "{refusal:?}");
            let result: Value = serde_json::from_slice(&refusal.stdout).unwrap();
            assert_eq!(result["reason"], "tree has no current gate pass");
        }
        assert!(!state.path("state/queue").unwrap().exists());
        assert!(!state.path("jobs").unwrap().exists());
        return;
    }

    let accepted = invoke(true);
    assert_eq!(accepted.status.code(), Some(7), "{accepted:?}");
    let result: Value = serde_json::from_slice(&accepted.stdout).unwrap();
    assert_eq!(result["schema"], "rounds.result-list/1");
    let expected_jobs = if card == "554" { FU554.len() } else { 2 };
    assert_eq!(result["results"].as_array().unwrap().len(), expected_jobs);
    let queued: Vec<_> = fs::read_dir(state.path("state/queue").unwrap())
        .unwrap()
        .collect::<Result<_, _>>()
        .unwrap();
    assert_eq!(queued.len(), expected_jobs);
    let mut selected = Vec::new();
    for entry in queued {
        let envelope: Value = serde_json::from_slice(&fs::read(entry.path()).unwrap()).unwrap();
        assert_eq!(envelope["tool"]["rust_toolchain"], digest);
        for test in envelope["request"]["tests"].as_array().unwrap() {
            selected.push(test.as_str().unwrap().to_owned());
        }
    }
    selected.sort_unstable();
    let expected_tests = if card == "554" {
        FU554.as_slice()
    } else {
        &["alternate", "d3d11-bgra-vertex"]
    };
    assert_eq!(selected, expected_tests);
    assert!(!state.path("jobs").unwrap().exists());
}
