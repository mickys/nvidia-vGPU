//! Test declarations and validation for the gate's manifests suite (DESIGN §6.9).

mod qualification;
use crate::profile::{self, Profiles, RiskClass};
pub use qualification::{CollectorKind, Qualification, VerdictOwner};
use serde::Deserialize;
use std::collections::{BTreeMap, BTreeSet};
use std::fmt;
use std::fs;
use std::path::{Path, PathBuf};

const SUFFIX: &str = ".test.toml";

/// Validate the checked-in profiles and their switch declarations.
pub fn check_profiles(windrivers: &Path) -> Result<(), profile::Error> {
    Profiles::load(windrivers).map(|_| ())
}

#[derive(Clone, Copy, Debug, Deserialize, Eq, Ord, PartialEq, PartialOrd)]
#[serde(rename_all = "kebab-case")]
pub enum Session {
    System,
    Interactive,
}

#[derive(Clone, Copy, Debug, Deserialize, Eq, PartialEq)]
#[serde(rename_all = "kebab-case")]
pub enum Reference {
    Warp,
    BasicRender,
    None,
}

#[derive(Clone, Copy, Debug, Deserialize, Eq, PartialEq)]
#[serde(rename_all = "kebab-case")]
pub enum Precondition {
    None,
    DriverCode0,
    Desktop,
}

/// Inputs for the planner, ordered by test name when loaded from a tree.
#[derive(Clone, Debug, Deserialize, Eq, PartialEq)]
#[serde(deny_unknown_fields)]
pub struct TestManifest {
    schema: u32,
    pub name: String,
    pub program: Option<String>,
    #[serde(default)]
    pub support_files: Vec<String>,
    pub qualification: Option<Qualification>,
    pub profile: String,
    pub session: Session,
    pub reference: Reference,
    pub reference_args: Vec<String>,
    pub compare: Vec<String>,
    pub legacy_exit_line: Option<bool>,
    pub precondition: Precondition,
    pub args: Vec<String>,
    pub expected_exit: Option<u32>,
    pub timeout_s: u32,
    pub risk: RiskClass,
    pub judged: Vec<String>,
    pub cards: Vec<u32>,
    pub cold: bool,
    pub steps: Vec<String>,
    pub collectors: Vec<String>,
}

#[derive(Debug)]
pub struct Error {
    path: PathBuf,
    message: String,
    source: Option<Box<dyn std::error::Error + Send + Sync>>,
}

impl Error {
    fn new(path: &Path, message: impl fmt::Display) -> Self {
        Self {
            path: path.into(),
            message: message.to_string(),
            source: None,
        }
    }

    fn with_read_source(path: &Path, error: impl std::error::Error + Send + Sync + 'static, operational: bool) -> Self {
        let mut result = Self::new(path, &error);
        if operational {
            result.source = Some(Box::new(error));
        }
        result
    }

    fn read(path: &Path, error: std::io::Error) -> Self {
        let operational = profile::operational_read_error(path, &error);
        Self::with_read_source(path, error, operational)
    }

    #[cfg(target_os = "linux")]
    pub(crate) fn relative_message(&self, tree: &Path) -> String {
        let path = self.path.strip_prefix(tree).unwrap_or(&self.path);
        format!("{}: {}", path.display(), self.message)
    }

    #[cfg(target_os = "linux")]
    pub(crate) fn is_read_failure(&self) -> bool {
        self.source.is_some()
    }
}

impl fmt::Display for Error {
    fn fmt(&self, out: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(out, "{}: {}", self.path.display(), self.message)
    }
}

impl std::error::Error for Error {
    fn source(&self) -> Option<&(dyn std::error::Error + 'static)> {
        self.source.as_deref().map(|source| source as _)
    }
}

fn identifier_byte(byte: u8) -> bool {
    byte.is_ascii_alphanumeric() || matches!(byte, b'-' | b'_')
}

fn valid_name(name: &str) -> bool {
    name.len() <= 64
        && name.starts_with(|c: char| c.is_ascii_lowercase() || c.is_ascii_digit())
        && name
            .bytes()
            .all(|byte| identifier_byte(byte) && !byte.is_ascii_uppercase())
}

fn valid_file_name(name: &str) -> bool {
    name.len() <= 200
        && name.starts_with(|c: char| c.is_ascii_alphanumeric() || c == '_')
        && name
            .bytes()
            .all(|byte| identifier_byte(byte) || matches!(byte, b'.' | b'+'))
}

fn valid_program(program: &str) -> bool {
    program.len() <= 200 && program.ends_with(".exe") && program.split('/').all(valid_file_name)
}

pub(crate) const REASON14_TRACE: &str = "trace:reason14";

pub const SPIRV_MAKE_DIR: &str = "vulkan-raster-replay";
pub const SPIRV_MAKE_OVERRIDE: &str = "VULKAN_RASTER_REPLAY=../../build/vulkan-raster-replay";

pub(crate) fn support_make_path(name: &str) -> PathBuf {
    if name.ends_with(".spv") {
        Path::new(SPIRV_MAKE_DIR).join(name)
    } else {
        PathBuf::from(name)
    }
}

fn valid_step(step: &str) -> bool {
    if step == "restart" {
        return true;
    }
    let Some((kind, value)) = step.split_once(':') else {
        return false;
    };
    match kind {
        "soak" => value.parse::<u32>().is_ok_and(|seconds| seconds > 0),
        "verifier" => {
            let digits = value.strip_prefix("0x").unwrap_or(value);
            !digits.is_empty() && digits.bytes().all(|byte| byte.is_ascii_hexdigit())
        }
        "run" => valid_name(value),
        "trace" => !value.is_empty() && value.bytes().all(identifier_byte),
        _ => false,
    }
}

const D3D_PROBE_STEP: &str = "trace:d3d-probe";

impl TestManifest {
    pub(crate) fn d3d_probe_mode(&self) -> Option<&str> {
        let [mode] = self.args.as_slice() else { return None };
        (self.steps.iter().any(|step| step == D3D_PROBE_STEP)
            && matches!(mode.as_str(), "d3d9" | "d3d11" | "d3d12")
            && self.program.as_deref() == Some("osvgpu-api-probe.exe")
            && self.session == Session::Interactive
            && self.reference == Reference::None)
            .then_some(mode)
    }

    /// Parse one declaration and verify its filename, fields and profile reference.
    pub fn parse(path: &Path, text: &str, profiles: &Profiles) -> Result<Self, Error> {
        let manifest: Self = toml::from_str(text).map_err(|error| Error::new(path, error))?;
        manifest
            .validate(path, profiles)
            .map_err(|message| Error::new(path, message))?;
        Ok(manifest)
    }

    fn validate(&self, path: &Path, profiles: &Profiles) -> Result<(), String> {
        if self.schema != 1 {
            return Err("schema must be 1".into());
        }
        if !valid_name(&self.name)
            || path.file_name().and_then(|name| name.to_str()) != Some(&format!("{}{SUFFIX}", self.name))
        {
            return Err("name must be a valid test name and match the filename".into());
        }
        if self.program.as_deref().is_some_and(|program| !valid_program(program)) {
            return Err(format!("bad program path: {}", self.name));
        }
        let mut names = BTreeSet::new();
        for name in &self.support_files {
            if self.program.is_none()
                || !valid_file_name(name)
                || name.ends_with('.')
                || self
                    .program
                    .as_deref()
                    .is_some_and(|program| program.rsplit('/').next().unwrap().eq_ignore_ascii_case(name))
                || !names.insert(name.to_ascii_lowercase())
            {
                return Err(format!("invalid or duplicate support_files entry {name:?}"));
            }
        }
        let profile = profiles
            .get(&self.profile)
            .ok_or_else(|| format!("unknown profile {:?}", self.profile))?;
        if self.risk < profile.risk() {
            return Err(format!("risk below profile: {}", self.name));
        }
        if !(1..=3600).contains(&self.timeout_s) {
            return Err("timeout_s must be within 1..=3600".into());
        }
        if self
            .args
            .iter()
            .chain(&self.reference_args)
            .any(|arg| arg.contains('\0'))
        {
            return Err("args and reference_args must exclude NUL bytes".into());
        }
        if self.reference == Reference::None && !(self.reference_args.is_empty() && self.compare.is_empty()) {
            return Err("reference_args and compare require a reference".into());
        }
        if self.legacy_exit_line == Some(true) && self.judged.iter().any(|pattern| pattern.starts_with("^EXIT")) {
            return Err("legacy_exit_line requires omitting ^EXIT from judged".into());
        }
        for pattern in &self.judged {
            if pattern.is_empty() {
                return Err("judged patterns must be nonempty".into());
            }
            crate::verdict::compile(pattern).map_err(|error| format!("invalid judged pattern {pattern:?}: {error}"))?;
        }
        if self.compare.iter().any(|pattern| !self.judged.contains(pattern)) {
            return Err("compare must be a subset of judged".into());
        }
        if self.cards.contains(&0) {
            return Err("cards must contain positive card numbers".into());
        }
        if let Some(step) = self.steps.iter().find(|step| !valid_step(step)) {
            return Err(format!("invalid step {step:?}"));
        }
        let d3d_traces = self.steps.iter().filter(|step| step.as_str() == D3D_PROBE_STEP).count();
        if d3d_traces != 0 && (d3d_traces != 1 || self.d3d_probe_mode().is_none()) {
            return Err(
                "trace:d3d-probe requires one interactive osvgpu-api-probe.exe mode without a reference".into(),
            );
        }
        let mut ran = false;
        for (index, step) in self.steps.iter().enumerate() {
            if step == REASON14_TRACE && (index + 1 != self.steps.len() || self.qualification.is_some()) {
                return Err("trace:reason14 must be the final step of an executable test".into());
            }
            if ran && step == "restart" {
                return Err(format!("run step before restart: {}", self.name));
            }
            ran |= step.starts_with("run:");
        }
        self.validate_qualification()?;
        Ok(())
    }

    #[cfg(unix)]
    pub(crate) fn support_paths(&self) -> impl Iterator<Item = (&str, String)> {
        let directory = self.program.as_deref().and_then(|program| program.rsplit_once('/'));
        self.support_files.iter().map(move |name| {
            let path = directory.map_or_else(|| name.clone(), |(parent, _)| format!("{parent}/{name}"));
            (name.as_str(), path)
        })
    }

    pub fn make_target(&self, build: &Path) -> Option<PathBuf> {
        self.program.as_ref().map(|program| build.join(program))
    }

    /// The goals the manifests gate dry-runs with the same BUILD directory.
    pub fn make_targets<'a>(&'a self, build: &'a Path) -> impl Iterator<Item = PathBuf> + 'a {
        self.make_target(build).into_iter().chain(
            self.support_files
                .iter()
                .map(|name| build.join(support_make_path(name))),
        )
    }
}

pub(crate) fn profile_error(windrivers: &Path, error: profile::Error) -> Error {
    let operational = error.is_read_failure();
    match error {
        profile::Error::Read { path, source } => Error::with_read_source(&path, source, operational),
        error => Error::new(&windrivers.join("profiles.toml"), error),
    }
}

/// Validate all declarations using the tree's profiles and return planner inputs.
/// The gate also dry-runs each returned declaration's make target.
pub fn load_plan_inputs(windrivers: &Path) -> Result<Vec<TestManifest>, Error> {
    let profiles = Profiles::load(windrivers).map_err(|error| profile_error(windrivers, error))?;
    let tests = windrivers.join("tests");
    let entries = fs::read_dir(&tests).map_err(|error| Error::read(&tests, error))?;
    let mut paths = Vec::new();
    for entry in entries {
        let entry = entry.map_err(|error| Error::read(&tests, error))?;
        if entry.file_name().to_string_lossy().ends_with(SUFFIX) {
            paths.push(entry.path());
        }
    }
    paths.sort_unstable();
    let manifests = paths
        .iter()
        .map(|path| {
            let text = profile::read_regular_text(path).map_err(|error| Error::read(path, error))?;
            TestManifest::parse(path, &text, &profiles)
        })
        .collect::<Result<Vec<_>, _>>()?;
    validate_plan_inputs(&tests, manifests)
}

pub(crate) fn validate_plan_inputs(tests: &Path, mut manifests: Vec<TestManifest>) -> Result<Vec<TestManifest>, Error> {
    manifests.sort_unstable_by(|left, right| left.name.cmp(&right.name));

    let by_name: BTreeMap<_, _> = manifests.iter().map(|test| (test.name.as_str(), test)).collect();
    let mut invocations = BTreeMap::new();
    for manifest in &manifests {
        let invocation = (
            manifest.qualification,
            manifest.program.as_deref().filter(|_| manifest.qualification.is_none()),
            &manifest.profile,
            manifest.session,
            &manifest.args,
            &manifest.reference_args,
            &manifest.steps,
        );
        if let Some(first) = invocations.insert(invocation, &manifest.name) {
            let path = tests.join(format!("{}{SUFFIX}", manifest.name));
            return Err(Error::new(
                &path,
                format!("duplicate invocation: {first} and {}", manifest.name),
            ));
        }
        for name in manifest.steps.iter().filter_map(|step| step.strip_prefix("run:")) {
            let path = tests.join(format!("{}{SUFFIX}", manifest.name));
            let Some(prerequisite) = by_name.get(name) else {
                return Err(Error::new(&path, format!("missing run prerequisite: {name}")));
            };
            let problem = if name == manifest.name {
                "self-referencing run prerequisite"
            } else if prerequisite.program.is_none() {
                "run prerequisite has no program"
            } else if prerequisite.profile != manifest.profile {
                "run prerequisite has a different profile"
            } else if prerequisite.session != manifest.session {
                "run prerequisite has a different session"
            } else if prerequisite.steps.iter().any(|step| step.starts_with("run:")) {
                "chained run prerequisite"
            } else {
                continue;
            };
            return Err(Error::new(&path, format!("{problem}: {name}")));
        }
    }
    Ok(manifests)
}

/// Check declarations and make targets. The gate supplies its bounded make
/// runner with private toolchain state and an explicit Windows test runner.
pub fn check_manifests<E: fmt::Display>(
    windrivers: &Path,
    build: &Path,
    mut dry_run: impl FnMut(&TestManifest, &Path) -> Result<(), E>,
) -> Result<(), Error> {
    for manifest in load_plan_inputs(windrivers)? {
        for target in manifest.make_targets(build) {
            dry_run(&manifest, &target).map_err(|error| {
                Error::new(
                    &windrivers.join("tests").join(format!("{}{SUFFIX}", manifest.name)),
                    format!("make target {}: {error}", target.display()),
                )
            })?;
        }
    }
    Ok(())
}
