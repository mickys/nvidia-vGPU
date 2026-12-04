use std::ffi::OsString;
use std::fmt;
use std::fs;
use std::io;
use std::path::{Path, PathBuf};

#[cfg(unix)]
mod gate;
mod gl_fragment;
#[cfg(unix)]
pub use gate::{gen_parity, generated};
mod vulkan_catalog_sweep;
mod vulkan_icd_argv;
pub use vulkan_icd_argv::read_vulkan_icd_argv;
mod vulkan_registry;
mod vulkan_unsupported;

#[derive(Debug)]
pub enum GenError {
    Input(String),
    Io(PathBuf, io::Error),
    Canonical,
}

impl GenError {
    fn input(error: impl fmt::Display) -> Self {
        Self::Input(error.to_string())
    }
}

impl fmt::Display for GenError {
    fn fmt(&self, out: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Input(message) => out.write_str(message),
            Self::Io(path, error) => write!(out, "{}: {error}", path.display()),
            Self::Canonical => out.write_str("generator produced noncanonical bytes"),
        }
    }
}

impl std::error::Error for GenError {}

#[derive(Clone)]
pub enum Inputs {
    VulkanUnsupported {
        xml: PathBuf,
        commands: PathBuf,
    },
    VulkanCatalogSweep {
        xml: PathBuf,
        supplement: PathBuf,
        catalog: PathBuf,
    },
    GlFragment {
        source: PathBuf,
    },
    VulkanIcdArgv {
        tokens: Vec<OsString>,
    },
}

#[derive(Clone, Copy, PartialEq, Eq, serde::Serialize)]
#[serde(rename_all = "kebab-case")]
pub enum Kind {
    CheckedIn,
    Build,
}

pub trait Generator: Sync {
    fn name(&self) -> &'static str;
    fn kind(&self) -> Kind;
    fn generate(&self, inputs: &Inputs) -> Result<Vec<u8>, GenError>;
}

pub struct Row {
    pub name: &'static str,
    pub kind: Kind,
    pub output: &'static str,
    pub legacy: &'static str,
}

impl Generator for Row {
    fn name(&self) -> &'static str {
        self.name
    }

    fn kind(&self) -> Kind {
        self.kind
    }

    fn generate(&self, inputs: &Inputs) -> Result<Vec<u8>, GenError> {
        let bytes = match (self.name, inputs) {
            ("vulkan-unsupported", Inputs::VulkanUnsupported { xml, commands }) => {
                let supplement = commands.with_file_name("vulkan_registry_supplement.xml");
                let extra = supplement
                    .try_exists()
                    .map_err(|error| GenError::Io(supplement.clone(), error))?
                    .then(|| read(&supplement))
                    .transpose()?;
                let xml = read(xml)?;
                let xml = roxmltree::Document::parse(&xml).map_err(GenError::input)?;
                let extra = extra
                    .as_deref()
                    .map(roxmltree::Document::parse)
                    .transpose()
                    .map_err(GenError::input)?;
                let registry = vulkan_registry::Registry::new(&xml, extra.as_ref())?;
                vulkan_unsupported::generate(&registry, &read(commands)?)?
            }
            (
                "vulkan-catalog-sweep",
                Inputs::VulkanCatalogSweep {
                    xml,
                    supplement,
                    catalog,
                },
            ) => {
                let xml = read(xml)?;
                let extra = read(supplement)?;
                let xml = roxmltree::Document::parse(&xml).map_err(GenError::input)?;
                let extra = roxmltree::Document::parse(&extra).map_err(GenError::input)?;
                let registry = vulkan_registry::Registry::new(&xml, Some(&extra))?;
                vulkan_catalog_sweep::generate(&registry, &read(catalog)?)?
            }
            ("gl-fragment", Inputs::GlFragment { source }) => gl_fragment::generate(&read(source)?)?,
            ("vulkan-icd-argv", Inputs::VulkanIcdArgv { tokens }) => vulkan_icd_argv::generate(tokens)?,
            _ => return Err(GenError::input("inputs do not match generator")),
        };
        if bytes.starts_with(&[0xef, 0xbb, 0xbf])
            || bytes.contains(&b'\r')
            || !bytes.ends_with(b"\n")
            || bytes.ends_with(b"\n\n")
            || std::str::from_utf8(&bytes).is_err()
        {
            return Err(GenError::Canonical);
        }
        Ok(bytes)
    }
}

pub const GENERATORS: &[Row] = &[
    Row {
        name: "vulkan-unsupported",
        kind: Kind::CheckedIn,
        output: "windrivers2/tests/vulkan_unsupported_table.inc",
        legacy: "windrivers2/tools/gen_vulkan_unsupported.py",
    },
    Row {
        name: "vulkan-catalog-sweep",
        kind: Kind::Build,
        output: "$(BUILD)/vulkan_catalog_sweep.inc",
        legacy: "windrivers2/tools/gen_vulkan_catalog_sweep.py",
    },
    Row {
        name: "gl-fragment",
        kind: Kind::Build,
        output: "$(BUILD)/production_gl_fragment.h",
        legacy: "windrivers2/tools/extract_gl_fragment.py",
    },
    Row {
        name: "vulkan-icd-argv",
        kind: Kind::Build,
        output: "$(BUILD)/vulkan-icd-argv.record.new",
        legacy: "windrivers2/tools/record_vulkan_argv.py",
    },
];

fn read(path: &Path) -> Result<String, GenError> {
    fs::read_to_string(path).map_err(|error| GenError::Io(path.into(), error))
}

pub fn matches(path: &Path, bytes: &[u8]) -> Result<bool, GenError> {
    match fs::read(path) {
        Ok(previous) => Ok(previous == bytes),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(false),
        Err(error) => Err(GenError::Io(path.into(), error)),
    }
}

pub fn write(path: &Path, bytes: &[u8], create_parent: bool) -> Result<(), GenError> {
    use std::io::Write;
    use std::sync::atomic::{AtomicU64, Ordering};

    static SEQUENCE: AtomicU64 = AtomicU64::new(0);
    let operation = || -> io::Result<()> {
        let parent = path
            .parent()
            .filter(|parent| !parent.as_os_str().is_empty())
            .unwrap_or_else(|| Path::new("."));
        if create_parent {
            fs::create_dir_all(parent)?;
        }
        let (temp, mut file) = loop {
            let sequence = SEQUENCE.fetch_add(1, Ordering::Relaxed);
            let name = path
                .file_name()
                .ok_or_else(|| io::Error::other("output requires a filename"))?;
            let mut temp = name.to_os_string();
            temp.push(format!(".tmp.{}.{sequence:08x}", std::process::id()));
            let temp = parent.join(temp);
            match fs::OpenOptions::new().create_new(true).write(true).open(&temp) {
                Ok(file) => break (temp, file),
                Err(error) if error.kind() == io::ErrorKind::AlreadyExists => {}
                Err(error) => return Err(error),
            }
        };
        let outcome = file.write_all(bytes).and_then(|()| file.sync_all());
        drop(file);
        if let Err(error) = outcome.and_then(|()| fs::rename(&temp, path)) {
            let _ = fs::remove_file(temp);
            return Err(error);
        }
        fs::File::open(parent)?.sync_all()
    };
    operation().map_err(|error| GenError::Io(path.into(), error))
}

pub const VK_XML: &str = "/usr/share/vulkan/registry/vk.xml";

pub fn fixed_inputs(name: &str, tree: &Path) -> Option<Inputs> {
    let source = tree.join("windrivers2");
    let xml = PathBuf::from(VK_XML);
    match name {
        "vulkan-unsupported" => Some(Inputs::VulkanUnsupported {
            xml,
            commands: source.join("tests/vulkan_unsupported_commands.txt"),
        }),
        "vulkan-catalog-sweep" => Some(Inputs::VulkanCatalogSweep {
            xml,
            supplement: source.join("tests/vulkan_registry_supplement.xml"),
            catalog: source.join("nvos/catalog.json"),
        }),
        "gl-fragment" => Some(Inputs::GlFragment {
            source: source.join("src/um/osvgpu_gl_icd.cpp"),
        }),
        _ => None,
    }
}

pub fn digest(bytes: &[u8]) -> String {
    use sha2::Digest;
    format!("{:x}", sha2::Sha256::digest(bytes))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn fixture_root() -> PathBuf {
        Path::new(env!("CARGO_MANIFEST_DIR")).join("../../tests/fixtures/gen")
    }

    fn fixtures(row: &Row) {
        let cases = fixture_root().join(row.name);
        for case in fs::read_dir(cases).unwrap() {
            let case = case.unwrap().path();
            if !case.is_dir() {
                continue;
            }
            let inputs = match row.name {
                "vulkan-unsupported" => Inputs::VulkanUnsupported {
                    xml: case.join("vk.xml"),
                    commands: case.join("commands.txt"),
                },
                "vulkan-catalog-sweep" => Inputs::VulkanCatalogSweep {
                    xml: case.join("vk.xml"),
                    supplement: case.join("supplement.xml"),
                    catalog: case.join("catalog.json"),
                },
                "gl-fragment" => Inputs::GlFragment {
                    source: case.join("fragment.cpp"),
                },
                "vulkan-icd-argv" => Inputs::VulkanIcdArgv {
                    tokens: serde_json::from_slice::<Vec<String>>(&fs::read(case.join("tokens.json")).unwrap())
                        .unwrap()
                        .into_iter()
                        .map(OsString::from)
                        .collect(),
                },
                _ => panic!("missing fixture reader for {}", row.name),
            };
            let result = row.generate(&inputs);
            match fs::read_to_string(case.join("expected.exit")).unwrap().trim() {
                "0" => assert_eq!(
                    result.unwrap().as_slice(),
                    fs::read(case.join("expected")).unwrap(),
                    "{}",
                    case.display(),
                ),
                "1" => {
                    let error = result.unwrap_err();
                    assert!(matches!(error, GenError::Input(_)), "{error}");
                    assert_eq!(
                        error.to_string(),
                        fs::read_to_string(case.join("expected.err"))
                            .unwrap()
                            .trim_end_matches('\n'),
                        "{}",
                        case.display(),
                    );
                }
                other => panic!("unexpected fixture exit {other}"),
            }
        }
    }

    #[test]
    fn vulkan_unsupported() {
        fixtures(&GENERATORS[0]);
    }

    #[test]
    fn vulkan_catalog_sweep() {
        fixtures(&GENERATORS[1]);
    }

    #[test]
    fn gl_fragment() {
        fixtures(&GENERATORS[2]);
    }

    #[test]
    fn vulkan_icd_argv() {
        fixtures(&GENERATORS[3]);
    }
}
