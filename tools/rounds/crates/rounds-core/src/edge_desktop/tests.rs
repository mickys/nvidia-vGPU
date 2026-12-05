use super::*;
use serde_json::json;

const PIN: &str = r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe";
const DEVICE: &str = r"\\.\DISPLAY2";
const BLOCK_ROWS: &str = include_str!("../../../../tests/fixtures/edge-desktop/legacy-blocks.txt");
const RESULTS: &str = include_str!("../../../../tests/fixtures/edge-desktop/legacy-results.txt");

fn inventory() -> Value {
    json!({"components":{"browsers":{"edge":{"path":PIN,"sha256":"a".repeat(64)}}}})
}

fn process(pid: u32) -> Process {
    Process {
        pid,
        birth_filetime: u64::from(pid) * 10,
        image: PIN.into(),
    }
}

#[derive(Default)]
struct Fake {
    events: Vec<&'static str>,
    shots: usize,
    stale: bool,
    wrong_display: bool,
    corrupt_stream: bool,
    delta: u8,
}

fn display() -> Display {
    Display {
        device: DEVICE.into(),
        x: -640,
        y: 80,
        width: 640,
        height: 480,
    }
}

impl ManagedWorker for Fake {
    fn display(&mut self, device: Option<&str>, _: Instant) -> io::Result<Display> {
        self.events.push("display");
        assert_eq!(device, Some(DEVICE));
        let mut selected = display();
        if self.wrong_display {
            selected.device = r"\\.\DISPLAY1".into();
        }
        Ok(selected)
    }

    fn stage_page(&mut self, path: &str, _: Instant) -> io::Result<String> {
        self.events.push("stage");
        assert_eq!(path, "windrivers2/tests/desktop_browser_probe.html");
        Ok("file:///C:/job/desktop_browser_probe.html".into())
    }

    fn start(&mut self, pin: &BrowserPin, args: &[String], _: Instant) -> io::Result<Launch> {
        self.events.push("start");
        assert_eq!(pin.path, PIN);
        assert_eq!(pin.sha256, "a".repeat(64));
        assert_eq!(
            args,
            [
                "--window-position=-640,80",
                "--window-size=640,420",
                "--app=file:///C:/job/desktop_browser_probe.html",
            ]
        );
        Ok(Launch {
            start_id: 17,
            boot: "boot".into(),
            session_id: 2,
            launcher: process(1),
        })
    }

    fn delay(&mut self, duration: Duration, _: Instant) -> io::Result<()> {
        self.events.push("delay");
        assert_eq!(
            duration,
            if self.shots == 0 {
                Duration::from_secs(25)
            } else {
                Duration::from_millis(300)
            }
        );
        Ok(())
    }

    fn activity(&mut self, start_id: u64, _: Instant) -> io::Result<Activity> {
        self.events.push("activity");
        assert_eq!(start_id, 17);
        Ok(Activity {
            boot: "boot".into(),
            session_id: 2,
            profile_root: process(2),
            gpu_processes: vec![GpuProcess {
                process: process(3),
                modules: vec!["d3d10warp.dll".into(), "d3d11.dll".into()],
                use_gl: Some("angle".into()),
            }],
            gpu_engine_and_dxgi: json!({"adapter":"WARP"}),
            system_info: SystemInfo {
                start_id,
                result: json!({"gpu":{"auxAttributes":{"maxMsaaSamples":16}}}),
            },
        })
    }

    fn window(&mut self, start_id: u64, _: Instant) -> io::Result<Window> {
        self.events.push("window");
        assert_eq!(start_id, 17);
        let mut owner = process(2);
        if self.stale && self.shots > 0 {
            owner.birth_filetime -= 1;
        }
        Ok(Window {
            hwnd: 12,
            foreground_hwnd: 12,
            boot: "boot".into(),
            session_id: 2,
            owner,
            title: "OSVGPU-BROWSER frames=30 dpr=1 renderer=ANGLE (WARP)".into(),
            display: display(),
            visible: true,
            minimized: false,
            cloaked: false,
        })
    }

    fn screenshot(&mut self, device: &str, _: Instant) -> io::Result<StreamZero> {
        self.events.push("screenshot");
        assert_eq!(device, DEVICE);
        self.shots += 1;
        let mut bytes = replay_pixels(self.delta);
        let sha256 = sha256(bytes.as_slice())?;
        if self.corrupt_stream {
            bytes[100] ^= 1;
        }
        Ok(StreamZero {
            byte_count: bytes.len() as u64,
            bytes,
            sha256,
        })
    }

    fn stop(&mut self, start_id: u64, _: Instant) -> io::Result<()> {
        self.events.push("stop");
        assert_eq!(start_id, 17);
        Ok(())
    }
}

fn replay_pixels(delta: u8) -> Vec<u8> {
    let (width, height) = (640, 480);
    let mut pixels = vec![0; width * height * 4];
    let (origin_x, origin_y) = (6, 12);
    let mut fill = |x, y, w, h, color: [u8; 3]| {
        for row in y..y + h {
            for col in x..x + w {
                let i: usize = ((origin_y + row) * width + origin_x + col) * 4;
                pixels[i..i + 4].copy_from_slice(&[color[2], color[1], color[0], 0]);
            }
        }
    };
    fill(0, 0, 24, 24, [255, 0, 255]);
    for row in BLOCK_ROWS.split("@('").skip(1) {
        let fields: Vec<_> = row.split(')').next().unwrap().split(", ").collect();
        let [x, y, w, h] = std::array::from_fn(|i| fields[i + 1].parse::<usize>().unwrap());
        let rgb = u32::from_str_radix(fields[5].strip_prefix("0x").unwrap(), 16)
            .unwrap()
            .to_be_bytes();
        assert_eq!(fields[6], "2");
        let delta = if fields[0] == "webgl'" { delta } else { 0 };
        fill(x, y, w, h, [rgb[1], rgb[2] + delta, rgb[3]]);
    }
    let mut bytes = Vec::new();
    png::write_bgrx(&mut bytes, width as u32, height as u32, &pixels).unwrap();
    bytes
}

fn replay(worker: &mut Fake, base: Value) -> io::Result<Report> {
    run(
        worker,
        &base["components"]["browsers"],
        Some(DEVICE),
        DEFAULT_SECONDS,
        Instant::now() + Duration::from_secs(60),
    )
}

#[test]
fn legacy_display2_control_and_bad_pixels() {
    for (delta, expected, legacy_row) in [(2, true, "10/10"), (3, false, "0/10")] {
        assert!(
            RESULTS
                .lines()
                .any(|row| row.contains(legacy_row) && row.contains("WARP"))
        );
        let mut fake = Fake {
            delta,
            ..Fake::default()
        };
        let report = replay(&mut fake, inventory()).unwrap();
        assert_eq!(report.passed(), expected);
        assert_eq!(report.renderer, "ANGLE (WARP)");
        assert_eq!(report.activity.gpu_processes[0].modules, ["d3d10warp.dll", "d3d11.dll"]);
        assert_eq!(report.activity.gpu_processes[0].use_gl.as_deref(), Some("angle"));
        assert_eq!(report.activity.gpu_engine_and_dxgi["adapter"], "WARP");
        assert_eq!(
            report.activity.system_info.result["gpu"]["auxAttributes"]["maxMsaaSamples"],
            16
        );
        assert_eq!(report.captures.len(), 10);
        assert!(report.captures.iter().all(|cap| cap.origin == Some((6, 12))));
        if !expected {
            assert!(report.captures.iter().all(|cap| cap.wrong == [("webgl", 19_200)]));
        }
        assert_eq!(&fake.events[..5], &["display", "stage", "start", "delay", "activity"]);
        assert_eq!(
            fake.events[5..45],
            ["window", "screenshot", "window", "delay"].repeat(10)
        );
        assert_eq!(fake.events[45], "stop");
    }
}

#[test]
fn refuses_missing_pin_and_wrong_display_before_start() {
    let mut fake = Fake::default();
    assert!(replay(&mut fake, json!({"components":{}})).is_err());
    assert!(fake.events.is_empty());
    fake.wrong_display = true;
    assert!(replay(&mut fake, inventory()).is_err());
    assert_eq!(fake.events, ["display"]);
}

#[test]
fn refuses_stale_window_and_tampered_stream_and_stops_once() {
    for (stale, corrupt_stream, reason) in [
        (true, false, "stale or foreign Edge window"),
        (false, true, "Edge screenshot stream 0 mismatch"),
    ] {
        let mut fake = Fake {
            stale,
            corrupt_stream,
            ..Fake::default()
        };
        assert_eq!(replay(&mut fake, inventory()).err().unwrap().to_string(), reason);
        assert_eq!(fake.shots, 1);
        assert_eq!(fake.events.iter().filter(|&&event| event == "stop").count(), 1);
    }
}

#[test]
fn counts_every_pixel_outside_the_selected_display() {
    // Crop two rows off the background sample; all remaining pixels match.
    let original = replay_pixels(0);
    let (width, _, rgb) = png::read_rgb(&original).unwrap();
    let cropped_height = 430;
    let cropped: Vec<_> = rgb[..width * cropped_height]
        .iter()
        .flat_map(|p| [p[2], p[1], p[0], 0])
        .collect();
    let mut bytes = Vec::new();
    png::write_bgrx(&mut bytes, width as u32, cropped_height as u32, &cropped).unwrap();
    let capture = judge(
        StreamZero {
            byte_count: bytes.len() as u64,
            sha256: sha256(bytes.as_slice()).unwrap(),
            bytes,
        },
        &Display {
            height: cropped_height as u32,
            ..display()
        },
    )
    .unwrap();
    assert_eq!(capture.origin, Some((6, 12)));
    assert_eq!(capture.wrong, [("background", 1040)]);
}

#[test]
fn managed_edge_start_only_accepts_plan_arguments() {
    let args = [
        "--window-position=-640,80",
        "--window-size=640,420",
        "--app=file:///W:/rounds/media/run/edge.html",
    ]
    .map(str::to_owned);
    assert!(valid_launch_args(&args));
    let mut invalid = args.clone();
    invalid[2] = "--app=https://example.invalid".into();
    assert!(!valid_launch_args(&invalid));
    assert!(!valid_launch_args(
        &[args.as_slice(), &["--remote-debugging-port=9222".into()]].concat()
    ));
}
