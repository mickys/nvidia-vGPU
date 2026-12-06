//! Guest output directories and reference file transfers (DESIGN §§6.9, 9.4.1, 9.5).

use serde::{Deserialize, Serialize};
use std::fs;
use std::io;
use std::path::Path;

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct OutputFile {
    pub(crate) components: Vec<String>,
    pub(crate) bytes: u64,
}

fn invalid(message: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message)
}

fn valid_component(name: &str) -> bool {
    !name.is_empty() && !name.ends_with(['.', ' ']) && !name.contains(['\\', '/', ':', '\0'])
}

pub(crate) fn inspect(root: &Path) -> io::Result<Vec<OutputFile>> {
    fn walk(path: &Path, components: &mut Vec<String>, files: &mut Vec<OutputFile>) -> io::Result<()> {
        for entry in fs::read_dir(path)? {
            let entry = entry?;
            let name = entry
                .file_name()
                .into_string()
                .map_err(|_| invalid("non-Unicode output filename"))?;
            if !valid_component(&name) {
                return Err(invalid("invalid output filename"));
            }
            components.push(name);
            let metadata = fs::symlink_metadata(entry.path())?;
            if redirected(&metadata) {
                return Err(invalid("redirected reference output"));
            }
            if metadata.is_dir() {
                walk(&entry.path(), components, files)?;
            } else if metadata.is_file() {
                files.push(OutputFile {
                    components: components.clone(),
                    bytes: metadata.len(),
                });
            } else {
                return Err(invalid("reference output must be a regular file"));
            }
            components.pop();
        }
        Ok(())
    }

    check_ancestors(root)?;
    let mut files = Vec::new();
    walk(root, &mut Vec::new(), &mut files)?;
    files.sort_by(|a, b| a.components.cmp(&b.components));
    Ok(files)
}

fn redirected(metadata: &fs::Metadata) -> bool {
    #[cfg(windows)]
    {
        use std::os::windows::fs::MetadataExt;
        const FILE_ATTRIBUTE_REPARSE_POINT: u32 = 0x400;
        metadata.file_attributes() & FILE_ATTRIBUTE_REPARSE_POINT != 0
    }
    #[cfg(not(windows))]
    metadata.file_type().is_symlink()
}

fn check_ancestors(path: &Path) -> io::Result<()> {
    for component in path.ancestors().filter(|ancestor| !ancestor.as_os_str().is_empty()) {
        match fs::symlink_metadata(component) {
            Ok(metadata) if redirected(&metadata) => return Err(invalid("redirected output directory")),
            Err(error) if error.kind() != io::ErrorKind::NotFound => return Err(error),
            _ => {}
        }
    }
    Ok(())
}

/// Create a fresh output directory for the runner's exec helper.
pub fn create_output_dir(path: &Path) -> io::Result<()> {
    check_ancestors(path)?;
    let parent = path.parent().ok_or_else(|| invalid("missing output parent"))?;
    fs::create_dir_all(parent)?;
    fs::create_dir(path)
}

/// Used by the runner's file-list helper, invoked through the existing exec op.
pub fn write_listing(path: &Path, output: impl io::Write) -> io::Result<()> {
    serde_json::to_writer(output, &inspect(path)?)?;
    Ok(())
}

#[cfg(unix)]
mod host;
#[cfg(unix)]
pub use host::GuestOutputs;
