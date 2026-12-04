#[cfg(unix)]
fn main() {
    use serde_json::json;
    use std::{env, fs, io, path::PathBuf, process::Command};

    // The installed CLI invokes this same executable as its fake board client.
    if matches!(env::args().nth(1).as_deref(), Some("kb_comment" | "kb_attach")) {
        io::copy(&mut io::stdin().lock(), &mut io::sink()).unwrap();
        let home = PathBuf::from(env::var_os("HOME").unwrap());
        let vars = env::vars().collect::<std::collections::BTreeMap<_, _>>();
        fs::write(home.join("env.json"), serde_json::to_vec(&vars).unwrap()).unwrap();
        println!("{{}}");
        return;
    }

    struct Scratch(PathBuf);
    impl Drop for Scratch {
        fn drop(&mut self) {
            fs::remove_dir_all(&self.0).unwrap();
        }
    }

    let root = env::temp_dir().join(format!("rounds-result-post-env-{}", std::process::id()));
    fs::create_dir(&root).unwrap();
    let scratch = Scratch(root);
    let root = &scratch.0;
    let home = root.join("home");
    fs::create_dir(&home).unwrap();
    fs::create_dir_all(root.join("src/.git")).unwrap();
    let id = "gate-20261203T233000Z-00000001";
    let run = root.join("tmp/runs").join(id);
    fs::create_dir_all(&run).unwrap();
    fs::write(
        run.join("result.json"),
        include_bytes!("../../../tests/fixtures/results/gate.json"),
    )
    .unwrap();

    let tool = root.join("tmp/tool/fixture");
    fs::create_dir_all(tool.join("config")).unwrap();
    let binary = tool.join("rounds");
    fs::copy(env!("CARGO_BIN_EXE_rounds"), &binary).unwrap();
    fs::write(
        tool.join("config/rounds.toml"),
        format!(
            "[board]\nt3kb = {:?}\nboard = 'thread'\nthread_id = 'fake-thread'\ncwd = '/'\nagent = 'fake'\n",
            env::current_exe().unwrap().to_str().unwrap()
        ),
    )
    .unwrap();

    let output = Command::new(binary)
        .env_clear()
        .arg("--root")
        .arg(root)
        .args(["--json", "result", "post", id])
        .env("HOME", &home)
        .env("ROUNDS_ROLE", "coordinator")
        .env("ROUNDS_AGENT", "PT-34 test")
        .env("T3_KB_URL", "unused-test-sentinel")
        .env("CLAUDE_CODE_SESSION_ID", "fake-session")
        .env("CODEX_THREAD_ID", "fake-codex-thread")
        .output()
        .unwrap();
    assert!(output.status.success(), "{output:?}");
    let vars: serde_json::Value = serde_json::from_slice(&fs::read(home.join("env.json")).unwrap()).unwrap();
    assert_eq!(
        vars,
        json!({"HOME": home, "PATH": "/usr/local/bin:/usr/bin:/bin", "T3_KB_THREAD": "fake-thread"})
    );
}

#[cfg(not(unix))]
fn main() {}
