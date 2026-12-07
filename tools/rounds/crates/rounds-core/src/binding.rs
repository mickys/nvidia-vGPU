//! Compare the package and test files reported by the runner to their expected digests.

use crate::artifact::{Artifact, ArtifactFile};
use crate::result::{BinaryRole, Binding, BoundBinary, BoundHost, BoundRunner, Status};
use crate::runner_session::Hello;
use serde::Deserialize;
use std::io;

pub mod package;

#[derive(Debug, Deserialize)]
pub struct DriverFiles {
    pub sys_path: String,
    pub umd_paths: Vec<String>,
}

#[derive(Debug, Deserialize)]
pub struct HashReply {
    pub files: Vec<HashFile>,
}

#[derive(Debug, Deserialize)]
#[serde(untagged)]
pub enum HashFile {
    Digest { path: String, sha256: String, bytes: u64 },
    Error { path: String, error: HashError },
}

#[derive(Debug, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum HashError {
    NotFound,
    AccessDenied,
}

impl HashFile {
    fn path(&self) -> &str {
        match self {
            Self::Digest { path, .. } | Self::Error { path, .. } => path,
        }
    }
}

pub struct TestBinary<'a> {
    pub artifact_path: &'a str,
    pub guest_path: &'a str,
    pub support: bool,
}

pub struct Inputs<'a> {
    pub requested_tree: &'a str,
    pub artifact: &'a Artifact,
    pub driver_files: &'a DriverFiles,
    pub hashes: &'a HashReply,
    /// Package-relative paths from the artifact's selected INF and ICD manifests.
    pub package_paths: &'a [String],
    pub tests: &'a [TestBinary<'a>],
    pub runner_path: &'a str,
    pub hello: &'a Hello,
    pub expected_runner_sha256: &'a str,
    pub base_id: &'a str,
    pub base_recorded: bool,
    pub host: BoundHost,
    pub reference_capture_keys: Vec<String>,
    pub checked_utc: &'a str,
}

#[derive(Debug)]
pub struct Check {
    pub binding: Binding,
    pub differing_files: Vec<String>,
}

impl Check {
    pub fn status_override(&self, requested_tree: &str) -> Option<Status> {
        self.binding.invalid_for(requested_tree).then_some(Status::Invalid)
    }
}

/// Call before creating the run job. The caller maps this error to refusal (2).
pub fn require_requested_tree(artifact: &Artifact, requested_tree: &str) -> io::Result<()> {
    if artifact.tree != requested_tree {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            format!(
                "artifact tree {} differs from requested tree {requested_tree}",
                artifact.tree
            ),
        ));
    }
    Ok(())
}

pub fn check(input: Inputs<'_>) -> io::Result<Check> {
    require_requested_tree(input.artifact, input.requested_tree)?;
    if input.artifact.schema != "rounds.artifact/1" {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "unsupported artifact schema",
        ));
    }
    if input.package_paths.is_empty() {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "artifact INF registers no package files",
        ));
    }
    let profile = input.artifact.profile["name"]
        .as_str()
        .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidData, "artifact has no profile name"))?;
    let driver = input.driver_files;
    let sys = expected_file(input.artifact, "package SYS", |file| {
        file.role == "sys" && file.path.starts_with("package/")
    })?;
    let mut binaries = Vec::new();
    let mut differing_files = Vec::new();
    let mut add = |role, guest_path: Option<&str>, expected: &ArtifactFile| {
        let mut path = guest_path.filter(|path| !path.is_empty());
        let hash = match path.and_then(|path| hash_reply(input.hashes, path)) {
            Some(HashFile::Digest { sha256, .. }) => Some(sha256.as_str()),
            Some(HashFile::Error {
                error: HashError::NotFound,
                ..
            }) => {
                path = None;
                None
            }
            _ => None,
        };
        let binary = binary(role, path, hash, &expected.sha256);
        if !binary.r#match {
            differing_files.push(expected.path.clone());
        }
        binaries.push(binary);
    };
    add(
        BinaryRole::Sys,
        matches_package_path(&driver.sys_path, &sys.path["package/".len()..]).then_some(driver.sys_path.as_str()),
        sys,
    );
    for path in input.package_paths {
        let artifact_path = format!("package/{path}");
        let file = expected_file(input.artifact, &artifact_path, |file| {
            file.path.eq_ignore_ascii_case(&artifact_path)
        })?;
        let guest_path = only(
            driver
                .umd_paths
                .iter()
                .filter(|guest| matches_package_path(guest, path)),
        );
        add(BinaryRole::Umd, guest_path.map(String::as_str), file);
    }
    for test in input.tests {
        let file = expected_file(input.artifact, test.artifact_path, |file| {
            file.path == test.artifact_path
                && file.role == "test"
                && file.path.starts_with("tests/")
                && (test.support || file.path.ends_with(".exe"))
        })?;
        let role = if test.support {
            BinaryRole::SupportFile
        } else {
            BinaryRole::Exe
        };
        add(role, Some(test.guest_path), file);
    }

    let runner_sha256 = &input.hello.runner_sha256;
    let runner = binary(
        BinaryRole::Runner,
        Some(input.runner_path),
        Some(runner_sha256),
        input.expected_runner_sha256,
    );
    if !runner.r#match {
        differing_files.push(input.runner_path.to_owned());
    }
    binaries.push(runner);
    differing_files.sort_unstable();
    differing_files.dedup();

    Ok(Check {
        binding: Binding {
            artifact_key: input.artifact.key.clone(),
            tree: input.artifact.tree.clone(),
            profile: profile.into(),
            binaries,
            driver_store_path: std::iter::once(&driver.sys_path)
                .chain(&driver.umd_paths)
                .find_map(|path| driver_store(path).map(|(root, _)| root.to_owned())),
            runner: BoundRunner {
                tool_id: input.hello.runner_tool_id.clone(),
                sha256: runner_sha256.clone(),
            },
            base_id: input.base_id.into(),
            base_recorded: input.base_recorded,
            windows_build: input.hello.windows_build.clone(),
            host: input.host,
            reference_capture_keys: input.reference_capture_keys,
            tree_is_ancestor_of_candidate: None,
            checked_utc: input.checked_utc.into(),
        },
        differing_files,
    })
}

fn expected_file<'a>(
    artifact: &'a Artifact,
    label: &str,
    matches: impl FnMut(&&ArtifactFile) -> bool,
) -> io::Result<&'a ArtifactFile> {
    only(artifact.files.iter().filter(matches))
        .filter(|file| valid_digest(&file.sha256))
        .ok_or_else(|| {
            io::Error::new(
                io::ErrorKind::InvalidData,
                format!("missing or invalid manifest digest for {label}"),
            )
        })
}

pub(crate) fn only<T>(mut values: impl Iterator<Item = T>) -> Option<T> {
    let first = values.next()?;
    values.next().is_none().then_some(first)
}

pub fn matches_package_path(guest: &str, relative: &str) -> bool {
    if let Some((_, tail)) = driver_store(guest) {
        return tail.replace('\\', "/").eq_ignore_ascii_case(relative);
    }
    guest
        .rsplit(['\\', '/'])
        .next()
        .is_some_and(|name| name.eq_ignore_ascii_case(relative))
}

fn driver_store(path: &str) -> Option<(&str, &str)> {
    let folded = path.to_ascii_lowercase();
    let marker = "\\driverstore\\filerepository\\";
    let start = folded.find(marker)? + marker.len();
    let end = path[start..].find('\\')? + start;
    (end > start).then_some((&path[..end], &path[end + 1..]))
}

fn hash_reply<'a>(reply: &'a HashReply, path: &str) -> Option<&'a HashFile> {
    only(reply.files.iter().filter(|file| file.path().eq_ignore_ascii_case(path)))
}

fn valid_digest(digest: &str) -> bool {
    digest.len() == 64 && digest.bytes().all(|byte| byte.is_ascii_hexdigit())
}

fn binary(role: BinaryRole, path: Option<&str>, sha256: Option<&str>, expected: &str) -> BoundBinary {
    let sha256 = sha256.filter(|sha256| valid_digest(sha256));
    BoundBinary {
        role,
        guest_path: path.map(str::to_owned),
        sha256: sha256.map(str::to_owned),
        expected_sha256: expected.to_owned(),
        r#match: path.is_some() && sha256.is_some_and(|actual| actual.eq_ignore_ascii_case(expected)),
    }
}

#[cfg(test)]
mod tests;
