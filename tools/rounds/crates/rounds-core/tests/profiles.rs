use rounds_core::manifests::check_profiles;
use rounds_core::profile::{Profiles, RiskClass};
use std::collections::BTreeSet;
use std::path::Path;

const DEFAULT: &str = r#"
schema = 1
[profile.default]
description = "Shipped configuration"
risk = "user-mode"
switches = {}
"#;

fn windrivers() -> &'static Path {
    Path::new(concat!(env!("CARGO_MANIFEST_DIR"), "/../../../../windrivers2"))
}

fn trial(switches: &str) -> String {
    format!(
        "{DEFAULT}\n[profile.trial]\ndescription = \"A trial\"\nrisk = \"kernel-submit\"\nswitches = {{ {switches} }}\n"
    )
}

#[test]
fn hashes_only_declared_switches_in_byte_order() {
    let source = trial("OSVGPU_KMD_SYMBOLS = 2_147_483_647, OSVGPU_DDI_TRACE = 0");
    let declarations = ["OSVGPU_KMD_SYMBOLS", "OSVGPU_DDI_TRACE", "OSVGPU_INTERNAL_BC3_SAMPLE"]
        .map(str::to_owned)
        .into();
    let profiles = Profiles::parse(&source, &declarations).unwrap();
    let profile = profiles.get("trial").unwrap();
    assert_eq!(profile.description(), "A trial");
    assert_eq!(profile.risk(), RiskClass::KernelSubmit);
    assert_eq!(
        profile.canonical_text(),
        "name=trial\nrisk=kernel-submit\nswitch OSVGPU_DDI_TRACE=0\nswitch OSVGPU_KMD_SYMBOLS=2147483647\n"
    );
    assert_eq!(
        profile.make_args(),
        ["OSVGPU_DDI_TRACE=0", "OSVGPU_KMD_SYMBOLS=2147483647"]
    );
    assert_eq!(
        profile.digest(),
        "cc441f67237c49c517e839fd14338474408013067a0274c9ac8b17d12eed485f"
    );
    let revised = Profiles::parse(&source.replace("A trial", "New description"), &declarations).unwrap();
    assert_eq!(revised.get("trial").unwrap().digest(), profile.digest());
    assert!(profiles.get("nonexistent").is_none());
    assert_eq!(
        profiles.get("default").unwrap().canonical_text(),
        "name=default\nrisk=user-mode\n"
    );
    assert!(profiles.get("default").unwrap().make_args().is_empty());
}

#[test]
fn rejects_invalid_switches() {
    let declarations = [
        "OSVGPU_DDI_TRACE",
        "OSVGPU_PACKAGE_DIR",
        "WDK_KM_LIB",
        "OSVGPU_INTERNAL_",
        "OSVGPU_INTERNAL_lowercase",
        "OSVGPU_DDI_TRACE_EXTRA",
        "OSVGPU_UNLOCK_ARBITRARY",
    ]
    .map(str::to_owned)
    .into();
    for (switches, expected) in [
        ("OSVGPU_DDI_TRACE = -1", "value must be in"),
        ("OSVGPU_DDI_TRACE = 2147483648", "value must be in"),
        ("OSVGPU_DDI_TRACE = true", "invalid type"),
        ("OSVGPU_DDI_TRACE = 1.0", "invalid type"),
        ("OSVGPU_DDI_TRACE = \"1\"", "invalid type"),
        ("OSVGPU_PACKAGE_DIR = 1", "tool-owned variable"),
        ("WDK_KM_LIB = 1", "tool-owned variable"),
        ("OSVGPU_INTERNAL_ = 1", "allowlist"),
        ("OSVGPU_INTERNAL_lowercase = 1", "allowlist"),
        ("OSVGPU_DDI_TRACE_EXTRA = 1", "allowlist"),
        ("OSVGPU_UNLOCK_ARBITRARY = 1", "allowlist"),
        ("OSVGPU_INTERNAL_MISSING = 1", "missing ?= declaration"),
    ] {
        let error = Profiles::parse(&trial(switches), &declarations).unwrap_err();
        assert!(error.to_string().contains(expected), "{switches}: {error}");
    }
}

#[test]
fn rejects_invalid_manifest_metadata() {
    let declarations = BTreeSet::new();
    for (before, after) in [
        ("schema = 1", "schema = 2"),
        ("profile.default", "profile.other"),
        ("user-mode", "unclassified"),
        ("Shipped configuration", " "),
        ("switches = {}", "switches = { OSVGPU_DDI_TRACE = 0 }"),
        ("switches = {}", "switches = {}\nunknown = 1"),
    ] {
        assert!(
            Profiles::parse(&DEFAULT.replace(before, after), &declarations).is_err(),
            "{after}"
        );
    }
}

#[test]
fn validates_profile_names() {
    let source = trial("");
    let declarations = BTreeSet::new();
    let max_length = "a".repeat(40);
    for name in ["a", "trial-2", max_length.as_str()] {
        let profiles = Profiles::parse(
            &source.replace("profile.trial", &format!("profile.{name}")),
            &declarations,
        )
        .unwrap();
        assert!(profiles.get(name).is_some());
    }

    let too_long = "a".repeat(41);
    for key in [
        "", "Upper", "1abc", "-trial", "a_b", "a b", r"a\nb", "a/b", r"a\\b", "a.b", &too_long,
    ] {
        let source = source.replace("profile.trial", &format!("profile.\"{key}\""));
        let error = Profiles::parse(&source, &declarations).unwrap_err();
        assert!(error.to_string().contains("invalid profile name"), "{key:?}: {error}");
    }
}

#[test]
fn d3d9_hal_profiles_cover_the_miniport_submit_path() {
    let profiles = Profiles::load(windrivers()).unwrap();
    for name in ["d3d9-hal", "d3d9-hal-trace"] {
        assert_eq!(profiles.get(name).unwrap().risk(), RiskClass::KernelSubmit, "{name}");
    }
}

#[test]
fn manifests_check_loads_repository_profiles() {
    check_profiles(windrivers()).unwrap();
}

#[test]
fn manifests_check_rejects_a_switch_without_a_conditional_default() {
    let root = std::env::temp_dir().join(format!("rounds-profile-check-{}", std::process::id()));
    let fragments = root.join("mk/nested");
    std::fs::create_dir_all(&fragments).unwrap();
    std::fs::write(root.join("Makefile"), "# no declarations in the main file\n").unwrap();
    std::fs::write(root.join("profiles.toml"), trial("OSVGPU_DDI_TRACE = 1")).unwrap();
    let fragment = fragments.join("trace.mk");
    std::fs::write(&fragment, "OSVGPU_DDI_TRACE := 0\n").unwrap();
    let invalid = check_profiles(&root);
    std::fs::write(&fragment, "OSVGPU_DDI_TRACE ?= 0\n").unwrap();
    let valid = check_profiles(&root);
    std::fs::remove_dir_all(&root).unwrap();
    assert!(invalid.unwrap_err().to_string().contains("missing ?= declaration"));
    valid.unwrap();
}

#[test]
fn recorded_switch_sets_map_to_profiles() {
    let profiles = Profiles::load(windrivers()).unwrap();
    let mut matched = BTreeSet::new();
    for record in include_str!("../../../tests/fixtures/profile-switch-sets.txt").lines() {
        if record.is_empty() || record.starts_with('#') {
            continue;
        }
        let (name, args) = record.split_once('|').unwrap();
        let args: Vec<_> = args.split_ascii_whitespace().collect();
        let matches: Vec<_> = profiles
            .iter()
            .filter(|profile| profile.make_args() == args)
            .map(|p| p.name())
            .collect();
        assert_eq!(matches, [name], "{record}");
        assert!(matched.insert(name), "{name}");
    }
    assert_eq!(matched, profiles.iter().map(|p| p.name()).collect());
}
