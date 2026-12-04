#![cfg(unix)]

use rounds_core::sha256;
use serde_json::{Value, json};
use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, Output};
use std::sync::atomic::{AtomicU32, Ordering};

static NEXT: AtomicU32 = AtomicU32::new(0);
const OLD: &str = "## Previous release\n\nPrevious text.\n";
const INDEX: &str = concat!(
    "<script src=\"assets/matrix-abcdefgh.js\"></script>",
    "<article id=\"changelog\" hidden><ol aria-label=\"Accepted patches, newest first\">",
    "<li>Previous release</li></ol></article>",
);
const DATE: &str = "2026-12-03T08:21:05+02:00";

struct Fixture {
    root: PathBuf,
    key: String,
    commit: String,
}

fn hash(bytes: &[u8]) -> String {
    sha256(bytes).unwrap()
}

fn git(path: &Path, args: &[&str]) -> String {
    let output = Command::new("git")
        .current_dir(path)
        .env_clear()
        .env("PATH", "/usr/bin:/bin")
        .env("GIT_CONFIG_NOSYSTEM", "1")
        .env("GIT_CONFIG_GLOBAL", "/dev/null")
        .env("GIT_AUTHOR_DATE", DATE)
        .env("GIT_COMMITTER_DATE", DATE)
        .args(["-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid"])
        .args(args)
        .output()
        .unwrap();
    assert!(output.status.success(), "{}", String::from_utf8_lossy(&output.stderr));
    String::from_utf8(output.stdout).unwrap().trim().into()
}

impl Fixture {
    fn new() -> Self {
        let root = std::env::temp_dir().join(format!(
            "nvos-pt41-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        fs::create_dir(&root).unwrap();
        let repo = root.join("src");
        fs::create_dir(&repo).unwrap();
        git(&repo, &["init", "--template=", "--object-format=sha1"]);
        fs::write(repo.join("driver"), "original").unwrap();
        git(&repo, &["add", "driver"]);
        git(&repo, &["commit", "-m", "Build first fixture"]);
        fs::write(repo.join("driver"), "second").unwrap();
        git(&repo, &["add", "driver"]);
        git(&repo, &["commit", "-m", "Fix fixture rendering"]);
        let commit = git(&repo, &["rev-parse", "HEAD"]);
        let tree = git(&repo, &["rev-parse", "HEAD^{tree}"]);
        let key_text =
            format!("rounds-artifact-key v1\ntree {tree}\nprofile default sample\ntoolchain sample\nrecipe 1\n");
        let key = hash(key_text.as_bytes());
        let this = Self { root, commit, key };
        this.write("tmp/nvos-site/Changelog.md", OLD);
        this.write("tmp/nvos-site/index.html", INDEX);
        this.write("tmp/nvos-site/evidence.html", "<p>Evidence</p>");
        this.write(
            "tmp/nvos-site/assets/matrix-abcdefgh.js",
            "fetch('catalog-abcdefgh.json')",
        );
        this.write("tmp/nvos-site/assets/catalog-abcdefgh.json", "{}");
        this.write("tmp/nvos-site/assets/matrix-12345678.css", "p{}");
        this.write(
            "tmp/nvos-assets.txt",
            "matrix-12345678.css\nnotes.txt\ncatalog-abcdefgh.json\nmatrix-abcdefgh.js\n",
        );
        this.write("description", "Verified fixture rendering.\n");
        this.write(&this.artifact("driver.sys"), "driver bytes");
        this.write_manifest(&json!({
            "schema":"rounds.artifact/1", "key":this.key, "key_text":key_text, "tree":tree, "commit":this.commit,
            "profile":{}, "toolchain":"sample", "recipe":1, "source_date_epoch":0, "versions":{"file_version":"2026.12.3.41","driver_ver":"12/03/2026,2026.12.3.41","date":"2026-12-03","n":41},
            "files":[{"path":"driver.sys","sha256":hash(b"driver bytes"),"bytes":12,"role":"sys","unsigned_sha256":null}],
            "build_log":{}, "built_utc":"2026-12-04T00:00:00Z", "duration_ms":0
        }));
        this.build_result("build-20261204T000000Z-00000001", &tree, &this.commit, false);
        this
    }

    fn build_result(&self, id: &str, tree: &str, commit: &str, reused: bool) {
        self.write(
            &format!("tmp/runs/{id}/result.json"),
            serde_json::to_vec(&json!({
                "schema":"rounds.result/1", "kind":"build", "job_id":id,
                "inputs":{"tree":tree, "commit":commit},
                "build":{"artifact":{"key":self.key,"reused":reused}}
            }))
            .unwrap(),
        );
    }

    fn artifact(&self, path: &str) -> String {
        format!("tmp/artifacts/{}/{path}", self.key)
    }

    fn write(&self, path: &str, data: impl AsRef<[u8]>) {
        let path = self.root.join(path);
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        fs::write(path, data).unwrap();
    }

    fn read(&self, path: &str) -> Vec<u8> {
        fs::read(self.root.join(path)).unwrap()
    }

    fn write_manifest(&self, data: &Value) {
        self.write(&self.artifact("manifest.json"), serde_json::to_vec(data).unwrap());
    }

    fn run(&self, args: &[&str]) -> Output {
        self.run_at(&self.root, args)
    }

    fn run_at(&self, cwd: &Path, args: &[&str]) -> Output {
        Command::new(env!("CARGO_BIN_EXE_nvos"))
            .current_dir(cwd)
            .arg("--root")
            .arg(&self.root)
            .args(args)
            .output()
            .unwrap()
    }

    fn prepare(&self, extra: &[&str]) -> Output {
        let mut args = vec![
            "release",
            "prepare",
            "--artifact",
            &self.key,
            "--card",
            "483",
            "--description",
            "description",
        ];
        args.extend_from_slice(extra);
        self.run(&args)
    }

    fn preview_id(&self) -> String {
        document(self.prepare(&[]))["preview_id"].as_str().unwrap().into()
    }

    fn approval(&self, preview: &str, approver: &str) -> String {
        let data = serde_json::to_vec(&json!({"schema":"nvos.approval/1", "preview_id":preview, "approver":approver}))
            .unwrap();
        let id = hash(&data);
        self.write(&format!("tmp/state/nvos/approvals/{id}.json"), data);
        id
    }

    fn publish(&self, preview: &str, approval: &str) -> Output {
        self.run(&["release", "publish", preview, "--approval", approval])
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.root).unwrap();
    }
}

fn document(output: Output) -> Value {
    assert!(output.status.success(), "{}", String::from_utf8_lossy(&output.stderr));
    serde_json::from_slice(&output.stdout).unwrap()
}

fn failed(output: Output, code: i32) {
    assert_eq!(
        output.status.code(),
        Some(code),
        "stdout: {}, stderr: {}",
        String::from_utf8_lossy(&output.stdout),
        String::from_utf8_lossy(&output.stderr)
    );
}

#[test]
fn rejects_typed_release_metadata() {
    let fixture = Fixture::new();
    for field in ["--commit", "--title", "--date", "--version", "--sha256"] {
        failed(fixture.prepare(&[field, &fixture.commit]), 64);
    }
    assert!(!fixture.root.join("tmp/state/nvos/previews").exists());
    assert!(fixture.prepare(&[]).status.success());
}

#[test]
fn refuses_inconsistent_manifest_and_description() {
    let fixture = Fixture::new();
    let mut manifest: Value = serde_json::from_slice(&fixture.read(&fixture.artifact("manifest.json"))).unwrap();
    let old = manifest.clone();
    manifest["commit"] = json!(git(&fixture.root.join("src"), &["rev-parse", "HEAD^"]));
    fixture.write_manifest(&manifest);
    failed(fixture.prepare(&[]), 2);
    fixture.write_manifest(&old);
    fixture.write(&fixture.artifact("driver.sys"), "driver BYTES");
    failed(fixture.prepare(&[]), 2);
    fixture.write(&fixture.artifact("driver.sys"), "driver bytes");
    for invalid in [
        "## Fake release".into(),
        "Valid line.\nSecond line.".into(),
        "@PLACEHOLDER@".into(),
        "é".repeat(2001),
    ] {
        fixture.write("description", invalid);
        failed(fixture.prepare(&[]), 2);
    }
    assert!(!fixture.root.join("tmp/state/nvos/previews").exists());
}

#[test]
fn rejects_substituted_manifest_version() {
    let fixture = Fixture::new();
    let original: Value = serde_json::from_slice(&fixture.read(&fixture.artifact("manifest.json"))).unwrap();
    for (field, replacement) in [
        ("file_version", json!("9999.1.1.1")),
        ("driver_ver", json!("12/04/2026,2026.12.3.41")),
        ("date", json!("2026-12-04")),
        ("n", json!(42)),
    ] {
        let mut manifest = original.clone();
        manifest["versions"][field] = replacement;
        fixture.write_manifest(&manifest);
        failed(fixture.prepare(&[]), 2);
    }
    assert!(!fixture.root.join("tmp/state/nvos/previews").exists());
}

#[test]
fn rejects_substituted_commit_with_same_tree() {
    let fixture = Fixture::new();
    let repo = fixture.root.join("src");
    let mut manifest: Value = serde_json::from_slice(&fixture.read(&fixture.artifact("manifest.json"))).unwrap();
    git(&repo, &["commit", "--allow-empty", "-m", "Unrelated same-tree commit"]);
    let replacement = git(&repo, &["rev-parse", "HEAD"]);
    let tree = git(&repo, &["rev-parse", "HEAD^{tree}"]);
    assert_eq!(manifest["tree"], tree);
    fixture.build_result("build-20261204T000001Z-00000002", &tree, &replacement, true);
    document(fixture.prepare(&[]));
    manifest["commit"] = json!(replacement);
    fixture.write_manifest(&manifest);
    failed(fixture.prepare(&[]), 2);
}

#[test]
fn retries_publish_after_markdown_replacement() {
    let fixture = Fixture::new();
    let id = fixture.preview_id();
    let preview = document(fixture.run(&["release", "preview", &id]));
    let approval = fixture.approval(&id, "owner");
    fixture.write("tmp/nvos-site/Changelog.md", preview["changelog"].as_str().unwrap());
    assert_eq!(fixture.read("tmp/nvos-site/index.html"), INDEX.as_bytes());
    document(fixture.publish(&id, &approval));
    assert_eq!(
        hash(&fixture.read("tmp/nvos-site/index.html")),
        preview["after"]["index.html"]
    );
    assert_ne!(preview["before"]["index.html"], preview["after"]["index.html"]);
}

#[test]
fn approval_is_required_and_must_match() {
    let fixture = Fixture::new();
    let id = fixture.preview_id();
    failed(fixture.publish(&id, &"1".repeat(64)), 2);
    fixture.write("description", "A different preview.\n");
    let other = fixture.preview_id();
    failed(fixture.publish(&id, &fixture.approval(&other, "owner")), 2);
    failed(fixture.publish(&id, &fixture.approval(&id, "publisher")), 2);
    assert_eq!(fixture.read("tmp/nvos-site/Changelog.md"), OLD.as_bytes());
}

#[test]
fn rehearsal_matches_preview_in_two_directories() {
    let first = Fixture::new();
    let second = Fixture::new();
    let id = first.preview_id();
    assert_eq!(id, second.preview_id());
    let first_output = first.run(&["release", "preview", &id]);
    assert_eq!(hash(&first_output.stdout), id);
    let second_output = second.run(&["release", "preview", &id]);
    assert_eq!(first_output.stdout, second_output.stdout);
    let preview = document(first_output);
    assert_eq!(preview["release"]["change"]["title"], "Fix fixture rendering");
    assert_eq!(preview["release"]["change"]["commit"], first.commit);
    assert_eq!(preview["release"]["change"]["date"], DATE);
    assert_eq!(preview["release"]["version"], "2026.12.3.41");
    assert_eq!(preview["release"]["files"][0]["sha256"], hash(b"driver bytes"));
    for fixture in [&first, &second] {
        let approval = fixture.approval(&id, "coordinator");
        document(fixture.publish(&id, &approval));
        document(fixture.publish(&id, &approval));
        assert_eq!(
            fixture.read("tmp/nvos-site/Changelog.md"),
            preview["changelog"].as_str().unwrap().as_bytes()
        );
        let index = String::from_utf8(fixture.read("tmp/nvos-site/index.html")).unwrap();
        let changelog = index
            .split_once("<article id=\"changelog\"")
            .unwrap()
            .1
            .split_once("</article>")
            .unwrap()
            .0;
        assert!(changelog.contains("<h3>Release 2026.12.3.41 — Fix fixture rendering</h3>"));
        assert!(changelog.contains("Verified fixture rendering."));
        assert!(changelog.contains("Previous release"));
        assert_eq!(index, preview["index_html"]);
        assert_eq!(hash(index.as_bytes()), preview["after"]["index.html"]);
        for (path, expected) in preview["after"].as_object().unwrap() {
            assert_eq!(hash(&fixture.read(&format!("tmp/nvos-site/{path}"))), *expected);
        }
    }
}

#[test]
fn refuses_tampered_preview_changed_artifact_and_stale_site() {
    let fixture = Fixture::new();
    let id = fixture.preview_id();
    let approval = fixture.approval(&id, "owner");
    let record = format!("tmp/state/nvos/previews/{id}.json");
    let original = fixture.read(&record);
    let mut edited: Value = serde_json::from_slice(&original).unwrap();
    edited["release"]["change"]["date"] = json!("2026-12-04T00:00:00Z");
    fixture.write(&record, serde_json::to_vec(&edited).unwrap());
    failed(fixture.publish(&id, &approval), 2);
    let edited = serde_json::to_vec(&edited).unwrap();
    let edited_id = hash(&edited);
    fixture.write(&format!("tmp/state/nvos/previews/{edited_id}.json"), edited);
    let edited_approval = fixture.approval(&edited_id, "owner");
    failed(fixture.publish(&edited_id, &edited_approval), 2);
    fixture.write(&record, original);
    fixture.write(&fixture.artifact("driver.sys"), "driver BYTES");
    failed(fixture.publish(&id, &approval), 2);
    fixture.write(&fixture.artifact("driver.sys"), "driver bytes");
    fixture.write("tmp/nvos-site/evidence.html", "<p>Updated</p>");
    failed(fixture.publish(&id, &approval), 2);
    assert_eq!(fixture.read("tmp/nvos-site/Changelog.md"), OLD.as_bytes());
}

#[test]
fn asset_report_preserves_the_site_and_listing() {
    let fixture = Fixture::new();
    let listing = fixture.read("tmp/nvos-assets.txt");
    let old = fixture.read("tmp/nvos-site/assets/matrix-12345678.css");
    let list = document(fixture.run(&["assets", "list"]));
    let prune = document(fixture.run(&["assets", "prune", "--dry-run"]));
    assert_eq!(list["assets"].as_array().unwrap().len(), 4);
    assert_eq!(prune["unreferenced"], json!(["matrix-12345678.css"]));
    assert_eq!(prune["dry_run"], true);
    assert_eq!(fixture.read("tmp/nvos-assets.txt"), listing);
    assert_eq!(fixture.read("tmp/nvos-site/assets/matrix-12345678.css"), old);
    failed(fixture.run(&["assets", "prune"]), 64);
}

#[test]
fn changelog_uses_work_clone_head() {
    let fixture = Fixture::new();
    let repo = fixture.root.join("tmp/work/483-1");
    fs::create_dir_all(&repo).unwrap();
    git(
        &repo,
        &[
            "clone",
            "--local",
            "--",
            fixture.root.join("src").to_str().unwrap(),
            ".",
        ],
    );
    fixture.write("tmp/work/483-1/windrivers2/nvos/Changelog.md", OLD);
    let options = [
        "changelog",
        "add",
        "--card",
        "483",
        "--description",
        fixture.root.join("description").to_str().unwrap(),
    ]
    .map(str::to_owned);
    let args: Vec<_> = options.iter().map(String::as_str).collect();
    failed(fixture.run_at(&fixture.root.join("src"), &args), 2);
    let mut invalid = args.clone();
    invalid.extend(["--commit", &fixture.commit]);
    failed(fixture.run_at(&repo, &invalid), 64);
    document(fixture.run_at(&repo, &args));
    let change = fs::read_to_string(repo.join("windrivers2/nvos/Changelog.md")).unwrap();
    assert!(change.starts_with(&format!(
        "## Fix fixture rendering (cards #483, commit `{}`, {DATE})",
        fixture.commit
    )));
    assert!(change.ends_with(OLD));
    failed(fixture.run_at(&repo, &args), 2);
}
