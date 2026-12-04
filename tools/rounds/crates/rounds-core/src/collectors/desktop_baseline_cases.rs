use super::*;

#[derive(Deserialize)]
struct Clock {
    timing: Timing,
    offset_ms: f64,
}

macro_rules! boot_case {
    ($name:ident) => {
        #[test]
        fn $name() {
            macro_rules! fixture {
                ($file:literal) => {
                    include_str!(concat!(
                        "../../../../tests/fixtures/collectors/desktop_baseline/",
                        stringify!($name),
                        "/",
                        $file
                    ))
                };
            }
            let Clock { timing, offset_ms } = serde_json::from_str(fixture!("timing.json")).unwrap();
            let events = serde_json::from_str(fixture!("events.json")).unwrap();
            let summary = collect(Input {
                slot: "c01",
                config: "stock",
                package_sha256: None,
                first_boot: BootInput {
                    timing: &timing,
                    events: &events,
                    offset_ms,
                },
                measured_boot: BootInput {
                    timing: &timing,
                    events: &events,
                    offset_ms,
                },
                desktop: &jsonl(fixture!("boot-desktop.jsonl").as_bytes()).unwrap(),
                system: &jsonl(fixture!("boot-system.jsonl").as_bytes()).unwrap(),
                load_desktop: &jsonl(fixture!("load.jsonl").as_bytes()).unwrap(),
                load_system: &jsonl(fixture!("load-system.jsonl").as_bytes()).unwrap(),
                presents: fixture!("presents.txt"),
                load_gpu: &serde_json::from_str::<Vec<(f64, f64)>>(fixture!("gpu.json")).unwrap(),
                after_load_events: &events,
            })
            .map(|output| serde_json::to_value(output).unwrap())
            .unwrap();
            let expected: Value = serde_json::from_str(fixture!("expected-summary.json")).unwrap();
            compare(&summary, &expected, "summary");
        }
    };
}

boot_case!(boot1);
boot_case!(boot2);
boot_case!(boot3);

// Python can preserve integer spelling through round(value, 1). Compare JSON numbers
// by value, and compare the entire object shape and all array ordering.
fn compare(actual: &Value, expected: &Value, path: &str) {
    match (actual, expected) {
        (Value::Object(actual), Value::Object(expected)) => {
            assert_eq!(
                actual.keys().collect::<Vec<_>>(),
                expected.keys().collect::<Vec<_>>(),
                "{path}"
            );
            for (key, value) in expected {
                compare(&actual[key], value, &format!("{path}.{key}"));
            }
        }
        (Value::Array(actual), Value::Array(expected)) => {
            assert_eq!(actual.len(), expected.len(), "{path}");
            for (index, (actual, expected)) in actual.iter().zip(expected).enumerate() {
                compare(actual, expected, &format!("{path}[{index}]"));
            }
        }
        (Value::Number(actual), Value::Number(expected)) if actual.is_f64() != expected.is_f64() => {
            assert_eq!(actual.as_f64(), expected.as_f64(), "{path}");
        }
        _ => assert_eq!(actual, expected, "{path}"),
    }
}

#[test]
fn extreme_load_ticks_and_cpu_totals() {
    let desktop = jsonl(
        br#"{"utc":-9223372036854775808,"event":"phase","edge":"begin","name":"idle","dwm_pid":[1184]}
{"utc":9223372036854775807,"event":"phase","edge":"end","name":"idle"}"#
            .as_slice(),
    )
    .unwrap();
    let system = [i64::MIN, i64::MAX].map(|utc| SystemRow {
        utc,
        interval_ms: u64::MAX,
        cpu_percent: Some(50.0),
        disk_busy_percent: None,
        dwm_ms: u64::MAX,
        explorer_ms: u64::MAX,
        dwm_pids: None,
        top_ms: vec![("dwm".to_owned(), u64::MAX)],
    });
    let presents = format!("dwm.exe 1184 {0} {0}\ndwm.exe 1184 {1} {1}", i64::MIN, i64::MAX);
    let load = summarise_load(&desktop, &[], &presents, &system).unwrap();
    let phase = load["idle"].phase.as_ref().unwrap();
    assert_eq!(phase.seconds, rounded(u64::MAX as f64 / 1000.0));
    assert_eq!(
        phase.presents["dwm"].frame_ms_max,
        Some(rounded(u64::MAX as f64 / 10000.0))
    );
    let cpu = phase.cpu.as_ref().unwrap();
    assert_eq!(cpu.dwm_percent_of_one_cpu, 100.0);
    assert_eq!(cpu.explorer_percent_of_one_cpu, 100.0);
    assert_eq!(
        cpu.top_cpu_s["dwm"],
        rounded((2 * u128::from(u64::MAX)) as f64 / 1000.0)
    );

    let timing = Timing {
        start: 0.0,
        start_to_agent_s: 0.0,
        samples: vec![],
    };
    let events = serde_json::from_str(include_str!(
        "../../../../tests/fixtures/collectors/desktop_baseline/boot1/events.json"
    ))
    .unwrap();
    let boot = summarise_boot(&timing, &events, &[], &system, 0.0);
    assert_eq!(
        boot.sampled_seconds,
        ((2 * u128::from(u64::MAX)) as f64 / 1000.0).round_ties_even() as u64
    );
}

#[test]
fn separate_first_measured_and_after_load_inputs() {
    macro_rules! fixture {
        ($name:literal) => {
            include_str!(concat!(
                "../../../../tests/fixtures/collectors/desktop_baseline/",
                $name
            ))
        };
    }

    let first: Clock = serde_json::from_str(fixture!("boot1/timing.json")).unwrap();
    let first_events = serde_json::from_str(fixture!("boot1/events.json")).unwrap();
    let measured: Clock = serde_json::from_str(fixture!("boot2/timing.json")).unwrap();
    let measured_events = serde_json::from_str(fixture!("boot2/events.json")).unwrap();
    let mut after_load: Events = serde_json::from_str(fixture!("boot3/events.json")).unwrap();
    after_load.bugchecks = 3;
    after_load.display_modules = vec!["after-load.dll".to_owned()];

    let summary = collect(Input {
        slot: "c01",
        config: "stock",
        package_sha256: None,
        first_boot: BootInput {
            timing: &first.timing,
            events: &first_events,
            offset_ms: first.offset_ms,
        },
        measured_boot: BootInput {
            timing: &measured.timing,
            events: &measured_events,
            offset_ms: measured.offset_ms + 500.0,
        },
        desktop: &[],
        system: &[],
        load_desktop: &[],
        load_system: &[],
        presents: "",
        load_gpu: &[],
        after_load_events: &after_load,
    })
    .unwrap();
    assert_eq!(summary.first_boot.start_to_logon_s, Some(20.1));
    assert_eq!(summary.boot.start_to_logon_s, Some(21.1));
    assert_eq!(summary.bugchecks_after_load, 3);
    assert_eq!(summary.dwm_modules_after_load, ["after-load.dll"]);
}
