use super::*;
use serde_json::json;

const INSTANCE: &str = r"PCI\VEN_10DE&DEV_26B1\device";

fn inventory(version: Value, problem: Value) -> Value {
    json!({"adapters":[
        {"instance_id":format!("{INSTANCE}0"),"driver_version":"other","problem_code":0},
        {"instance_id":INSTANCE,"driver_version":version,"problem_code":problem},
    ]})
}

#[test]
fn end_requires_exact_instance() {
    let inventory = inventory(json!("1.2.3.4"), json!(43));
    assert!(installed_driver(&inventory, r"PCI\VEN_10DE&DEV_26B1").is_err());
    assert_eq!(
        installed_driver(&inventory, &INSTANCE.to_ascii_lowercase()).unwrap(),
        (INSTANCE, "1.2.3.4", 43)
    );
}

#[test]
fn end_requires_driver_version() {
    for version in [Value::Null, json!("")] {
        assert!(installed_driver(&inventory(version, json!(0)), INSTANCE).is_err());
    }
}

#[test]
fn end_requires_problem_code() {
    for code in [Value::Null, json!("0"), json!(-1), json!(u64::MAX)] {
        assert!(installed_driver(&inventory(json!("1.2.3.4"), code), INSTANCE).is_err());
    }
}

#[test]
fn end_rejects_future_boot_start() {
    let boot = 134_409_337_321_234_560;
    assert!(boot_utc(boot, boot).is_ok());
    assert!(boot_utc(boot, boot - 1).is_err());
}

#[test]
fn end_checks_dwm_image() {
    assert!(dwm_birth(r"C:\Windows\System32\dwm.exe.old", 123, 0).is_err());
}

#[test]
fn end_checks_dwm_live_identity() {
    assert!(dwm_birth(r"C:\Windows\System32\dwm.exe", 123, 124).is_err());
}

#[test]
fn end_matches_wmi_precision_for_dwm_identity() {
    assert_eq!(dwm_birth(r"C:\Windows\System32\DWM.EXE", 123, 0).unwrap(), 120);
}

#[test]
fn end_checks_module_process_birth() {
    assert!(verify_module_birth(123, 120).is_ok());
    assert!(verify_module_birth(133, 120).is_err());
}

#[test]
fn end_checks_module_process_exit() {
    assert!(verify_module_live(258).is_ok());
    assert!(verify_module_live(0).is_err());
}

#[test]
fn end_checks_module_basename() {
    assert!(is_umd(r"C:\Windows\System32\OSVGPU-WDDM-UMD.DLL").unwrap());
    assert!(!is_umd(r"C:\Windows\System32\osvgpu-wddm-umd.dll.old").unwrap());
    assert!(is_umd("").is_err());
}

#[test]
fn end_filters_live_report_timestamp() {
    let bracket = 10..=20;
    let reports = [9, 10, 20, 21]
        .into_iter()
        .filter_map(|utc| live_report(format!("{utc}.dmp"), utc, &bracket))
        .map(|report| report.utc)
        .collect::<Vec<_>>();
    assert_eq!(reports, [10, 20]);
}
