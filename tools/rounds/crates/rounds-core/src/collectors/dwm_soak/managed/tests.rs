use super::*;

const BOOT: &str = "boot";
const DEVICE: &str = "PCI\\VGPU";
const VERSION: &str = "2026.11.29.5200";

fn stamp(utc: FileTime) -> Stamp {
    Stamp {
        boot_id: BOOT.into(),
        utc,
    }
}

fn dwm() -> Dwm {
    Dwm {
        pid: 1200,
        birth: 11,
        session: 1,
    }
}

fn umd() -> Module {
    Module {
        path: "C:\\DriverStore\\osvgpu-wddm-umd.dll".into(),
        sha256: "a".repeat(64),
    }
}

fn installation(umd: &Module) -> Installation<'_> {
    Installation {
        boot_id: BOOT,
        device_instance: DEVICE,
        driver_version: VERSION,
        adapter_luid: Some(5),
        umd,
    }
}

#[derive(Default)]
struct FakeConsole(Vec<&'static str>);

impl Console for FakeConsole {
    fn boot_start(&mut self, _: Instant) -> io::Result<Stamp> {
        self.0.push("boot");
        Ok(stamp(10))
    }

    fn logon(&mut self, _: Instant) -> io::Result<Logon> {
        self.0.push("logon");
        Ok(Logon {
            at: stamp(20),
            dwm: vec![dwm()],
        })
    }

    fn exercise(&mut self, duration: Duration, deadline: Instant) -> io::Result<Vec<ShellStep>> {
        self.0.push("exercise");
        assert_eq!(duration, Duration::from_secs(180));
        assert!(deadline > Instant::now());
        Ok(["begin", "start", "search", "settings", "drag", "end"]
            .into_iter()
            .zip(21..)
            .map(|(name, utc)| ShellStep {
                at: stamp(utc),
                name: name.into(),
                ok: true,
                detail: String::new(),
                taskbar_ms: Some(3),
                dwm: vec![dwm()],
            })
            .collect())
    }

    fn end(&mut self, _: Instant) -> io::Result<End> {
        self.0.push("end");
        Ok(End {
            at: stamp(30),
            device_instance: DEVICE.into(),
            driver_version: VERSION.into(),
            problem_code: 0,
            dwm: vec![EndProcess {
                dwm: dwm(),
                modules: vec![umd()],
                adapters: [5, 6]
                    .map(|luid| {
                        (
                            luid,
                            Counters {
                                committed: Some(100),
                                engine_time: Some(200),
                            },
                        )
                    })
                    .into(),
            }],
            application_faults: vec![],
            system_faults: vec![],
            live_kernel_reports: vec![],
        })
    }
}

fn receipt() -> Receipt {
    let mut runner = FakeConsole::default();
    let mut bracket = Bracket::default();
    collect(
        &mut runner,
        Duration::from_secs(180),
        Instant::now() + Duration::from_secs(200),
        &mut bracket,
    )
    .unwrap();
    assert_eq!(runner.0, ["boot", "logon", "exercise", "end"]);
    serde_json::from_value(serde_json::to_value(bracket).unwrap()).unwrap()
}

fn problems(receipt: &Receipt) -> Vec<String> {
    judge_receipt(receipt, &installation(&umd())).unwrap().problems
}

#[test]
fn shell_budget_must_fit_before_starting_any_runner_action() {
    let mut runner = FakeConsole::default();
    let deadline = Instant::now() + Duration::from_secs(60);
    assert!(collect(&mut runner, Duration::ZERO, deadline, &mut Bracket::default()).is_err());
    assert!(collect(&mut runner, Duration::from_secs(180), deadline, &mut Bracket::default()).is_err());
    assert!(runner.0.is_empty());
}

#[test]
fn bracket_and_boot_are_required() {
    let mut record = receipt();
    assert!(problems(&record).is_empty());
    record.steps.swap(1, 2);
    assert!(judge_receipt(&record, &installation(&umd())).is_err());
    record.steps.swap(1, 2);
    record.logon.at.boot_id = "another".into();
    assert!(judge_receipt(&record, &installation(&umd())).is_err());
    record.logon.at.boot_id = BOOT.into();
    record.logon.dwm[0].birth = 9;
    assert!(judge_receipt(&record, &installation(&umd())).is_err());
}

#[test]
fn missing_and_zero_are_distinct_and_foreign_counters_cannot_pass() {
    let mut record = receipt();
    record.end.dwm[0].adapters.get_mut(&5).unwrap().engine_time = Some(0);
    assert!(problems(&record)[0].contains("no GPU memory and engine time"));
    record.end.dwm[0].adapters.get_mut(&5).unwrap().engine_time = Some(-1);
    assert!(judge_receipt(&record, &installation(&umd())).is_err());
    record.end.dwm[0].adapters.get_mut(&5).unwrap().engine_time = None;
    assert!(judge_receipt(&record, &installation(&umd())).is_err());
    record.end.dwm[0].adapters.remove(&5);
    assert!(judge_receipt(&record, &installation(&umd())).is_err());
    record.end.dwm[0].adapters.insert(
        5,
        Counters {
            committed: Some(100),
            engine_time: Some(200),
        },
    );
    assert!(problems(&record).is_empty());
    let mut binding = installation(&record.end.dwm[0].modules[0]);
    binding.adapter_luid = None;
    assert!(judge_receipt(&record, &binding).is_err());
}

#[test]
fn persistent_birth_session_shell_and_installed_driver_are_judged() {
    let mut record = receipt();
    record.steps[1].dwm[0].birth += 1;
    record.steps[2].dwm[0].session += 1;
    record.steps[3].taskbar_ms = Some(-1);
    record.steps.remove(4);
    record.end.driver_version = "old".into();
    record.end.problem_code = 43;
    record.end.dwm[0].modules[0].sha256 = "b".repeat(64);
    let diagnostics = problems(&record).join("\n");
    for expected in [
        "first at start",
        "first at search",
        "taskbar did not answer",
        "drag never ran",
        "driver version",
        "problem code 43",
        "has not loaded",
    ] {
        assert!(diagnostics.contains(expected), "{expected}: {diagnostics}");
    }
    record.steps.remove(0);
    assert!(problems(&record).iter().any(|message| message.contains("begin/end")));
    record.end.device_instance = "PCI\\OTHER".into();
    assert!(judge_receipt(&record, &installation(&umd())).is_err());
}

#[test]
fn fault_window_is_inclusive_and_unrelated_crashes_are_retained() {
    let mut record = receipt();
    let other = json!({"app":"LogonUI.exe", "code":"c000027b"});
    for utc in [9, 10, 30, 31] {
        let app = if utc == 10 {
            other.clone()
        } else {
            json!({"app":"DWM.EXE"})
        };
        record.end.application_faults.push(Timed { utc, value: app });
        record.end.system_faults.push(Timed {
            utc,
            value: SystemEvent {
                source: "Display".into(),
                id: 4101,
            },
        });
        record.end.live_kernel_reports.push(Timed {
            utc,
            value: format!("{utc}.dmp"),
        });
    }
    record.end.system_faults.push(Timed {
        utc: 15,
        value: SystemEvent {
            source: "Unrelated".into(),
            id: 4101,
        },
    });
    let verdict = judge_receipt(&record, &installation(&umd())).unwrap();
    assert_eq!(verdict.other_faults, vec![other]);
    assert_eq!(verdict.problems.len(), 5);
    assert!(verdict.problems[0].starts_with("1 DWM fault"));
    for utc in [10, 30] {
        assert!(
            verdict
                .problems
                .contains(&format!("system event Display 4101 at {utc}"))
        );
        assert!(verdict.problems.contains(&format!("live kernel report {utc}.dmp")));
    }
}

#[test]
fn uses_wmi_offset_and_subseconds_for_utc_boot_time() {
    let utc = boot_filetime("20261205084212.123456+000").unwrap();
    assert_eq!(utc, 134_409_337_321_234_560);
    assert_eq!(boot_filetime("20261205104212.123456+120"), Some(utc));
    assert_eq!(boot_filetime("20261205081212.123456-030"), Some(utc));
    assert_eq!(boot_filetime("20261205084212.123456+***"), None);
    assert_eq!(boot_filetime("20260230084212.123456+000"), None);
}

#[test]
fn end_verdict_requires_matching_umd_path() {
    let mut record = receipt();
    record.end.dwm[0].modules[0].path = r"C:\Other\osvgpu-wddm-umd.dll".into();
    assert!(
        problems(&record)
            .iter()
            .any(|message| message.contains("has not loaded"))
    );
}

#[test]
fn end_verdict_requires_matching_umd_digest() {
    let mut record = receipt();
    record.end.dwm[0].modules[0].sha256 = "b".repeat(64);
    assert!(
        problems(&record)
            .iter()
            .any(|message| message.contains("has not loaded"))
    );
}

#[test]
fn end_verdict_requires_matching_driver_version() {
    let mut record = receipt();
    record.end.driver_version = "old".into();
    assert!(
        problems(&record)
            .iter()
            .any(|message| message.contains("driver version"))
    );
}

#[test]
fn end_verdict_requires_zero_problem_code() {
    let mut record = receipt();
    record.end.problem_code = 43;
    assert!(
        problems(&record)
            .iter()
            .any(|message| message.contains("problem code 43"))
    );
}
