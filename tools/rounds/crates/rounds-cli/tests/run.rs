#![cfg(target_os = "linux")]

mod fixture_executable;

use rounds_core::state::State;
use rounds_core::work::git;
use serde_json::{Value, json};
use std::fs;
use std::os::unix::fs::PermissionsExt;
use std::os::unix::net::UnixListener;
use std::path::Path;
use std::process::Command;
use std::time::Duration;

#[test]
fn cli_enqueues_resolved_profiles_with_the_current_gate() {
    check_gate(None);
}

#[test]
fn cli_refuses_a_gate_for_a_different_rust_toolchain() {
    check_gate(Some(&"d".repeat(64)));
    check_gate(Some("rust-1.100.0"));
}

fn check_gate(wrong_digest: Option<&str>) {
    let name = if wrong_digest.is_some() { "stale" } else { "current" };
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
    git(&mirror, ["add", "--", "windrivers2"]).unwrap();
    let tree = String::from_utf8(git(&mirror, ["write-tree"]).unwrap()).unwrap();
    let tree = tree.trim();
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
    let invoke = |background: bool| {
        Command::new(&binary)
            .args(["--json", "run", tree, "--card", "363"])
            .args(background.then_some("--no-wait"))
            .env("ROUNDS_ROLE", "worker")
            .env("ROUNDS_AGENT", "fixture")
            .env_remove("ROUNDS_CARD")
            .output()
            .unwrap()
    };

    // Stop at a deterministic scheduler error after foreground preflight,
    // before the test could acquire a slot or invoke the host backend.
    let host = state.path("state/host.json").unwrap();
    fs::write(&host, "{").unwrap();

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

    let foreground = invoke(false);
    assert_eq!(foreground.status.code(), Some(70), "{foreground:?}");
    let result: Value = serde_json::from_slice(&foreground.stdout).unwrap();
    assert!(result["reason"].as_str().unwrap().contains("EOF"), "{result}");
    fs::remove_file(host).unwrap();

    let refusal = invoke(true);
    assert_eq!(refusal.status.code(), Some(2), "{refusal:?}");
    assert!(
        String::from_utf8_lossy(&refusal.stdout).contains("no scheduler"),
        "{refusal:?}"
    );
    assert!(!state.path("state/queue").unwrap().exists());
    let _lock = state.lock("serve", Duration::ZERO).unwrap();
    let socket_path = state.path("state/rounds.sock").unwrap();
    // Use a file descriptor for the parent so AF_UNIX's path bound is
    // independent of the test scratch directory length.
    use std::os::fd::AsRawFd;
    let parent = fs::File::open(socket_path.parent().unwrap()).unwrap();
    let _listener = UnixListener::bind(format!("/proc/self/fd/{}/rounds.sock", parent.as_raw_fd())).unwrap();

    let accepted = invoke(true);
    assert_eq!(accepted.status.code(), Some(7), "{accepted:?}");
    let result: Value = serde_json::from_slice(&accepted.stdout).unwrap();
    assert_eq!(result["schema"], "rounds.result-list/1");
    assert_eq!(result["results"].as_array().unwrap().len(), 2);
    let queued: Vec<_> = fs::read_dir(state.path("state/queue").unwrap())
        .unwrap()
        .collect::<Result<_, _>>()
        .unwrap();
    assert_eq!(queued.len(), 2);
    for entry in queued {
        let envelope: Value = serde_json::from_slice(&fs::read(entry.path()).unwrap()).unwrap();
        assert_eq!(envelope["tool"]["rust_toolchain"], digest);
    }
    assert!(!state.path("jobs").unwrap().exists());
}
