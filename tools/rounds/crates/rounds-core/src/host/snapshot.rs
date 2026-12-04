use super::{Commands, LEFTOVERS, lifecycle, live, output};
use lifecycle::{Journal, base_dir, child_id, fixed_dir, refuse, remove, slot_dir};
use serde_json::json;
use std::fs::{self, File};
use std::io;
use std::path::Path;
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
    super::stop::stop_tpm(commands, &domain)?;

    match action {
        Action::Create if !exists => {
            if journal.state[&child]["resetting"] == true {
                return Err(refuse("child reset is incomplete"));
            }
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
            File::open(&parent)?.sync_all()?;
            journal.append("snapshot", &id, "created", json!({}))?;
        }
        Action::Restore => {
            fixed_dir(root, &path)?;
            journal.append(
                "child",
                &child,
                "created",
                json!({"resetting":true,"restoring_snapshot":true}),
            )?;
            for name in LEFTOVERS {
                remove(&dir.join(name))?;
            }
            copy(commands, &path, &dir)?;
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

#[cfg(test)]
mod tests {
    use super::*;
    use crate::exchange::Exchange;

    struct Fake;

    impl Commands for Fake {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            self.run_with_timeout(argv, Duration::from_secs(30))
        }

        fn run_with_timeout(&mut self, argv: &[&str], _: Duration) -> io::Result<Exchange> {
            let stdout = match argv {
                ["virsh", "domstate", "vgpu-round-c01"] => "shut off",
                ["systemctl", "stop" | "reset-failed", "vgpu-round-c01-tpm"] => "",
                ["cp", "-a", "--reflink=auto", "--sparse=always", "--", source, target] => {
                    let source = Path::new(source);
                    let target = Path::new(target);
                    if source.is_dir() {
                        lifecycle::copy_tpm(source, target)?;
                    } else {
                        fs::copy(source, target)?;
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
        let mut act = |action| apply(&mut Fake, &root, &mut journal, action, "c01", &key).unwrap();
        assert!(!act(Action::Restore));
        assert!(act(Action::Create));
        let snapshot = root.join("bases/b0003/snapshots").join(&key);
        fs::write(slot.join("disk.qcow2"), "test mutation").unwrap();
        assert!(act(Action::Restore));
        assert_eq!(fs::read(slot.join("disk.qcow2")).unwrap(), b"installed");
        assert!(gc_keys(&journal.state).is_empty());
        journal.append("base", "base/b0003", "removed", json!({})).unwrap();
        assert_eq!(gc_keys(&journal.state), std::slice::from_ref(&key));
        assert!(apply(&mut Fake, &root, &mut journal, Action::Remove, "c01", &key).unwrap());
        assert!(!snapshot.exists());
        assert!(!apply(&mut Fake, &root, &mut journal, Action::Restore, "c01", &key).unwrap());
        assert_eq!(journal.state[&format!("snapshot/{key}")]["op"], "removed");
        assert_eq!(fs::read(slot.join("disk.qcow2")).unwrap(), b"installed");
    }
}
