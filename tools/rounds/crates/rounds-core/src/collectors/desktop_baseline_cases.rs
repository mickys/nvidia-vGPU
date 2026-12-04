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
