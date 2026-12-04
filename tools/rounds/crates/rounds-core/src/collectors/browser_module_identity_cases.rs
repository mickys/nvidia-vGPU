use super::*;
use crate::collectors::tests::{named_cases, replay_named};
use serde::Deserialize;
use serde_json::Value;

#[derive(Deserialize)]
struct Case {
    case: String,
    bundle: Value,
    ci: Vec<String>,
    output: Option<Value>,
    error: Option<String>,
}

fn replay(name: &str) {
    replay_named(
        include_str!("../../../../tests/fixtures/collectors/browser_module_identity/cases.jsonl"),
        name,
        |case: &Case| &case.case,
        |case| {
            let actual = collect(Input {
                bundle: &case.bundle.to_string(),
                ci_xml_lines: Some(&case.ci.join("\n")),
            });
            match (case.output, case.error) {
                (Some(output), None) => assert_eq!(serde_json::to_value(actual.unwrap()).unwrap(), output),
                (None, Some(error)) => assert_eq!(actual.unwrap_err().0, error),
                _ => panic!("missing legacy result for {name}"),
            }
        },
    );
}

named_cases!(replay;
    test_load_and_disk_remain_distinct,
    test_distinct_directory_with_ligature,
    test_wrong_volume_and_disk_hash,
    test_wrong_image_and_outside_process_window,
    test_ambiguous_pid_and_multiple_module_paths,
    test_ci_deny_and_signature_activity,
    test_explicit_mixed_boot_rejected,
    test_missing_birth_stop_and_overlapping_lifetimes,
    test_live_snapshot_requires_birth_for_lifetime,
    test_birth_mismatch_is_unattributed,
    test_observation_span_keeps_weaker_label,
    test_alternate_path_and_hash_scope,
    test_wrong_path_same_basename_never_expected_file_denial,
    test_ci_bound_export_preserved_and_mismatch_rejected,
    test_known_incomplete_trace_cannot_supply_lifetime,
    test_traced_boundary_tick_and_birth_key,
    test_ci_activity_collision_and_known_loss,
);
