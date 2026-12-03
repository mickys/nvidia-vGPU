use rounds_core::windows_version::{ResourceKind, check_version, inf_file_version, resource_script, stage_inf};

macro_rules! fixture {
    ($name:literal) => {
        include_str!(concat!("../../../tests/fixtures/windows-version/", $name))
    };
}

#[test]
fn legacy_generator_preserves_default_and_derives_all_resources() {
    let authored = fixture!("authored.inf");
    assert_eq!(stage_inf(authored, None).unwrap(), fixture!("default.inf"));
    let version = inf_file_version(authored).unwrap();
    for (kind, expected) in [
        (ResourceKind::Kmd, fixture!("default.kmd")),
        (ResourceKind::Umd, fixture!("default.umd")),
        (ResourceKind::Wgl, fixture!("default.wgl")),
    ] {
        assert_eq!(resource_script(kind, version), expected);
    }
    let trial = stage_inf(authored, Some("12/03/2026,2026.12.3.20000")).unwrap();
    assert_eq!(trial, fixture!("trial.inf"));
    assert_eq!(
        resource_script(ResourceKind::Kmd, inf_file_version(&trial).unwrap()),
        fixture!("trial.kmd")
    );
}

#[test]
fn legacy_checker_accepts_match_and_reports_mismatch() {
    let rc = fixture!("trial.windres");
    let version = check_version(fixture!("trial.inf"), rc).unwrap();
    assert_eq!(
        format!("Verified matching INF and SYS version {version}\n"),
        fixture!("check.stdout")
    );
    let error = check_version(fixture!("authored.inf"), rc).unwrap_err();
    assert_eq!(format!("trial.sys: {error}\n"), fixture!("mismatch.stderr"));
    let mismatch_after_match = format!("{rc}\n FILEVERSION 2026,12,3,20001\n");
    assert!(check_version(fixture!("trial.inf"), &mismatch_after_match).is_err());
    assert!(check_version(fixture!("trial.inf"), "").is_err());
    assert!(inf_file_version(&fixture!("trial.inf").repeat(2)).is_err());
    assert!(stage_inf(fixture!("trial.inf"), Some("12/03/2026,2026.12.3.65536")).is_err());
}
