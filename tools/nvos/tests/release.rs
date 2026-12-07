#![cfg(unix)]

use rounds_core::{
    board::{Board, BoardError, CardRead},
    build::reuse_or_build,
    gc::collect_live,
    sha256,
    state::{Event, Op, State},
};
use serde_json::{Value, json};
use std::fs;
use std::os::unix::fs::PermissionsExt;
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
const ORIGINAL: &str = "build-20261204T000000Z-00000001";
const REUSE: &str = "build-20261204T000001Z-00000002";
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
        this.build_result(ORIGINAL, &tree, &this.commit, false);
        this
    }

    fn build_result(&self, id: &str, tree: &str, commit: &str, reused: bool) {
        let manifest = self.read(&self.artifact("manifest.json"));
        let manifest_data: Value = serde_json::from_slice(&manifest).unwrap();
        let card = if reused { 484 } else { 483 };
        self.write(
            &format!("tmp/runs/{id}/result.json"),
            serde_json::to_vec(&json!({
                "schema":"rounds.result/1", "kind":"build", "job_id":id,
                "status":"pass", "exit_code":0, "summary":"passed",
                "created_utc":DATE,"started_utc":DATE,"finished_utc":DATE,
                "tool":{"tool_id":"fixture","commit":commit,"binary_sha256":hash(b"tool"),"rust_toolchain":"fixture"},
                "caller":{"role":"worker","agent":"fixture","card":card},
                "request":{},"inputs":{"tree":tree,"commit":commit,"base_tree":null,"profile":"default","toolchain":hash(b"toolchain")},
                "admission":{"checked_utc":DATE,"cpu_percent":null,"mem_percent":null,"mem_available_gib":null,"free_gib":null,
                    "job_dir_gib_max":10,"waited_ms":0,"planned":{"cpus":1,"mem_gib":1},"recent_admitted":[],"edi":null},
                "timings":{"total_ms":0,"steps":[]},"infra_events":[],"evidence":[],"binding":null,
                "build":{"artifact":{"key":self.key,"key_text":manifest_data["key_text"],
                    "path": self.root.join(self.artifact("")),
                    "manifest_sha256":hash(&manifest),"reused":reused,
                    "versions":{"driver_ver":"fixture","file_version":"fixture","iso_label":"fixture"}},
                    "repro":null,"compare":null,"compare_unmatched":null}
            }))
            .unwrap(),
        );
    }

    fn publish_artifact(&self, state: &State, tree: &str) -> PathBuf {
        let staged = state.path("fixture-artifact").unwrap();
        fs::rename(self.root.join(self.artifact("")), &staged).unwrap();
        let (path, reused) =
            reuse_or_build(state, &self.key, ORIGINAL, (tree, Some(&self.commit)), || Ok(staged)).unwrap();
        assert!(!reused);
        // Allow fixture cleanup as an unprivileged user.
        fs::set_permissions(&path, fs::Permissions::from_mode(0o755)).unwrap();
        path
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
        // A matching original digest isolates the version consistency guard.
        let repo = fixture.root.join("src");
        fixture.build_result(
            ORIGINAL,
            &git(&repo, &["rev-parse", "HEAD^{tree}"]),
            &fixture.commit,
            false,
        );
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
    fixture.build_result(REUSE, &tree, &replacement, true);
    document(fixture.prepare(&[]));
    manifest["commit"] = json!(replacement);
    fixture.write_manifest(&manifest);
    // Keep the original result's source identity while isolating its commit check.
    fixture.build_result(ORIGINAL, &tree, &fixture.commit, false);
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
fn placeholder_stops_release_prepare() {
    let fixture = Fixture::new();
    for path in ["evidence.html", "assets/matrix-abcdefgh.js"] {
        let path = format!("tmp/nvos-site/{path}");
        let original = fixture.read(&path);
        fixture.write(&path, [original.as_slice(), b" @BUILD_TIME@"].concat());
        let output = fixture.prepare(&[]);
        assert!(String::from_utf8_lossy(&output.stderr).contains("unresolved placeholder"));
        failed(output, 2);
        fixture.write(&path, original);
    }
    assert_eq!(fixture.read("tmp/nvos-site/Changelog.md"), OLD.as_bytes());
    assert!(fixture.prepare(&[]).status.success());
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

#[test]
fn rejects_coordinated_version_substitution_at_prepare_and_publish() {
    let fixture = Fixture::new();
    let id = fixture.preview_id();
    let approval = fixture.approval(&id, "owner");
    let mut manifest: Value = serde_json::from_slice(&fixture.read(&fixture.artifact("manifest.json"))).unwrap();
    manifest["versions"]["n"] = json!(42);
    manifest["versions"]["file_version"] = json!("2026.12.3.42");
    manifest["versions"]["driver_ver"] = json!("12/03/2026,2026.12.3.42");
    fixture.write_manifest(&manifest);
    for output in [fixture.prepare(&[]), fixture.publish(&id, &approval)] {
        assert!(
            [&output.stdout, &output.stderr]
                .iter()
                .any(|bytes| String::from_utf8_lossy(bytes)
                    .contains("artifact manifest SHA-256 does not match the original build record")),
            "{output:?}"
        );
        failed(output, 2);
    }
    assert_eq!(fixture.read("tmp/nvos-site/Changelog.md"), OLD.as_bytes());
}

struct LocalBoard {
    reuse_done: bool,
}

impl Board for LocalBoard {
    fn card_column(&self, card: u32) -> Result<CardRead, BoardError> {
        Ok(CardRead {
            card,
            column: if card == 483 || self.reuse_done {
                "done"
            } else {
                "in_progress"
            }
            .into(),
            read_utc: rounds_core::state::utc_now(),
        })
    }
}

const SNAPSHOT: &str = "run-20261204T000002Z-00000003";

fn record_run(state: &State, id: &str, card: u32) {
    let mut event = Event::path("run", id, &state.path(format!("runs/{id}")).unwrap());
    event.card = Some(card);
    state.ledger().unwrap().record(&mut event, Op::Created).unwrap();
}

fn gc_release_fixture(legacy: bool) -> (Fixture, State, String) {
    let fixture = Fixture::new();
    let repo = fixture.root.join("src");
    let tree = git(&repo, &["rev-parse", "HEAD^{tree}"]);
    let state = State::open(&fixture.root).unwrap();
    let mut manifest: Value = serde_json::from_slice(&fixture.read(&fixture.artifact("manifest.json"))).unwrap();
    manifest["toolchain"] = json!(hash(b"toolchain"));
    fixture.write_manifest(&manifest);
    if legacy {
        let path = state.path(format!("artifacts/{}", fixture.key)).unwrap();
        let mut event = Event::path("artifact", &fixture.key, &path);
        state.ledger().unwrap().record(&mut event, Op::Created).unwrap();
    } else {
        fixture.publish_artifact(&state, &tree);
    }

    // The original result and package are both off main.
    fs::write(repo.join("driver"), "new main").unwrap();
    git(&repo, &["add", "driver"]);
    git(&repo, &["commit", "-m", "Advance main"]);
    let mirror = state.path("mirror/vgpu-drivers.git").unwrap();
    fs::create_dir_all(mirror.parent().unwrap()).unwrap();
    git(&repo, &["clone", "--bare", "--local", ".", mirror.to_str().unwrap()]);
    git(
        &mirror,
        &["update-ref", "refs/heads/main", &git(&repo, &["rev-parse", "HEAD"])],
    );

    fixture.build_result(ORIGINAL, &tree, &fixture.commit, false);
    record_run(&state, ORIGINAL, 483);
    (fixture, state, tree)
}

fn add_reuse(fixture: &Fixture, state: &State, tree: &str) {
    fixture.build_result(REUSE, tree, &fixture.commit, true);
    record_run(state, REUSE, 484);
}

fn apply_release_gc(fixture: &Fixture, state: &State) {
    collect_live(
        state,
        &LocalBoard { reuse_done: false },
        &fixture.root.join("absent.toml"),
        true,
    )
    .unwrap();
}

#[test]
fn releases_after_gc_removes_original_run() {
    let (fixture, state, tree) = gc_release_fixture(false);
    add_reuse(&fixture, &state, &tree);
    apply_release_gc(&fixture, &state);
    assert!(!state.path(format!("runs/{ORIGINAL}")).unwrap().exists());
    assert!(state.path(format!("runs/{REUSE}/result.json")).unwrap().is_file());
    assert!(fixture.root.join(fixture.artifact("manifest.json")).is_file());

    let id = fixture.preview_id();
    document(fixture.publish(&id, &fixture.approval(&id, "owner")));
}

#[test]
fn legacy_release_gc_retains_original_for_reuse() {
    let (fixture, state, tree) = gc_release_fixture(true);
    add_reuse(&fixture, &state, &tree);
    apply_release_gc(&fixture, &state);
    assert!(state.path(format!("runs/{REUSE}/result.json")).unwrap().is_file());
    fixture.preview_id();
    assert!(state.path(format!("runs/{ORIGINAL}/result.json")).unwrap().is_file());
}

#[test]
fn legacy_release_gc_retains_original_for_snapshot() {
    let (fixture, state, tree) = gc_release_fixture(true);
    let mut result: Value = serde_json::from_slice(&fixture.read(&format!("tmp/runs/{ORIGINAL}/result.json"))).unwrap();
    result["kind"] = json!("run");
    result["job_id"] = json!(SNAPSHOT);
    result.as_object_mut().unwrap().remove("build");
    result["run"] = json!({
        "slot":"vgpu-round-c01", "base_id":"b0003", "snapshot":{"key":hash(b"snapshot"), "used":true},
        "cold":false, "tests":[], "collectors":[], "ring_log":null, "batch":null, "quarantine":null
    });
    result["binding"] = json!({
        "artifact_key":fixture.key, "tree":tree, "profile":"default", "binaries":[], "driver_store_path":null,
        "runner":{"tool_id":"fixture","sha256":hash(b"runner")}, "base_id":"b0003", "base_recorded":true,
        "windows_build":"fixture", "host":{"nvidia_driver_version":"fixture","vgpu_manager_version":"fixture",
        "mdev_type":"fixture"}, "reference_capture_keys":[], "tree_is_ancestor_of_candidate":null, "checked_utc":DATE
    });
    fixture.write(
        &format!("tmp/runs/{SNAPSHOT}/result.json"),
        serde_json::to_vec(&result).unwrap(),
    );
    record_run(&state, SNAPSHOT, 483);
    apply_release_gc(&fixture, &state);
    assert!(state.path(format!("runs/{SNAPSHOT}/result.json")).unwrap().is_file());
    fixture.preview_id();
    assert!(state.path(format!("runs/{ORIGINAL}/result.json")).unwrap().is_file());
}

#[test]
fn legacy_release_gc_collects_original_when_reuse_closes() {
    let (fixture, state, tree) = gc_release_fixture(true);
    add_reuse(&fixture, &state, &tree);
    apply_release_gc(&fixture, &state);
    let collect_closed = || {
        collect_live(
            &state,
            &LocalBoard { reuse_done: true },
            &fixture.root.join("absent.toml"),
            true,
        )
        .unwrap();
    };

    let lock = state
        .lock(&format!("artifact-{}", fixture.key), std::time::Duration::from_secs(1))
        .unwrap();
    collect_closed();
    assert!(fixture.root.join(fixture.artifact("manifest.json")).is_file());
    assert!(state.path(format!("runs/{ORIGINAL}/result.json")).unwrap().is_file());
    drop(lock);

    collect_closed();
    assert!(!state.path(format!("runs/{REUSE}")).unwrap().exists());
    assert!(!state.path(format!("runs/{ORIGINAL}")).unwrap().exists());
    assert!(!fixture.root.join(fixture.artifact("")).exists());
}

#[test]
fn releases_published_artifact_before_result_exists() {
    let fixture = Fixture::new();
    let tree = git(&fixture.root.join("src"), &["rev-parse", "HEAD^{tree}"]);
    let state = State::open(&fixture.root).unwrap();
    fs::remove_dir_all(state.path("runs").unwrap()).unwrap();
    failed(fixture.prepare(&[]), 2);

    fixture.publish_artifact(&state, &tree);
    let id = fixture.preview_id();
    document(fixture.publish(&id, &fixture.approval(&id, "owner")));
}

#[test]
fn legacy_release_gc_unledgered_package_does_not_pin_original() {
    let (fixture, state, _) = gc_release_fixture(true);
    let path = state.path(format!("artifacts/{}", fixture.key)).unwrap();
    // Model an orphaned directory: the ledger no longer owns this package.
    let mut event = Event::path("artifact", &fixture.key, &path);
    {
        let mut ledger = state.ledger().unwrap();
        ledger.record(&mut event, Op::Removing).unwrap();
        ledger.record(&mut event, Op::Removed).unwrap();
    }
    let ledger_before = fs::read(state.path("state/ledger.jsonl").unwrap()).unwrap();
    let result_path = state.path(format!("runs/{ORIGINAL}/result.json")).unwrap();
    let result_before = fs::read(&result_path).unwrap();
    let report = collect_live(
        &state,
        &LocalBoard { reuse_done: true },
        &fixture.root.join("absent.toml"),
        false,
    )
    .unwrap();
    assert_eq!(
        fs::read(state.path("state/ledger.jsonl").unwrap()).unwrap(),
        ledger_before
    );
    assert_eq!(fs::read(&result_path).unwrap(), result_before);
    assert!(!state.path("state/cards/483.json").unwrap().exists());
    assert!(path.exists());
    assert!(
        !report
            .removals
            .iter()
            .any(|entry| entry.target().contains(&fixture.key))
    );

    apply_release_gc(&fixture, &state);
    assert!(path.exists(), "GC must leave the unledgered directory alone");
    assert!(
        !result_path.exists(),
        "an orphaned package must not pin its original result"
    );
}

fn add_compare_base(fixture: &Fixture, state: &State, tree: &str) -> PathBuf {
    let repo = fixture.root.join("src");
    let base_commit = git(&repo, &["rev-parse", &format!("{}^", fixture.commit)]);
    let base_tree = git(&repo, &["rev-parse", &format!("{base_commit}^{{tree}}")]);
    let mut manifest: Value = serde_json::from_slice(&fixture.read(&fixture.artifact("manifest.json"))).unwrap();
    let base_key_text = manifest["key_text"].as_str().unwrap().replace(tree, &base_tree);
    let base_key = hash(base_key_text.as_bytes());
    manifest["key"] = json!(base_key);
    manifest["key_text"] = json!(base_key_text);
    manifest["tree"] = json!(base_tree);
    manifest["commit"] = json!(base_commit);
    fixture.write(&format!("tmp/artifacts/{base_key}/driver.sys"), "driver bytes");
    fixture.write(
        &format!("tmp/artifacts/{base_key}/manifest.json"),
        serde_json::to_vec(&manifest).unwrap(),
    );
    let base_path = state.path(format!("artifacts/{base_key}")).unwrap();
    let mut event = Event::path("artifact", &base_key, &base_path);
    state.ledger().unwrap().record(&mut event, Op::Created).unwrap();

    let result_file = format!("tmp/runs/{ORIGINAL}/result.json");
    let mut original: Value = serde_json::from_slice(&fixture.read(&result_file)).unwrap();
    original["inputs"]["base_tree"] = json!(base_tree);
    original["build"]["compare"] = json!([{
        "profile":"default", "base_key":base_key,
        "base_identity":{"seq":1,"driver_ver":"fixture","source_date_epoch":0},
        "candidate_tree":tree, "files":[], "differs":[], "reason":null, "reason_detail":null
    }]);
    fixture.write(&result_file, serde_json::to_vec(&original).unwrap());

    base_path
}

#[test]
fn legacy_release_gc_kept_original_retains_distinct_compare_base() {
    let (fixture, state, tree) = gc_release_fixture(true);
    let base_path = add_compare_base(&fixture, &state, &tree);
    add_reuse(&fixture, &state, &tree);
    apply_release_gc(&fixture, &state);
    assert!(state.path(format!("runs/{ORIGINAL}/result.json")).unwrap().is_file());
    fixture.preview_id();
    assert!(
        base_path.exists(),
        "a kept build result still references this compare base"
    );
}

#[test]
fn legacy_release_gc_busy_original_keeps_distinct_compare_base() {
    for busy_package in [true, false] {
        let (fixture, state, tree) = gc_release_fixture(true);
        let base = add_compare_base(&fixture, &state, &tree);
        let package = fixture.root.join(fixture.artifact(""));
        let run = state.path(format!("runs/{ORIGINAL}")).unwrap();
        let lock_name = if busy_package {
            format!("artifact-{}", fixture.key)
        } else {
            format!("post-{ORIGINAL}")
        };
        let _lock = state.lock(&lock_name, std::time::Duration::from_secs(1)).unwrap();

        for apply in [true, false] {
            let report = collect_live(
                &state,
                &LocalBoard { reuse_done: true },
                &fixture.root.join("absent.toml"),
                apply,
            )
            .unwrap();
            for path in [&package, &run, &base] {
                assert!(path.exists(), "a kept legacy result needs {path:?}");
                assert!(report.removals.iter().all(|entry| Path::new(entry.target()) != path));
            }
        }
    }
}

#[test]
fn legacy_release_gc_collects_package_result_and_compare_base_after_unlock() {
    let (fixture, state, tree) = gc_release_fixture(true);
    let base = add_compare_base(&fixture, &state, &tree);
    let package = fixture.root.join(fixture.artifact(""));
    let run = state.path(format!("runs/{ORIGINAL}")).unwrap();
    let lock = state
        .lock(&format!("artifact-{}", fixture.key), std::time::Duration::from_secs(1))
        .unwrap();
    apply_release_gc(&fixture, &state);
    drop(lock);

    for apply in [false, true] {
        let report = collect_live(
            &state,
            &LocalBoard { reuse_done: true },
            &fixture.root.join("absent.toml"),
            apply,
        )
        .unwrap();
        for path in [&package, &run, &base] {
            assert!(report.removals.iter().any(|entry| Path::new(entry.target()) == path));
            assert_eq!(path.exists(), !apply, "unexpected collection state for {path:?}");
        }
    }
}
