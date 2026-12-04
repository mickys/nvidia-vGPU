use super::*;
use crate::runner_session::{SessionIds, WorkVolume};
use serde_json::json;

const SYS: &str = r"C:\Windows\System32\DriverStore\FileRepository\osvgpu.inf_amd64_a\osvgpu.sys";
const UMD: &str = r"C:\Windows\System32\DriverStore\FileRepository\osvgpu.inf_amd64_a\display.dll";
const SYS_ALIAS: &str = r"C:\Windows\System32\drivers\osvgpu.sys";
const TEST: &str = r"W:\tests\probe.exe";
const RUNNER: &str = r"C:\Rounds\runner.exe";

fn check_fixture(sys_digest: &str, has_umd: bool, base_recorded: bool, requested_tree: &str) -> io::Result<Check> {
    let digest = "a".repeat(64);
    let mut files = vec![
        json!({"path":SYS.to_ascii_lowercase(),"sha256":sys_digest,"bytes":42}),
        json!({"path":SYS_ALIAS,"sha256":"b".repeat(64),"bytes":42}),
        json!({"path":TEST,"sha256":digest,"bytes":42}),
    ];
    if has_umd {
        files.push(json!({"path":UMD,"sha256":digest,"bytes":42}));
    }
    let file = |path, role| ArtifactFile {
        path,
        role,
        sha256: digest.clone(),
        bytes: 42,
        unsigned_sha256: None,
    };
    let artifact = Artifact {
        schema: "rounds.artifact/1".into(),
        key: "artifact-key".into(),
        key_text: "artifact-key".into(),
        tree: "current-tree".into(),
        commit: None,
        profile: json!({"name":"default"}),
        toolchain: String::new(),
        recipe: 1,
        source_date_epoch: 0,
        versions: json!({}),
        files: vec![
            file("package/osvgpu.sys".into(), "sys".into()),
            file("package/display.dll".into(), "umd".into()),
            file("package/support.dll".into(), "umd".into()),
            file("tests/probe.exe".into(), "test".into()),
        ],
        build_log: json!({}),
        built_utc: String::new(),
        duration_ms: 0,
    };
    let driver_files = serde_json::from_value(json!({
        "sys_path": SYS,
        "umd_paths": if has_umd { vec![UMD] } else { vec![] }
    }))
    .unwrap();
    let hashes = serde_json::from_value(json!({"files":files})).unwrap();
    check(Inputs {
        requested_tree,
        artifact: &artifact,
        driver_files: &driver_files,
        hashes: &hashes,
        package_paths: &["display.dll".into()],
        tests: &[TestBinary {
            artifact_path: "tests/probe.exe",
            guest_path: TEST,
        }],
        runner_path: RUNNER,
        hello: &Hello {
            protocol: 1,
            runner_tool_id: "runner-1".into(),
            runner_sha256: digest.clone(),
            windows_build: "10.0.26100.1".into(),
            boot_id: "boot".into(),
            session_ids: SessionIds { console: None },
            work_volume: WorkVolume::W,
        },
        expected_runner_sha256: &digest,
        base_id: "b0003",
        base_recorded,
        host: BoundHost {
            nvidia_driver_version: "driver".into(),
            vgpu_manager_version: "manager".into(),
            mdev_type: "type".into(),
        },
        reference_capture_keys: vec!["capture".into()],
        checked_utc: "2026-12-04T00:00:00Z",
    })
}

#[test]
fn uses_reported_driver_store_paths() {
    let check = check_fixture(&"a".repeat(64), true, true, "current-tree").unwrap();
    assert_eq!(check.status_override("current-tree"), None);
    assert_eq!(check.binding.binaries.len(), 4);
    assert_eq!(check.binding.binaries[0].guest_path.as_deref(), Some(SYS));
    assert_eq!(
        check.binding.driver_store_path.as_deref(),
        SYS.rsplit_once('\\').map(|(root, _)| root)
    );
    assert_eq!(check.status_override("different-tree"), Some(Status::Invalid));
}

#[test]
fn swapped_and_missing_binaries_are_invalid() {
    let check = check_fixture(&"b".repeat(64), false, true, "current-tree").unwrap();
    assert_eq!(check.status_override("current-tree"), Some(Status::Invalid));
    assert_eq!(check.differing_files, ["package/display.dll", "package/osvgpu.sys"]);
    let missing = &check.binding.binaries[1];
    assert_eq!(missing.guest_path, None);
    assert_eq!(missing.sha256, None);
    assert_eq!(missing.expected_sha256, "a".repeat(64));
    let json = serde_json::to_value(&check.binding).unwrap();
    let binding: Binding = serde_json::from_value(json).unwrap();
    assert!(binding.invalid_for("current-tree"));
}

#[test]
fn unrecorded_base_invalidates_matching_binaries() {
    let check = check_fixture(&"a".repeat(64), true, false, "current-tree").unwrap();
    assert!(check.differing_files.is_empty());
    assert_eq!(check.status_override("current-tree"), Some(Status::Invalid));
}

#[test]
fn wrong_artifact_tree_is_refused() {
    let error = check_fixture(&"a".repeat(64), true, true, "different-tree").unwrap_err();
    assert_eq!(error.kind(), io::ErrorKind::InvalidInput);
}

#[test]
fn binds_registered_files_including_the_vulkan_library() {
    let inf = include_str!("../../../../../../windrivers2/src/kmd/osvgpu-wddm.inf");
    let paths = package::registered_paths(inf, None, |name| {
        assert_eq!(name, "osvgpu-vulkan-x64.json");
        Ok(include_str!("../../../../../../windrivers2/src/um/osvgpu-vulkan-x64.json").into())
    })
    .unwrap();
    assert_eq!(
        paths,
        ["osvgpu-vulkan-icd.dll", "osvgpu-vulkan-x64.json", "osvgpu-wddm-umd.dll"]
    );
}

#[test]
fn follows_only_selected_addreg_and_resolves_nested_icd() {
    let inf = r#"
[Install]
aDdReG=Selected
DelReg=Obsolete
[Selected]
HKR,,uSeRmOdEdRiVeRnAmE,0x10000,"%13%\A.dll","%13%\a.DLL","%13%\B.dll"
HKR,,UserModeDriverNameWoW,0,"%13%\wow.dll"
HKR,,VulkanDriverName,0,"%13%\manifests\driver.json"
[Obsolete]
HKR,,UserModeDriverName,0,"%13%\unused.dll"
"#;
    let paths = package::registered_paths(inf, Some("INSTALL"), |name| {
        assert_eq!(name, "manifests/driver.json");
        Ok(r#"{"ICD":{"library_path":"../lib/icd.dll"}}"#.into())
    })
    .unwrap();
    assert_eq!(
        paths,
        ["A.dll", "B.dll", "lib/icd.dll", "manifests/driver.json", "wow.dll"]
    );
}

#[test]
fn guest_with_corrupt_icd_still_reports_manifest_for_comparison() {
    let inf = include_str!("../../../../../../windrivers2/src/kmd/osvgpu-wddm.inf");
    let paths = package::reported_paths(inf, |_| Ok("corrupt json".into())).unwrap();
    assert_eq!(paths, ["osvgpu-vulkan-x64.json", "osvgpu-wddm-umd.dll"]);
    assert!(package::registered_paths(inf, None, |_| Ok("corrupt json".into())).is_err());
}
