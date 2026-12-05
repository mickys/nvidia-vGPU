use super::{Commands, Journal, lifecycle};
use crate::host::backing;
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
    };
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
        if row["external"] == true {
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
            Err(error) if removing && error.kind() == io::ErrorKind::NotFound => (),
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
        } else if path.extension().is_some_and(|ext| ext == "qcow2")
            && let Some(parent) = backing(commands, &path)?
        {
            let parent = dir.join(parent);
            match parent.canonicalize() {
                Ok(real) => users.insert(real),
                Err(error) if error.kind() == io::ErrorKind::NotFound => users.insert(parent),
                Err(error) => return Err(error),
            };
        }
    }
    Ok(())
}
