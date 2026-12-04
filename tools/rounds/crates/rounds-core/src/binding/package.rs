//! Package-relative files registered by the selected display INF.

use std::{collections::BTreeMap, io};

/// Read the AddReg sections for the selected install section. If the caller
/// has no section name, require the INF to name a single install section in
/// its manufacturer model tables.
pub fn registered_paths(
    inf: &str,
    install_section: Option<&str>,
    mut read_manifest: impl FnMut(&str) -> io::Result<String>,
) -> io::Result<Vec<String>> {
    paths(inf, install_section, |path| {
        library_path(path, &read_manifest(path)?).map(Some)
    })
}

/// A missing or unreadable guest ICD can still be hashed (or reported missing)
/// and compared to the trusted artifact. Its unverified library path is optional.
pub fn reported_paths(inf: &str, mut read_manifest: impl FnMut(&str) -> io::Result<String>) -> io::Result<Vec<String>> {
    paths(inf, None, |path| {
        Ok(read_manifest(path).and_then(|text| library_path(path, &text)).ok())
    })
}

fn library_path(path: &str, text: &str) -> io::Result<String> {
    let manifest: serde_json::Value = serde_json::from_str(text.trim_start_matches('\u{feff}'))?;
    let library = manifest["ICD"]["library_path"]
        .as_str()
        .ok_or_else(|| invalid("Vulkan manifest is missing ICD.library_path"))?;
    let parent = path.rsplit_once('/').map_or("", |(parent, _)| parent);
    resolve(parent, library)
}

fn paths(
    inf: &str,
    install_section: Option<&str>,
    mut library: impl FnMut(&str) -> io::Result<Option<String>>,
) -> io::Result<Vec<String>> {
    let sections = sections(inf);
    let install = match install_section {
        Some(name) => name.to_ascii_lowercase(),
        None => single_install_section(&sections)?,
    };
    let add_reg = sections
        .get(&install)
        .ok_or_else(|| invalid("display INF is missing the selected install section"))?
        .iter()
        .filter_map(|line| line.split_once('='))
        .filter(|(key, _)| key.trim().eq_ignore_ascii_case("AddReg"))
        .flat_map(|(_, names)| names.split(','));
    let mut paths = BTreeMap::new();
    for section in add_reg {
        let rows = sections
            .get(&section.trim().to_ascii_lowercase())
            .ok_or_else(|| invalid("display INF is missing a referenced AddReg section"))?;
        for row in rows {
            let fields = fields(row);
            let name = fields.get(2).copied().unwrap_or_default();
            if !["UserModeDriverName", "UserModeDriverNameWoW", "VulkanDriverName"]
                .iter()
                .any(|value| name.eq_ignore_ascii_case(value))
            {
                continue;
            }
            for value in fields.iter().skip(4) {
                let relative = value
                    .strip_prefix(r"%13%\")
                    .ok_or_else(|| invalid("registered display file is outside the package"))?;
                let path = resolve("", relative)?;
                if name.eq_ignore_ascii_case("VulkanDriverName")
                    && let Some(dll) = library(&path)?
                {
                    paths.entry(dll.to_ascii_lowercase()).or_insert(dll);
                }
                paths.entry(path.to_ascii_lowercase()).or_insert(path);
            }
        }
    }
    Ok(paths.into_values().collect())
}

fn invalid(message: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message)
}

fn sections(inf: &str) -> BTreeMap<String, Vec<&str>> {
    let mut sections: BTreeMap<String, Vec<&str>> = BTreeMap::new();
    let mut name = String::new();
    for line in inf.lines() {
        let line = line
            .trim_start_matches('\u{feff}')
            .split(';')
            .next()
            .unwrap_or_default()
            .trim();
        if let Some(header) = line.strip_prefix('[').and_then(|line| line.strip_suffix(']')) {
            name = header.to_ascii_lowercase();
            sections.entry(name.clone()).or_default();
        } else if !line.is_empty() && !name.is_empty() {
            sections.entry(name.clone()).or_default().push(line);
        }
    }
    sections
}

fn fields(row: &str) -> Vec<&str> {
    let mut quoted = false;
    row.split(|character| {
        if character == '"' {
            quoted = !quoted;
        }
        character == ',' && !quoted
    })
    .map(|field| field.trim().trim_matches('"'))
    .collect()
}

fn single_install_section(sections: &BTreeMap<String, Vec<&str>>) -> io::Result<String> {
    let mut installs = std::collections::BTreeSet::new();
    for row in sections.get("manufacturer").into_iter().flatten() {
        let Some((_, models)) = row.split_once('=') else {
            continue;
        };
        let fields = fields(models);
        let model = fields[0].to_ascii_lowercase();
        let decorated = fields[1..]
            .iter()
            .map(|platform| format!("{model}.{}", platform.to_ascii_lowercase()));
        for table in std::iter::once(model.clone()).chain(decorated) {
            for row in sections.get(&table).into_iter().flatten() {
                if let Some((_, install)) = row.split_once('=') {
                    installs.insert(
                        install
                            .split(',')
                            .next()
                            .unwrap_or_default()
                            .trim()
                            .to_ascii_lowercase(),
                    );
                }
            }
        }
    }
    super::only(installs.into_iter()).ok_or_else(|| invalid("display INF does not identify a unique install section"))
}

fn resolve(parent: &str, relative: &str) -> io::Result<String> {
    if relative.is_empty() || relative.starts_with(['/', '\\']) || relative.contains(':') {
        return Err(invalid("invalid package-relative display file"));
    }
    let mut parts: Vec<_> = parent.split('/').filter(|part| !part.is_empty()).collect();
    for part in relative.split(['/', '\\']) {
        match part {
            "" | "." => {}
            ".." if parts.pop().is_none() => return Err(invalid("display file escapes the package")),
            ".." => {}
            _ => parts.push(part),
        }
    }
    if parts.is_empty() {
        return Err(invalid("empty package-relative display file"));
    }
    Ok(parts.join("/"))
}
