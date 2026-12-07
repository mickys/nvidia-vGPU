use super::*;

macro_rules! fixture {
    ($file:literal) => {
        include_str!(concat!("../../../../tests/fixtures/collectors/boot_gap/", $file))
    };
}

#[test]
fn replays_legacy_boot_gap_summary() {
    let first = serde_json::from_str(fixture!("boot1-guest.json")).unwrap();
    let second = serde_json::from_str(fixture!("boot2-guest.json")).unwrap();
    let boot1 = || Boot {
        label: "boot1",
        host_log: fixture!("boot1-host.log"),
        guest: &first,
        offset_ms: 20.0,
    };
    let boot2 = || Boot {
        label: "boot2",
        host_log: fixture!("boot2-host.log"),
        guest: &second,
        offset_ms: 20.0,
    };
    let expected: Value = serde_json::from_str(fixture!("legacy.json")).unwrap();
    assert_eq!(json!(summarise(None, [boot1(), boot2()]).unwrap()), expected);
    let summary = summarise(Some(boot1()), [boot2()]).unwrap();
    assert_eq!(summary.boots.len(), 2);
    assert!(!summary.median.contains_key("driver_entry"));
    assert_eq!(summary.range["start_device_s"], [0.14, 0.14]);
}
