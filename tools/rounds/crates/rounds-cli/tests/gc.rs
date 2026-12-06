#![cfg(unix)]

mod serve_fixture;
use serve_fixture::ServeFixture as _;

use rounds_core::state::{Event, Op, State};
use serde_json::{Value, json};
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

struct Fixture(PathBuf);

impl Drop for Fixture {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}

fn git(path: &Path, args: &[&str]) -> String {
    let output = Command::new("/usr/bin/git")
        .current_dir(path)
        .env_clear()
        .args(["-c", "user.name=GC fixture", "-c", "user.email=gc@example.invalid"])
        .args(args)
        .serve_output()
        .unwrap();
    assert!(output.status.success(), "{output:?}");
    String::from_utf8(output.stdout).unwrap().trim().into()
}

#[test]
fn cli_gc_respects_inventories_and_converges() {
    let root = std::env::temp_dir().join(format!("rounds-gc-cli-{}", std::process::id()));
    fs::create_dir(&root).unwrap();
    let fixture = Fixture(root);
    fs::create_dir_all(fixture.0.join("src/tools/rounds/config")).unwrap();
    git(&fixture.0.join("src"), &["init", "-b", "main"]);
    fs::create_dir(fixture.0.join("tmp")).unwrap();
    let state = State::open(&fixture.0).unwrap();
    let mirror = state.path("mirror/vgpu-drivers.git").unwrap();
    fs::create_dir_all(&mirror).unwrap();
    git(&mirror, &["init", "--bare", "--initial-branch=main"]);
    let main = git(&mirror, &["mktree"]);
    let commit = git(&mirror, &["commit-tree", &main, "-m", "main"]);
    git(&mirror, &["update-ref", "refs/heads/main", &commit]);

    let driver = "1".repeat(64);
    let rust_digest = "2".repeat(64);
    let artifact_toolchain = "3".repeat(64);
    let old_toolchain = "4".repeat(64);
    let main_key = "5".repeat(64);
    let orphan_key = "6".repeat(64);
    let orphan_capture = "7".repeat(64);
    let mut result: Value = serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/run.json")).unwrap();
    result["caller"]["card"] = Value::Null;
    result["run"]["snapshot"] = json!({"key": "8".repeat(64), "used": true});
    let key = result["binding"]["artifact_key"].as_str().unwrap();
    let tree = result["inputs"]["tree"].as_str().unwrap();
    let run_id = result["job_id"].as_str().unwrap();
    let create = |kind: &str, id: &str, relative: String| {
        let path = state.path(relative).unwrap();
        fs::create_dir_all(&path).unwrap();
        let mut event = Event::path(kind, id, &path);
        if kind == "toolchain" {
            event.owner = Some("fixture".into());
        }
        state.ledger().unwrap().record(&mut event, Op::Created).unwrap();
        path
    };
    let run = create("run", run_id, format!("runs/{run_id}"));
    state.json(run.join("result.json"), &result).unwrap();
    for (key, tree, toolchain) in [
        (key, tree, &artifact_toolchain),
        (&main_key, &main, &artifact_toolchain),
        (&orphan_key, tree, &old_toolchain),
    ] {
        let path = create("artifact", key, format!("artifacts/{key}"));
        state
            .json(
                path.join("manifest.json"),
                &json!({
                    "schema": "rounds.artifact/1", "key": key, "tree": tree, "toolchain": toolchain,
                }),
            )
            .unwrap();
    }
    for id in [key, &orphan_capture] {
        create("reference", id, format!("artifacts/references/{id}"));
    }
    for id in [&driver, &rust_digest, &artifact_toolchain, &old_toolchain] {
        create("toolchain", id, format!("toolchain/{id}"));
    }
    let rust = create("toolchain", "rust-1.100.0", "toolchain/rust-1.100.0".into());
    fs::write(rust.join("MANIFEST.sha256"), format!("{rust_digest}\n")).unwrap();
    fs::write(
        fixture.0.join("src/tools/rounds/config/rounds.toml"),
        format!("[toolchain]\ndriver = \"{driver}\"\nrust = \"rust-1.100.0\"\n"),
    )
    .unwrap();
    let sentinel = state.path(format!("artifacts/{}", "9".repeat(64))).unwrap();
    state.write(sentinel.join("sentinel"), b"unledgered").unwrap();

    let gc = |args: &[&str]| {
        let output = Command::new(env!("CARGO_BIN_EXE_rounds"))
            .arg("--root")
            .arg(&fixture.0)
            .args(["--json", "gc"])
            .args(args)
            .env("ROUNDS_ROLE", "coordinator")
            .env("ROUNDS_AGENT", "gc-fixture")
            .env_remove("ROUNDS_CARD")
            .serve_output()
            .unwrap();
        assert_eq!(output.status.code(), Some(0), "{output:?}");
        let report: Value = serde_json::from_slice(&output.stdout).unwrap();
        assert_eq!(report["schema"], "rounds.gc/1");
        report["removals"]
            .as_array()
            .unwrap()
            .iter()
            .map(|item| item["id"].as_str().unwrap().to_owned())
            .collect::<std::collections::BTreeSet<_>>()
    };
    let before = state.ledger().unwrap().events().len();
    let expected = [orphan_key.clone(), orphan_capture.clone(), old_toolchain.clone()].into();
    assert_eq!(gc(&[]), expected);
    assert_eq!(state.ledger().unwrap().events().len(), before);
    assert_eq!(gc(&["--apply"]), expected);
    let entries = state.ledger().unwrap().events().to_vec();
    for id in [&orphan_key, &orphan_capture, &old_toolchain] {
        assert_eq!(
            entries
                .iter()
                .filter(|entry| &entry.id == id)
                .map(|entry| entry.op)
                .collect::<Vec<_>>(),
            [Op::Created, Op::Removing, Op::Removed],
        );
    }
    for path in [
        format!("artifacts/{orphan_key}"),
        format!("artifacts/references/{orphan_capture}"),
        format!("toolchain/{old_toolchain}"),
    ] {
        assert!(!state.path(path).unwrap().exists());
    }
    assert_eq!(gc(&[]), Default::default());
    assert_eq!(gc(&["--apply"]), Default::default());
    assert_eq!(state.ledger().unwrap().events().len(), entries.len());
    for path in [
        format!("artifacts/{key}"),
        format!("artifacts/{main_key}"),
        format!("artifacts/references/{key}"),
        format!("toolchain/{driver}"),
        format!("toolchain/{rust_digest}"),
        format!("toolchain/{artifact_toolchain}"),
    ] {
        assert!(state.path(path).unwrap().exists());
    }
    assert!(rust.exists() && run.exists());
    assert_eq!(fs::read(sentinel.join("sentinel")).unwrap(), b"unledgered");
}
