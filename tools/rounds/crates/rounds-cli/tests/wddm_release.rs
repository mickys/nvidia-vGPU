#![cfg(target_os = "linux")]

use rounds_core::r#gen::read_vulkan_icd_argv;
use rounds_core::profile::Profiles;
use std::collections::BTreeSet;
use std::fs;
use std::os::unix::fs::symlink;
use std::path::{Path, PathBuf};
use std::process::Command;

struct Fixture {
    root: PathBuf,
    generator: PathBuf,
}

impl Fixture {
    fn new(name: &str) -> Self {
        let root = std::env::temp_dir().join(format!("rounds-wddm-release-{}-{name}", std::process::id()));
        fs::create_dir(&root).unwrap();
        let generator = root.join("osvgpu-gen");
        symlink(env!("CARGO_BIN_EXE_rounds"), &generator).unwrap();
        Self { root, generator }
    }

    fn make(&self, arguments: &[&str]) {
        let output = Command::new("timeout")
            .args([
                "30s",
                "make",
                "--no-print-directory",
                "-s",
                "-j2",
                "WINDOWS_TEST_RUNNER=/nonexistent",
            ])
            .current_dir(Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../../windrivers2"))
            .env_remove("MAKEFLAGS")
            .env_remove("MFLAGS")
            .env_remove("MAKEOVERRIDES")
            .env("WINEPREFIX", self.root.join("unused-wine"))
            .arg(format!("BUILD={}", self.root.display()))
            .arg(format!("OSVGPU_GEN='{}'", self.generator.display()))
            .args(arguments)
            .output()
            .unwrap();
        assert!(
            output.status.success(),
            "make failed ({:?}): {}",
            output.status.code(),
            String::from_utf8_lossy(&output.stderr)
        );
    }

    fn read(&self, name: &str) -> Vec<u8> {
        fs::read(self.root.join(name)).unwrap()
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.root).unwrap();
    }
}

#[test]
fn test_actual_make_producer_round_trip() {
    compiler_argv(
        "producer",
        "'-DOSVGPU_REVIEW_PROBE=one  two   three'",
        "-DOSVGPU_REVIEW_PROBE=one  two   three",
    );
}

#[test]
fn test_make_preserves_staging_words() {
    // The old release-wrapper quoting no longer runs in rounds builds.
    // Test the surviving Make-to-shell boundary on the compiler argv producer.
    compiler_argv(
        "quoting",
        "'-DNAME=a space b'\"'\"'quote\"dquote $$(literal)#sign'",
        "-DNAME=a space b'quote\"dquote $(literal)#sign",
    );
}

fn compiler_argv(name: &str, trial_flags: &str, expected: &str) {
    let fixture = Fixture::new(name);
    let dll = fixture.root.join("osvgpu-vulkan-icd.dll");
    let captured = fixture.root.join("compiler-argv");
    let compiler = format!("WINCXX=printf '%s\\0' > '{}'", captured.display());
    let trial = format!("VULKAN_ICD_TRIAL_FLAGS={trial_flags}");
    fixture.make(&[
        &compiler,
        &trial,
        "VULKAN_ICD_SUBGROUP_FLAGS='-I/tmp/路径 with spaces'",
        dll.to_str().unwrap(),
    ]);

    let captured = fixture.read("compiler-argv");
    let actual: Vec<_> = captured
        .strip_suffix(b"\0")
        .unwrap()
        .split(|&byte| byte == 0)
        .map(|word| std::str::from_utf8(word).unwrap())
        .collect();
    assert!(actual.contains(&expected), "{actual:?}");
    assert!(actual.contains(&"-I/tmp/路径 with spaces"));
    assert_eq!(
        read_vulkan_icd_argv(&fixture.read("vulkan-icd-argv.record")).unwrap(),
        actual
    );
}

#[test]
fn test_release_stamp_includes_actual_tokens() {
    let fixture = Fixture::new("stamp");
    let package = fixture.root.join("media/wddm");
    fs::create_dir_all(&package).unwrap();
    fs::write(
        package.join("osvgpu-wddm.inf"),
        "DriverVer=12/03/2026,2026.12.3.20000\n",
    )
    .unwrap();
    fs::write(fixture.root.join("select.exe"), "selector fixture").unwrap();
    fixture.make(&[
        "-owddm-package",
        &format!("-o{}/select.exe", fixture.root.display()),
        &format!("OSVGPU_PACKAGE_DIR={}", package.display()),
        "VULKAN_ICD_TRIAL_FLAGS='-DNAME=a  b'",
        "VULKAN_ICD_SUBGROUP_FLAGS='-I/tmp/路径'",
        "wddm-trial-package",
    ]);

    let stamp = fixture.read("media/wddm/VULKAN-ICD-ARGV");
    assert_eq!(stamp, fixture.read("vulkan-icd-argv.record"));
    let expected: Vec<String> =
        serde_json::from_str(include_str!("../../../tests/fixtures/wddm-release/stamp-tokens.json")).unwrap();
    let actual: Vec<_> = read_vulkan_icd_argv(&stamp)
        .unwrap()
        .into_iter()
        .filter(|token| token.starts_with("-DNAME=") || token.starts_with("-I/tmp/"))
        .collect();
    assert_eq!(actual, expected);
}

fn profile_with(switch: &str, value: &str) -> String {
    format!(
        "schema = 1\n[profile.default]\ndescription = 'default'\nrisk = 'test-only'\nswitches = {{}}\n\
         [profile.trial]\ndescription = 'trial'\nrisk = 'test-only'\n[profile.trial.switches]\n{switch} = {value}\n"
    )
}

#[test]
fn test_bad_staging_input() {
    // The build constructs its own staging argv. Even a declared switch
    // cannot override it with a profile value.
    let name = "OSVGPU_COMPILER_STAGE_ARGS";
    let declarations = BTreeSet::from([name.to_owned()]);
    let error = Profiles::parse(&profile_with(name, "1"), &declarations).unwrap_err();
    assert_eq!(
        error.to_string(),
        format!("profile trial, switch {name}: tool-owned variable")
    );
}

#[test]
fn test_named_stamps_and_normalized_interface() {
    // The profile is the source of named switch provenance in rounds.
    let name = "OSVGPU_DDI_TRACE";
    let declarations = BTreeSet::from([name.to_owned()]);
    let profiles = Profiles::parse(&profile_with(name, "1"), &declarations).unwrap();
    let profile = profiles.get("trial").unwrap();
    assert_eq!(profile.make_args(), ["OSVGPU_DDI_TRACE=1"]);
    assert!(profile.canonical_text().contains("switch OSVGPU_DDI_TRACE=1\n"));
    for invalid in [
        "'secret'",
        "4294967296",
        "1\nOSVGPU_DDI_TRACE = 1",
        "1\nOSVGPU_UNKNOWN = 0",
    ] {
        assert!(
            Profiles::parse(&profile_with(name, invalid), &declarations).is_err(),
            "{invalid}"
        );
    }
}
