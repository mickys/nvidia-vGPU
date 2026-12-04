use super::{extract, invalid, sha256};
use std::collections::{BTreeMap, BTreeSet};
use std::path::{Component, Path};
use std::{fs, io};

const REQUIRED: &[&str] = &[
    "gl.xml",
    "wgl.xml",
    "vk.xml",
    "cl.xml",
    "egl.xml",
    "xr.xml",
    "nvenc.h",
    "nvdec.h",
    "nvapi.h",
    "webgpu.idl",
    "webgl.idl",
    "webgl2.idl",
    "group__CUDA__TYPES.html",
];

fn flat_path(name: &str) -> bool {
    let path = Path::new(name);
    let mut parts = path.components();
    matches!(parts.next(), Some(Component::Normal(_)))
        && parts.next().is_none()
        && path.file_name().and_then(|part| part.to_str()) == Some(name)
}

fn modification(path: &str) -> io::Error {
    invalid(format!("modified: {path}"))
}

pub fn verify(snapshot: &Path, sdk: &Path, manifest: &[u8]) -> io::Result<usize> {
    let check = |file: &Path, path: &str, digest: &str, read_only: bool| {
        extract::require_regular(file).map_err(|error| {
            if matches!(error.kind(), io::ErrorKind::NotFound | io::ErrorKind::InvalidData) {
                modification(path)
            } else {
                error
            }
        })?;
        #[cfg(unix)]
        if read_only {
            use std::os::unix::fs::PermissionsExt;
            if file.metadata()?.permissions().mode() & 0o7777 != 0o444 {
                return Err(modification(path));
            }
        }
        #[cfg(not(unix))]
        let _ = read_only;
        if sha256(&fs::read(file)?) != digest {
            return Err(modification(path));
        }
        Ok(())
    };
    let stored = snapshot.join("MANIFEST");
    check(&stored, "MANIFEST", &sha256(manifest), false)?;
    let inputs = snapshot.join("inputs");
    match inputs.symlink_metadata() {
        Ok(metadata) if metadata.file_type().is_dir() => {}
        Ok(_) => return Err(modification("inputs")),
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Err(modification("inputs")),
        Err(error) => return Err(error),
    }

    let mut headers = BTreeMap::new();
    let mut files = BTreeSet::new();
    let mut provenance = false;
    let mut last = None;
    for line in std::str::from_utf8(manifest).map_err(invalid)?.lines() {
        let parts: Vec<_> = line.split_whitespace().collect();
        let [kind, digest, mode, path] = parts.as_slice() else {
            return Err(modification("MANIFEST"));
        };
        if last.is_some_and(|previous| previous >= (*kind, *path))
            || digest.len() != 64
            || !digest.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
        {
            return Err(modification("MANIFEST"));
        }
        last = Some((*kind, *path));
        match (*kind, *mode, *path) {
            ("file", "444", "PROVENANCE.toml") => {
                check(&snapshot.join(path), path, digest, true)?;
                provenance = true;
            }
            ("file", "444", path) if path.starts_with("inputs/") && flat_path(&path[7..]) => {
                check(&snapshot.join(path), path, digest, true)?;
                files.insert(&path[7..]);
            }
            ("sdk", "-", path) if path.starts_with("sdk/") => {
                headers.insert(path, *digest);
            }
            _ => return Err(modification(path)),
        }
    }

    if !provenance {
        return Err(modification("PROVENANCE.toml"));
    }
    for entry in fs::read_dir(snapshot)? {
        let entry = entry?;
        if !matches!(
            entry.file_name().to_str(),
            Some("MANIFEST" | "PROVENANCE.toml" | "inputs")
        ) {
            return Err(modification(&entry.file_name().to_string_lossy()));
        }
    }
    for entry in fs::read_dir(inputs)? {
        let entry = entry?;
        let name = entry.file_name();
        if !name.to_str().is_some_and(|name| files.contains(name)) {
            return Err(modification(&format!("inputs/{}", name.to_string_lossy())));
        }
    }
    for name in REQUIRED {
        if !files.contains(name) {
            return Err(modification(&format!("inputs/{name}")));
        }
    }
    let html = |name: &&str, prefix: &str| name.starts_with(prefix) && name.ends_with(".html");
    if !files
        .iter()
        .any(|name| html(name, "group__CUDA__") && *name != "group__CUDA__TYPES.html")
        || !files.iter().any(|name| html(name, "group__CUDART"))
        || files
            .iter()
            .any(|name| !REQUIRED.contains(name) && !html(name, "group__CUDA"))
    {
        return Err(modification("inputs"));
    }
    for file in extract::sdk_files(sdk)? {
        let relative = file.strip_prefix(sdk).expect("SDK listing is inside SDK");
        let path = format!("sdk/{}", relative.display());
        if !headers.contains_key(path.as_str()) {
            return Err(modification(&path));
        }
    }
    for (path, hash) in &headers {
        let (_, relative) = path.split_once('/').expect("SDK prefix checked");
        let (dir, filename) = relative.split_once('/').ok_or_else(|| modification(path))?;
        if !flat_path(dir)
            || !flat_path(filename)
            || !sdk
                .join(dir)
                .symlink_metadata()
                .is_ok_and(|metadata| metadata.file_type().is_dir())
        {
            return Err(modification(path));
        }
        check(&sdk.join(relative), path, hash, false)?;
    }
    Ok(headers.len())
}
