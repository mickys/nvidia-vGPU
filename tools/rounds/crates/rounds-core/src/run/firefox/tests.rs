use super::*;
use serde_json::{Value, json};
use std::time::Duration;

const CANVAS: &str = include_str!("../../../../../tests/fixtures/collectors/visible_canvas/case.json");
const STRICT: &str = include_str!("../../../../../tests/fixtures/collectors/firefox_launch_boundary/strict.jsonl");
const DIAGNOSTIC: &str = include_str!("../../../../../tests/fixtures/collectors/firefox_gpu_activity/cases.jsonl");
const RENDERER: &str = "ANGLE (NVIDIA, Open Source vGPU WDDM Miniport Direct3D11 vs_5_0 ps_5_0)";
const FIRST_RGBA: &str = "/wAA/wD/AP8AAP////8A//////8AAAD/";
const BOTH_RGBA: &str = "/wAA/wD/AP8AAP////8A//////8AAAD//wAA/wD/AP8AAP////8A//////8AAAD/";

fn scope() -> Attempt {
    Attempt {
        job: "job".into(),
        test: "firefox-webgl2".into(),
        attempt: 2,
        child: "child".into(),
        boot: "2026-11-19T19:44:00Z".into(),
        console_session: 1,
    }
}

fn seal(bytes: Vec<u8>) -> Evidence {
    Evidence {
        attempt: scope(),
        size: bytes.len(),
        sha256: format!("{:x}", Sha256::digest(&bytes)),
        bytes,
    }
}

fn raw(value: &Value) -> Vec<u8> {
    serde_json::to_vec(value).unwrap()
}

fn utf16(value: &Value) -> Vec<u8> {
    let json = value.to_string();
    [0xff, 0xfe]
        .into_iter()
        .chain(json.encode_utf16().flat_map(u16::to_le_bytes))
        .collect()
}

fn png(recording: &Value, index: usize, draw: bool) -> Vec<u8> {
    let width: usize = serde_json::from_value(recording["width"].clone()).unwrap();
    let height: usize = serde_json::from_value(recording["height"].clone()).unwrap();
    let mut bgrx = vec![0; width * height * 4];
    if draw {
        for shape in recording["checks"][index]["shapes"].as_array().unwrap() {
            let ([l, t, r, b], [red, green, blue]): ([usize; 4], [u8; 3]) =
                serde_json::from_value(shape.clone()).unwrap();
            for y in t..b {
                for x in l..r {
                    let offset = (y * width + x) * 4;
                    bgrx[offset..offset + 4].copy_from_slice(&[blue, green, red, 0]);
                }
            }
        }
    }
    let mut png = Vec::new();
    crate::png::write_bgrx(&mut png, width as u32, height as u32, &bgrx).unwrap();
    png
}

struct FakeDispatch {
    acquired: Option<Acquired<Value>>,
    calls: Vec<&'static str>,
    boundary_error: Option<Failure>,
    activity_error: Option<Failure>,
    acquisition_error: Option<Failure>,
    webgl: WebGl,
}

impl FakeDispatch {
    fn new() -> Self {
        let canvas: Value = serde_json::from_str(CANVAS).unwrap();
        let trace: Value = serde_json::from_str(STRICT.lines().next().unwrap()).unwrap();
        let receipt = |text: &Value| seal(text.as_str().unwrap().as_bytes().to_vec());
        let process_receipt = receipt(&trace["trace"]["launch-receipt.json"]);
        let module_receipt = receipt(&trace["args"]["module_receipt"]);
        let journal: Value = serde_json::from_str(trace["trace"]["launch.json"].as_str().unwrap()).unwrap();
        let activity: Value = serde_json::from_str(trace["args"]["capture_run"].as_str().unwrap()).unwrap();
        let checkpoint = |index: usize, rgba: &str| {
            let png = seal(png(&canvas, index, true));
            let mut meta = canvas["checks"][index]["meta"].clone();
            assert!(png.sha256.eq_ignore_ascii_case(meta["sha256"].as_str().unwrap()));
            // Join the synthetic screen fixture to the retained strict
            // recording's workload interval without changing its PNG bytes.
            shift(&mut meta["captureStartUtc"]);
            shift(&mut meta["captureEndUtc"]);
            shift(&mut meta["before"]["utc"]);
            shift(&mut meta["after"]["utc"]);
            shift(&mut meta["page"]["presentation"]["publishedUtc"]);
            shift(&mut meta["page"]["presentation"]["expiresUtc"]);
            meta["page"]["startUtc"] = trace["args"]["start"].clone();
            if index == 1 {
                meta["page"]["endUtc"] = trace["args"]["end"].clone();
            }
            for side in ["before", "after"] {
                meta[side]["ownerCreatedUtc"] = activity["ownerCreatedUtc"].clone();
            }
            meta["page"]["actualRGBA"] = json!(rgba);
            meta["page"]["renderer"] = json!(RENDERER);
            CheckpointEvidence {
                observation: seal(utf16(&meta)),
                png,
            }
        };
        let mut launch = canvas["launch"].clone();
        launch["ownerCreatedUtc"] = activity["ownerCreatedUtc"].clone();
        let acquired = Acquired {
            launch: seal(raw(&launch)),
            first: checkpoint(0, FIRST_RGBA),
            complete: checkpoint(1, BOTH_RGBA),
            journal_process_sha256: journal["receipt_sha256"].as_str().unwrap().into(),
            activity_module_sha256: activity["moduleReceiptSha256"].as_str().unwrap().into(),
            process_receipt,
            module_receipt,
            trace,
        };
        Self {
            acquired: Some(acquired),
            calls: Vec::new(),
            boundary_error: None,
            activity_error: None,
            acquisition_error: None,
            webgl: WebGl::Two,
        }
    }

    fn acquired(&mut self) -> &mut Acquired<Value> {
        self.acquired.as_mut().unwrap()
    }

    fn execute(&mut self) -> Result<Judgment<u64, String>, Failure> {
        execute(
            self,
            &Request {
                attempt: &scope(),
                source_tree: "job-source",
                webgl: self.webgl,
                browser_path: r"C:\Program Files\Mozilla Firefox\firefox.exe",
                browser_sha256: "f".repeat(64).as_str(),
                pci_device: 0x26b1,
                deadline: Instant::now() + Duration::from_secs(90),
            },
        )
    }
}

impl Dispatch for FakeDispatch {
    type Trace = Value;
    type LaunchJudgment = u64;
    type ActivityJudgment = String;

    fn acquire(&mut self, request: &Request<'_>, workload: &str) -> Result<Acquired<Value>, Failure> {
        self.calls.push("acquire");
        assert_eq!(request.attempt, &scope());
        assert_eq!(request.webgl, self.webgl);
        assert!(request.deadline > Instant::now());
        assert_eq!(request.source_tree, "job-source");
        assert_eq!(workload, "windrivers2/tests/browser/angle.html");
        assert_eq!(request.browser_path, r"C:\Program Files\Mozilla Firefox\firefox.exe");
        assert_eq!(request.browser_sha256, "f".repeat(64));
        assert_eq!(request.pci_device, 0x26b1);
        if let Some(error) = self.acquisition_error.take() {
            return Err(error);
        }
        Ok(self.acquired.take().unwrap())
    }

    fn launch_boundary(&mut self, capture: &Value, receipt: &[u8], workload: &Workload<'_>) -> Result<u64, Failure> {
        self.calls.push("launch");
        check_workload(capture, workload);
        assert_eq!(
            receipt,
            capture["trace"]["launch-receipt.json"].as_str().unwrap().as_bytes()
        );
        if let Some(error) = self.boundary_error.take() {
            return Err(error);
        }
        let receipt: Value = serde_json::from_slice(receipt).unwrap();
        Ok(receipt["worker"]["pid"].as_u64().unwrap())
    }

    fn strict_activity(
        &mut self,
        capture: &Value,
        launch: &u64,
        receipt: &[u8],
        workload: &Workload<'_>,
    ) -> Result<String, Failure> {
        self.calls.push("strict");
        check_workload(capture, workload);
        assert_eq!(self.calls, ["acquire", "launch", "strict"]);
        assert_eq!(*launch, 2536);
        assert_eq!(receipt, capture["args"]["module_receipt"].as_str().unwrap().as_bytes());
        if let Some(error) = self.activity_error.take() {
            return Err(error);
        }
        Ok(capture["stdout"].as_str().unwrap().to_owned())
    }
}

fn shift(value: &mut Value) {
    let stamp = value.as_str().unwrap();
    let seconds: u8 = stamp[17..19].parse().unwrap();
    assert!(seconds + 7 < 60);
    *value = json!(format!("{}{:02}Z", &stamp[..17], seconds + 7));
}

fn check_workload(trace: &Value, workload: &Workload<'_>) {
    let activity: Value = serde_json::from_str(trace["args"]["capture_run"].as_str().unwrap()).unwrap();
    assert_eq!(workload.owner_pid, activity["ownerPid"].as_u64().unwrap() as u32);
    assert_eq!(
        workload.owner_created_utc,
        activity["ownerCreatedUtc"].as_str().unwrap()
    );
    assert_eq!(workload.start_utc, trace["args"]["start"].as_str().unwrap());
    assert_eq!(workload.end_utc, trace["args"]["end"].as_str().unwrap());
}

fn edit_json(evidence: &mut Evidence, edit: impl FnOnce(&mut Value)) {
    let mut value = evidence.json("fixture").unwrap();
    edit(&mut value);
    *evidence = seal(utf16(&value));
}

#[test]
fn retained_dispatch_checks_both_frames_and_strict_judgments() {
    for mode in [WebGl::One, WebGl::Two] {
        let mut fake = FakeDispatch::new();
        fake.webgl = mode;
        let acquired = fake.acquired();
        edit_json(&mut acquired.launch, |launch| launch["webgl"] = json!(mode as u8));
        for checkpoint in [&mut acquired.first, &mut acquired.complete] {
            edit_json(&mut checkpoint.observation, |meta| {
                meta["page"]["webgl"] = json!(mode as u8)
            });
        }
        let expected = acquired.trace["stdout"].as_str().unwrap().to_owned();
        let actual = fake.execute().unwrap();
        assert_eq!(actual.renderer, RENDERER);
        assert_eq!(actual.launch_boundary, 2536);
        assert_eq!(actual.strict_activity, expected);
        assert_eq!(
            actual.frames.map(|frame| frame.marker),
            [[8, 20, 20, 26], [160, 30, 172, 36]]
        );
    }
}

#[test]
fn both_screenshots_must_pass_on_their_own() {
    let canvas = serde_json::from_str(CANVAS).unwrap();
    for index in 0..2 {
        let mut fake = FakeDispatch::new();
        let acquired = fake.acquired();
        let checkpoint = if index == 0 {
            &mut acquired.first
        } else {
            &mut acquired.complete
        };
        checkpoint.png = seal(png(&canvas, index, false));
        edit_json(&mut checkpoint.observation, |meta| {
            meta["sha256"] = json!(checkpoint.png.sha256)
        });
        assert_eq!(
            fake.execute().unwrap_err(),
            Failure::new(Status::Fail, "expected one solid four-color quad")
        );
    }
}

#[test]
fn uia_readback_and_renderer_are_required_even_with_good_pixels() {
    for phase in ["frame1", "complete"] {
        let mut fake = FakeDispatch::new();
        let acquired = fake.acquired();
        let checkpoint = if phase == "frame1" {
            &mut acquired.first
        } else {
            &mut acquired.complete
        };
        edit_json(&mut checkpoint.observation, |meta| {
            let rgba = meta["page"]["actualRGBA"].as_str().unwrap();
            let mut actual = crate::exchange::decode_qga_output(rgba).unwrap();
            actual[3] = 0;
            meta["page"]["actualRGBA"] = json!(crate::exchange::encode_qga_output(&actual));
        });
        assert_eq!(
            fake.execute().unwrap_err(),
            Failure::new(Status::Fail, format!("{phase}: wrong RGBA readback"))
        );
    }

    let mut fake = FakeDispatch::new();
    edit_json(&mut fake.acquired().complete.observation, |meta| {
        meta["page"]["actualRGBA"] = Value::Null
    });
    assert_eq!(
        fake.execute().unwrap_err(),
        Failure::new(Status::Infra, "complete: UIA readback missing")
    );

    for renderer in [
        "WebKit WebGL",
        "Open Source vGPU WDDM Miniport Direct3D11",
        "ANGLE (NVIDIA, Open Source vGPU WDDM Miniport OpenGL)",
        "ANGLE (Microsoft, Microsoft Basic Render Driver Direct3D11)",
    ] {
        let mut fake = FakeDispatch::new();
        let acquired = fake.acquired();
        for checkpoint in [&mut acquired.first, &mut acquired.complete] {
            edit_json(&mut checkpoint.observation, |meta| {
                meta["page"]["renderer"] = json!(renderer)
            });
        }
        assert_eq!(
            fake.execute().unwrap_err(),
            Failure::new(Status::Fail, "wrong or inconsistent Firefox renderer")
        );
    }
    let mut fake = FakeDispatch::new();
    edit_json(&mut fake.acquired().first.observation, |meta| {
        meta["page"]["renderer"] = json!("ANGLE (NVIDIA, Open Source vGPU WDDM Miniport Direct3D11 vs_4_1 ps_4_1)");
    });
    assert_eq!(
        fake.execute().unwrap_err(),
        Failure::new(Status::Fail, "wrong or inconsistent Firefox renderer")
    );
}

#[test]
fn scope_and_inventory_are_checked_before_collectors() {
    for name in [
        "frame1 observation",
        "complete PNG",
        "process receipt",
        "module receipt",
    ] {
        let mut fake = FakeDispatch::new();
        let acquired = fake.acquired();
        let input = match name {
            "frame1 observation" => &mut acquired.first.observation,
            "complete PNG" => &mut acquired.complete.png,
            "process receipt" => &mut acquired.process_receipt,
            _ => &mut acquired.module_receipt,
        };
        input.attempt.attempt -= 1;
        assert_eq!(
            fake.execute().unwrap_err(),
            Failure::new(Status::Invalid, format!("{name}: custody mismatch"))
        );
        assert_eq!(fake.calls, ["acquire"]);
    }
    let mut fake = FakeDispatch::new();
    fake.acquired().first.observation.bytes[0] = 0;
    assert_eq!(
        fake.execute().unwrap_err(),
        Failure::new(Status::Invalid, "frame1 observation: evidence size or digest mismatch")
    );
    let mut fake = FakeDispatch::new();
    fake.acquired().launch.size -= 1;
    assert_eq!(
        fake.execute().unwrap_err(),
        Failure::new(Status::Invalid, "launch: evidence size or digest mismatch")
    );
}

#[test]
fn bound_window_owner_mismatch_is_invalid() {
    for (phase, side, field, value) in [
        ("frame1", "before", "hwnd", json!("43")),
        ("complete", "before", "ownerPid", json!(4825)),
        ("complete", "after", "ownerCreatedUtc", json!("2026-11-19T19:44:01Z")),
    ] {
        let mut fake = FakeDispatch::new();
        let acquired = fake.acquired();
        let checkpoint = if phase == "frame1" {
            &mut acquired.first
        } else {
            &mut acquired.complete
        };
        edit_json(&mut checkpoint.observation, |meta| meta[side][field] = value);
        assert_eq!(
            fake.execute().unwrap_err(),
            Failure::new(
                Status::Invalid,
                format!("{phase}: window or owner lifetime does not match launch")
            )
        );
        assert_eq!(fake.calls, ["acquire"]);
    }
}

#[test]
fn checkpoint_and_receipt_digests_must_match_their_capture() {
    let mut fake = FakeDispatch::new();
    edit_json(&mut fake.acquired().first.observation, |meta| {
        meta["sha256"] = json!("bad")
    });
    assert_eq!(
        fake.execute().unwrap_err(),
        Failure::new(Status::Invalid, "frame1: PNG does not match checkpoint")
    );

    let mut fake = FakeDispatch::new();
    edit_json(&mut fake.acquired().complete.observation, |meta| {
        meta["page"]["runId"] = json!("a".repeat(32))
    });
    assert_eq!(
        fake.execute().unwrap_err(),
        Failure::new(Status::Invalid, "complete: page does not match launch")
    );

    for swap_process in [true, false] {
        let mut fake = FakeDispatch::new();
        if swap_process {
            fake.acquired().process_receipt = seal(b"other process receipt".to_vec());
        } else {
            fake.acquired().module_receipt = seal(b"other module receipt".to_vec());
        }
        assert_eq!(
            fake.execute().unwrap_err(),
            Failure::new(Status::Invalid, "Firefox receipt digest does not match capture")
        );
        assert_eq!(fake.calls, ["acquire"]);
    }
}

#[test]
fn manifest_mode_is_bound_to_the_launch() {
    let mut fake = FakeDispatch::new();
    fake.webgl = WebGl::One;
    assert_eq!(
        fake.execute().unwrap_err(),
        Failure::new(Status::Invalid, "launch WebGL mode does not match manifest")
    );
}

#[test]
fn diagnostic_pass_cannot_replace_launch_or_strict_activity() {
    // The old CLI reports positive diagnostic activity with both adapters.
    let diagnostic: Value = serde_json::from_str(DIAGNOSTIC.lines().next().unwrap()).unwrap();
    assert_eq!(diagnostic["exit"], 0);
    assert!(diagnostic["stdout"].as_str().unwrap().contains("dxgi_software=1"));
    let mut fake = FakeDispatch::new();
    fake.boundary_error = Some(Failure::new(Status::Infra, "native process judgment unavailable"));
    assert_eq!(
        fake.execute().unwrap_err(),
        Failure::new(Status::Infra, "native process judgment unavailable")
    );
    assert_eq!(fake.calls, ["acquire", "launch"]);

    let mut fake = FakeDispatch::new();
    fake.activity_error = Some(Failure::new(Status::Fail, "no strict hardware activity"));
    assert_eq!(
        fake.execute().unwrap_err(),
        Failure::new(Status::Fail, "no strict hardware activity")
    );
    assert_eq!(fake.calls, ["acquire", "launch", "strict"]);
}

#[test]
fn confirmed_workload_timeout_and_incomplete_acquisition_keep_distinct_status() {
    for (status, reason) in [
        (Status::Fail, "workload deadline"),
        (Status::Infra, "ending CI bookmark unavailable"),
    ] {
        let mut fake = FakeDispatch::new();
        fake.acquisition_error = Some(Failure::new(status, reason));
        assert_eq!(fake.execute().unwrap_err(), Failure::new(status, reason));
        assert_eq!(fake.calls, ["acquire"]);
    }
}
