#[cfg(target_os = "linux")]
mod fixture_executable;

#[cfg(target_os = "linux")]
mod linux {
    use serde_json::{Value, json};
    use std::{
        env, fs,
        io::{BufRead, Write},
        path::{Path, PathBuf},
        process::{Command, Stdio},
    };

    const OPERANDS: [&str; 5] = ["slot", "quarantine-release", "c04", "--reason", "evidence checked"];
    const SLOT_STATE: &str = "tmp/state/slots/c04.json";
    const AUDIT: &str = "tmp/state/audit.jsonl";
    const KEYGEN: &str = "/usr/bin/ssh-keygen";

    pub fn run() {
        if env::args_os()
            .next()
            .as_deref()
            .and_then(|arg| Path::new(arg).file_name())
            == Some("ssh".as_ref())
        {
            fake_ssh();
            return;
        }
        let root = env::temp_dir().join(format!("release-cli-{}", std::process::id()));
        fs::create_dir(&root).unwrap();
        let _scratch = Scratch(&root);
        let installed = root.join("installed");
        let rehearsal = installed.join("tmp/rehearsal/fixture");
        for site in [&installed, &rehearsal] {
            fs::create_dir_all(site.join("src/.git")).unwrap();
            fs::create_dir_all(site.join("tmp/state/slots")).unwrap();
            fs::write(
                site.join(SLOT_STATE),
                json!({
                    "schema":"rounds.slot/1", "slot":"c04", "state":"quarantined",
                    "updated_utc":"2026-12-05T00:00:00Z",
                    "quarantine":{"reason":"xid","at_utc":"2026-12-05T00:00:00Z"}
                })
                .to_string(),
            )
            .unwrap();
        }

        let tool = installed.join("tmp/tool/fixture");
        fs::create_dir_all(&tool).unwrap();
        let binary = tool.join("rounds");
        super::fixture_executable::copy(&binary);
        let bin = root.join("bin");
        fs::create_dir(&bin).unwrap();
        fs::copy(env::current_exe().unwrap(), bin.join("ssh")).unwrap();
        std::os::unix::fs::symlink(KEYGEN, bin.join("ssh-keygen")).unwrap();

        let home = root.join("home");
        fs::create_dir_all(home.join(".ssh")).unwrap();
        let key = home.join(".ssh/rounds-edi");
        assert!(
            Command::new(KEYGEN)
                .args(["-q", "-t", "ed25519", "-N", "", "-f"])
                .arg(&key)
                .status()
                .unwrap()
                .success()
        );
        let public = fs::read_to_string(key.with_extension("pub")).unwrap();
        fs::write(root.join("signers"), format!("rounds-scheduler {public}")).unwrap();

        let cli = |site: &Path| {
            Command::new(&binary)
                .env_clear()
                .env("TMPDIR", env::temp_dir())
                .env("PATH", &bin)
                .env("HOME", &home)
                .env("ROUNDS_ROLE", "coordinator")
                .env("ROUNDS_AGENT", "release-fixture")
                .env("RELEASE_FIXTURE", &root)
                .env("RELEASE_SITE", site)
                .args(["--json", "--root"])
                .arg(site)
                .args(OPERANDS)
                .output()
                .unwrap()
        };

        // Refuse the rehearsal before recording even an authorization attempt.
        let refusal = cli(&rehearsal);
        assert_eq!(refusal.status.code(), Some(2), "{refusal:?}");
        let report: Value = serde_json::from_slice(&refusal.stdout).unwrap();
        assert_eq!(report["reason"], "guest commands are refused in a rehearsal root");
        assert!(!rehearsal.join(AUDIT).exists());
        assert!(!root.join("scope").exists());
        assert!(!root.join("permit").exists());
        assert_eq!(read(&rehearsal.join(SLOT_STATE))["state"], "quarantined");

        let release = cli(&installed);
        assert!(release.status.success(), "{release:?}");
        let audit = read(&installed.join(AUDIT));
        assert_eq!(audit["argv"], json!(OPERANDS));
        assert_eq!(audit["agent"], "release-fixture");
        let permit = read(&root.join("permit"));
        let slot = read(&installed.join(SLOT_STATE));
        assert_eq!(slot["state"], "needs-reset");
        assert_eq!(slot["edi_fingerprint"], "after-release");
        assert_eq!(permit["released_utc"], slot["quarantine"]["released_utc"]);
    }

    fn fake_ssh() {
        let root = PathBuf::from(env::var_os("RELEASE_FIXTURE").unwrap());
        let site = PathBuf::from(env::var_os("RELEASE_SITE").unwrap());
        let args: Vec<_> = env::args().skip(1).collect();
        assert_eq!(
            &args[4..],
            [
                "edi",
                "/usr/local/libexec/rounds/current/rounds",
                "host",
                "--json",
                "--stdin-argv"
            ]
        );
        fs::write(root.join("scope"), b"contacted").unwrap();
        assert_eq!(read(&site.join(AUDIT))["argv"], json!(OPERANDS));
        assert_eq!(read(&site.join(SLOT_STATE))["state"], "quarantined");

        let mut line = String::new();
        std::io::stdin().lock().read_line(&mut line).unwrap();
        let invocation: Value = serde_json::from_str(&line).unwrap();
        let request: Vec<String> = serde_json::from_value(invocation["args"].clone()).unwrap();
        let scope = || json!({"child":"child/rounds/c04", "seq":42, "hold_seq":21});
        let data = match request.iter().map(String::as_str).collect::<Vec<_>>().as_slice() {
            ["child", "permit-scope", "c04"] => {
                assert!(invocation["fingerprint"].is_null());
                let mut data = scope();
                data["edi_fingerprint"] = json!("scope-baseline");
                data
            }
            ["child", "release", "c04", "--permit", body, signature] => {
                assert_eq!(invocation["fingerprint"], "scope-baseline");
                let permit: Value = serde_json::from_str(body).unwrap();
                assert_eq!(permit["scope"], scope());
                assert_eq!(permit["slot"], "c04");
                assert_eq!(permit["action"], "release");
                assert!(
                    permit["released_utc"]
                        .as_str()
                        .is_some_and(|time| rounds_core::state::parse_utc_seconds(time).is_some())
                );
                let path = root.join("signature");
                fs::write(&path, signature).unwrap();
                let mut verify = Command::new(KEYGEN)
                    .args([
                        "-Y",
                        "verify",
                        "-I",
                        "rounds-scheduler",
                        "-n",
                        "rounds-child-release",
                        "-f",
                    ])
                    .arg(root.join("signers"))
                    .arg("-s")
                    .arg(path)
                    .stdin(Stdio::piped())
                    .stdout(Stdio::null())
                    .spawn()
                    .unwrap();
                verify.stdin.take().unwrap().write_all(body.as_bytes()).unwrap();
                assert!(verify.wait().unwrap().success());
                fs::write(root.join("permit"), body).unwrap();
                json!({"child":"child/rounds/c04", "edi_fingerprint":"after-release"})
            }
            _ => panic!("unexpected fake SSH request {request:?}"),
        };
        println!("{}", json!({"schema":"rounds.host/1","exit":0,"ok":true,"data":data}));
    }

    fn read(path: &Path) -> Value {
        serde_json::from_slice(&fs::read(path).unwrap()).unwrap()
    }

    struct Scratch<'a>(&'a Path);
    impl Drop for Scratch<'_> {
        fn drop(&mut self) {
            fs::remove_dir_all(self.0).unwrap();
        }
    }
}

fn main() {
    #[cfg(target_os = "linux")]
    linux::run();
}
