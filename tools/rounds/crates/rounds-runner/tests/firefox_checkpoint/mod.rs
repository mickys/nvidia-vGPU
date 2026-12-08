use super::{Pipe, pair};
use rounds_core::collectors::visible_canvas;
use rounds_core::runner_client::Client;
use rounds_core::runner_session::{ErrorCode, Hello, PROTOCOL, SessionIds, WorkVolume};
use rounds_runner::qualification::{
    capture, engine_sample, firefox_owner_created_utc, page_record, verify_mozilla, verify_pin,
};
use rounds_runner::{DesktopObservation, Exec, Execution, Failure, Output, Platform, Reply, Upload, serve};
use serde::Deserialize;
use serde_json::{Value, json};
use std::collections::VecDeque;
use std::io::Cursor;
use std::time::{Duration, Instant};

const OWNER_BIRTH: u64 = 134395910411234567;
const OWNER_UTC: &str = "2026-11-19T19:44:01.1234567Z";

enum Step {
    Window(Value),
    Screenshot(Value, Vec<u8>),
}

struct Console(VecDeque<Step>);

impl Platform for Console {
    fn exec(
        &mut self,
        _: Exec,
        _: Option<Vec<u8>>,
        _: Instant,
        _: Duration,
        _: &dyn Output,
    ) -> Result<Execution, Failure> {
        unreachable!()
    }

    fn open_put(&mut self, _: &str) -> Result<Box<dyn Upload>, Failure> {
        unreachable!()
    }

    fn operation(&mut self, _: u64, op: &str, args: Value, _: Instant, _: Duration) -> Result<Reply, Failure> {
        assert_eq!(op, "screenshot");
        assert_eq!(args, json!({"display":"display"}));
        let Some(Step::Screenshot(result, bytes)) = self.0.pop_front() else {
            panic!("screenshot is out of order")
        };
        Ok(Reply {
            result,
            payload: Some(Box::new(Cursor::new(bytes))),
        })
    }

    fn desktop_observe(&mut self, selector: DesktopObservation, _: Instant, _: Duration) -> Result<Value, Failure> {
        assert_eq!(selector, DesktopObservation::Window { start_id: 1 });
        let Some(Step::Window(value)) = self.0.pop_front() else {
            panic!("window observation is out of order")
        };
        Ok(value)
    }

    fn shutdown(&mut self) -> Result<(), Failure> {
        unreachable!()
    }
    fn utc_now(&self) -> String {
        "2026-11-19T19:44:00Z".into()
    }
}

#[derive(Deserialize)]
struct Recording {
    launch: Value,
    checks: [RecordedCheckpoint; 2],
    width: usize,
    height: usize,
}

#[derive(Deserialize)]
struct RecordedCheckpoint {
    shapes: Vec<([usize; 4], [u8; 3])>,
    meta: Value,
}

impl Recording {
    fn load() -> Self {
        serde_json::from_str(include_str!(
            "../../../../tests/fixtures/collectors/visible_canvas/case.json"
        ))
        .unwrap()
    }

    fn steps(&self, index: usize) -> [Step; 3] {
        let checkpoint = &self.checks[index];
        let meta = &checkpoint.meta;
        let mut bgrx = vec![0; self.width * self.height * 4];
        for &([l, t, r, b], [red, green, blue]) in &checkpoint.shapes {
            for y in t..b {
                for x in l..r {
                    let offset = (y * self.width + x) * 4;
                    bgrx[offset..offset + 4].copy_from_slice(&[blue, green, red, 0]);
                }
            }
        }
        let mut png = Vec::new();
        rounds_core::png::write_bgrx(&mut png, self.width as u32, self.height as u32, &bgrx).unwrap();
        let observe = |key| {
            let mut value = meta[key].clone();
            for key in ["hwnd", "foregroundHwnd"] {
                value[key] = json!(value[key].as_str().unwrap().parse::<u64>().unwrap());
            }
            for (key, extra) in [
                ("page", meta["page"].clone()),
                ("session_id", json!(3)),
                ("boot_id", json!("b".repeat(32))),
                ("birth_filetime", json!(OWNER_BIRTH)),
                (
                    "ownerCreatedUtc",
                    json!(firefox_owner_created_utc(OWNER_BIRTH).unwrap()),
                ),
                ("dpi_awareness", json!(2)),
                ("title", json!("Firefox")),
                ("visible", json!(true)),
                ("minimized", json!(false)),
                ("cloaked", json!(false)),
            ] {
                value[key] = extra;
            }
            Step::Window(value)
        };
        [
            observe("before"),
            Step::Screenshot(
                json!({
                    "width":self.width,"height":self.height,"format":"png","session_id":3,"boot_id":"b".repeat(32),
                    "capture_start_utc":meta["captureStartUtc"],"capture_end_utc":meta["captureEndUtc"],
                }),
                png,
            ),
            observe("after"),
        ]
    }
}

fn with_console(steps: impl IntoIterator<Item = Step>, test: impl FnOnce(&mut Client<Pipe>)) {
    let (host, mut guest) = pair();
    let mut platform = Console(steps.into_iter().collect());
    std::thread::scope(|scope| {
        let worker = scope.spawn(|| {
            let hello = Hello {
                protocol: PROTOCOL,
                runner_tool_id: "fake".into(),
                runner_sha256: "ab".repeat(32),
                windows_build: "26100.1".into(),
                boot_id: "b".repeat(32),
                session_ids: SessionIds { console: Some(3) },
                work_volume: WorkVolume::C,
            };
            serve(&mut guest, &hello, &mut platform).unwrap();
            assert!(platform.0.is_empty());
        });
        let mut client = Client::connect(host, "host", |_| Ok(())).unwrap();
        test(&mut client);
        drop(client);
        worker.join().unwrap();
    });
}

#[test]
fn bracketed_checkpoints_replay_the_visible_canvas() {
    let recording = Recording::load();
    with_console(recording.steps(0).into_iter().chain(recording.steps(1)), |client| {
        let deadline = Instant::now() + Duration::from_secs(4);
        let first = capture(client, 1, deadline).unwrap();
        let last = capture(client, 1, deadline).unwrap();
        let launch = first
            .launch(
                recording.launch["runId"].as_str().unwrap(),
                2,
                recording.launch["launchUtc"].as_str().unwrap(),
                recording.launch["invokeUtc"].as_str().unwrap(),
            )
            .unwrap();
        assert_eq!(first.metadata["before"]["ownerCreatedUtc"], OWNER_UTC);
        // Use the independent process birth as the host does during qualification.
        let mut launch = serde_json::to_value(launch).unwrap();
        launch["ownerCreatedUtc"] = json!(OWNER_UTC);
        let launch = serde_json::from_value(launch).unwrap();
        assert_eq!(last.page["status"], "passed");
        visible_canvas::collect(&launch, first.capture(), last.capture()).unwrap();
    });
}

#[test]
fn checkpoint_rejects_changes_during_the_bracket() {
    let recording = Recording::load();
    for (field, replacement, failure) in [
        ("page", json!(null), "page checkpoint changed"),
        ("boot_id", json!("another boot"), "crossed boot or console session"),
        ("session_id", json!(4), "crossed boot or console session"),
        ("foregroundHwnd", json!(66), "not a verified foreground browser"),
        ("visible", json!(false), "not a verified foreground browser"),
        ("minimized", json!(true), "not a verified foreground browser"),
        ("cloaked", json!(true), "not a verified foreground browser"),
        ("birth_filetime", json!(502), "identity or geometry changed"),
        ("canvas", json!([0, 0, 1, 1]), "identity or geometry changed"),
    ] {
        let mut steps = recording.steps(0);
        let Step::Window(after) = &mut steps[2] else {
            unreachable!()
        };
        after[field] = replacement;
        with_console(steps, |client| {
            let error = capture(client, 1, Instant::now() + Duration::from_secs(4))
                .err()
                .unwrap();
            assert!(error.message.contains(failure), "{field}: {}", error.message);
        });
    }
    for (field, replacement) in [("width", json!(1)), ("format", json!("jpeg"))] {
        let mut steps = recording.steps(0);
        let Step::Screenshot(shot, _) = &mut steps[1] else {
            unreachable!()
        };
        shot[field] = replacement;
        with_console(steps, |client| {
            let error = capture(client, 1, Instant::now() + Duration::from_secs(4))
                .err()
                .unwrap();
            assert!(error.message.contains("screenshot does not match"), "{field}");
        });
    }
}

#[test]
fn image_pin_and_firefox_signer_fail_closed() {
    use rounds_runner::Browser::Firefox;
    let path = r"C:\Program Files\Mozilla Firefox\firefox.exe";
    let digest = "ab".repeat(32);
    verify_pin(Firefox, path, path, "firefox.exe", &digest, &digest).unwrap();
    assert_eq!(
        verify_pin(Firefox, path, path, "firefox.exe", &digest, &"cd".repeat(32))
            .unwrap_err()
            .code,
        ErrorCode::DigestMismatch
    );
    assert!(
        verify_pin(
            Firefox,
            path,
            r"C:\different\firefox.exe",
            "firefox.exe",
            &digest,
            &digest
        )
        .is_err()
    );
    assert!(verify_pin(Firefox, path, path, "other.exe", &digest, &digest).is_err());
    verify_mozilla(true, Some("Mozilla Corporation")).unwrap();
    assert!(verify_mozilla(false, Some("Mozilla Corporation")).is_err());
    assert!(verify_mozilla(true, Some("Other Corporation")).is_err());
}

#[test]
fn page_record_and_system_counters_require_valid_measurements() {
    assert_eq!(
        page_record("Firefox G01LOG eyJydW5JZCI6IjEyMyJ9"),
        Some(json!({"runId":"123"}))
    );
    assert!(page_record("Firefox G01LOG eyJydW5JZCI6IjEyMyJ9%%%%").is_none());
    assert!(page_record("Firefox without a result").is_none());
    let prefix = "\"PDH\",\"\\\\GUEST\\GPU Engine(pid_41_engtype_3D)\\Utilization Percentage\"\r\n";
    assert_eq!(
        engine_sample(&format!("{prefix}\"stamp\",\"0\""), None).unwrap(),
        json!([{"instance":"pid_41_engtype_3D","value":0.0}])
    );
    assert!(engine_sample(prefix, None).is_err());
    assert!(engine_sample(&format!("{prefix}\"stamp\",\"NaN\""), None).is_err());
}

#[test]
fn firefox_gpu_sample_ignores_invalid_unrelated_counters_and_keeps_all_worker_luids() {
    let vgpu = "pid_41_luid_0x00000000_0x00006D96_phys_0_eng_0_engtype_3D";
    let basic = "pid_41_luid_0x00000000_0x00001234_phys_0_eng_0_engtype_3D";
    let other = "pid_412_luid_0x00000000_0x00006D96_phys_0_eng_0_engtype_3D";
    let csv = |worker_value: &str| {
        format!(
            r#""PDH","\\GUEST\GPU Engine({other})\Utilization Percentage","\\GUEST\GPU Engine({vgpu})\Utilization Percentage","\\GUEST\GPU Engine({basic})\Utilization Percentage"
"stamp","-1","{worker_value}","0""#
        )
    };
    assert_eq!(
        engine_sample(&csv(" 1.25 "), Some(41)).unwrap(),
        json!([{"instance":vgpu,"value":1.25},{"instance":basic,"value":0.0}]),
    );
    for raw in ["", "-1", "NaN", "unexpected"] {
        let error = engine_sample(&csv(raw), Some(41)).unwrap_err();
        assert_eq!(error.code, rounds_core::runner_session::ErrorCode::NotFound);
        assert!(error.message.contains(vgpu) && error.message.contains(&format!("value={raw:?}")));
    }
    let absent = engine_sample(&csv("0"), Some(42)).unwrap_err();
    assert!(absent.message.contains("pid 42") && absent.message.contains(other));
}

#[test]
fn firefox_profile_is_fresh_and_writable() {
    let path = std::env::temp_dir().join(format!("rounds-firefox-profile-{}", std::process::id()));
    rounds_runner::qualification::fresh_profile(&path).unwrap();
    let result = {
        assert_eq!(std::fs::read_dir(&path).unwrap().count(), 0);
        std::fs::write(path.join("prefs.js"), b"fixture")
    };
    let reused = rounds_runner::qualification::fresh_profile(&path);
    std::fs::remove_dir_all(path).unwrap();
    result.unwrap();
    assert!(reused.is_err());
}

#[test]
fn firefox_profile_prefs_and_package_module_scope() {
    use rounds_runner::qualification::{firefox_package_module, fresh_firefox_profile};
    let path = std::env::temp_dir().join(format!("rounds-firefox-prefs-{}", std::process::id()));
    fresh_firefox_profile(&path).unwrap();
    let prefs = std::fs::read_to_string(path.join("user.js")).unwrap();
    let refused_reuse = fresh_firefox_profile(&path);
    std::fs::remove_dir_all(path).unwrap();
    for pref in [
        r#"user_pref("browser.aboutwelcome.enabled", false);"#,
        r#"user_pref("browser.preonboarding.enabled", false);"#,
        r#"user_pref("termsofuse.bypassNotification", true);"#,
        r#"user_pref("startup.homepage_override.mstone", "ignore");"#,
        r#"user_pref("datareporting.policy.dataSubmissionPolicyBypassNotification", true);"#,
        r#"user_pref("datareporting.policy.dataSubmissionEnabled", false);"#,
        r#"user_pref("browser.shell.checkDefaultBrowser", false);"#,
        r#"user_pref("toolkit.telemetry.reportingpolicy.firstRun", false);"#,
    ] {
        assert!(prefs.lines().any(|line| line == pref));
    }
    assert!(refused_reuse.is_err());
    let package = |name| firefox_package_module(std::ffi::OsStr::new(name));
    assert!(package("osvgpu-wddm-umd.dll"));
    assert!(package("OSVGPU-SHADER-COMPILER.DLL"));
    assert!(!package("xul.dll"));
    assert!(!package("osvgpu-wddm-umd.dll.bak"));
}
