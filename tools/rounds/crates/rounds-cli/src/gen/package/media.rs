use super::{Path, fs, invalid, io};
use std::collections::{BTreeMap, BTreeSet};

const MANIFEST: &str = "SHA256SUMS";

fn filename(name: &str) -> io::Result<()> {
    let stem = name.split('.').next().unwrap_or_default().to_ascii_uppercase();
    let number_device = ["COM", "LPT"].iter().any(|prefix| {
        stem.strip_prefix(prefix)
            .is_some_and(|tail| tail.len() == 1 && tail.as_bytes()[0].is_ascii_digit())
    });
    if name.is_empty()
        || name.starts_with('.')
        || name.ends_with('.')
        || !name.bytes().all(|c| c.is_ascii_alphanumeric() || b"_.-".contains(&c))
        || matches!(stem.as_str(), "CON" | "PRN" | "AUX" | "NUL")
        || number_device
    {
        return Err(invalid(format!("invalid media filename: {name:?}")));
    }
    Ok(())
}

fn unique(seen: &mut BTreeSet<String>, name: &str) -> io::Result<()> {
    if !seen.insert(name.to_ascii_lowercase()) {
        return Err(invalid(format!("case-insensitive media collision: {name:?}")));
    }
    Ok(())
}

pub(super) fn required(inf: &Path) -> io::Result<BTreeSet<String>> {
    let name = inf
        .file_name()
        .and_then(|n| n.to_str())
        .ok_or_else(|| invalid("invalid INF name"))?;
    filename(name)?;
    let mut files = BTreeSet::from([name.to_owned()]);
    let mut seen = BTreeSet::from([name.to_ascii_lowercase()]);
    let source = fs::read_to_string(inf)?;
    let mut section = "";
    let mut catalog = None;
    for raw in source.trim_start_matches('\u{feff}').lines() {
        let line = raw.split(';').next().unwrap_or_default().trim();
        if let Some(header) = line.strip_prefix('[').and_then(|rest| rest.strip_suffix(']')) {
            section = header;
            continue;
        }
        let Some((key, value)) = line.split_once('=') else {
            continue;
        };
        let key = key.trim();
        if section.eq_ignore_ascii_case("SourceDisksFiles") {
            let name = key.trim_matches('"');
            filename(name)?;
            let subdir = value.split(',').nth(1).unwrap_or_default().trim().trim_matches('"');
            let path = match subdir {
                "" => name.to_owned(),
                "wow64" => format!("wow64/{name}"),
                _ => return Err(invalid("unexpected INF source subdirectory")),
            };
            unique(&mut seen, &path)?;
            files.insert(path);
        } else if section.eq_ignore_ascii_case("Version")
            && (key.eq_ignore_ascii_case("CatalogFile.ntamd64")
                || (catalog.is_none() && key.eq_ignore_ascii_case("CatalogFile")))
        {
            catalog = Some(value.trim().trim_matches('"'));
        }
    }
    let catalog = catalog
        .filter(|_| files.len() > 1)
        .ok_or_else(|| invalid("INF must declare SourceDisksFiles and a catalog"))?;
    filename(catalog)?;
    unique(&mut seen, catalog)?;
    files.insert(catalog.to_owned());
    Ok(files)
}

fn read_manifest(path: &Path) -> io::Result<BTreeMap<String, String>> {
    let mut hashes = BTreeMap::new();
    let mut seen = BTreeSet::new();
    for line in fs::read_to_string(path)?.lines() {
        let (digest, name) = line
            .split_at_checked(64)
            .filter(|(digest, _)| digest.bytes().all(|b| b.is_ascii_hexdigit()))
            .and_then(|(digest, tail)| {
                tail.strip_prefix("  ")
                    .or_else(|| tail.strip_prefix(" *"))
                    .map(|name| (digest, name))
            })
            .ok_or_else(|| invalid("invalid SHA256SUMS entry"))?;
        filename(name.strip_prefix("wow64/").unwrap_or(name))?;
        unique(&mut seen, name)?;
        hashes.insert(name.to_owned(), digest.to_ascii_lowercase());
    }
    Ok(hashes)
}

fn scan(root: &Path, nested: bool, allow_wow64: bool, files: &mut BTreeSet<String>) -> io::Result<()> {
    let mut seen = BTreeSet::new();
    for entry in fs::read_dir(root)? {
        let entry = entry?;
        let name = entry
            .file_name()
            .into_string()
            .map_err(|_| invalid("invalid media filename"))?;
        filename(&name)?;
        unique(&mut seen, &name)?;
        let kind = entry.file_type()?;
        match (nested, name.as_str()) {
            (false, MANIFEST) => continue,
            (false, "wow64") if kind.is_dir() && allow_wow64 => scan(&entry.path(), true, false, files)?,
            _ if kind.is_file() => {
                files.insert(if nested { format!("wow64/{name}") } else { name });
            }
            _ => return Err(invalid(format!("expected a regular media file: {name}"))),
        }
    }
    Ok(())
}

pub(super) fn check(inf: &Path) -> io::Result<()> {
    let required = required(inf)?;
    let root = inf
        .parent()
        .filter(|p| !p.as_os_str().is_empty())
        .unwrap_or(Path::new("."));
    let manifest = root.join(MANIFEST);
    match fs::symlink_metadata(&manifest) {
        Ok(metadata) if metadata.is_file() => {}
        Ok(_) => return Err(invalid("expected a regular SHA256SUMS file")),
        Err(error) if error.kind() == io::ErrorKind::NotFound => {
            for name in &required {
                if !root.join(name).is_file() {
                    return Err(invalid(format!("missing package file: {name}")));
                }
            }
            return Ok(());
        }
        Err(error) => return Err(error),
    }
    let hashes = read_manifest(&manifest)?;
    let mut files = BTreeSet::new();
    scan(
        root,
        false,
        hashes.keys().any(|name| name.starts_with("wow64/")),
        &mut files,
    )?;
    let listed = hashes.keys().cloned().collect::<BTreeSet<_>>();
    if files != listed
        || !required.is_subset(&files)
        || files.iter().any(|name| name.contains('/') && !required.contains(name))
    {
        return Err(invalid("media layout mismatch"));
    }
    for (name, digest) in hashes {
        if rounds_core::sha256_file(root.join(&name))? != digest {
            return Err(invalid(format!("SHA-256 mismatch: {name}")));
        }
    }
    Ok(())
}

#[cfg(all(test, target_os = "linux"))]
mod tests {
    use super::*;
    use crate::r#gen::package::Scratch;

    #[test]
    fn legacy_manifest_checks_payload_and_nested_layout() {
        let scratch = Scratch::new(&std::env::temp_dir(), "package-media").unwrap();
        let root = &scratch.0;
        let inf = root.join("osvgpu-wddm.inf");
        fs::write(
            &inf,
            include_str!("../../../../../tests/fixtures/wddm-package/osvgpu-wddm.inf"),
        )
        .unwrap();
        fs::write(
            root.join(MANIFEST),
            include_str!("../../../../../tests/fixtures/wddm-package/SHA256SUMS"),
        )
        .unwrap();
        fs::create_dir(root.join("wow64")).unwrap();
        let nested = root.join("wow64/umd32.dll");
        fs::write(&nested, "umd32\n").unwrap();
        fs::write(root.join("osvgpu-wddm.cat"), "catalog\n").unwrap();
        fs::write(root.join("osvgpu-wddm.sys"), "miniport\n").unwrap();
        check(&inf).unwrap();

        fs::write(&nested, "corrupted").unwrap();
        assert_eq!(
            check(&inf).unwrap_err().to_string(),
            "SHA-256 mismatch: wow64/umd32.dll"
        );
        fs::write(&nested, "umd32\n").unwrap();
        fs::rename(&nested, root.join("umd32.dll")).unwrap();
        assert_eq!(check(&inf).unwrap_err().to_string(), "media layout mismatch");
    }
}
