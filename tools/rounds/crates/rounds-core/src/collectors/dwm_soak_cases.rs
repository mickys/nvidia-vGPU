use super::{Verdict, judge, parse_steps};
use crate::collectors::tests::{named_cases, replay_named};
use serde::Deserialize;
use serde_json::Value;

const CASES: &str = include_str!("../../../../tests/fixtures/guest/dwm-soak.jsonl");

#[derive(Deserialize)]
struct Recording {
    name: String,
    #[serde(flatten)]
    input: Input,
}

#[derive(Deserialize)]
#[serde(untagged)]
enum Input {
    Judge {
        record: Value,
        expect_version: Option<String>,
        outcome: (Vec<String>, Vec<Value>),
        input_unchanged: bool,
    },
    Parse {
        text: String,
        steps: Vec<Value>,
    },
}

fn replay(name: &str) {
    replay_named(
        CASES,
        name,
        |case: &Recording| &case.name,
        |case| match case.input {
            Input::Judge {
                record,
                expect_version,
                outcome: (problems, other_faults),
                input_unchanged,
            } => {
                let before = record.clone();
                assert_eq!(
                    judge(&record, expect_version.as_deref()).unwrap(),
                    Verdict { problems, other_faults }
                );
                assert_eq!(record == before, input_unchanged);
            }
            Input::Parse { text, steps } => assert_eq!(parse_steps(&text).unwrap(), steps),
        },
    );
}

named_cases!(replay;
    test_stable_hardware_dwm_passes,
    test_powershell_single_element_arrays,
    test_restart_between_steps_fails,
    test_reused_pid_with_new_start_time_fails,
    test_missing_dwm_fails,
    test_warp_only_dwm_fails,
    test_loaded_but_idle_adapter_fails,
    test_dwm_fault_fails_even_with_one_process,
    test_other_faults_are_reported_not_gated,
    test_display_timeout_and_live_report_fail,
    test_shell_use_must_run_and_succeed,
    test_hung_taskbar_fails_while_dwm_looks_healthy,
    test_driver_state_and_version,
    test_original_is_not_modified,
    test_shell_log_lines_with_byte_order_mark,
    isolated_missing_umd,
    isolated_zero_memory,
    isolated_wrong_adapter,
    no_taskbar_window,
    duplicate_process,
);
