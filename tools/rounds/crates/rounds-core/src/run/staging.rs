use super::{Package, Plan, response};
use crate::artifact::{Artifact, ArtifactFile, transfer_bytes};
use crate::runner_client::{Client, Transfers};
use crate::runner_session::WorkVolume;
use crate::state::{State, invalid};
use serde_json::json;
use std::collections::{BTreeMap, BTreeSet};
use std::io::{self, Read, Write};
use std::time::Duration;

pub(super) fn stage<T: Read + Write>(
    state: &State,
    job_id: &str,
    plan: &Plan,
    package: &mut Package,
    runner: &mut Client<T>,
) -> io::Result<()> {
    let _lock = state.lock(
        &crate::build::artifact_lock(&package.artifact.key)?,
        Duration::from_secs(30),
    )?;
    let work = match runner.hello.work_volume {
        WorkVolume::W => r"W:\rounds",
        WorkVolume::C => r"C:\ProgramData\rounds\work",
    };
    let media = format!(r"{work}\media\{job_id}");
    let directory = format!(r"{media}\package");
    let package_files: Vec<_> = package
        .artifact
        .files
        .iter()
        .filter(|file| file.path.starts_with("package/"))
        .collect();
    for required in ["package/osvgpu-wddm.inf", "package/osvgpu-install-wddm.exe"] {
        if !package_files.iter().any(|file| file.path == required) {
            return Err(invalid(format!("artifact is missing {required}")));
        }
    }

    let mut names = BTreeSet::new();
    let mut put = |file: &ArtifactFile| -> io::Result<String> {
        if file
            .path
            .split('/')
            .any(|part| part.is_empty() || part.ends_with(['.', ' ']) || part.contains(['\\', ':', '\0']))
        {
            return Err(invalid(format!("invalid artifact transfer path: {}", file.path)));
        }
        if !names.insert(file.path.to_uppercase()) {
            return Err(invalid(format!(
                "case-insensitive artifact transfer collision: {}",
                file.path
            )));
        }
        let bytes = transfer_bytes(
            state,
            &package.directory,
            &file.path,
            Some(file.bytes),
            Some(&file.sha256),
        )?;
        let guest_path = format!(r"{media}\{}", file.path.replace('/', "\\"));
        response(runner.call(
            "put",
            json!({"guest_path":guest_path,"bytes":file.bytes,"sha256":file.sha256}),
            120_000,
            Transfers {
                upload: Some(&mut bytes.as_slice()),
                ..Default::default()
            },
            |_| Ok(()),
        ))?;
        Ok(guest_path)
    };
    for file in package_files {
        put(file)?;
    }
    let mut test_paths = BTreeMap::new();
    let support = plan.support_files();
    for name in plan.programs().into_iter().chain(support.iter().map(String::as_str)) {
        let path = format!("tests/{name}");
        let file = test_file(&package.artifact, &path)?;
        test_paths.insert(path, put(file)?);
    }
    package.guest_directory = directory;
    package.test_paths = test_paths;
    Ok(())
}

pub(super) fn test_file<'a>(artifact: &'a Artifact, path: &str) -> io::Result<&'a ArtifactFile> {
    crate::binding::only(
        artifact
            .files
            .iter()
            .filter(|file| file.path == path && file.role == "test"),
    )
    .ok_or_else(|| invalid(format!("artifact is missing {path} or has duplicate entries")))
}
