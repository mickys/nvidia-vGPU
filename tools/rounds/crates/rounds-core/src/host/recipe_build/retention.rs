use super::{Commands, Journal, lifecycle};
use crate::host::output;
use serde_json::{Value, json};
use std::collections::BTreeSet;
use std::fs::{self, File};
use std::io;
use std::path::{Path, PathBuf};

pub(super) fn retire(root: &Path, commands: &mut impl Commands, journal: &mut Journal) -> io::Result<()> {
    let config: Value = serde_json::from_slice(&fs::read(root.join("config.json"))?)?;
    let keep = match config.get("keep_bases") {
        None => 2,
        Some(value) => serde_json::from_value::<usize>(value.clone())?,
    }
    .max(1);
    let pinned = match config.get("pinned_bases") {
        None => BTreeSet::new(),
        Some(value) => serde_json::from_value::<BTreeSet<String>>(value.clone())?,
    };
    if pinned.iter().any(|id| !crate::base::base_id(id)) {
        return Err(io::Error::other("invalid base ID in pinned_bases"));
    }
    let mut published: Vec<_> = journal
        .state
        .iter()
        .filter(|(_, row)| row["kind"] == "base" && row["op"] == "published")
        .map(|(id, row)| (row["seq"].as_u64(), id.clone()))
        .collect();
    published.sort_unstable_by(|a, b| b.cmp(a));
    let mut candidates: Vec<_> = published.into_iter().skip(keep).map(|(_, id)| (id, false)).collect();
    candidates.extend(
        journal
            .state
            .iter()
            .filter(|(_, row)| row["kind"] == "base" && row["op"] == "removing")
            .map(|(id, _)| (id.clone(), true)),
    );
    if candidates.is_empty() {
        return Ok(());
    }

    // Scan the whole host root, including unledgered overlays, before removing anything.
    // An unreadable image leaves its backing unknown, so abort the retirement pass.
    let real_root = root.canonicalize()?;
    let bases = lifecycle::fixed_dir(&real_root, &real_root.join("bases"))?;
    let mut users = BTreeSet::new();
    collect_backing(&real_root, commands, &mut users)?;
    for (id, removing) in candidates {
        let name = id
            .strip_prefix("base/")
            .filter(|name| crate::base::base_id(name))
            .ok_or_else(|| io::Error::other("invalid retirement base ID"))?;
        let row = &journal.state[&id];
        // A pin protects bases whose removal has not started. A started removal always completes:
        // its directory may already be partial, so it can no longer serve as a parent (#574 review).
        if (!removing && pinned.contains(name)) || row["external"] == true {
            continue;
        }
        let ledger_path = root.join("bases").join(name);
        if row["path"] != json!(ledger_path) {
            return Err(io::Error::other(format!("{id} has an unexpected retirement path")));
        }
        let dir = bases.join(name);
        if ["disk.qcow2", "work.qcow2"]
            .iter()
            .any(|name| users.contains(&dir.join(name)))
        {
            continue;
        }
        match fs::symlink_metadata(&dir) {
            Ok(_) => {
                lifecycle::fixed_dir(&real_root, &dir)?;
            }
            // A missing directory is already retired: an interrupted pass removed it, or it was
            // deleted outside the tool (b0015, 2026-12-07). Record the removal instead of failing
            // every later publish.
            Err(error) if error.kind() == io::ErrorKind::NotFound => (),
            Err(error) => return Err(error),
        }
        if !removing {
            journal.append("base", &id, "removing", json!({}))?;
        }
        lifecycle::remove(&dir)?;
        File::open(&bases)?.sync_all()?;
        journal.append("base", &id, "removed", json!({}))?;
    }
    Ok(())
}

fn collect_backing(dir: &Path, commands: &mut impl Commands, users: &mut BTreeSet<PathBuf>) -> io::Result<()> {
    for entry in fs::read_dir(dir)? {
        let entry = entry?;
        let path = entry.path();
        if entry.file_type()?.is_dir() {
            collect_backing(&path, commands, users)?;
        } else if path.extension().is_some_and(|ext| ext == "qcow2") {
            inspect_chain(path, commands, users)?;
        }
    }
    Ok(())
}

fn inspect_chain(mut path: PathBuf, commands: &mut impl Commands, users: &mut BTreeSet<PathBuf>) -> io::Result<()> {
    let mut chain = BTreeSet::new();
    let mut expected_format = Some(String::from("qcow2"));
    loop {
        let real = path.canonicalize()?;
        if !fs::metadata(&real)?.is_file() || !chain.insert(real) {
            return Err(io::Error::other(format!("invalid backing chain at {}", path.display())));
        }

        let image = path.to_str().ok_or_else(|| io::Error::other("non-UTF-8 image path"))?;
        let info: Value =
            serde_json::from_str(&output(commands, &["qemu-img", "info", "-U", "--output=json", image])?)?;
        let invalid = || io::Error::other(format!("incomplete image info for {image}"));
        let field = |key| {
            info.get(key)
                .map(|value| {
                    value
                        .as_str()
                        .filter(|s| !s.is_empty() && !s.contains('\0'))
                        .ok_or_else(invalid)
                })
                .transpose()
        };
        let format = field("format")?.ok_or_else(invalid)?;
        if field("filename")?.is_none()
            || info["virtual-size"].as_u64().is_none()
            || expected_format.as_deref().is_some_and(|expected| format != expected)
        {
            return Err(invalid());
        }
        let backing = field("backing-filename")?;
        let full = field("full-backing-filename")?;
        let backing_format = field("backing-filename-format")?;
        let Some(backing) = backing else {
            if full.is_some() || backing_format.is_some() {
                return Err(invalid());
            }
            return Ok(());
        };

        // Resolve relative links beside the image as opened, before canonicalizing for matching.
        let parent = path.parent().expect("absolute image path").join(backing);
        let real_parent = parent.canonicalize()?;
        if let Some(full) = full
            && (!Path::new(full).is_absolute() || Path::new(full).canonicalize()? != real_parent)
        {
            return Err(invalid());
        }
        users.insert(real_parent);
        path = parent;
        expected_format = backing_format.map(str::to_owned);
    }
}
