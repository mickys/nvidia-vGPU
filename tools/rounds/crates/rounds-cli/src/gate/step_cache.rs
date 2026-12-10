use super::*;
use rounds_core::work::git;

// ls-tree emits the object mode, kind, object id and pathname. Naming a
// directory includes its entire contents through its Git tree object id.
const COMMON: &[&str] = &[
    "tools",
    ".cargo",
    "rust-toolchain",
    "rust-toolchain.toml",
    "rustfmt.toml",
    ".rustfmt.toml",
    "clippy.toml",
    ".clippy.toml",
    ".gitattributes",
];
const LINT: &[&str] = &[
    "windrivers2/profiles.toml",
    "windrivers2/src/kmd/osvgpu-wddm.inf",
    "windrivers2/src/um/osvgpu-vulkan-x64.json",
    "windrivers2/tests/d3d11-bgra-vertex.test.toml",
    "windrivers2/tests/firefox-qualification.test.toml",
    "windrivers2/tests/browser/angle.html",
    "windrivers2/tests/display-changes.test.toml",
    "windrivers2/tests/desktop-updates.test.toml",
    "windrivers2/tests/reference-files.test.toml",
    "windrivers2/tools/patches/mesa-26.3-nak-only.patch",
    "windrivers2/.gitattributes",
    "windrivers2/src/.gitattributes",
    "windrivers2/src/kmd/.gitattributes",
    "windrivers2/src/um/.gitattributes",
    "windrivers2/tests/.gitattributes",
    "windrivers2/tests/browser/.gitattributes",
    "windrivers2/tools/.gitattributes",
    "windrivers2/tools/patches/.gitattributes",
];

fn entries(repo: &Path, tree: &str, paths: &[&str]) -> Option<Vec<u8>> {
    let mut args = vec!["ls-tree", "-z", tree, "--"];
    args.extend_from_slice(paths);
    git(repo, args).ok()
}

// gate's release integration test replaces the Vulkan compiler with printf.
// Make still requires the source paths to exist. Preserve every path/type/mode;
// only plain UMD implementation bodies are outside that test's input.
fn driver_inputs(records: &[u8]) -> Option<String> {
    let mut input = Vec::new();
    for record in records.split(|b| *b == 0).filter(|r| !r.is_empty()) {
        let tab = record.iter().position(|&b| b == b'\t')?;
        let path = &record[tab + 1..];
        if !path.starts_with(b"windrivers2/") {
            continue;
        }
        let implementation = path.starts_with(b"windrivers2/src/um/")
            && [b".inc".as_slice(), b".cpp", b".c"]
                .iter()
                .any(|ext| path.ends_with(ext))
            && !path.ends_with(b"/osvgpu_gl_icd.cpp")
            && !path.ends_with(b"/wddm_status.c");
        if implementation && record.starts_with(b"100644 blob ") {
            input.extend_from_slice(b"100644 body\t");
            input.extend_from_slice(path);
        } else {
            input.extend_from_slice(record);
        }
        input.push(0);
    }
    sha256(input.as_slice()).ok()
}

pub(super) fn key(work: &suite::Work, tool: &Tool, driver: &str) -> Option<String> {
    let name = work.suite.builtin_name()?;
    if !matches!(name, "tool-lint" | "tool-tests")
        || work.missing().is_some()
        || work.driver.is_none()
        || work.rust.is_none()
    {
        return None;
    }
    // A symlink can expose an unkeyed file through a tracked input path.
    let files = git(&work.mirror, ["ls-tree", "-r", "-z", &work.tree]).ok()?;
    if files
        .split(|&b| b == 0)
        .any(|line| line.starts_with(b"120000 ") || line.starts_with(b"160000 "))
    {
        return None;
    }
    let mut controls = COMMON.to_vec();
    if name == "tool-tests" {
        controls.extend([
            "windrivers2/GNUmakefile",
            "windrivers2/makefile",
            "windrivers2/Makefile",
            "windrivers2/mk",
        ]);
    }
    let candidate = entries(&work.mirror, &work.tree, &controls)?;
    if !candidate
        .split(|&b| b == 0)
        .any(|line| line.starts_with(b"040000 tree ") && line.ends_with(b"\ttools"))
    {
        return None;
    }
    // A changed Cargo test, build script or Make recipe may read a new path.
    // The dependency audit below applies to the installed implementation.
    let objects = if entries(&work.mirror, &tool.commit, &controls).as_ref() != Some(&candidate) {
        work.tree.clone()
    } else {
        let inputs = if name == "tool-tests" {
            driver_inputs(&files)?
        } else {
            sha256(entries(&work.mirror, &work.tree, LINT)?.as_slice()).ok()?
        };
        let controls = sha256(candidate.as_slice()).ok()?;
        format!("{controls}:{inputs}")
    };
    let payload = serde_json::to_vec(&("rounds.step-cache/1", &work.suite, objects, tool, driver, work.jobs)).ok()?;
    sha256(payload.as_slice()).ok()
}

/// The gate base has the same step key: every hashed input, tool and toolchain identity match.
pub(super) fn same_inputs(work: &suite::Work, base: &str, tool: &Tool, driver: &str) -> bool {
    let mut base_work = work.clone();
    base_work.tree = base.to_owned();
    key(work, tool, driver).is_some_and(|key| Some(key) == self::key(&base_work, tool, driver))
}

fn pointer(key: &str) -> String {
    format!("state/gate/steps/{key}.json")
}

pub(super) fn source(state: &State, key: &str, name: &str) -> Option<(String, Vec<u8>)> {
    let id: String = serde_json::from_slice(&fs::read(state.path(pointer(key)).ok()?).ok()?).ok()?;
    if rounds_core::job::job_id_kind(&id) != Some("gate") {
        return None;
    }
    let dir = state.path(format!("runs/{id}")).ok()?;
    let doc = Document::decode(&fs::read(state.path(dir.join("result.json")).ok()?).ok()?).ok()?;
    if doc.job_id != id
        || doc.kind != "gate"
        || doc.status != Status::Pass
        || doc.block["gate"]["cache"]["hit"] != false
    {
        return None;
    }
    let row = doc.block["gate"]["suites"]
        .as_array()?
        .iter()
        .find(|row| row["name"] == name)?;
    if row["status"] != "pass" || row["step_key"] != key || !row["cached_from"].is_null() {
        return None;
    }
    let path = format!("evidence/gate/{name}/log.txt");
    let evidence = doc.evidence.iter().find(|e| e.path == path)?;
    let bytes = fs::read(state.path(dir.join(&path)).ok()?).ok()?;
    if row["log"]["path"] != path
        || row["log"]["sha256"] != evidence.sha256
        || bytes.len() as u64 != evidence.bytes
        || sha256(bytes.as_slice()).ok()? != evidence.sha256
    {
        return None;
    }
    Some((id, bytes))
}

pub(super) fn publish(state: &State, doc: &Document) {
    if doc.status != Status::Pass {
        return;
    }
    for row in doc.block["gate"]["suites"].as_array().into_iter().flatten() {
        if row["status"] == "pass"
            && row["cached_from"].is_null()
            && let Some(key) = row["step_key"].as_str()
            && let Err(error) = state.json(pointer(key), &doc.job_id)
        {
            eprintln!("could not index {} step pass: {error}", row["name"]);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::process::Command;

    struct Fixture(PathBuf);
    impl Fixture {
        fn new(name: &str) -> Self {
            let root = std::env::temp_dir().join(format!("rounds-step-cache-{name}-{}", std::process::id()));
            fs::create_dir(&root).unwrap();
            fs::create_dir_all(root.join("src/tools")).unwrap();
            fs::create_dir(root.join("tmp")).unwrap();
            assert!(
                Command::new("/usr/bin/git")
                    .current_dir(root.join("src"))
                    .args(["init", "-q"])
                    .status()
                    .unwrap()
                    .success()
            );
            Self(root)
        }
        fn tree(&self, path: &str, data: &str) -> String {
            let repo = self.0.join("src");
            let file = repo.join(path);
            fs::create_dir_all(file.parent().unwrap()).unwrap();
            fs::write(file, data).unwrap();
            git(&repo, ["add", "."]).unwrap();
            String::from_utf8(git(&repo, ["write-tree"]).unwrap())
                .unwrap()
                .trim()
                .to_owned()
        }
    }
    impl Drop for Fixture {
        fn drop(&mut self) {
            fs::remove_dir_all(&self.0).unwrap();
        }
    }

    #[test]
    fn git_inputs_and_execution_identity_determine_hits() {
        let f = Fixture::new("inputs");
        let mut work = suite::Work {
            suite: suite::Suite::builtin("tool-tests"),
            suite_dir: f.0.clone(),
            job_scratch: f.0.clone(),
            tree: f.tree("tools/Cargo.toml", "workspace"),
            mirror: f.0.join("src"),
            driver: Some(f.0.clone()),
            rust: Some(f.0.clone()),
            workspace: f.0.clone(),
            jobs: 2,
            covered_goals: Default::default(),
            trial: None,
        };
        let mut tool = super::super::tests::sample_document().tool;
        tool.commit = work.tree.clone();
        work.tree = f.tree("windrivers2/src/um/example.inc", "initial UMD");
        let first = key(&work, &tool, "driver").unwrap();
        work.tree = f.tree("windrivers2/src/um/example.inc", "ordinary UMD update");
        assert_eq!(key(&work, &tool, "driver").unwrap(), first);

        work.tree = f.tree("README.md", "notes");
        assert_eq!(key(&work, &tool, "driver").unwrap(), first);
        work.tree = f.tree("windrivers2/src/kmd/wddm.c", "new driver");
        assert_ne!(key(&work, &tool, "driver").unwrap(), first);
        work.suite = suite::Suite::builtin("tool-lint");
        let lint = key(&work, &tool, "driver").unwrap();
        work.tree = f.tree("windrivers2/src/kmd/wddm.c", "another driver");
        assert_eq!(key(&work, &tool, "driver").unwrap(), lint);
        work.tree = f.tree("windrivers2/src/kmd/osvgpu-wddm.inf", "fixture");
        assert_ne!(key(&work, &tool, "driver").unwrap(), lint);
        let before = key(&work, &tool, "driver").unwrap();
        assert_ne!(key(&work, &tool, "different").unwrap(), before);
        work.tree = f.tree("tools/Cargo.toml", "different");
        assert_ne!(key(&work, &tool, "driver").unwrap(), before);
        let custom = key(&work, &tool, "driver").unwrap();
        work.tree = f.tree("README.md", "possible new build script input");
        assert_ne!(key(&work, &tool, "driver").unwrap(), custom);
        std::os::unix::fs::symlink("../../README.md", f.0.join("src/tools/fixture")).unwrap();
        work.tree = f.tree("README.md", "link target");
        assert!(key(&work, &tool, "driver").is_none());
    }

    #[test]
    fn only_tool_inputs_unchanged_from_the_base_count_as_unchanged() {
        let f = Fixture::new("base");
        let mut work = suite::Work {
            suite: suite::Suite::builtin("tool-tests"),
            suite_dir: f.0.clone(),
            job_scratch: f.0.clone(),
            tree: f.tree("tools/Cargo.toml", "workspace"),
            mirror: f.0.join("src"),
            driver: Some(f.0.clone()),
            rust: Some(f.0.clone()),
            workspace: f.0.clone(),
            jobs: 2,
            covered_goals: Default::default(),
            trial: None,
        };
        let mut tool = super::super::tests::sample_document().tool;
        tool.commit = work.tree.clone();
        f.tree("windrivers2/src/um/example.inc", "UMD body");
        let base = f.tree("windrivers2/nvos/catalog-carried-keys.txt", "DXGI\tsorted\n");
        work.tree = f.tree("windrivers2/src/um/example.inc", "changed UMD body");
        assert!(same_inputs(&work, &base, &tool, "driver"));
        work.tree = f.tree("windrivers2/nvos/catalog-carried-keys.txt", "b\na\n");
        assert!(!same_inputs(&work, &base, &tool, "driver"));
        work.tree = f.tree("windrivers2/nvos/catalog-carried-keys.txt", "DXGI\tsorted\n");
        assert!(same_inputs(&work, &base, &tool, "driver"));
        work.tree = f.tree("windrivers2/tests/x.test.toml", "manifest");
        assert!(!same_inputs(&work, &base, &tool, "driver"));
        work.suite = suite::Suite::builtin("tool-lint");
        assert!(same_inputs(&work, &base, &tool, "driver"));
        work.tree = f.tree("windrivers2/src/kmd/osvgpu-wddm.inf", "inf");
        assert!(!same_inputs(&work, &base, &tool, "driver"));
    }

    #[test]
    fn only_a_finished_pass_with_intact_direct_evidence_is_reused() {
        let f = Fixture::new("lookup");
        let state = State::open(&f.0).unwrap();
        let mut doc = super::super::tests::sample_document();
        let id = doc.job_id.clone();
        let dir = format!("runs/{id}");
        let path = "evidence/gate/tool-tests/log.txt";
        let data = b"direct run";
        let hash = sha256(data.as_slice()).unwrap();
        doc.evidence[0].path = path.into();
        doc.evidence[0].bytes = data.len() as u64;
        doc.evidence[0].sha256 = hash.clone();
        let row = &mut doc.block.get_mut("gate").unwrap()["suites"][0];
        row["name"] = json!("tool-tests");
        row["step_key"] = json!("key");
        row["log"] = json!({"path":path,"sha256":hash});
        state.write(format!("{dir}/{path}"), data).unwrap();
        let result = format!("{dir}/result.json");
        state.write(&result, &doc.encode().unwrap()).unwrap();
        publish(&state, &doc);
        assert_eq!(source(&state, "key", "tool-tests"), Some((id, data.to_vec())));
        assert_eq!(source(&state, "other", "tool-tests"), None);
        state.write(format!("{dir}/{path}"), b"modified").unwrap();
        assert_eq!(source(&state, "key", "tool-tests"), None);
        state.write(format!("{dir}/{path}"), data).unwrap();
        doc.status = Status::Fail;
        doc.exit_code = 1;
        state.write(&result, &doc.encode().unwrap()).unwrap();
        assert_eq!(source(&state, "key", "tool-tests"), None);
    }

    #[test]
    fn force_flags_disable_both_shortcuts() {
        for flag in ["--no-cache", "--no-step-cache"] {
            let request = Request::parse(&["HEAD".into(), flag.into()]).unwrap();
            assert!(!request.reuse_steps());
        }
        assert!(Request::parse(&["HEAD".into()]).unwrap().reuse_steps());
    }
}
