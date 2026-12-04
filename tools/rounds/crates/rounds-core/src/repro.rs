//! Exact comparison of independently measured artifact file inventories.

use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::io;

#[cfg(target_os = "linux")]
mod replay;
#[cfg(all(test, target_os = "linux"))]
pub(crate) use replay::iso_arguments;
#[cfg(target_os = "linux")]
pub(crate) use replay::make_iso_with_program;
#[cfg(target_os = "linux")]
pub use replay::{ScratchBuild, compare_builds, make_iso};

#[derive(Debug, Clone, Copy, PartialEq, Eq, Deserialize, Serialize)]
#[serde(rename_all = "kebab-case")]
pub enum Outcome {
    Identical,
    MaskedCodeview,
    Different,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Deserialize, Serialize)]
#[serde(rename_all = "kebab-case")]
pub enum Reason {
    Rsds,
    MulticallLog,
    ReplayMismatch,
    ReplayFailed,
    Scratch,
    Toolchain,
}

#[derive(Clone, Copy)]
pub struct FileDigest<'a> {
    pub path: &'a str,
    pub sha256: &'a str,
    pub unsigned_sha256: Option<&'a str>,
}

#[derive(Debug, PartialEq, Eq, Serialize)]
pub struct Repro {
    pub checked: bool,
    pub identical: bool,
    pub outcome: Outcome,
    pub reason: Option<Reason>,
    pub reason_detail: Option<String>,
    pub differences: Vec<Difference>,
}

#[derive(Debug, PartialEq, Eq, Serialize)]
pub struct Difference {
    pub path: String,
    pub sha256_a: Option<String>,
    pub sha256_b: Option<String>,
    pub unsigned_sha256_a: Option<String>,
    pub unsigned_sha256_b: Option<String>,
    pub masked: bool,
    pub masked_sha256_a: Option<String>,
    pub masked_sha256_b: Option<String>,
}

/// Compare all manifest roles, using fresh hashes of the files in each build.
/// The caller supplies complete inventories measured under one build identity.
pub fn compare(a: &[FileDigest<'_>], b: &[FileDigest<'_>]) -> io::Result<Repro> {
    let mut files = BTreeMap::<_, [Option<FileDigest<'_>>; 2]>::new();
    for (side, inventory) in [a, b].into_iter().enumerate() {
        for file in inventory {
            if files.entry(file.path).or_default()[side].replace(*file).is_some() {
                return Err(io::Error::new(
                    io::ErrorKind::InvalidData,
                    format!("duplicate artifact path: {}", file.path),
                ));
            }
        }
    }

    let mut differences = Vec::new();
    for (path, [a, b]) in files {
        let sha256_a = a.map(|file| file.sha256);
        let sha256_b = b.map(|file| file.sha256);
        if sha256_a != sha256_b {
            differences.push(Difference {
                path: path.into(),
                masked: false,
                masked_sha256_a: None,
                masked_sha256_b: None,
                sha256_a: sha256_a.map(str::to_owned),
                sha256_b: sha256_b.map(str::to_owned),
                unsigned_sha256_a: a.and_then(|file| file.unsigned_sha256).map(str::to_owned),
                unsigned_sha256_b: b.and_then(|file| file.unsigned_sha256).map(str::to_owned),
            });
        }
    }

    Ok(Repro {
        outcome: if differences.is_empty() {
            Outcome::Identical
        } else {
            Outcome::Different
        },
        checked: true,
        identical: differences.is_empty(),
        reason: None,
        reason_detail: None,
        differences,
    })
}

/// Diagnostic digest of a signed PE image, with the checksum and certificate
/// table zeroed as specified by DESIGN §6.2. Unsigned or invalid images have
/// no diagnostic digest.
pub fn unsigned_sha256(pe: &[u8]) -> Option<String> {
    use sha2::{Digest, Sha256};

    if !pe.starts_with(b"MZ") {
        return None;
    }
    let word = |offset: usize| {
        let bytes = pe.get(offset..offset.checked_add(4)?)?;
        Some(u32::from_le_bytes(bytes.try_into().ok()?) as usize)
    };
    let header = word(0x3c)?;
    let optional = header.checked_add(24)?;
    if pe.get(header..header.checked_add(4)?)? != b"PE\0\0" {
        return None;
    }
    let size = u16::from_le_bytes(pe.get(header + 20..header + 22)?.try_into().ok()?) as usize;
    let end = optional.checked_add(size)?;
    let optional_header = pe.get(optional..end)?;
    let security = match optional_header.get(..2)? {
        [0x0b, 0x01] => 128,
        [0x0b, 0x02] => 144,
        _ => return None,
    };
    if security + 8 > size || word(optional + security - 36)? < 5 {
        return None;
    }
    let start = word(optional + security)?;
    let length = word(optional + security + 4)?;
    let after_table = start.checked_add(length)?;
    if start < end || length < 8 || after_table > pe.len() {
        return None;
    }

    let checksum = optional + 64;
    let mut digest = Sha256::new();
    digest.update(&pe[..checksum]);
    digest.update([0; 4]);
    digest.update(&pe[checksum + 4..start]);
    let zeros = [0; 4096];
    for block in pe[start..after_table].chunks(zeros.len()) {
        digest.update(&zeros[..block.len()]);
    }
    digest.update(&pe[after_table..]);
    Some(format!("{:x}", digest.finalize()))
}
