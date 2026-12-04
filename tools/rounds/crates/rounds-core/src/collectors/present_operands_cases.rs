use super::*;
use crate::collectors::tests::{named_cases, replay_named};
use serde::Deserialize;

#[derive(Deserialize)]
struct Case {
    case: String,
    #[serde(flatten)]
    input: RecordedInput,
}

#[derive(Deserialize)]
#[serde(tag = "kind", rename_all = "snake_case")]
enum RecordedInput {
    Cli {
        markers: Vec<u8>,
        records: Vec<u8>,
        rc: u8,
        stdout: String,
        stderr: String,
    },
    Events {
        lines: Vec<String>,
        output: Option<Value>,
        error: Option<String>,
    },
    Ledger {
        lines: Vec<String>,
        output: Value,
    },
}

#[test]
fn cr_only_export() {
    replay(
        include_str!("../../../../tests/fixtures/collectors/present_operands/pt35-3-cases.jsonl"),
        "cr_only_export",
    );
}

fn replay_existing(name: &str) {
    replay(
        include_str!("../../../../tests/fixtures/collectors/present_operands/cases.jsonl"),
        name,
    );
}

fn replay(cases: &str, name: &str) {
    replay_named(
        cases,
        name,
        |case: &Case| &case.case,
        |case| match case.input {
            RecordedInput::Cli {
                markers,
                records,
                rc,
                stdout,
                stderr,
            } => {
                let actual = collect(Input {
                    markers: &markers,
                    records: &records,
                });
                match actual {
                    Ok(report) => {
                        assert_eq!(rc, 0);
                        assert_eq!(report.legacy_bytes(), stdout.into_bytes());
                    }
                    Err(error) => {
                        assert_eq!(rc, 2, "{error:?}");
                        assert_eq!(String::from_utf8(error.legacy_stderr()).unwrap(), stderr);
                    }
                }
            }
            RecordedInput::Events { lines, output, error } => {
                let actual = read_events(&lines.iter().map(String::as_str).collect::<Vec<_>>());
                match (output, error) {
                    (Some(output), None) => assert_eq!(serde_json::to_value(actual.unwrap()).unwrap(), output),
                    (None, Some(error)) => assert_eq!(actual.unwrap_err().0, error),
                    _ => panic!("missing legacy result for {name}"),
                }
            }
            RecordedInput::Ledger { lines, output } => {
                let events = read_events(&lines.iter().map(String::as_str).collect::<Vec<_>>()).unwrap();
                assert_eq!(serde_json::to_value(allocation_lifetimes(&events)).unwrap(), output);
            }
        },
    );
}

named_cases!(replay_existing;
    test_cli_decodes_bom_inputs_and_rejects_bad_or_incomplete_exports,
    test_historical_v1_is_unscoped_and_excluded_from_ledger,
    test_version_discrimination_fails_closed,
    test_open_close_and_adapter_scope,
    test_repeated_and_missing_ids_fail_closed,
    test_malformed_close_preserves_live_identity,
);

fn replay_pt35_488(name: &str) {
    replay(
        include_str!("../../../../tests/fixtures/collectors/present_operands/pt35-488-cases.jsonl"),
        name,
    );
}

named_cases!(replay_pt35_488;
    tab_is_not_line_boundary,
    unit_separator_is_word_whitespace,
    empty_record_line_is_counted,
);
