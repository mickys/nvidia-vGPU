//! Named driver switch profiles (DESIGN §§2.1 and 6.6).

use serde::Deserialize;
use std::collections::{BTreeMap, BTreeSet};
use std::fmt;
use std::io;
use std::path::{Path, PathBuf};

#[derive(Clone, Copy, Debug, Deserialize, Eq, Ord, PartialEq, PartialOrd)]
#[serde(rename_all = "kebab-case")]
pub enum RiskClass {
    TestOnly,
    UserMode,
    MemoryManagement,
    Restart,
    KernelSubmit,
}

impl RiskClass {
    pub fn is_high(self) -> bool {
        self >= Self::MemoryManagement
    }

    pub fn as_str(self) -> &'static str {
        match self {
            Self::TestOnly => "test-only",
            Self::UserMode => "user-mode",
            Self::MemoryManagement => "memory-management",
            Self::Restart => "restart",
            Self::KernelSubmit => "kernel-submit",
        }
    }
}

#[derive(Debug, Clone)]
pub struct Profile {
    name: String,
    description: String,
    risk: RiskClass,
    switches: BTreeMap<String, u32>,
}

impl Profile {
    pub fn name(&self) -> &str {
        &self.name
    }

    pub fn description(&self) -> &str {
        &self.description
    }

    pub fn risk(&self) -> RiskClass {
        self.risk
    }

    pub fn switches(&self) -> &BTreeMap<String, u32> {
        &self.switches
    }

    pub fn make_args(&self) -> Vec<String> {
        self.switches
            .iter()
            .map(|(name, value)| format!("{name}={value}"))
            .collect()
    }

    pub fn canonical_text(&self) -> String {
        use fmt::Write as _;
        let mut text = format!("name={}\nrisk={}\n", self.name, self.risk.as_str());
        for (name, value) in &self.switches {
            writeln!(text, "switch {name}={value}").expect("writing to a String is infallible");
        }
        text
    }

    pub fn digest(&self) -> String {
        super::sha256(self.canonical_text().as_bytes()).expect("reading a slice is infallible")
    }
}

#[derive(Debug)]
pub struct Profiles(BTreeMap<String, Profile>);

#[derive(Debug)]
pub enum Error {
    Read { path: PathBuf, source: io::Error },
    Toml(toml::de::Error),
    Invalid(String),
}

impl Error {
    pub(crate) fn is_read_failure(&self) -> bool {
        matches!(self, Self::Read { path, source } if operational_read_error(path, source))
    }
}

pub(crate) fn operational_read_error(path: &Path, error: &io::Error) -> bool {
    !matches!(
        error.kind(),
        io::ErrorKind::NotFound | io::ErrorKind::NotADirectory | io::ErrorKind::InvalidData
    ) && std::fs::symlink_metadata(path).is_ok_and(|metadata| metadata.is_file() || metadata.is_dir())
}

pub(crate) fn read_regular_text(path: &Path) -> io::Result<String> {
    if !std::fs::symlink_metadata(path)?.is_file() {
        return Err(io::Error::new(io::ErrorKind::InvalidData, "expected a regular file"));
    }
    std::fs::read_to_string(path)
}

impl fmt::Display for Error {
    fn fmt(&self, out: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Read { path, source } => write!(out, "{}: {source}", path.display()),
            Self::Toml(source) => write!(out, "profiles.toml: {source}"),
            Self::Invalid(message) => out.write_str(message),
        }
    }
}

impl std::error::Error for Error {
    fn source(&self) -> Option<&(dyn std::error::Error + 'static)> {
        match self {
            Self::Read { source, .. } => Some(source),
            Self::Toml(source) => Some(source),
            Self::Invalid(_) => None,
        }
    }
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Document {
    schema: u32,
    profile: BTreeMap<String, Entry>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Entry {
    description: String,
    risk: RiskClass,
    switches: BTreeMap<String, i64>,
}

impl Profiles {
    /// Load profiles and check their declarations against the same source tree.
    pub fn load(windrivers: &Path) -> Result<Self, Error> {
        Self::load_inner(windrivers, true)
    }

    #[cfg(target_os = "linux")]
    pub(crate) fn load_for_comparison(windrivers: &Path) -> Result<Self, Error> {
        Self::load_inner(windrivers, false)
    }

    fn load_inner(windrivers: &Path, require_default: bool) -> Result<Self, Error> {
        let path = windrivers.join("profiles.toml");
        let text = read_text(&path)?;
        let mut declarations = BTreeSet::new();
        collect_assignments(&read_text(&windrivers.join("Makefile"))?, &mut declarations);
        collect_fragments(&windrivers.join("mk"), &mut declarations)?;
        Self::parse_inner(&text, Some(&declarations), require_default)
    }

    /// Parse and validate a document using names declared with make's `?=`.
    pub fn parse(text: &str, declarations: &BTreeSet<String>) -> Result<Self, Error> {
        Self::parse_inner(text, Some(declarations), true)
    }

    #[cfg(target_os = "linux")]
    pub(crate) fn parse_for_comparison(text: &str, declarations: Option<&BTreeSet<String>>) -> Result<Self, Error> {
        Self::parse_inner(text, declarations, false)
    }

    /// Resolve a profile's identity when the extracted tree will fail its mk directory check.
    #[cfg(target_os = "linux")]
    pub(crate) fn parse_without_declarations(text: &str) -> Result<Self, Error> {
        Self::parse_inner(text, None, true)
    }

    fn parse_inner(text: &str, declarations: Option<&BTreeSet<String>>, require_default: bool) -> Result<Self, Error> {
        let document: Document = toml::from_str(text).map_err(Error::Toml)?;
        if document.schema != 1 {
            return Err(Error::Invalid(format!(
                "unsupported profiles.toml schema {}",
                document.schema
            )));
        }
        match document.profile.get("default") {
            None if require_default => return Err(Error::Invalid("profiles.toml must declare profile.default".into())),
            Some(default) if !default.switches.is_empty() => {
                return Err(Error::Invalid("profile.default must have no switches".into()));
            }
            _ => {}
        }

        let mut profiles = BTreeMap::new();
        for (name, entry) in document.profile {
            // Profile names appear verbatim in newline-delimited key material.
            if !valid_name(&name) {
                return Err(Error::Invalid(format!("invalid profile name {name:?}")));
            }
            if entry.description.trim().is_empty() {
                return Err(Error::Invalid(format!("profile {name}: empty description")));
            }
            let mut switches = BTreeMap::new();
            for (switch, value) in entry.switches {
                let invalid = |reason| Error::Invalid(format!("profile {name}, switch {switch}: {reason}"));
                if TOOL_OWNED.contains(&switch.as_str()) {
                    return Err(invalid("tool-owned variable"));
                }
                if !allowed_switch(&switch) {
                    return Err(invalid("name is outside the profile switch allowlist"));
                }
                if declarations.is_some_and(|declarations| !declarations.contains(&switch)) {
                    return Err(invalid("missing ?= declaration in Makefile or mk fragments"));
                }
                let value = i32::try_from(value)
                    .ok()
                    .and_then(|value| u32::try_from(value).ok())
                    .ok_or_else(|| invalid("value must be in 0..=2147483647"))?;
                switches.insert(switch, value);
            }
            profiles.insert(
                name.clone(),
                Profile {
                    name,
                    description: entry.description,
                    risk: entry.risk,
                    switches,
                },
            );
        }
        Ok(Self(profiles))
    }

    pub fn get(&self, name: &str) -> Option<&Profile> {
        self.0.get(name)
    }

    pub fn iter(&self) -> impl Iterator<Item = &Profile> {
        self.0.values()
    }
}

pub(crate) fn valid_name(name: &str) -> bool {
    name.len() <= 40
        && name.as_bytes().first().is_some_and(u8::is_ascii_lowercase)
        && name
            .bytes()
            .all(|byte| byte.is_ascii_lowercase() || byte.is_ascii_digit() || byte == b'-')
}

const TOOL_OWNED: &[&str] = &[
    "WDDM_DRIVER_VER",
    "OSVGPU_PACKAGE_DIR",
    "OSVGPU_WGL_PACKAGE_DIR",
    "OSVGPU_RELEASE_DIR",
    "OSVGPU_CERT",
    "OSVGPU_KEY",
    "OSVGPU_CERT_DER",
    "OSVGPU_CA_CERT",
    "OSVGPU_CA_KEY",
    "OSVGPU_CA_DER",
    "OSVGPU_CA_SERIAL_ARGS",
    "OSVGPU_SIGN",
    "OSVGPU_CATGEN",
    "OSVGPU_HARDWARE_ID",
    "OSVGPU_CAT_OS",
    "OSVGPU_CAT_OS_ATTR",
    "OSVGPU_COMPILER_STAGE_ARGS",
    "OSVGPU_D3D_UMD_INTERFACE_VERSION",
    "OSVGPU_NVENC_REFERENCE",
    "OSVGPU_NVENC_VENDOR",
    "SDK_SHARED",
    "SDK_UM",
    "WDK_SHARED",
    "WDK_UM",
    "WDK_KM",
    "WDK_KM_LIB",
    "WINRC",
    "VULKAN_HEADERS",
    "BUILD",
    "CC",
    "CLANG",
    "CLANGXX",
    "WINCC",
    "WINCXX",
    "WIN32CC",
    "WIN32CXX",
    "WINDOWS_TEST_RUNNER",
];

fn allowed_switch(name: &str) -> bool {
    if matches!(name, "OSVGPU_DDI_TRACE" | "OSVGPU_KMD_SYMBOLS") {
        return true;
    }
    let Some((group, suffix)) = name.strip_prefix("OSVGPU_").and_then(|rest| rest.split_once('_')) else {
        return false;
    };
    matches!(group, "INTERNAL" | "DIAGNOSTIC" | "EXPERIMENTAL" | "ENABLE" | "TRIAL")
        && !suffix.is_empty()
        && suffix
            .bytes()
            .all(|byte| byte.is_ascii_uppercase() || byte.is_ascii_digit() || byte == b'_')
}

fn read_text(path: &Path) -> Result<String, Error> {
    read_regular_text(path).map_err(|source| Error::Read {
        path: path.into(),
        source,
    })
}

fn collect_fragments(path: &Path, declarations: &mut BTreeSet<String>) -> Result<(), Error> {
    let read_error = |source| Error::Read {
        path: path.into(),
        source,
    };
    if !std::fs::symlink_metadata(path).map_err(read_error)?.is_dir() {
        return Err(read_error(io::Error::new(
            io::ErrorKind::NotADirectory,
            "expected a directory",
        )));
    }
    for entry in std::fs::read_dir(path).map_err(read_error)? {
        let entry = entry.map_err(read_error)?;
        let kind = entry.file_type().map_err(read_error)?;
        let path = entry.path();
        if kind.is_dir() {
            collect_fragments(&path, declarations)?;
        } else if kind.is_file() && path.extension().is_some_and(|ext| ext == "mk") {
            collect_assignments(&read_text(&path)?, declarations);
        }
    }
    Ok(())
}

pub(crate) fn collect_assignments(text: &str, declarations: &mut BTreeSet<String>) {
    // Join make continuations so a continued recipe, comment, or variable value
    // cannot look like a separate declaration.
    let text = text.replace("\\\r\n", " ").replace("\\\n", " ");
    let mut define_depth = 0u32;
    for line in text.lines().filter(|line| !line.starts_with('\t')) {
        let line = line.split('#').next().unwrap_or_default().trim();
        let mut modifiers = line.split_ascii_whitespace();
        let keyword = modifiers.find(|word| !matches!(*word, "override" | "export" | "private"));
        match keyword {
            Some("define") => define_depth += 1,
            Some("endef") => define_depth = define_depth.saturating_sub(1),
            _ if define_depth == 0 => {
                let Some((lhs, _)) = line.split_once("?=") else {
                    continue;
                };
                let mut words = lhs.split_ascii_whitespace();
                let Some(name) = words.find(|word| !matches!(*word, "override" | "export" | "private")) else {
                    continue;
                };
                if words.next().is_none() && allowed_switch(name) {
                    declarations.insert(name.to_owned());
                }
            }
            _ => {}
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn recognizes_make_conditional_assignments() {
        let input = "\
 OSVGPU_INTERNAL_A?=0
export OSVGPU_INTERNAL_B ?= 1
# OSVGPU_INTERNAL_COMMENT ?= 1
OSVGPU_INTERNAL_SIMPLE := 1
OSVGPU_INTERNAL_NORMAL = 1
target: OSVGPU_INTERNAL_TARGET ?= 1
OSVGPU_INTERNAL_TARGET : OSVGPU_INTERNAL_SPACED ?= 1
\tOSVGPU_INTERNAL_RECIPE ?= 1
# continued comment \\\nOSVGPU_INTERNAL_CONTINUATION ?= 1
define macro
OSVGPU_INTERNAL_MACRO ?= 1
endef
";
        let mut names = BTreeSet::new();
        collect_assignments(input, &mut names);
        assert_eq!(
            names,
            ["OSVGPU_INTERNAL_A", "OSVGPU_INTERNAL_B"].map(str::to_owned).into()
        );
    }
}
