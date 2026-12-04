use super::*;
use crate::collectors::tests::{named_cases, replay_named};
use serde::Deserialize;
use serde_json::Value;

#[derive(Deserialize)]
struct Case {
    case: String,
    #[serde(flatten)]
    input: RecordedInput,
}

#[derive(Deserialize)]
struct CliResult {
    rc: u8,
    stdout: String,
    stderr: String,
    stderr_prefix: Option<String>,
}

impl CliResult {
    fn check(self, actual: Result<Output, InvalidTrace>) {
        match actual {
            Ok(report) => {
                assert_eq!(self.rc, 0, "legacy stderr: {}", self.stderr);
                assert_eq!(report.legacy_bytes(), self.stdout.into_bytes());
            }
            Err(error) => {
                assert_eq!(self.rc, 2, "{error:?}");
                assert!(self.stdout.is_empty());
                let stderr = error.legacy_stderr();
                if let Some(prefix) = self.stderr_prefix {
                    // JSON parser diagnostics differ after the CLI's common error prefix.
                    assert!(!prefix.is_empty() && self.stderr.starts_with(&prefix));
                    assert!(stderr.starts_with(prefix.as_bytes()), "{error:?}");
                } else {
                    assert_eq!(stderr, self.stderr.into_bytes());
                }
            }
        }
    }
}

#[derive(Deserialize)]
#[serde(tag = "kind", rename_all = "snake_case")]
enum RecordedInput {
    Ingest {
        meta: Value,
        lines: Vec<String>,
        ci: Vec<String>,
        expected: Value,
        pid: u64,
        image: String,
        session: u64,
        output: Option<Value>,
        error: Option<String>,
    },
    Cli {
        files: BTreeMap<String, String>,
        #[serde(flatten)]
        result: CliResult,
    },
    Native {
        lines: Vec<String>,
        records: Vec<String>,
        output: Option<u64>,
        error: Option<String>,
    },
    NativeCli {
        meta: String,
        mode: String,
        records: String,
        digest: String,
        #[serde(flatten)]
        result: CliResult,
    },
}

fn decode_hex(text: &str) -> Vec<u8> {
    (0..text.len())
        .step_by(2)
        .map(|offset| u8::from_str_radix(&text[offset..offset + 2], 16).unwrap())
        .collect()
}

#[test]
fn kernel_record_count_mismatch() {
    replay(
        include_str!("../../../../tests/fixtures/collectors/browser_etw/pt35-3-cases.jsonl"),
        "kernel_record_count_mismatch",
    );
}

fn replay_bom(name: &str) {
    replay(
        include_str!("../../../../tests/fixtures/collectors/browser_etw/pt35-4-cases.jsonl"),
        name,
    );
}

named_cases!(replay_bom;
    capture_json_doubled_bom,
    ci_xml_doubled_bom,
    native_headers_doubled_bom,
    native_payload_doubled_bom,
);

fn replay_existing(name: &str) {
    replay(
        include_str!("../../../../tests/fixtures/collectors/browser_etw/cases.jsonl"),
        name,
    );
}

fn replay(cases: &str, name: &str) {
    replay_named(
        cases,
        name,
        |case: &Case| &case.case,
        |case| match case.input {
            RecordedInput::Ingest {
                mut meta,
                lines,
                ci,
                expected,
                pid,
                image,
                session,
                output,
                error,
            } => {
                let base = tests::input();
                let kernel = lines.join("\n");
                let ci = ci.join("\n");
                // The old Ingest helper bypasses the file transport. Bind its rows to the
                // same raw fixture inputs as the CLI and omit these bindings in the comparison.
                let bindings = [
                    ("etl_sha256", base.kernel_etl),
                    ("ci_evtx_sha256", base.ci_evtx),
                    ("kernel_sha256", kernel.as_bytes()),
                    ("ci_sha256", ci.as_bytes()),
                ];
                for (key, bytes) in bindings {
                    meta[key] = digest(bytes).into();
                }
                let actual = collect(Input {
                    metadata: &meta.to_string(),
                    kernel_xml: kernel.as_bytes(),
                    ci_xml: ci.as_bytes(),
                    expected: &expected.to_string(),
                    root_pid: pid,
                    browser_image: &image,
                    session,
                    ..base
                });
                match (output, error) {
                    (Some(expected), None) => {
                        let mut actual = serde_json::to_value(actual.unwrap()).unwrap();
                        for (key, _) in bindings {
                            actual["capture"].as_object_mut().unwrap().remove(key);
                        }
                        assert_eq!(actual, expected);
                    }
                    (None, Some(error)) => assert_eq!(actual.unwrap_err().0, error),
                    _ => panic!("missing legacy result for {name}"),
                }
            }
            RecordedInput::Cli { files, result } => {
                let files: BTreeMap<_, _> = files
                    .into_iter()
                    .map(|(key, value)| (key, decode_hex(&value)))
                    .collect();
                result.check(collect(Input {
                    metadata: std::str::from_utf8(&files["capture.json"]).unwrap(),
                    expected: std::str::from_utf8(&files["expected.json"]).unwrap(),
                    kernel_etl: &files["kernel.etl"],
                    ci_evtx: &files["ci.evtx"],
                    kernel_xml: &files["kernel.xml.txt"],
                    ci_xml: &files["ci.xml.txt"],
                    ..tests::input()
                }));
            }
            RecordedInput::Native {
                lines,
                records,
                output,
                error,
            } => {
                let lines: Vec<_> = lines.iter().map(String::as_str).collect();
                let records: Vec<_> = records.iter().map(String::as_str).collect();
                let actual = events(&lines, "test-host", 0, &mut BTreeSet::new(), true)
                    .and_then(|events| verify_native(&events, &records, true, output.unwrap_or(1)));
                match (output, error) {
                    (Some(_), None) => actual.unwrap(),
                    (None, Some(error)) => assert_eq!(actual.unwrap_err().0, error),
                    _ => panic!("missing legacy result for {name}"),
                }
            }
            RecordedInput::NativeCli {
                meta,
                mode,
                records,
                digest,
                result,
            } => {
                let records = records.as_bytes();
                let sha256 = &digest;
                let native = match mode.as_str() {
                    "payload" => NativeReplay::Payload { records, sha256 },
                    "headers" => NativeReplay::Headers { records, sha256 },
                    _ => panic!("unknown native mode: {mode}"),
                };
                result.check(collect(Input {
                    metadata: &meta,
                    kernel_xml: include_bytes!("../../../../tests/fixtures/collectors/browser_etw/native.xml-lines"),
                    native: Some(native),
                    ..tests::input()
                }));
            }
        },
    );
}

named_cases!(replay_existing;
    test_short_lived_reused_pid_in_unordered_export,
    test_image_birth_evidence,
    test_partial_boundary_blocks_pid_attribution,
    test_partial_root_boundary_cuts_off_parent_attribution,
    test_scope_metadata_and_mixed_boot,
    test_raw_unsigned_exit_and_reused_pid,
    test_missing_invalid_and_conflicting_creation_exits,
    test_missing_start_and_stop_are_not_lifetimes,
    test_raw_substitution_and_counter_mismatch_fail_closed,
    test_opt_in_tdh_payload_identity,
    test_lost_trace_fails_closed,
    test_overlapping_identity_fails_closed,
);

fn replay_pt35_488(name: &str) {
    replay(
        include_str!("../../../../tests/fixtures/collectors/browser_etw/pt35-488-cases.jsonl"),
        name,
    );
}

named_cases!(replay_pt35_488;
    native_header_count_precedes_export_count,
);
