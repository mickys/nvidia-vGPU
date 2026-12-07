use super::*;
use crate::runner_session::{SessionIds, WorkVolume};
use serde_json::json;

const SYS: &str = r"C:\Windows\System32\DriverStore\FileRepository\osvgpu.inf_amd64_a\osvgpu.sys";
const UMD: &str = r"C:\Windows\System32\DriverStore\FileRepository\osvgpu.inf_amd64_a\display.dll";
const SYS_ALIAS: &str = r"C:\Windows\System32\drivers\osvgpu.sys";
const TEST: &str = r"W:\tests\probe.exe";
const RUNNER: &str = r"C:\Rounds\runner.exe";

fn check_fixture(sys_digest: &str, has_umd: bool, base_recorded: bool, requested_tree: &str) -> io::Result<Check> {
    check_with_replies(sys_digest, has_umd, base_recorded, requested_tree, |_, _, _| {})
}

fn check_with_replies(
    sys_digest: &str,
    has_umd: bool,
    base_recorded: bool,
    requested_tree: &str,
    adjust: impl FnOnce(&mut DriverFiles, &mut HashReply, &mut Hello),
) -> io::Result<Check> {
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
    let mut driver_files = serde_json::from_value(json!({
        "sys_path": SYS,
        "umd_paths": if has_umd { vec![UMD] } else { vec![] }
    }))
    .unwrap();
    let mut hashes = serde_json::from_value(json!({"files":files})).unwrap();
    let mut hello = Hello {
        protocol: 1,
        runner_tool_id: "runner-1".into(),
        runner_sha256: digest.clone(),
        windows_build: "10.0.26100.1".into(),
        boot_id: "boot".into(),
        session_ids: SessionIds { console: None },
        work_volume: WorkVolume::W,
    };
    adjust(&mut driver_files, &mut hashes, &mut hello);
    check(Inputs {
        requested_tree,
        artifact: &artifact,
        driver_files: &driver_files,
        hashes: &hashes,
        package_paths: &["display.dll".into()],
        tests: &[TestBinary {
            artifact_path: "tests/probe.exe",
            guest_path: TEST,
            support: false,
        }],
        runner_path: RUNNER,
        hello: &hello,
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
    assert_eq!(check.binding.binaries[0].sha256, Some("b".repeat(64)));
    let missing = &check.binding.binaries[1];
    assert_eq!(missing.guest_path, None);
    assert_eq!(missing.sha256, None);
    assert_eq!(missing.expected_sha256, "a".repeat(64));
    let json = serde_json::to_value(&check.binding).unwrap();
    let binding: Binding = serde_json::from_value(json).unwrap();
    assert!(binding.invalid_for("current-tree"));
}

#[test]
fn rejects_a_swapped_runner() {
    let check = check_with_replies(&"a".repeat(64), true, true, "current-tree", |_, _, hello| {
        hello.runner_sha256 = "b".repeat(64);
    })
    .unwrap();
    assert_eq!(check.status_override("current-tree"), Some(Status::Invalid));
    assert_eq!(check.differing_files, [RUNNER]);
}

#[test]
fn rejects_duplicate_hash_rows() {
    let check = check_with_replies(&"a".repeat(64), true, true, "current-tree", |_, hashes, _| {
        hashes.files.push(HashFile::Digest {
            path: SYS.into(),
            sha256: "a".repeat(64),
            bytes: 42,
        });
    })
    .unwrap();
    assert_eq!(check.differing_files, ["package/osvgpu.sys"]);
    assert_eq!(check.binding.binaries[0].sha256, None);
}

#[test]
fn rejects_ambiguous_umd_paths() {
    let check = check_with_replies(&"a".repeat(64), true, true, "current-tree", |driver, _, _| {
        driver.umd_paths.push(UMD.replace("_amd64_a", "_amd64_b"));
    })
    .unwrap();
    assert_eq!(check.differing_files, ["package/display.dll"]);
    assert_eq!(check.binding.binaries[1].guest_path, None);
}

#[test]
fn records_missing_and_unreadable_files() {
    let check = check_with_replies(&"a".repeat(64), true, true, "current-tree", |_, hashes, _| {
        for (path, error) in [(SYS, HashError::NotFound), (UMD, HashError::AccessDenied)] {
            let hash = hashes
                .files
                .iter_mut()
                .find(|hash| hash.path().eq_ignore_ascii_case(path))
                .unwrap();
            *hash = HashFile::Error {
                path: path.into(),
                error,
            };
        }
    })
    .unwrap();
    assert_eq!(check.differing_files, ["package/display.dll", "package/osvgpu.sys"]);
    let json = serde_json::to_value(&check.binding.binaries).unwrap();
    assert_eq!(json[0].get("guest_path"), Some(&serde_json::Value::Null));
    assert_eq!(json[0].get("sha256"), Some(&serde_json::Value::Null));
    assert_eq!(json[1]["guest_path"], UMD);
    assert_eq!(json[1].get("sha256"), Some(&serde_json::Value::Null));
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
