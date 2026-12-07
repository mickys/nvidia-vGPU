use super::{Commands, LEFTOVERS, lifecycle, live, output};
use lifecycle::{Journal, base_dir, child_id, fixed_dir, refuse, remove, slot_dir};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::collections::BTreeMap;
use std::fs::{self, File};
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::time::Duration;

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Action {
    Create,
    Restore,
    Remove,
}

pub fn apply(
    commands: &mut impl Commands,
    root: &Path,
    journal: &mut Journal,
    action: Action,
    slot: &str,
    key: &str,
) -> io::Result<bool> {
    apply_with_exchange(commands, root, journal, action, slot, key, exchange_dirs)
}

fn exchange_dirs(stage: &Path, dir: &Path) -> io::Result<()> {
    #[cfg(target_os = "linux")]
    return crate::sys_unix::rename_exchange(stage, dir).map_err(|error| {
        if matches!(error.raw_os_error(), Some(libc::EINVAL | libc::ENOSYS)) {
            refuse(format!(
                "snapshot restore requires atomic directory exchange (renameat2 RENAME_EXCHANGE): {error}"
            ))
        } else {
            io::Error::other(format!("snapshot directory exchange failed: {error}"))
        }
    });
    #[cfg(not(target_os = "linux"))]
    {
        let _ = (stage, dir);
        Err(refuse("snapshot restore requires Linux atomic directory exchange"))
    }
}

fn apply_with_exchange(
    commands: &mut impl Commands,
    root: &Path,
    journal: &mut Journal,
    action: Action,
    slot: &str,
    key: &str,
    exchange: impl FnOnce(&Path, &Path) -> io::Result<()>,
) -> io::Result<bool> {
    if key.len() != 64 || !key.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b)) {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "invalid snapshot key"));
    }
    let id = format!("snapshot/{key}");
    let record = journal.state.get(&id).cloned().unwrap_or_default();
    if action == Action::Remove {
        if record.is_null() || record["op"] == "removed" {
            return Ok(false);
        }
        let base = record["base"]
            .as_str()
            .and_then(|base| base.strip_prefix("base/"))
            .filter(|base| crate::base::base_id(base))
            .ok_or_else(|| refuse("invalid snapshot base"))?;
        let path = root.join("bases").join(base).join("snapshots");
        if path.try_exists()? {
            fixed_dir(root, &path)?;
            journal.append("snapshot", &id, "removing", json!({}))?;
            remove(&path.join(key))?;
            File::open(path)?.sync_all()?;
        }
        journal.append("snapshot", &id, "removed", json!({}))?;
        return Ok(true);
    }

    let child = child_id(&journal.state, slot)?;
    let base = journal.state[&child]["base"]
        .as_str()
        .ok_or_else(|| refuse("child lacks base"))?
        .to_owned();
    let parent = base_dir(root, &base)?.join("snapshots");
    let path = parent.join(key);
    let exists = live(&record) && record["base"] == base;
    if !record.is_null() && record["base"] != base {
        return Ok(false);
    }
    if action == Action::Restore && !exists {
        return Ok(false);
    }
    if action == Action::Create && exists {
        fixed_dir(root, &path)?;
        return Ok(true);
    }
    let dir = slot_dir(root, slot)?;
    let domain = format!("vgpu-round-{slot}");
    if output(commands, &["virsh", "domstate", &domain])?.trim() != "shut off" {
        return Err(refuse("snapshot requires a shut-off child"));
    }

    match action {
        Action::Create if !exists => {
            if journal.state[&child]["resetting"] == true {
                return Err(refuse("child reset is incomplete"));
            }
            super::stop::stop_tpm(commands, &domain)?;
            if !parent.try_exists()? {
                fs::create_dir(&parent)?;
                File::open(parent.parent().unwrap())?.sync_all()?;
            }
            fixed_dir(root, &parent)?;
            if record["op"] == "removing" {
                return Err(refuse("snapshot removal is incomplete"));
            }
            if record["op"] == "intent" {
                remove(&path)?;
            }
            journal.append("snapshot", &id, "intent", json!({"base":base, "path":path}))?;
            fs::create_dir(&path)?;
            copy(commands, &dir, &path)?;
            let bytes = serde_json::to_vec(&inventory(&path)?)?;
            let mut manifest = File::create(path.join("manifest.json"))?;
            manifest.write_all(&bytes)?;
            manifest.sync_all()?;
            File::open(&path)?.sync_all()?;
            File::open(&parent)?.sync_all()?;
            journal.append(
                "snapshot",
                &id,
                "created",
                json!({"manifest_sha256":crate::sha256(bytes.as_slice())?}),
            )?;
        }
        Action::Restore => {
            fixed_dir(root, &path)?;
            let manifest = read_manifest(&path, &record)?;
            verify(&path, &manifest)?;
            discard_stage(&dir)?;
            let (stage, stage_handle) = create_stage(&dir)?;
            let exchanged = (|| {
                prepare_restore(commands, &dir, &path, &stage, &manifest)?;
                super::stop::stop_tpm(commands, &domain)?;
                journal.append(
                    "child",
                    &child,
                    "created",
                    json!({"resetting":true,"restoring_snapshot":true}),
                )?;
                check_stage(&stage, &stage_handle)?;
                exchange(&stage, &dir)
            })();
            if let Err(error) = exchanged {
                discard_restore_stage(&dir, &stage)?;
                return Err(error);
            }
            verify(&dir, &manifest)?;
            remove(&stage)?;
            File::open(dir.parent().unwrap())?.sync_all()?;
            journal.append(
                "child",
                &child,
                "created",
                json!({"resetting":false,"restoring_snapshot":false}),
            )?;
        }
        Action::Create | Action::Remove => {}
    }
    Ok(true)
}

#[derive(Debug, Deserialize, PartialEq, Eq, Serialize)]
struct Member {
    bytes: u64,
    sha256: String,
}

type Manifest = BTreeMap<String, Member>;

fn inventory(dir: &Path) -> io::Result<Manifest> {
    fn visit(root: &Path, path: &Path, files: &mut Manifest) -> io::Result<()> {
        let metadata = path.symlink_metadata()?;
        if metadata.is_dir() {
            for entry in path.read_dir()? {
                visit(root, &entry?.path(), files)?;
            }
        } else if metadata.is_file() {
            let name = path
                .strip_prefix(root)
                .unwrap()
                .to_str()
                .ok_or_else(|| refuse("invalid snapshot member name"))?;
            files.insert(
                name.to_owned(),
                Member {
                    bytes: metadata.len(),
                    sha256: crate::sha256_file(path)?,
                },
            );
        } else {
            return Err(refuse("unexpected snapshot file type"));
        }
        Ok(())
    }

    let mut files = Manifest::new();
    for name in LEFTOVERS {
        let path = dir.join(name);
        let kind = path.symlink_metadata()?.file_type();
        if !(if name == "tpm-state" {
            kind.is_dir()
        } else {
            kind.is_file()
        }) {
            return Err(refuse(format!("unexpected snapshot member type: {name}")));
        }
        visit(dir, &path, &mut files)?;
    }
    Ok(files)
}

fn read_manifest(path: &Path, record: &Value) -> io::Result<Manifest> {
    let path = path.join("manifest.json");
    if !path.symlink_metadata().is_ok_and(|metadata| metadata.is_file()) {
        return Err(refuse("snapshot manifest is missing or invalid"));
    }
    let bytes = fs::read(path)?;
    if record["manifest_sha256"].as_str() != Some(crate::sha256(bytes.as_slice())?.as_str()) {
        return Err(refuse("snapshot manifest checksum mismatch"));
    }
    serde_json::from_slice(&bytes).map_err(|error| refuse(format!("invalid snapshot manifest: {error}")))
}

fn verify(path: &Path, manifest: &Manifest) -> io::Result<()> {
    let actual = inventory(path).map_err(|error| refuse(format!("cannot verify snapshot files: {error}")))?;
    if actual != *manifest {
        return Err(refuse("snapshot file size or checksum mismatch"));
    }
    Ok(())
}

fn create_stage(dir: &Path) -> io::Result<(PathBuf, File)> {
    // Never reuse a pathname that a surviving exchange helper may still hold.
    let mut nonce = [0; 16];
    File::open("/dev/urandom")?.read_exact(&mut nonce)?;
    let stage = dir.with_extension(format!("snapshot-restore-{:032x}", u128::from_be_bytes(nonce)));
    fs::create_dir(&stage)?;
    let handle = File::open(&stage)?;
    Ok((stage, handle))
}

fn check_stage(stage: &Path, handle: &File) -> io::Result<()> {
    use std::os::unix::fs::MetadataExt;

    let expected = handle.metadata()?;
    let actual = stage.symlink_metadata()?;
    if !actual.is_dir() || (actual.dev(), actual.ino()) != (expected.dev(), expected.ino()) {
        return Err(refuse("snapshot restore staging directory changed"));
    }
    Ok(())
}

/// Remove interrupted restore stages while the caller holds the slot lock.
pub fn discard_stage(dir: &Path) -> io::Result<()> {
    let legacy = dir.with_extension("snapshot-restore");
    let name = legacy.file_name().unwrap().to_string_lossy();
    let prefix = format!("{name}-");
    let parent = dir.parent().unwrap();
    let mut stages = Vec::new();
    for entry in parent.read_dir()? {
        let entry = entry?;
        let filename = entry.file_name();
        let filename = filename.to_string_lossy();
        if filename == name
            || filename.strip_prefix(&prefix).is_some_and(|nonce| {
                nonce.len() == 32 && nonce.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
            })
        {
            stages.push(entry.path());
        }
    }
    for stage in stages {
        discard_restore_stage(dir, &stage)?;
    }
    Ok(())
}

fn discard_restore_stage(dir: &Path, stage: &Path) -> io::Result<()> {
    if !stage.symlink_metadata()?.is_dir() {
        return remove(stage);
    }
    // Fence any exchange helper left by an older binary before rolling back. After a successful
    // exchange the old slot has no carried directories, so there is nothing to move.
    let (retired, _) = create_stage(dir)?;
    fs::rename(stage, &retired)?;
    for entry in retired.read_dir()? {
        let entry = entry?;
        let name = entry.file_name();
        if entry.file_type()?.is_dir() && !LEFTOVERS.iter().any(|member| name == *member) {
            let target = dir.join(name);
            match target.symlink_metadata() {
                Err(error) if error.kind() == io::ErrorKind::NotFound => fs::rename(entry.path(), target)?,
                Err(error) => return Err(error),
                Ok(_) => return Err(refuse("slot entry already exists during restore rollback")),
            }
        }
    }
    File::open(dir)?.sync_all()?;
    remove(&retired)?;
    File::open(dir.parent().unwrap())?.sync_all()
}

fn prepare_restore(
    commands: &mut impl Commands,
    dir: &Path,
    snapshot: &Path,
    stage: &Path,
    manifest: &Manifest,
) -> io::Result<()> {
    copy(commands, snapshot, stage)?;
    verify(stage, manifest)?;
    // Keep the slot lock on the same inode across the directory exchange.
    for entry in dir.read_dir()? {
        let entry = entry?;
        let name = entry.file_name();
        if LEFTOVERS.iter().any(|member| name == *member) {
            continue;
        }
        let kind = entry.file_type()?;
        if kind.is_file() {
            fs::hard_link(entry.path(), stage.join(&name))?;
        } else if kind.is_dir() {
            fs::rename(entry.path(), stage.join(&name))?;
        } else {
            return Err(refuse("unsupported slot entry type during snapshot restore"));
        }
    }
    fs::set_permissions(stage, dir.metadata()?.permissions())?;
    File::open(stage)?.sync_all()?;
    File::open(dir.parent().unwrap())?.sync_all()
}

/// Host-local GC handles interrupted writes and snapshots whose base has retired.
/// Artifact retention decisions belong to the controller's GC.
pub fn gc_keys(state: &super::Ledger) -> Vec<String> {
    state
        .iter()
        .filter_map(|(id, record)| {
            let key = id.strip_prefix("snapshot/")?;
            let base_live = record["base"].as_str().and_then(|id| state.get(id)).is_some_and(live);
            (matches!(record["op"].as_str(), Some("intent" | "removing")) || (live(record) && !base_live))
                .then(|| key.to_owned())
        })
        .collect()
}

fn copy(commands: &mut impl Commands, from: &Path, to: &Path) -> io::Result<()> {
    let deadline = std::time::Instant::now() + Duration::from_secs(900);
    for name in LEFTOVERS {
        let source = from.join(name);
        let target = to.join(name);
        let exchange = commands.run_with_timeout(
            &[
                "cp",
                "-a",
                "--reflink=auto",
                "--sparse=always",
                "--",
                source.to_str().ok_or_else(|| refuse("invalid snapshot source"))?,
                target.to_str().ok_or_else(|| refuse("invalid snapshot destination"))?,
            ],
            deadline.saturating_duration_since(std::time::Instant::now()),
        )?;
        if super::command_exit(&exchange, &["cp"])? != 0 {
            return Err(io::Error::other(format!("snapshot copy failed for {name}")));
        }
        sync(&target)?;
    }
    File::open(to)?.sync_all()
}

fn sync(path: &Path) -> io::Result<()> {
    let kind = path.symlink_metadata()?.file_type();
    if kind.is_dir() {
        for entry in path.read_dir()? {
            sync(&entry?.path())?;
        }
    } else if !kind.is_file() {
        return Err(refuse("unexpected snapshot file type"));
    }
    File::open(path)?.sync_all()
}

#[cfg(all(test, target_os = "linux"))]
mod tests {
    use super::*;
    use crate::exchange::Exchange;

    #[derive(Default)]
    struct Fake {
        corrupt_copy: bool,
        fail_tpm_stop: Option<PathBuf>,
    }

    impl Commands for Fake {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            self.run_with_timeout(argv, Duration::from_secs(30))
        }

        fn run_with_timeout(&mut self, argv: &[&str], _: Duration) -> io::Result<Exchange> {
            let stdout = match argv {
                ["virsh", "domstate", "vgpu-round-c01"] => "shut off",
                ["systemctl", "stop", "vgpu-round-c01-tpm"] if self.fail_tpm_stop.is_some() => {
                    assert!(
                        !self.fail_tpm_stop.as_ref().unwrap().exists(),
                        "media should already be staged"
                    );
                    return Err(io::Error::other("injected TPM stop failure"));
                }
                ["systemctl", "stop" | "reset-failed", "vgpu-round-c01-tpm"] => "",
                ["cp", "-a", "--reflink=auto", "--sparse=always", "--", source, target] => {
                    let source = Path::new(source);
                    let target = Path::new(target);
                    if source.is_dir() {
                        lifecycle::copy_tpm(source, target)?;
                    } else {
                        fs::copy(source, target)?;
                        if self.corrupt_copy {
                            fs::write(target, b"bad copy")?;
                        }
                    }
                    ""
                }
                _ => panic!("unexpected command {argv:?}"),
            };
            Ok(Exchange {
                exit: Some(0),
                stdout: Some(stdout.into()),
                ..Exchange::default()
            })
        }
    }

    #[test]
    fn ledgered_snapshot_can_be_restored_and_retired() {
        let root = std::env::temp_dir().join(format!("rounds-snapshot-{}", std::process::id()));
        fs::create_dir(&root).unwrap();
        struct Temp(std::path::PathBuf);
        impl Drop for Temp {
            fn drop(&mut self) {
                fs::remove_dir_all(&self.0).unwrap();
            }
        }
        let _temp = Temp(root.clone());
        let slot = root.join("slots/c01");
        fs::create_dir_all(slot.join("tpm-state")).unwrap();
        fs::write(slot.join("slot.json"), "{}").unwrap();
        fs::create_dir(slot.join("media")).unwrap();
        let media = slot.join("media/trial.iso");
        fs::write(&media, "trial media").unwrap();
        fs::create_dir_all(root.join("bases/b0003")).unwrap();
        fs::write(root.join("ledger.jsonl"), "").unwrap();
        let mut journal = Journal::open(&root).unwrap();
        journal
            .append("custody", "custody/rounds", "created", json!({}))
            .unwrap();
        journal
            .append("child", "child/rounds/c01", "created", json!({"base":"base/b0003"}))
            .unwrap();
        for file in ["disk.qcow2", "work.qcow2", "nvram.fd", "tpm-state/state"] {
            fs::write(slot.join(file), "installed").unwrap();
        }
        journal.append("base", "base/b0003", "published", json!({})).unwrap();
        let key = crate::run::snapshot_key(&"a".repeat(64), "b0003").unwrap();
        let act = |journal: &mut Journal, action| apply(&mut Fake::default(), &root, journal, action, "c01", &key);
        assert!(!act(&mut journal, Action::Restore).unwrap());
        assert!(act(&mut journal, Action::Create).unwrap());
        let snapshot = root.join("bases/b0003/snapshots").join(&key);
        fs::write(slot.join("disk.qcow2"), "test mutation").unwrap();
        let current = inventory(&slot).unwrap();
        let ledger = fs::read(root.join("ledger.jsonl")).unwrap();
        for (name, replacement) in [
            ("work.qcow2", Some(&b"short"[..])),
            ("tpm-state/state", Some(&b"new-state"[..])),
            ("nvram.fd", None),
        ] {
            let member = snapshot.join(name);
            if let Some(bytes) = replacement {
                fs::write(&member, bytes).unwrap();
            } else {
                fs::remove_file(&member).unwrap();
            }
            let error = act(&mut journal, Action::Restore).unwrap_err();
            assert!(error.to_string().contains("snapshot"), "{error}");
            assert_eq!(inventory(&slot).unwrap(), current, "{name}");
            assert_eq!(fs::read(root.join("ledger.jsonl")).unwrap(), ledger);
            fs::write(member, "installed").unwrap();
        }
        let error = apply(
            &mut Fake {
                corrupt_copy: true,
                ..Fake::default()
            },
            &root,
            &mut journal,
            Action::Restore,
            "c01",
            &key,
        )
        .unwrap_err();
        assert!(error.to_string().contains("checksum"), "{error}");
        assert_eq!(inventory(&slot).unwrap(), current);
        assert_eq!(fs::read(root.join("ledger.jsonl")).unwrap(), ledger);
        assert_eq!(slot.parent().unwrap().read_dir().unwrap().count(), 1);
        let error = apply(
            &mut Fake {
                fail_tpm_stop: Some(media.clone()),
                ..Fake::default()
            },
            &root,
            &mut journal,
            Action::Restore,
            "c01",
            &key,
        )
        .unwrap_err();
        assert_eq!(error.to_string(), "injected TPM stop failure");
        assert_eq!(inventory(&slot).unwrap(), current);
        assert_eq!(fs::read(&media).unwrap(), b"trial media");
        assert_eq!(fs::read(root.join("ledger.jsonl")).unwrap(), ledger);
        assert_eq!(slot.parent().unwrap().read_dir().unwrap().count(), 1);
        let error = apply_with_exchange(
            &mut Fake::default(),
            &root,
            &mut journal,
            Action::Restore,
            "c01",
            &key,
            |stage, _| {
                assert!(!media.exists());
                // The kernel refuses an exchange of a directory with its own subdirectory.
                exchange_dirs(stage, &stage.join("media"))
            },
        )
        .unwrap_err();
        assert!(
            error.to_string().contains("requires atomic directory exchange"),
            "{error}"
        );
        assert_eq!(inventory(&slot).unwrap(), current);
        assert_eq!(fs::read(&media).unwrap(), b"trial media");
        assert_eq!(journal.state["child/rounds/c01"]["restoring_snapshot"], true);
        assert_eq!(slot.parent().unwrap().read_dir().unwrap().count(), 1);
        let error = apply_with_exchange(
            &mut Fake::default(),
            &root,
            &mut journal,
            Action::Restore,
            "c01",
            &key,
            |stage, dir| {
                exchange_dirs(stage, dir)?;
                exchange_dirs(stage, dir)
            },
        )
        .unwrap_err();
        assert!(error.to_string().contains("checksum"), "{error}");
        assert_eq!(journal.state["child/rounds/c01"]["restoring_snapshot"], true);
        discard_stage(&slot).unwrap();
        assert_eq!(fs::read(&media).unwrap(), b"trial media");
        let manifest = read_manifest(&snapshot, &journal.state[&format!("snapshot/{key}")]).unwrap();
        let (stage, _) = create_stage(&slot).unwrap();
        prepare_restore(&mut Fake::default(), &slot, &snapshot, &stage, &manifest).unwrap();
        assert!(!media.exists());
        discard_stage(&slot).unwrap();
        assert_eq!(fs::read(&media).unwrap(), b"trial media");
        assert_eq!(slot.parent().unwrap().read_dir().unwrap().count(), 1);
        use std::os::unix::fs::MetadataExt;
        let old_slot = slot.metadata().unwrap().ino();
        let lock = lifecycle::lock(&slot.join("slot.json"), Duration::ZERO, &|| false).unwrap();
        assert!(act(&mut journal, Action::Restore).unwrap());
        assert_ne!(slot.metadata().unwrap().ino(), old_slot);
        assert_eq!(inventory(&slot).unwrap(), inventory(&snapshot).unwrap());
        assert_eq!(fs::read(&media).unwrap(), b"trial media");
        assert!(lifecycle::lock(&slot.join("slot.json"), Duration::ZERO, &|| false).is_err());
        drop(lock);
        assert_eq!(slot.parent().unwrap().read_dir().unwrap().count(), 1);
        assert!(gc_keys(&journal.state).is_empty());
        journal.append("base", "base/b0003", "removed", json!({})).unwrap();
        assert_eq!(gc_keys(&journal.state), std::slice::from_ref(&key));
        assert!(apply(&mut Fake::default(), &root, &mut journal, Action::Remove, "c01", &key).unwrap());
        assert!(!snapshot.exists());
        assert!(!apply(&mut Fake::default(), &root, &mut journal, Action::Restore, "c01", &key).unwrap());
        assert_eq!(journal.state[&format!("snapshot/{key}")]["op"], "removed");
        assert_eq!(fs::read(slot.join("disk.qcow2")).unwrap(), b"installed");
    }
}
