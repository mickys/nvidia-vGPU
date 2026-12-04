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

#[derive(Deserialize)]
struct CliCase {
    case: String,
    bundle_text: String,
    ci_text: String,
    rc: u8,
    stdout: String,
    stderr: String,
    stderr_prefix: Option<String>,
}

fn replay_cli_fixture(cases: &str, name: &str) {
    replay_named(
        cases,
        name,
        |case: &CliCase| &case.case,
        |case| match collect(Input {
            bundle: &case.bundle_text,
            ci_xml_lines: Some(&case.ci_text),
        }) {
            Ok(output) => {
                assert_eq!(case.rc, 0, "legacy stderr: {}", case.stderr);
                assert_eq!(output.legacy_bytes(), case.stdout.into_bytes());
                assert!(case.stderr.is_empty());
            }
            Err(error) => {
                assert_eq!(case.rc, 2, "{error:?}");
                assert!(case.stdout.is_empty());
                let stderr = error.legacy_stderr();
                if let Some(prefix) = case.stderr_prefix {
                    assert!(!prefix.is_empty() && case.stderr.starts_with(&prefix));
                    assert!(stderr.starts_with(prefix.as_bytes()), "{error:?}");
                } else {
                    assert_eq!(stderr, case.stderr.into_bytes());
                }
            }
        },
    );
}

named_cases!(replay_pt35_3;
    ci_xml_unicode_line_separator,
    module_load_at_process_end,
);

fn replay_pt35_3(name: &str) {
    replay_cli_fixture(
        include_str!("../../../../tests/fixtures/collectors/browser_module_identity/pt35-3-cases.jsonl"),
        name,
    );
}

fn replay_pt35_4(name: &str) {
    replay_cli_fixture(
        include_str!("../../../../tests/fixtures/collectors/browser_module_identity/pt35-4-cases.jsonl"),
        name,
    );
}

named_cases!(replay_pt35_4;
    ci_unit_separator_blank_line,
    ci_xml_character_column,
    ci_xml_nel_boundary,
);

fn replay_pt35_5(name: &str) {
    replay_cli_fixture(
        include_str!("../../../../tests/fixtures/collectors/browser_module_identity/pt35-5-cases.jsonl"),
        name,
    );
}

named_cases!(replay_pt35_5;
    bundle_doubled_bom,
    ci_tripled_bom,
    bundle_single_bom,
    ci_xml_lf_boundary,
    ci_xml_cr_boundary,
    ci_xml_crlf_boundary,
    ci_xml_vt_boundary,
    ci_xml_ff_boundary,
    ci_xml_fs_boundary,
    ci_xml_gs_boundary,
    ci_xml_rs_boundary,
    ci_xml_ls_boundary,
    ci_xml_ps_boundary,
);

fn replay_pt35_488(name: &str) {
    replay_cli_fixture(
        include_str!("../../../../tests/fixtures/collectors/browser_module_identity/pt35-488-cases.jsonl"),
        name,
    );
}

named_cases!(replay_pt35_488;
    ci_single_bom_bound_export,
    ci_truncated_start_tag,
);
