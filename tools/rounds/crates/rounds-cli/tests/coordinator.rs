#![cfg(target_os = "linux")]

mod fixture_executable;

mod serve_fixture;
use serve_fixture::ServeFixture as _;

use rounds_core::state::State;
use rounds_core::work::git;
use serde_json::{Value, json};
use std::fs;
use std::os::unix::fs::PermissionsExt;
use std::os::unix::process::ExitStatusExt;
use std::path::PathBuf;
use std::process::{Command, Output};
use std::sync::atomic::{AtomicUsize, Ordering};

const SSH: &str = r#"#!/bin/sh
if [ "$6" = edi ] && [ "$FAKE_MODE" = veto ]; then
    shift 7
    [ "$*" = "host --json --stdin-argv" ] || exit 99
    IFS= read -r request
    [ "$request" = '["runner","c04"]' ] || exit 99
    printf '%s\n' "$request" > "$FAKE_HOST/capture"
    exit 99
fi
[ "$5" = "offline.invalid" ] || exit 99
shift 5
[ "$1" = "/usr/local/libexec/rounds/current/rounds" ] || exit 99
shift
[ "$*" = "host --json --stdin-argv" ] || exit 99
IFS= read -r request
case "$request" in
    '["journal","follow",'*)
        printf '%s\n' '{"boot":"fixture","slots":{},"tail":null}'
        read -r unused
        exit 0
        ;;
esac
printf '%s\n' "$request" >> "$FAKE_HOST/calls"
case "$request" in
    '["custody","take","--reason","cutover with spaces","--agent","fixture"]')
        if [ "$FAKE_MODE" = refused ]; then
            printf '%s\n' '{"schema":"rounds.host/1","exit":2,"ok":false,"refused_reason":"custody check failed","data":{"findings":["open round","active trigger"]}}'
            exit 2
        fi
        if [ "$FAKE_MODE" = missing-seq ]; then
            data='{"already":false}'
        elif [ "$FAKE_MODE" = other-seq ]; then
            data='{"seq":42,"already":true}'
        elif [ -f "$FAKE_HOST/event" ]; then
            data='{"seq":41,"already":true}'
        else
            printf '%s\n' 41 > "$FAKE_HOST/event"
            if [ "$FAKE_MODE" = kill ]; then
                kill -KILL "$PPID"
                exit 99
            fi
            data='{"seq":41,"already":false}'
        fi
        ;;
    '["child","status","c04"]')
        data='{"slot":"c04","domain_state":"shut off","child":null}'
        ;;
    '["status"]')
        data='{"slots":[{"slot":"c00","domain_state":"shut off","child":null},{"slot":"c01","domain_state":"shut off","child":null},{"slot":"c02","domain_state":"shut off","child":null},{"slot":"c03","domain_state":"shut off","child":null},{"slot":"c04","domain_state":"shut off","child":null}]}'
        ;;
    '{"args":["child","permit-scope","c04"],"fingerprint":null}')
        data='{"child":"child/rounds/c04","seq":42,"hold_seq":null,"edi_fingerprint":"scope-baseline"}'
        ;;
    '{"args":["child","reset","c04","--permit",'*'-----BEGIN SSH SIGNATURE-----'*'],"fingerprint":"scope-baseline"}')
        data='{"child":"child/rounds/c04","edi_fingerprint":"after-reset"}'
        ;;
    '{"args":["child","stop","c04","--since-us","'[0-9]*'","--require-clean"],"fingerprint":"after-reset"}')
        data='{"message":"clean shutdown","edi_fingerprint":"after-clean"}'
        ;;
    '{"args":["child","stop","c04","--since-us","'[0-9]*'","--hard"],"fingerprint":"after-clean"}')
        if [ "$FAKE_MODE" = veto ]; then
            printf '%s\n' '{"schema":"rounds.host/1","exit":2,"ok":false,"refused_reason":"stop veto","data":{"edi_fingerprint":"after-clean","stop_fault":{"fault":{"xid":43,"pid":123,"mdev":null,"slot":"c04"},"timestamp_us":1,"journal":"fixture Xid"}}}'
            exit 2
        fi
        if [ "$FAKE_MODE" = foreign ]; then
            printf '%s\n' '{"schema":"rounds.host/1","exit":2,"ok":false,"refused_reason":"foreign-change","data":{"foreign_change":{"expected":"after-clean","observed":"foreign"}}}'
            exit 2
        fi
        data='{"message":"powered off","edi_fingerprint":"after-hard"}'
        ;;
    *) exit 99 ;;
esac
printf '{"schema":"rounds.host/1","exit":0,"ok":true,"data":%s}\n' "$data"
"#;

struct Fixture {
    root: PathBuf,
    binary: PathBuf,
}

impl Fixture {
    fn new() -> Self {
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let root = std::env::temp_dir().join(format!(
            "rounds-coordinator-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        let installed = root.join("tmp/tool/fixture");
        let binary = installed.join("rounds");
        fs::create_dir_all(installed.join("config")).unwrap();
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fixture_executable::copy(&binary);
        fs::write(
            installed.join("config/rounds.toml"),
            format!(
                "[edi]\nssh_host='offline.invalid'\ntool_dir='/usr/local/libexec/rounds'\n[toolchain]\ndriver='{}'\n[budget]\nbuild_jobs=2\n",
                "a".repeat(64)
            ),
        )
        .unwrap();
        fs::write(root.join("ssh"), SSH).unwrap();
        fs::set_permissions(root.join("ssh"), fs::Permissions::from_mode(0o700)).unwrap();
        Self { root, binary }
    }

    fn set_up_jobs(&self) {
        let state = State::open(&self.root).unwrap();
        fs::write(self.root.join("tmp/test-admission-cpu"), "5\n").unwrap();
        let ssh_dir = self.root.join(".ssh");
        fs::create_dir(&ssh_dir).unwrap();
        let generated = Command::new("/usr/bin/ssh-keygen")
            .args(["-q", "-t", "ed25519", "-N", "", "-f"])
            .arg(ssh_dir.join("rounds-edi"))
            .serve_output()
            .unwrap();
        assert!(generated.status.success(), "{generated:?}");
        let mirror = state.path("mirror/vgpu-drivers.git").unwrap();
        fs::create_dir_all(&mirror).unwrap();
        git(&mirror, ["init", "-q"]).unwrap();
        git(
            &mirror,
            [
                "-c",
                "user.name=Fixture",
                "-c",
                "user.email=fixture@example.invalid",
                "commit",
                "--allow-empty",
                "-qm",
                "fixture",
            ],
        )
        .unwrap();
        let commit = String::from_utf8(git(&mirror, ["rev-parse", "HEAD"]).unwrap()).unwrap();
        fs::write(
            self.binary.with_file_name("MANIFEST.json"),
            json!({"schema":"rounds.tool/1", "tool_id":"fixture", "commit":commit.trim()}).to_string(),
        )
        .unwrap();

        let rust = state.path("toolchain").unwrap().join("rust-1.100.0");
        fs::create_dir_all(&rust).unwrap();
        fs::write(rust.join("compiler"), "fixture").unwrap();
        fs::write(
            rust.join("MANIFEST"),
            format!(
                "{}  444  compiler\n",
                rounds_core::sha256_file(rust.join("compiler")).unwrap()
            ),
        )
        .unwrap();
        fs::write(
            rust.join("MANIFEST.sha256"),
            rounds_core::sha256_file(rust.join("MANIFEST")).unwrap(),
        )
        .unwrap();
        for path in ["compiler", "MANIFEST", "MANIFEST.sha256"] {
            fs::set_permissions(rust.join(path), fs::Permissions::from_mode(0o444)).unwrap();
        }
    }

    fn output(&self, role: &str, mode: &str, json: bool, args: &[&str]) -> Output {
        Command::new(&self.binary)
            .arg("--root")
            .arg(&self.root)
            .args(json.then_some("--json"))
            .args(args)
            .env("PATH", format!("{}:/usr/bin:/bin", self.root.display()))
            .env("ROUNDS_ROLE", role)
            .env("ROUNDS_AGENT", "fixture")
            .env_remove("ROUNDS_CARD")
            .env("HOME", &self.root)
            .env("FAKE_HOST", &self.root)
            .env("FAKE_MODE", mode)
            .serve_output()
            .unwrap()
    }

    fn run(&self, role: &str, mode: &str, args: &[&str], code: i32) -> Value {
        let output = self.output(role, mode, true, args);
        assert_eq!(
            output.status.code(),
            Some(code),
            "{args:?}: {} {}",
            String::from_utf8_lossy(&output.stdout),
            String::from_utf8_lossy(&output.stderr)
        );
        serde_json::from_slice(&output.stdout).unwrap()
    }

    fn custody(&self) -> PathBuf {
        self.root.join("tmp/state/custody.json")
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.root).unwrap();
    }
}

const TAKE: &[&str] = &["custody", "take", "--reason", "cutover with spaces"];

#[test]
fn custody_take_and_show() {
    let fixture = Fixture::new();
    assert_eq!(
        fixture.run("worker", "", &["custody", "show"], 0),
        json!({"schema":"rounds.custody-show/1","taken":false,"custody":null,"exit_code":0})
    );
    let custody = fixture.run("coordinator", "", TAKE, 0);
    assert_eq!(custody["schema"], "rounds.custody/1");
    assert_eq!(custody["edi_seq"], 41);
    assert_eq!(custody["agent"], "fixture");
    assert_eq!(custody["reason"], "cutover with spaces");
    assert_eq!(custody["slots"], json!(["c01", "c02", "c03", "c04"]));
    assert_eq!(custody["builder"], "c00");
    assert!(custody["taken_utc"].as_str().unwrap().ends_with('Z'));
    assert_eq!(
        fixture.run("publisher", "", &["custody", "show"], 0),
        json!({"schema":"rounds.custody-show/1","taken":true,"custody":custody,"exit_code":0})
    );
    assert_eq!(fixture.run("coordinator", "", TAKE, 0), custody);
}

#[test]
fn custody_refusal_reports_all_findings_and_never_writes_custody() {
    let fixture = Fixture::new();
    let error = fixture.run("coordinator", "refused", TAKE, 2);
    assert_eq!(error["detail"]["findings"], json!(["open round", "active trigger"]));
    let human = fixture.output("coordinator", "refused", false, TAKE);
    assert_eq!(human.status.code(), Some(2));
    assert_eq!(
        human.stderr,
        b"refused: custody check failed\nopen round\nactive trigger\n"
    );
    assert!(!fixture.custody().exists());
    assert!(!fixture.root.join("event").exists());
}

#[test]
fn custody_rerun_completes_the_write_after_the_host_event_and_local_kill() {
    let fixture = Fixture::new();
    let interrupted = fixture.output("coordinator", "kill", true, TAKE);
    assert_eq!(interrupted.status.signal(), Some(9));
    let event = fixture.root.join("event");
    assert_eq!(fs::read_to_string(&event).unwrap(), "41\n");
    fs::set_permissions(&event, fs::Permissions::from_mode(0o444)).unwrap();
    assert!(!fixture.custody().exists());
    assert_eq!(fixture.run("coordinator", "", TAKE, 0)["edi_seq"], 41);
    assert!(fixture.custody().exists());
    assert_eq!(fs::read_to_string(event).unwrap(), "41\n");
}

#[test]
fn custody_record_requires_the_host_sequence_and_keeps_the_first_record() {
    let fixture = Fixture::new();
    let error = fixture.run("coordinator", "missing-seq", TAKE, 4);
    assert_eq!(error["reason"], "missing host custody event sequence");
    assert!(!fixture.custody().exists());
    fixture.run("coordinator", "", TAKE, 0);
    let original = fs::read(fixture.custody()).unwrap();
    let error = fixture.run("coordinator", "other-seq", TAKE, 70);
    assert_eq!(error["reason"], "local custody record differs from the host event");
    assert_eq!(fs::read(fixture.custody()).unwrap(), original);
}

#[test]
fn invalid_coordinator_arguments_are_usage_errors() {
    let fixture = Fixture::new();
    for args in [
        &["custody", "take", "--reason", "  "][..],
        &["child", "stop", "c04", "--hard", "--require-clean"],
        &["child", "reset", "c04", "--hard"],
        &["slot", "status", "c05"],
    ] {
        fixture.run("coordinator", "", args, 64);
    }
    assert!(!fixture.root.join("calls").exists());
}

#[test]
fn status_checks_work_without_local_custody_or_slot_leases() {
    let fixture = Fixture::new();
    let child = fixture.run("coordinator", "", &["child", "status", "c04"], 0);
    assert_eq!(child, json!({"slot":"c04","domain_state":"shut off","child":null}));
    assert_eq!(fixture.run("worker", "", &["slot", "status", "c04"], 0), child);
    let status = fixture.run("reviewer", "", &["slot", "status"], 0);
    assert_eq!(
        status["slots"]
            .as_array()
            .unwrap()
            .iter()
            .map(|entry| entry["slot"].as_str().unwrap())
            .collect::<Vec<_>>(),
        ["c01", "c02", "c03", "c04"]
    );
    assert!(!fixture.custody().exists());
    assert!(!fixture.root.join("tmp/jobs").exists());
}

#[test]
fn human_status_and_custody_show_use_short_summaries() {
    let fixture = Fixture::new();
    let human = |args: &[&str]| {
        let output = fixture.output("coordinator", "", false, args);
        assert!(output.status.success(), "{output:?}");
        String::from_utf8(output.stdout).unwrap()
    };
    assert_eq!(human(&["custody", "show"]), "Custody not taken\n");
    fixture.run("coordinator", "", TAKE, 0);
    assert_eq!(human(&["custody", "show"]), "Custody taken by fixture (Edi seq 41)\n");
    assert_eq!(human(&["child", "status", "c04"]), "c04: shut off (no child)\n");
    assert_eq!(human(&["slot", "status", "c04"]), "c04: shut off (no child)\n");
    assert_eq!(
        human(&["slot", "status"]),
        "c01: shut off (no child)\nc02: shut off (no child)\nc03: shut off (no child)\nc04: shut off (no child)\n"
    );
}

#[test]
fn mutations_refuse_before_host_io_without_role_or_custody() {
    let fixture = Fixture::new();
    for args in [
        TAKE,
        &["child", "status", "c04"][..],
        &["child", "reset", "c04"],
        &["child", "stop", "c04"],
    ] {
        let error = fixture.run("worker", "", args, 2);
        assert_eq!(error["reason"], "command requires a coordinator");
    }
    for action in ["reset", "stop"] {
        let error = fixture.run("coordinator", "", &["child", action, "c04"], 2);
        assert_eq!(error["reason"], "custody not taken (10.2)");
    }
    assert!(!fixture.root.join("calls").exists());
    assert!(!fixture.root.join("tmp/jobs").exists());
}

#[test]
fn reset_and_stop_run_leased_jobs_and_forward_both_stop_modes() {
    exercise_lifecycle(false);
}

#[test]
fn guarded_stop_quarantines_a_foreign_change() {
    exercise_lifecycle(true);
}

#[test]
fn explicit_stop_veto_records_the_fault_and_attempts_capture() {
    let fixture = Fixture::new();
    fixture.set_up_jobs();
    fixture.run("coordinator", "", TAKE, 0);
    fixture.run("coordinator", "", &["child", "reset", "c04"], 0);
    fixture.run("coordinator", "", &["child", "stop", "c04", "--require-clean"], 0);
    let result = fixture.run("coordinator", "veto", &["child", "stop", "c04", "--hard"], 5);
    assert_eq!(result["child"]["host_exit"], 2);
    assert_eq!(result["status"], "quarantined");
    assert_eq!(
        fs::read_to_string(fixture.root.join("capture")).unwrap(),
        "[\"runner\",\"c04\"]\n"
    );
    let slot: Value =
        serde_json::from_slice(&fs::read(fixture.root.join("tmp/state/slots/c04.json")).unwrap()).unwrap();
    assert_eq!(slot["quarantine"]["reason"], "xid");
    assert_eq!(slot["quarantine"]["xid"], 43);
}

fn exercise_lifecycle(foreign: bool) {
    let fixture = Fixture::new();
    fixture.set_up_jobs();
    fixture.run("coordinator", "", TAKE, 0);
    for (action, option, mode, code) in [
        ("reset", None, "", 0),
        ("stop", Some("--require-clean"), "", 0),
        (
            "stop",
            Some("--hard"),
            if foreign { "foreign" } else { "" },
            if foreign { 5 } else { 0 },
        ),
    ] {
        let mut args = vec!["child", action, "c04"];
        args.extend(option);
        let result = fixture.run("coordinator", mode, &args, code);
        assert_eq!(result["kind"], "child");
        assert_eq!(result["child"]["slot"], "c04");
        assert_eq!(result["child"]["action"], action);
        assert_eq!(result["child"]["host_exit"], if code == 0 { 0 } else { 2 });
        assert_eq!(
            result["child"]["domain_state_after"],
            if code == 0 { "shut off" } else { "unknown" }
        );
        let id = result["job_id"].as_str().unwrap();
        assert!(fixture.root.join(format!("tmp/runs/{id}/result.json")).exists());
        if code == 5 {
            assert_eq!(result["infra_events"][0]["kind"], "foreign-change");
        }
    }
    let calls = fs::read_to_string(fixture.root.join("calls")).unwrap();
    let requests: Vec<Value> = calls.lines().map(|line| serde_json::from_str(line).unwrap()).collect();
    let reset = requests.iter().find(|call| call["args"][1] == "reset").unwrap();
    let argv = reset["args"].as_array().unwrap();
    assert_eq!(argv.len(), 6);
    assert_eq!(argv[3], "--permit");
    assert_eq!(reset["fingerprint"], "scope-baseline");
    let body = argv[4].as_str().unwrap();
    let permit: Value = serde_json::from_str(body).unwrap();
    assert_eq!(permit["action"], "reset");
    assert_eq!(permit["slot"], "c04");
    assert_eq!(
        permit["scope"],
        json!({"child":"child/rounds/c04","seq":42,"hold_seq":null})
    );
    assert!(permit["released_utc"].is_null());
    let signers = fixture.root.join("signers");
    let public = fs::read_to_string(fixture.root.join(".ssh/rounds-edi.pub")).unwrap();
    fs::write(&signers, format!("rounds-scheduler {public}")).unwrap();
    let signature = fixture.root.join("signature");
    fs::write(&signature, argv[5].as_str().unwrap()).unwrap();
    use std::io::Write as _;
    use std::process::Stdio;
    let mut verify = Command::new("/usr/bin/ssh-keygen")
        .args([
            "-Y",
            "verify",
            "-I",
            "rounds-scheduler",
            "-n",
            "rounds-child-release",
            "-f",
        ])
        .arg(signers)
        .arg("-s")
        .arg(signature)
        .stdin(Stdio::piped())
        .stdout(Stdio::null())
        .spawn()
        .unwrap();
    verify.stdin.take().unwrap().write_all(body.as_bytes()).unwrap();
    assert!(verify.wait().unwrap().success());
    for stop in requests.iter().filter(|call| call["args"][1] == "stop") {
        assert_eq!(stop["args"][3], "--since-us");
        assert!(stop["args"][4].as_str().unwrap().parse::<u64>().unwrap() > 0);
    }
    let slot: Value =
        serde_json::from_slice(&fs::read(fixture.root.join("tmp/state/slots/c04.json")).unwrap()).unwrap();
    assert_eq!(slot["state"], if foreign { "quarantined" } else { "free" });
    if foreign {
        assert_eq!(slot["quarantine"]["reason"], "foreign-change");
    } else {
        assert_eq!(slot["edi_fingerprint"], "after-hard");
    }
}
