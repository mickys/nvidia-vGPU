use super::*;
use crate::collectors::tests::{named_cases, replay_named};
use serde::Deserialize;

const CASES: &str = include_str!("../../../../tests/fixtures/collectors/desktop_paint_recovery/cases.jsonl");

#[derive(Deserialize)]
struct Case {
    name: String,
    input: String,
    expected: serde_json::Value,
    exit_code: u8,
    consumed: u64,
}

fn replay(name: &str) {
    replay_named(
        CASES,
        name,
        |case: &Case| &case.name,
        |case| {
            let mut source = io::Cursor::new(case.input.as_bytes());
            let status = case.expected["process_status"].as_i64().unwrap();
            let actual = collect(&mut source, status).unwrap();
            assert_eq!(serde_json::to_value(&actual).unwrap(), case.expected);
            assert_eq!(actual.legacy_exit_code(), case.exit_code);
            assert_eq!(source.position(), case.consumed);
        },
    );
}

named_cases!(replay;
    test_complete_and_empty,
    test_every_torn_second_frame,
    test_malformed_order_stops_at_first_error,
    test_oversized_line_read_is_bounded,
    test_exit_status_is_independent_of_recovered_pairs,
);

#[test]
fn qualification_receipts() {
    #[derive(Deserialize)]
    struct Receipt {
        name: String,
        input: String,
        process_status: i64,
        task_result: i64,
        watchdog_expired: bool,
        probe_error: bool,
        evidence_valid: bool,
        expected: u8,
    }
    let cases = include_str!("../../../../tests/fixtures/collectors/desktop_paint_recovery/qualification.jsonl");
    for receipt in crate::collectors::tests::recordings::<Receipt>(cases) {
        let recovery = collect(receipt.input.as_bytes(), receipt.process_status).unwrap();
        let actual = qualification_exit_code(Qualification {
            evidence_valid: receipt.evidence_valid,
            watchdog_expired: receipt.watchdog_expired,
            task_result: receipt.task_result,
            probe_error: receipt.probe_error,
            recovery: Some(&recovery),
        });
        assert_eq!(actual, receipt.expected, "{}", receipt.name);
    }
}
