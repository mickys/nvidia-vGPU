use super::*;
use std::cell::RefCell;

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
    let result = collect(
        &mut runner,
        Duration::from_secs(180),
        Instant::now() + Duration::from_secs(200),
    )
    .unwrap();
    assert_eq!(runner.0, ["boot", "logon", "exercise", "end"]);
    result
}

fn problems(receipt: &Receipt) -> Vec<String> {
    judge_receipt(receipt, &installation(&umd())).unwrap().problems
}

#[test]
fn shell_budget_must_fit_before_starting_any_runner_action() {
    let mut runner = FakeConsole::default();
    let deadline = Instant::now() + Duration::from_secs(60);
    assert!(collect(&mut runner, Duration::ZERO, deadline).is_err());
    assert!(collect(&mut runner, Duration::from_secs(180), deadline).is_err());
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

fn result(id: &str, status: Status) -> Vec<u8> {
    let mut document: Document =
        serde_json::from_str(include_str!("../../../../../../tests/fixtures/results/run.json")).unwrap();
    document.job_id = id.into();
    document.status = status;
    document.exit_code = status.exit_code();
    serde_json::to_vec(&document).unwrap()
}

#[test]
fn caller_reads_three_distinct_cold_job_results_in_order() {
    let runs = Path::new("tmp/runs");
    let calls = RefCell::new(Vec::new());
    let ids = (1..=3)
        .map(|n| format!("run-20261205T010101Z-{n:08x}"))
        .collect::<Vec<_>>();
    for middle in [Status::Pass, Status::Fail, Status::Infra] {
        calls.borrow_mut().clear();
        let results = RefCell::new(Vec::new());
        let report = qualify(
            runs,
            "tree",
            "dwm-soak.toml",
            |args| {
                assert_eq!(args, ["run", "tree", "--tests", "dwm-soak.toml", "--cold"]);
                let mut trace = calls.borrow_mut();
                let index = trace.len() / 2;
                trace.push("submit");
                let mut record = receipt();
                if index == 1 {
                    record.end.dwm[0].adapters.get_mut(&5).unwrap().engine_time = match middle {
                        Status::Pass => Some(200),
                        Status::Fail => Some(0),
                        Status::Infra => None,
                        other => panic!("unexpected fixture status {other:?}"),
                    };
                }
                let status = match judge_receipt(&record, &installation(&umd())) {
                    Ok(verdict) if verdict.problems.is_empty() => Status::Pass,
                    Ok(_) => Status::Fail,
                    Err(_) => Status::Infra,
                };
                results.borrow_mut().push(result(&ids[index], status));
                Ok(ids[index].clone())
            },
            |path| {
                let mut trace = calls.borrow_mut();
                let index = trace.len() / 2;
                assert_eq!(path, runs.join(&ids[index]).join("result.json"));
                trace.push("read");
                Ok(results.borrow()[index].clone())
            },
        );
        assert_eq!(*calls.borrow(), ["submit", "read", "submit", "read", "submit", "read"]);
        assert_eq!(
            report.boots.each_ref().map(|boot| boot.as_ref().unwrap().status),
            [Status::Pass, middle, Status::Pass]
        );
        assert_eq!(report.passed(), middle == Status::Pass);
    }
}

#[test]
fn caller_rejects_reused_job_and_substituted_result() {
    let mut ids = [
        "run-20261205T010101Z-00000001",
        "run-20261205T010101Z-00000001",
        "run-20261205T010101Z-00000002",
    ]
    .into_iter();
    let report = qualify(
        Path::new("tmp/runs"),
        "tree",
        "dwm-soak.toml",
        |_| Ok(ids.next().unwrap().into()),
        |_| Ok(result("run-20261205T010101Z-00000003", Status::Pass)),
    );
    assert!(
        report.boots[0]
            .as_ref()
            .unwrap_err()
            .to_string()
            .contains("does not belong")
    );
    assert!(report.boots[1].as_ref().unwrap_err().to_string().contains("reused"));
    assert!(!report.passed());
}

#[test]
fn caller_rejects_an_invalid_result_envelope() {
    let mut ids = (1..=3).map(|n| format!("run-20261205T010101Z-{n:08x}"));
    let report = qualify(
        Path::new("tmp/runs"),
        "tree",
        "dwm-soak.toml",
        |_| Ok(ids.next().unwrap()),
        |path| {
            let id = path.parent().unwrap().file_name().unwrap().to_str().unwrap();
            let mut document: Value = serde_json::from_slice(&result(id, Status::Pass)).unwrap();
            document["exit_code"] = json!(1);
            Ok(serde_json::to_vec(&document).unwrap())
        },
    );
    assert!(
        report
            .boots
            .iter()
            .all(|boot| boot.as_ref().unwrap_err().to_string().contains("result envelope"))
    );
}
