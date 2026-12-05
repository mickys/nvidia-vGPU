use rounds_core::manifests::{Reference, TestManifest};
use rounds_core::verdict::{Capture, Status, judge};

const USAGE: &[u8] = include_bytes!("../../../tests/fixtures/pt23-wine-usage.stdout");
const USAGE_ERR: &[u8] = include_bytes!("../../../tests/fixtures/pt23-wine-usage.stderr");
const SETUP: &[u8] = include_bytes!("../../../tests/fixtures/pt23-wine-setup.stdout");
const SETUP_ERR: &[u8] = include_bytes!("../../../tests/fixtures/pt23-wine-setup.stderr");
const SETUP_RESULT: &str = "^RESULT device creation at feature level 11_0 FAIL$";

fn manifest(judged: &[&str]) -> TestManifest {
    let mut manifest: TestManifest = toml::from_str(
        r#"
schema = 1
name = "device"
program = "test_d3d12_device_harness.exe"
profile = "default"
session = "interactive"
reference = "none"
reference_args = []
compare = []
legacy_exit_line = false
precondition = "none"
args = []
expected_exit = 0
timeout_s = 5
risk = "test-only"
judged = []
cards = [465]
cold = false
steps = []
collectors = []
"#,
    )
    .unwrap();
    manifest.judged = judged.iter().map(|pattern| (*pattern).to_string()).collect();
    manifest
}

#[test]
fn recorded_usage_requires_agreement_with_process_exit() {
    let mut manifest = manifest(&["^EXIT 2$"]);
    assert_eq!(judge(&manifest, USAGE, Some(2), None).status, Status::Fail);
    manifest.expected_exit = Some(2);
    let verdict = judge(&manifest, USAGE, Some(2), None);
    assert_eq!(verdict.status, Status::Pass);
    assert!(verdict.exit_line_ok);
    assert_eq!(verdict.judged[0].line, "EXIT 2");
    let wrong = judge(&manifest, USAGE, Some(0), None);
    assert_eq!(wrong.status, Status::Fail);
    assert!(wrong.exit_line_ok);
    assert_eq!(judge(&manifest, USAGE, None, None).status, Status::Fail);
    assert!(judge(&manifest, USAGE, None, None).exit_line_ok);
    assert!(!judge(&manifest, USAGE_ERR, None, None).exit_line_ok);
    assert_eq!(judge(&manifest, USAGE_ERR, Some(2), None).status, Status::Fail);
}

#[test]
fn recorded_setup_result_is_judged_per_line() {
    let mut manifest = manifest(&[SETUP_RESULT, "^EXIT 1$"]);
    manifest.expected_exit = Some(1);
    let crlf_without_final_newline: Vec<_> = SETUP
        .strip_suffix(b"\n")
        .unwrap()
        .split(|&byte| byte == b'\n')
        .collect::<Vec<_>>()
        .join(&b"\r\n"[..]);
    for stdout in [SETUP, &crlf_without_final_newline] {
        let verdict = judge(&manifest, stdout, Some(1), None);
        assert_eq!(verdict.status, Status::Pass);
        assert!(verdict.exit_line_ok);
        assert_eq!(verdict.judged.len(), 2);
    }

    let trailing_diagnostic = [SETUP, SETUP_ERR].concat();
    let verdict = judge(&manifest, &trailing_diagnostic, Some(1), None);
    assert_eq!(verdict.status, Status::Fail);
    assert!(!verdict.exit_line_ok);
    assert!(verdict.unmatched_patterns.is_empty());

    manifest.judged.push("^RESULT second creation PASS$".into());
    let verdict = judge(&manifest, SETUP, Some(1), None);
    assert_eq!(verdict.status, Status::Fail);
    assert_eq!(verdict.unmatched_patterns, ["^RESULT second creation PASS$"]);
}

#[test]
fn byte_matching_and_empty_line_boundaries() {
    let manifest = manifest(&["RESULT bytes$", "^$"]);
    let verdict = judge(&manifest, b"\xffRESULT bytes\r\n\r\nEXIT 0\r\n\n", Some(0), None);
    assert_eq!(verdict.status, Status::Pass);
    assert_eq!(
        verdict.judged.iter().map(|line| line.line.as_str()).collect::<Vec<_>>(),
        ["\u{fffd}RESULT bytes", "", ""]
    );
    assert_eq!(
        judge(&manifest, b"\xffRESULT bytes\nEXIT 0\n", Some(0), None).unmatched_patterns,
        ["^$"]
    );
    assert!(!judge(&manifest, b"EXIT 0\n \n", Some(0), None).exit_line_ok);
    assert!(!judge(&manifest, b"EXIT 0\r\r\n", Some(0), None).exit_line_ok);
}

#[test]
fn legacy_lines_do_not_require_harness_exit() {
    let mut manifest = manifest(&["^PASS$"]);
    assert_eq!(judge(&manifest, b"PASS", Some(0), None).status, Status::Fail);
    manifest.legacy_exit_line = Some(true);
    assert_eq!(judge(&manifest, b"PASS", Some(0), None).status, Status::Pass);
    assert_eq!(judge(&manifest, b"PASS", None, None).status, Status::Fail);
    assert_eq!(judge(&manifest, b"PASS", Some(1), None).status, Status::Fail);
    assert!(judge(&manifest, b"PASS", Some(1), None).exit_line_ok);
    assert!(judge(&manifest, b"PASS", None, None).exit_line_ok);
}

#[test]
fn reference_requires_success_and_compares_complete_ordered_byte_sequences() {
    let mut manifest = manifest(&["^RESULT "]);
    manifest.reference = Reference::Warp;
    manifest.compare.clone_from(&manifest.judged);
    let reference = Capture {
        stdout: b"RESULT A \xff\r\nRESULT B\r\nEXIT 0\r\n",
        stderr: b"RESULT stderr ignored",
        exit_code: Some(0),
    };
    let stdout = b"RESULT A \xff\nRESULT B\nEXIT 0\n";
    let verdict = judge(&manifest, stdout, Some(0), Some(&reference));
    assert_eq!(verdict.status, Status::Pass);
    assert_eq!(verdict.judged[0].reference_line.as_deref(), Some("RESULT A \u{fffd}"));
    assert!(verdict.judged.iter().all(|line| line.ok));

    let different_bytes = b"RESULT A \xfe\nRESULT B\nEXIT 0\n";
    let verdict = judge(&manifest, different_bytes, Some(0), Some(&reference));
    assert_eq!(verdict.status, Status::Fail);
    assert!(!verdict.judged[0].ok);
    assert_eq!(Some(&verdict.judged[0].line), verdict.judged[0].reference_line.as_ref());

    let shorter = b"RESULT A \xff\nEXIT 0\n";
    let verdict = judge(&manifest, shorter, Some(0), Some(&reference));
    assert_eq!(verdict.status, Status::Fail);
    assert!(verdict.judged[0].ok);

    let longer = b"RESULT A \xff\nRESULT B\nRESULT C\nEXIT 0\n";
    let verdict = judge(&manifest, longer, Some(0), Some(&reference));
    assert_eq!(verdict.status, Status::Fail);
    assert!(!verdict.judged[2].ok);
    assert_eq!(verdict.judged[2].reference_line, None);

    let reversed = b"RESULT B\nRESULT A \xff\nEXIT 0";
    let verdict = judge(&manifest, reversed, Some(0), Some(&reference));
    assert_eq!(verdict.status, Status::Fail);
    assert!(verdict.judged.iter().all(|line| !line.ok));

    let missing_lines = Capture {
        stdout: b"EXIT 0\n",
        ..reference
    };
    let bad_exit = Capture {
        exit_code: Some(1),
        ..reference
    };
    for capture in [None, Some(&missing_lines), Some(&bad_exit)] {
        assert_eq!(judge(&manifest, stdout, Some(0), capture).status, Status::Infra);
    }

    manifest.compare.clear();
    assert_eq!(
        judge(&manifest, stdout, Some(0), Some(&missing_lines)).status,
        Status::Infra
    );
    let verdict = judge(&manifest, different_bytes, Some(0), Some(&reference));
    assert_eq!(verdict.status, Status::Pass);
    assert!(
        verdict
            .judged
            .iter()
            .all(|line| line.ok && line.reference_line.is_none())
    );
}
