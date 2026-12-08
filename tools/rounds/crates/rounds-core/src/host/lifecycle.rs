use super::{Commands, LEFTOVERS, Ledger, SLOTS, ledger, live, output, stop::stop_tpm};
use serde_json::{Value, json};
use std::collections::BTreeMap;
use std::fs::{self, File, OpenOptions, TryLockError};
use std::io::{self, Write};
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

pub fn refuse(reason: impl Into<String>) -> io::Error {
    io::Error::new(io::ErrorKind::PermissionDenied, reason.into())
}

/// Canonical path of a host input file below the tool root or an input root (10.1).
pub(super) fn input_file(root: &Path, config: &Value, path: &Path, what: &str) -> io::Result<PathBuf> {
    let file = path
        .canonicalize()
        .map_err(|error| refuse(format!("{what}: {error}")))?;
    let mut allowed = file.starts_with(root.canonicalize()?);
    if !allowed {
        if let Some(paths) = config["input_roots"].as_array() {
            for path in paths.iter().filter_map(Value::as_str) {
                allowed |= Path::new(path).canonicalize().is_ok_and(|base| file.starts_with(base));
            }
        } else {
            allowed = Path::new("/mnt/support")
                .canonicalize()
                .is_ok_and(|base| file.starts_with(base));
        }
    }
    if !allowed || !file.is_file() {
        return Err(refuse(format!("{what} is outside the configured input roots")));
    }
    Ok(file)
}

pub fn lock(path: &Path, timeout: Duration, cancelled: &impl Fn() -> bool) -> io::Result<File> {
    let file = File::open(path)?;
    let deadline = Instant::now() + timeout;
    loop {
        check_cancel(cancelled)?;
        match file.try_lock() {
            Ok(()) => return Ok(file),
            Err(TryLockError::WouldBlock) if Instant::now() < deadline => {
                std::thread::sleep(Duration::from_millis(100));
            }
            Err(TryLockError::WouldBlock) => {
                return Err(io::Error::new(io::ErrorKind::TimedOut, "host lock timed out"));
            }
            Err(TryLockError::Error(error)) => return Err(error),
        }
    }
}

pub fn check_cancel(cancelled: &impl Fn() -> bool) -> io::Result<()> {
    if cancelled() {
        return Err(io::Error::new(
            io::ErrorKind::Interrupted,
            "host command cancelled: stdin EOF",
        ));
    }
    Ok(())
}

/// Preserve the previous ledger before publishing a single snapshot under the same lock.
pub fn compact_ledger(root: &Path, cancelled: &impl Fn() -> bool) -> io::Result<Option<io::Error>> {
    compact_ledger_with_sync(root, cancelled, |parent| File::open(parent)?.sync_all())
}

fn compact_ledger_with_sync(
    root: &Path,
    cancelled: &impl Fn() -> bool,
    sync_active_parent: impl FnOnce(&Path) -> io::Result<()>,
) -> io::Result<Option<io::Error>> {
    let lock = lock(&root.join("ledger.lock"), Duration::ZERO, cancelled).map_err(|error| {
        if error.kind() == io::ErrorKind::TimedOut {
            refuse("ledger.lock is held")
        } else {
            error
        }
    })?;
    let _lock = crate::state::StateLock::from_locked_file(lock);
    let path = root.join("ledger.jsonl");
    let source = fs::read_to_string(&path)?;
    let mut seq = 0;
    let mut order = BTreeMap::new();
    let mut created = BTreeMap::new();
    let state = super::parse_ledger(&source, |row| {
        super::observe_base_created(&mut created, row);
        seq = seq.max(row["seq"].as_u64().unwrap_or_default());
        if row["op"] == "snapshot" {
            order.clear();
        } else if let Some(id) = row["id"].as_str() {
            let position = order.len();
            order.entry(id.to_owned()).or_insert(position);
        }
    })?;
    let mut events: Vec<_> = state
        .into_values()
        .filter(|row| row["op"] != "removed" && (row["op"] != "failed" || row["keep"] == true))
        .collect();
    events.sort_by_key(|row| order[row["id"].as_str().expect("ledger id")]);
    // Keep creation history separate from the legacy merged event records.
    let created: BTreeMap<_, _> = events
        .iter()
        .filter(|row| row["op"] != "created")
        .filter_map(|row| {
            let id = row["id"].as_str().expect("ledger id");
            created.get(id).filter(|ts| ts.is_string()).map(|ts| (id, ts))
        })
        .collect();
    let mut snapshot = json!({
        "op": "snapshot", "seq": seq, "ts": crate::state::utc_now(), "tool": "rounds", "events": events,
    });
    if !created.is_empty() {
        snapshot["base_created_utc"] = json!(created);
    }
    let mut snapshot = serde_json::to_vec(&snapshot)?;
    snapshot.push(b'\n');

    check_cancel(cancelled)?;
    crate::state::write_atomic(&root.join("ledger.jsonl.1"), source.as_bytes())
        .map_err(|error| io::Error::other(format!("publish ledger backup: {error}")))?;
    Ok(crate::state::publish_atomic(&path, &snapshot, sync_active_parent)?.err())
}

#[cfg(test)]
#[test]
fn ledger_compact_warns_if_active_directory_sync_fails() {
    let root = std::env::temp_dir().join(format!("rounds-ledger-sync-{}", std::process::id()));
    fs::create_dir(&root).unwrap();
    let path = root.join("ledger.jsonl");
    let backup = root.join("ledger.jsonl.1");
    let source = "{\"kind\":\"base\",\"id\":\"base/b0001\",\"op\":\"published\",\"seq\":1}\n";
    fs::write(&path, source).unwrap();
    fs::write(root.join("ledger.lock"), "").unwrap();

    let result = compact_ledger_with_sync(&root, &|| false, |parent| {
        assert_eq!(parent, root);
        assert!(fs::read_to_string(&path).unwrap().contains("\"op\":\"snapshot\""));
        assert_eq!(fs::read_to_string(&backup).unwrap(), source);
        Err(io::Error::from_raw_os_error(libc::EIO))
    });

    fs::remove_dir_all(&root).unwrap();
    assert_eq!(result.unwrap().unwrap().raw_os_error(), Some(libc::EIO));
}

pub struct Journal {
    file: File,
    seq: u64,
    pub state: Ledger,
}

impl Journal {
    // The caller holds ledger.lock.
    pub fn open(root: &Path) -> io::Result<Self> {
        let path = root.join("ledger.jsonl");
        let text = fs::read_to_string(&path)?;
        let mut seq = 0;
        let state = super::parse_ledger(&text, |value| {
            seq = seq.max(value["seq"].as_u64().unwrap_or_default());
        })?;
        Ok(Self {
            file: OpenOptions::new().append(true).open(path)?,
            seq,
            state,
        })
    }

    pub fn append(&mut self, kind: &str, id: &str, op: &str, fields: Value) -> io::Result<()> {
        self.seq = self
            .seq
            .checked_add(1)
            .ok_or_else(|| io::Error::other("ledger sequence overflow"))?;
        let mut event =
            json!({"kind":kind,"id":id,"op":op,"seq":self.seq,"ts":crate::state::utc_now(),"tool":"rounds"});
        event
            .as_object_mut()
            .unwrap()
            .extend(fields.as_object().unwrap().clone());
        let mut bytes = serde_json::to_vec(&event)?;
        bytes.push(b'\n');
        self.file.write_all(&bytes)?;
        self.file.sync_all()?;
        self.state
            .entry(id.into())
            .or_insert_with(|| json!({}))
            .as_object_mut()
            .unwrap()
            .extend(event.as_object().unwrap().clone());
        Ok(())
    }
}

pub fn open_round(state: &Ledger) -> Option<&str> {
    state
        .iter()
        .find(|(id, event)| id.starts_with("round/") && live(event))
        .map(|(id, _)| id.as_str())
}

pub(super) fn no_open_round(state: &Ledger, reason: &str) -> io::Result<()> {
    if open_round(state).is_some() {
        Err(refuse(reason))
    } else {
        Ok(())
    }
}

const EDI_GC_HINT: &str = concat!(
    "run rounds host gc --apply on Edi via ",
    "ssh edi /usr/local/libexec/rounds/current/rounds host --json --stdin-argv",
    " (send [\"gc\",\"--apply\"] and keep stdin open)",
);

pub fn builder_preflight(state: &Ledger) -> io::Result<()> {
    no_open_round(state, "a round is open; the builder borrows a slot mdev")?;
    if let Some((id, _)) = state.iter().find(|(_, record)| super::pending_build(record)) {
        return Err(refuse(format!(
            "{id} still owns builder files; once c00 is shut off, {EDI_GC_HINT}"
        )));
    }
    Ok(())
}

pub fn child_id(state: &Ledger, slot: &str) -> io::Result<String> {
    if !SLOTS[1..].contains(&slot) {
        return Err(io::Error::other("unknown guest slot"));
    }
    let round = if super::custody_taken(state) {
        "rounds"
    } else {
        open_round(state)
            .and_then(|id| id.strip_prefix("round/"))
            .ok_or_else(|| refuse("no round is open"))?
    };
    let id = format!("child/{round}/{slot}");
    if !state.get(&id).is_some_and(live) {
        let reason = if round == "rounds" {
            format!("{slot} holds no child")
        } else {
            format!("{slot} holds no child in round/{round}")
        };
        return Err(refuse(reason));
    }
    Ok(id)
}

pub fn current_base(state: &Ledger) -> io::Result<String> {
    state
        .iter()
        .filter(|(id, event)| id.starts_with("base/") && event["op"] == "published")
        .max_by_key(|(_, event)| event["seq"].as_u64())
        .map(|(id, _)| id.clone())
        .ok_or_else(|| refuse("no published base"))
}

pub(super) fn base_dir(root: &Path, id: &str) -> io::Result<PathBuf> {
    let name = id
        .strip_prefix("base/")
        .filter(|name| crate::base::base_id(name))
        .ok_or_else(|| io::Error::other("invalid base ID"))?;
    checked_dir("base dir", root, &root.join("bases").join(name))
}

pub fn slot_dir(root: &Path, slot: &str) -> io::Result<PathBuf> {
    if !SLOTS.contains(&slot) {
        return Err(io::Error::other("unknown slot"));
    }
    checked_dir("slot dir", root, &root.join("slots").join(slot))
}

pub(super) fn fixed_dir(root: &Path, path: &Path) -> io::Result<PathBuf> {
    checked_dir("host dir", root, path)
}

/// Names the path in an I/O error and keeps its kind, so that callers matching on `NotFound`
/// still work and the operator sees which directory is missing.
fn checked_dir(what: &str, root: &Path, path: &Path) -> io::Result<PathBuf> {
    let named = |what: &str, path: &Path, error: io::Error| {
        io::Error::new(error.kind(), format!("{what} {}: {error}", path.display()))
    };
    let real = path.canonicalize().map_err(|error| named(what, path, error))?;
    let real_root = root.canonicalize().map_err(|error| named("host root", root, error))?;
    if real != real_root.join(path.strip_prefix(root).unwrap()) {
        return Err(io::Error::other("unexpected symlink in host directory"));
    }
    Ok(path.to_owned())
}

#[cfg(test)]
#[test]
fn missing_host_dirs_name_the_path_and_stay_not_found() {
    let root = std::env::temp_dir().join(format!("rounds-missing-dir-{}", std::process::id()));
    fs::create_dir_all(root.join("bases")).unwrap();
    fs::create_dir_all(root.join("slots")).unwrap();
    let base = base_dir(&root, "base/b0022").unwrap_err();
    let slot = slot_dir(&root, "c01").unwrap_err();
    let fixed = fixed_dir(&root, &root.join("evidence")).unwrap_err();
    fs::create_dir(root.join("bases/b0022")).unwrap();
    let present = base_dir(&root, "base/b0022");
    fs::remove_dir_all(&root).unwrap();
    let gone = fixed_dir(&root, &root.join("bases")).unwrap_err();

    let os = io::Error::from_raw_os_error(libc::ENOENT);
    for (error, what, path) in [
        (base, "base dir", root.join("bases/b0022")),
        (slot, "slot dir", root.join("slots/c01")),
        (fixed, "host dir", root.join("evidence")),
        (gone, "host dir", root.join("bases")),
    ] {
        assert_eq!(error.kind(), io::ErrorKind::NotFound);
        assert_eq!(error.to_string(), format!("{what} {}: {os}", path.display()));
    }
    assert_eq!(present.unwrap(), root.join("bases/b0022"));
}

pub(super) fn remove(path: &Path) -> io::Result<()> {
    match fs::symlink_metadata(path) {
        Ok(meta) if meta.is_dir() => fs::remove_dir_all(path),
        Ok(_) => fs::remove_file(path),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(error) => Err(error),
    }
}

pub(super) fn copy_tpm(source: &Path, dest: &Path) -> io::Result<()> {
    let metadata = fs::symlink_metadata(source)?;
    if metadata.is_dir() {
        fs::create_dir(dest)?;
        fs::set_permissions(dest, metadata.permissions())?;
        for entry in fs::read_dir(source)? {
            let entry = entry?;
            copy_tpm(&entry.path(), &dest.join(entry.file_name()))?;
        }
    } else if metadata.is_file() {
        fs::copy(source, dest)?;
    } else {
        return Err(io::Error::other("unexpected file in TPM template"));
    }
    Ok(())
}

fn make_child(commands: &mut impl Commands, base: &Path, dir: &Path, work: bool) -> io::Result<()> {
    let overlay = |commands: &mut _, name| -> io::Result<()> {
        let backing = base.join(name);
        let target = dir.join(name);
        output(
            commands,
            &[
                "qemu-img",
                "create",
                "-q",
                "-f",
                "qcow2",
                "-F",
                "qcow2",
                "-b",
                backing.to_str().unwrap(),
                target.to_str().unwrap(),
            ],
        )?;
        Ok(())
    };
    if work {
        overlay(commands, "work.qcow2")?;
        output(
            commands,
            &[
                "chown",
                "libvirt-qemu:libvirt-qemu",
                dir.join("work.qcow2").to_str().unwrap(),
            ],
        )?;
    }
    overlay(commands, "disk.qcow2")?;
    let nvram = dir.join("nvram.fd");
    fs::copy(base.join("nvram.fd"), &nvram)?;
    fs::set_permissions(&nvram, fs::Permissions::from_mode(0o600))?;
    let tpm = dir.join("tpm-state");
    copy_tpm(&base.join("tpm-state"), &tpm)?;
    output(
        commands,
        &[
            "chown",
            "-R",
            "libvirt-qemu:libvirt-qemu",
            dir.join("disk.qcow2").to_str().unwrap(),
            nvram.to_str().unwrap(),
            tpm.to_str().unwrap(),
        ],
    )?;
    File::open(dir)?.sync_all()
}

pub fn discard_boot(commands: &mut impl Commands, slot: &str) -> io::Result<()> {
    let domain = format!("vgpu-round-{slot}");
    if output(commands, &["virsh", "domstate", &domain])?.trim() != "shut off" {
        output(commands, &["virsh", "destroy", &domain])?;
    }
    stop_tpm(commands, &domain)
}

pub fn reset(commands: &mut impl Commands, root: &Path, journal: &mut Journal, slot: &str) -> io::Result<String> {
    let dir = slot_dir(root, slot)?;
    super::snapshot::discard_stage(&dir)?;
    let held = child_id(&journal.state, slot);
    if super::custody_taken(&journal.state) && held.is_err() {
        let id = format!("child/rounds/{slot}");
        let base = current_base(&journal.state)?;
        let template = base_dir(root, &base)?;
        if LEFTOVERS.iter().any(|name| dir.join(name).symlink_metadata().is_ok()) {
            return Err(refuse("leftover child state"));
        }
        discard_boot(commands, slot)?;
        create_child(commands, journal, &id, slot, &base, &template, &dir)?;
        return Ok(id);
    }
    let id = held?;
    let record = &journal.state[&id];
    let recorded_base = record["base"]
        .as_str()
        .ok_or_else(|| io::Error::other("child lacks base"))?;
    let base = if super::custody_taken(&journal.state) {
        current_base(&journal.state)?
    } else {
        recorded_base.to_owned()
    };
    let template = base_dir(root, &base)?;
    let count = record["resets"]
        .as_u64()
        .unwrap_or_default()
        .checked_add(1)
        .ok_or_else(|| io::Error::other("reset counter overflow"))?;
    let replace_work = record["restoring_snapshot"] == true;
    let base_changed = base != recorded_base;
    let rebase_work = !replace_work && base_changed;
    let work = dir.join("work.qcow2");
    discard_boot(commands, slot)?;
    journal.append("child", &id, "created", json!({"resets":count,"resetting":true}))?;
    for name in &LEFTOVERS[..if replace_work { 4 } else { 3 }] {
        remove(&dir.join(name))?;
    }
    if rebase_work && work.try_exists()? {
        // Safe rebase preserves the guest-visible contents of the retained work disk.
        let backing = template.join("work.qcow2");
        let argv = [
            "qemu-img",
            "rebase",
            "-f",
            "qcow2",
            "-F",
            "qcow2",
            "-b",
            backing.to_str().unwrap(),
            work.to_str().unwrap(),
        ];
        super::checked_output(commands.run_with_timeout(&argv, Duration::from_secs(240))?, &argv)?;
    }
    make_child(commands, &template, &dir, replace_work)?;
    let mut completed = json!({"resetting":false,"restoring_snapshot":false});
    if base_changed {
        completed["base"] = json!(base);
    }
    journal.append("child", &id, "created", completed)?;
    Ok(id)
}

fn create_child(
    commands: &mut impl Commands,
    journal: &mut Journal,
    id: &str,
    slot: &str,
    base: &str,
    template: &Path,
    dir: &Path,
) -> io::Result<()> {
    let round = id.split('/').nth(1).unwrap();
    journal.append(
        "child",
        id,
        "intent",
        json!({"slot":slot,"base":base,"round":round,
        "paths": LEFTOVERS.map(|name| dir.join(name))}),
    )?;
    match make_child(commands, template, dir, true) {
        Ok(()) => journal.append(
            "child",
            id,
            "created",
            json!({"resetting":false,"restoring_snapshot":false}),
        ),
        Err(error) => {
            journal.append("child", id, "failed", json!({"keep":true}))?;
            Err(error)
        }
    }
}

pub fn release(
    commands: &mut impl Commands,
    root: &Path,
    journal: &mut Journal,
    slot: &str,
    evidence: &[PathBuf],
    failed: bool,
) -> io::Result<String> {
    let id = child_id(&journal.state, slot)?;
    let dir = slot_dir(root, slot)?;
    let round = id.split('/').nth(1).unwrap();
    if !evidence.is_empty() {
        if round == "rounds" {
            return Err(refuse("use job evidence after custody"));
        }
        let config: Value = serde_json::from_slice(&fs::read(root.join("config.json"))?)?;
        let cap = config["evidence_cap_mib"]
            .as_u64()
            .ok_or_else(|| io::Error::other("missing evidence cap"))?;
        let mut bytes = 0u64;
        for file in evidence {
            let base = root.canonicalize()?;
            if !file.canonicalize()?.starts_with(&base) || !file.is_file() {
                return Err(refuse("evidence must be a regular file beneath the host root"));
            }
            bytes = bytes.saturating_add(file.metadata()?.len());
        }
        if bytes > cap.saturating_mul(1 << 20) {
            return Err(refuse("evidence exceeds cap"));
        }
    }
    discard_boot(commands, slot)?;
    if !evidence.is_empty() {
        let dest = root.join("evidence").join(round).join(slot);
        let key = format!("evidence/{round}/{slot}");
        fixed_dir(root, &root.join("evidence"))?;
        if let Some(parent) = dest.parent()
            && parent.symlink_metadata().is_ok()
        {
            fixed_dir(root, parent)?;
        }
        journal.append("evidence", &key, "intent", json!({"path":dest,"round":round}))?;
        let copy = || -> io::Result<()> {
            fs::create_dir_all(dest.parent().unwrap())?;
            fs::create_dir(&dest)?;
            for file in evidence {
                fs::copy(file, dest.join(file.file_name().unwrap()))?;
            }
            File::open(&dest)?.sync_all()
        };
        if let Err(error) = copy() {
            journal.append("evidence", &key, "failed", json!({"keep":true}))?;
            return Err(error);
        }
        journal.append("evidence", &key, "created", json!({}))?;
    }
    super::snapshot::discard_stage(&dir)?;
    journal.append("child", &id, "removing", json!({"failed":failed}))?;
    for name in LEFTOVERS {
        remove(&dir.join(name))?;
    }
    File::open(&dir)?.sync_all()?;
    journal.append("child", &id, "removed", json!({}))?;
    Ok(id)
}

pub fn read_state(root: &Path) -> io::Result<Ledger> {
    ledger(&fs::read_to_string(root.join("ledger.jsonl"))?)
}

pub fn audit(root: &Path, commands: &mut impl Commands) -> io::Result<std::collections::BTreeSet<String>> {
    let state = read_state(root)?;
    let mut findings = std::collections::BTreeSet::new();
    let domains = domains(commands)?;
    let slot_mdevs: Vec<_> = state
        .iter()
        .filter_map(|(id, event)| Some((id.strip_prefix("slot/")?, event["mdev"].as_str()?)))
        .collect();
    for (name, status) in &domains {
        if name.starts_with("vgpu-round-") {
            if !state.get(&format!("domain/{name}")).is_some_and(live) {
                findings.insert(format!("unledgered domain: {name} ({status})"));
            }
        } else if status == "running" {
            let xml = output(commands, &["virsh", "dumpxml", name])?;
            let document = roxmltree::Document::parse(&xml).map_err(io::Error::other)?;
            for (slot, mdev) in &slot_mdevs {
                if document
                    .descendants()
                    .any(|node| node.has_tag_name("address") && node.attribute("uuid") == Some(mdev))
                {
                    findings.insert(format!("slot {slot} mdev {mdev} attached to running {name}"));
                }
            }
        }
    }
    let builder = domains.get("vgpu-round-c00").map_or("absent", String::as_str);
    for (id, event) in &state {
        if let Some(name) = id.strip_prefix("domain/")
            && live(event)
            && !domains.contains_key(name)
        {
            findings.insert(format!("ledgered domain missing from libvirt: {name}"));
        }
        if let Some(op @ ("intent" | "removing")) = event["op"].as_str() {
            findings.insert(format!("unresolved {op}: {id}"));
        }
        if live(event) && event["kind"] == "child" && event["resetting"] == true {
            findings.insert(format!("{id}: reset was interrupted; run child reset again"));
        }
        if super::pending_build(event) {
            let label = if event["op"] == "failed" {
                "retained failed"
            } else {
                "unfinished"
            };
            findings.insert(format!(
                "{label} build: {id} (builder state: {builder}; once c00 is shut off, {EDI_GC_HINT})"
            ));
        }
    }
    super::audit(root, &state, commands, &mut findings)?;
    Ok(findings)
}

fn domains(commands: &mut impl Commands) -> io::Result<std::collections::BTreeMap<String, String>> {
    output(commands, &["virsh", "list", "--all", "--name"])?
        .split_whitespace()
        .map(|name| {
            let state = output(commands, &["virsh", "domstate", name])?;
            Ok((name.into(), state.trim().into()))
        })
        .collect()
}

/// Recover an interrupted or failed builder, keeping files outside its ledgered work area.
pub fn gc_builds(
    commands: &mut impl Commands,
    root: &Path,
    journal: &mut Journal,
    apply: bool,
) -> io::Result<Vec<String>> {
    let builds = pending_builds(&journal.state);
    collect_builds(commands, root, builds, apply.then_some(journal))
}

pub fn plan_gc_builds(commands: &mut impl Commands, root: &Path) -> io::Result<Vec<String>> {
    let state = ledger(&fs::read_to_string(root.join("ledger.jsonl"))?)?;
    collect_builds(commands, root, pending_builds(&state), None)
}

fn pending_builds(state: &Ledger) -> Vec<(String, Value)> {
    state
        .iter()
        .filter(|(_, row)| super::pending_build(row))
        .map(|(id, row)| (id.clone(), row.clone()))
        .collect()
}

fn collect_builds(
    commands: &mut impl Commands,
    root: &Path,
    builds: Vec<(String, Value)>,
    mut journal: Option<&mut Journal>,
) -> io::Result<Vec<String>> {
    if builds.is_empty() {
        return Ok(Vec::new());
    }
    let domain = "vgpu-round-c00";
    if domains(commands)?.get(domain).is_none_or(|state| state != "shut off") {
        return Ok(Vec::new());
    }
    let dir = slot_dir(root, "c00")?;
    let allowed = [
        "disk.qcow2",
        "nvram.fd",
        "tpm-state",
        "work.qcow2",
        "domain.xml.tmp",
        "media",
    ];
    let mut actions = Vec::new();
    if journal.is_some() {
        stop_tpm(commands, domain)?;
    }
    for (id, row) in builds {
        let mut existing = Vec::new();
        for path in super::paths(&row) {
            if path.parent() != Some(&dir)
                || !path
                    .file_name()
                    .and_then(|name| name.to_str())
                    .is_some_and(|name| allowed.contains(&name))
            {
                return Err(io::Error::other("invalid failed build path"));
            }
            if path.symlink_metadata().is_ok() {
                existing.push(path);
            }
        }
        let removing = row["op"] == "removing";
        let action = if removing { "finish-remove" } else { "discard" };
        actions.push(format!(
            "{action} {id}: {}",
            existing
                .iter()
                .map(|p| p.to_string_lossy())
                .collect::<Vec<_>>()
                .join(" ")
        ));
        if let Some(journal) = journal.as_deref_mut() {
            for path in existing {
                remove(path)?;
            }
            File::open(&dir)?.sync_all()?;
            let op = if removing { "removed" } else { "failed" };
            journal.append("build", &id, op, json!({"keep":false}))?;
        }
    }
    Ok(actions)
}

pub fn round_close(commands: &mut impl Commands, root: &Path, journal: &mut Journal) -> io::Result<String> {
    let id = replay_round(&journal.state)?
        .ok_or_else(|| refuse("no round is open"))?
        .to_owned();
    for slot in &SLOTS[1..] {
        if child_id(&journal.state, slot).is_ok() {
            release(commands, root, journal, slot, &[], false)?;
        }
    }
    journal.append("round", &id, "removed", json!({}))?;
    Ok(id)
}

pub fn replay_round(state: &Ledger) -> io::Result<Option<&str>> {
    if super::custody_taken(state) {
        return Err(refuse("round operations are unavailable after custody"));
    }
    Ok(open_round(state))
}

pub fn round_open(commands: &mut impl Commands, root: &Path, journal: &mut Journal) -> io::Result<String> {
    replay_round(&journal.state)?;
    let findings = audit(root, commands)?;
    if !findings.is_empty() {
        return Err(refuse(format!(
            "audit failed:\n  {}",
            findings.into_iter().collect::<Vec<_>>().join("\n  ")
        )));
    }
    no_open_round(&journal.state, "a round is already open")?;
    let base = current_base(&journal.state)?;
    let template = base_dir(root, &base)?;
    if !template.join("work.qcow2").is_file() {
        return Err(refuse("base has no work disk template"));
    }
    let last = journal
        .state
        .keys()
        .filter_map(|id| id.strip_prefix("round/r")?.parse::<u64>().ok())
        .max()
        .unwrap_or(0);
    let next = last
        .checked_add(1)
        .ok_or_else(|| io::Error::other("round number overflow"))?;
    let id = format!("round/r{next:04}");
    let mut dirs = Vec::new();
    for slot in &SLOTS[1..] {
        if journal.state.get(&format!("slot/{slot}")).is_some_and(live) {
            let dir = slot_dir(root, slot)?;
            if LEFTOVERS.iter().any(|name| dir.join(name).symlink_metadata().is_ok()) {
                return Err(refuse(format!("{slot}: leftover child state")));
            }
            dirs.push((*slot, dir));
        }
    }
    if dirs.is_empty() {
        return Err(refuse("no slots defined"));
    }
    journal.append("round", &id, "created", json!({"base":base}))?;
    for (slot, dir) in dirs {
        create_child(
            commands,
            journal,
            &format!("child/{}/{slot}", &id[6..]),
            slot,
            &base,
            &template,
            &dir,
        )?;
    }
    Ok(id)
}

/// Execute the native balloon-driver install after locating the support ISO.
pub fn install_balloon_driver(
    commands: &mut impl Commands,
    journal: &mut Journal,
    id: &str,
    source: &str,
) -> io::Result<()> {
    let inf = format!(r"{}\balloon.inf", source.trim_end_matches('\\'));
    let result = super::builder_exec(
        commands,
        r"C:\Windows\System32\pnputil.exe",
        &["/add-driver", &inf, "/install"],
        Duration::from_secs(300),
    );
    let failure = match result {
        Ok((0 | 3010, _)) => return Ok(()),
        Ok((exit, _)) => format!("vgpu-round-c00: pnputil exited {exit}"),
        Err(error) => format!("vgpu-round-c00: pnputil failed: {error}"),
    };
    if journal
        .state
        .get(id)
        .is_none_or(|record| record["kind"] != "build" || record["op"] != "created")
    {
        return Err(io::Error::other("no active builder record"));
    }
    let domain = "vgpu-round-c00";
    let query = ["virsh", "domstate", domain];
    if output(commands, &query)?.trim() != "shut off" {
        output(commands, &["virsh", "destroy", domain])?;
        if output(commands, &query)?.trim() != "shut off" {
            return Err(io::Error::other(format!("{failure}; builder state is uncertain")));
        }
    }
    stop_tpm(commands, domain)?;
    journal.append("build", id, "failed", json!({"keep":true}))?;
    Err(io::Error::other(failure))
}

/// Inputs to the support build before the guest-side installer starts.
/// The caller supplies the managed c00 XML and holds the c01 and ledger locks.
pub struct SupportBuild<'a> {
    pub start: super::StartConfig<'a>,
    pub iso: &'a Path,
    pub domain_xml: &'a str,
}

pub fn prepare_support_build(
    commands: &mut impl Commands,
    journal: &mut Journal,
    build: &SupportBuild<'_>,
    socket_exists: impl FnMut(&Path) -> bool,
    wait: impl FnMut(Duration),
) -> io::Result<String> {
    prepare_build(commands, journal, build, None, socket_exists, wait)
}

pub(super) struct RecipeBuild<'a> {
    pub parent: &'a str,
    pub media: bool,
    pub iso_digest: &'a str,
    pub fields: Value,
}

pub(super) fn builder_paths(dir: &Path, media: bool) -> Vec<PathBuf> {
    [
        "disk.qcow2",
        "nvram.fd",
        "tpm-state",
        "work.qcow2",
        "domain.xml.tmp",
        "media",
    ]
    .into_iter()
    .filter(|name| media || *name != "media")
    .map(|name| dir.join(name))
    .collect()
}

pub(super) fn prepare_build(
    commands: &mut impl Commands,
    journal: &mut Journal,
    build: &SupportBuild<'_>,
    recipe: Option<RecipeBuild<'_>>,
    socket_exists: impl FnMut(&Path) -> bool,
    wait: impl FnMut(Duration),
) -> io::Result<String> {
    let root = build.start.root;
    let domain = "vgpu-round-c00";
    if build.start.slot != "c00" {
        return Err(io::Error::other("support builder must be c00"));
    }
    builder_preflight(&journal.state)?;
    let parent = match &recipe {
        Some(recipe) => {
            let id = format!("base/{}", recipe.parent);
            if journal.state.get(&id).is_none_or(|entry| entry["op"] != "published") {
                return Err(refuse(format!("parent {} is not a live published base", recipe.parent)));
            }
            id
        }
        None => current_base(&journal.state)?,
    };
    let states = domains(commands)?;
    for slot in SLOTS {
        if states
            .get(&format!("vgpu-round-{slot}"))
            .is_none_or(|state| state != "shut off")
        {
            return Err(refuse(format!("slot {slot} is not shut off")));
        }
    }
    for (name, state) in states.iter().filter(|(_, state)| state.as_str() != "shut off") {
        let xml = output(commands, &["virsh", "dumpxml", name])?;
        let document = roxmltree::Document::parse(&xml).map_err(io::Error::other)?;
        if document
            .descendants()
            .any(|node| node.has_tag_name("address") && node.attribute("uuid") == Some(build.start.mdev))
        {
            return Err(refuse(format!(
                "mdev {} is in use by {name} ({state})",
                build.start.mdev
            )));
        }
    }
    let dir = slot_dir(root, "c00")?;
    let base = base_dir(root, &parent)?;
    let config: Value = serde_json::from_slice(&fs::read(root.join("config.json"))?)?;
    let iso = input_file(root, &config, build.iso, "support ISO")?;
    if let Some(recipe) = &recipe
        && crate::sha256_file(&iso)? != recipe.iso_digest
    {
        return Err(refuse("support ISO digest differs"));
    }
    if builder_paths(&dir, true)
        .iter()
        .any(|path| path.symlink_metadata().is_ok())
    {
        return Err(refuse(format!("leftover builder state; {EDI_GC_HINT}")));
    }
    let gib = 1u64 << 30;
    let amount = |key| {
        config[key]
            .as_u64()
            .ok_or_else(|| io::Error::other(format!("config lacks {key}")))
    };
    let planned = amount("base_reserve_gib")?
        .saturating_add(amount("overlay_reserve_gib")?)
        .saturating_mul(gib);
    let mut ignored = std::collections::BTreeSet::new();
    let allocated = super::tree(root, root, &std::collections::BTreeSet::new(), &mut ignored)?;
    let (free, _) = crate::sys_unix::statvfs(root)?;
    if allocated.saturating_add(planned) > amount("budget_gib")?.saturating_mul(gib) || free < planned {
        return Err(refuse("insufficient disk budget for support build"));
    }
    let number = journal
        .state
        .keys()
        .filter_map(|id| {
            id.strip_prefix("base/b")
                .or_else(|| id.strip_prefix("build/b"))?
                .parse::<u64>()
                .ok()
        })
        .max()
        .unwrap_or_default()
        .checked_add(1)
        .ok_or_else(|| io::Error::other("base number overflow"))?;
    if number > 9999 {
        return Err(io::Error::other("base number exceeds four digits"));
    }
    let id = format!("build/b{number:04}");
    let xml = super::runner_domain_xml(build.domain_xml)?;
    let definition = roxmltree::Document::parse(&xml).map_err(io::Error::other)?;
    let text = |tag| {
        definition
            .root_element()
            .children()
            .find(|child| child.has_tag_name(tag))?
            .text()
    };
    if text("name") != Some(domain) {
        return Err(refuse("support builder XML does not define c00"));
    }
    if recipe.is_some() {
        let devices = definition
            .root_element()
            .children()
            .find(|node| node.has_tag_name("devices"));
        let attached = devices
            .into_iter()
            .flat_map(|node| node.children())
            .filter(|node| node.has_tag_name("hostdev") && node.attribute("type") == Some("mdev"))
            .flat_map(|node| node.descendants())
            .filter_map(|node| node.attribute("uuid"))
            .collect::<Vec<_>>();
        let mut memory = definition
            .root_element()
            .children()
            .filter(|node| node.has_tag_name("memory") || node.has_tag_name("currentMemory"))
            .map(|node| (node.attribute("unit"), node.text().map(str::trim)));
        if attached != [build.start.mdev] || memory.next().zip(memory.next()).is_none_or(|(a, b)| a != b) {
            return Err(refuse("builder XML lacks the borrowed mdev or equal memory pins"));
        }
    }
    let media = recipe.as_ref().is_none_or(|recipe| recipe.media);
    let iso_digest = recipe.as_ref().map(|recipe| recipe.iso_digest);
    let mut fields = recipe.map_or_else(|| json!({}), |recipe| recipe.fields);
    fields["parent"] = json!(parent);
    fields["paths"] = json!(builder_paths(&dir, media));
    let check_uuid = |commands: &mut _| {
        let uuid = output(commands, &["virsh", "domuuid", domain])?;
        if uuid.trim().is_empty() || text("uuid") != Some(uuid.trim()) {
            return Err(refuse("support builder XML does not preserve the c00 UUID"));
        }
        Ok(())
    };
    if iso_digest.is_some() {
        check_uuid(commands)?;
    }
    journal.append("build", &id, "intent", fields)?;
    let mut prepare = || -> io::Result<()> {
        make_child(commands, &base, &dir, false)?;
        let work = dir.join("work.qcow2");
        output(
            commands,
            &[
                "qemu-img",
                "convert",
                "-O",
                "qcow2",
                base.join("work.qcow2").to_str().unwrap(),
                work.to_str().unwrap(),
            ],
        )?;
        output(
            commands,
            &["chown", "libvirt-qemu:libvirt-qemu", work.to_str().unwrap()],
        )?;
        if media {
            let media = dir.join("media");
            fs::create_dir(&media)?;
            let staged = media.join("support.iso");
            fs::copy(&iso, &staged)?;
            if let Some(digest) = iso_digest
                && crate::sha256_file(&staged)? != digest
            {
                return Err(io::Error::other("copied support ISO digest differs"));
            }
        }
        if iso_digest.is_none() {
            check_uuid(commands)?;
        }
        let path = dir.join("domain.xml.tmp");
        let mut file = OpenOptions::new().create_new(true).write(true).open(&path)?;
        file.write_all(xml.as_bytes())?;
        file.sync_all()?;
        output(commands, &["virsh", "define", path.to_str().unwrap()])?;
        Ok(())
    };
    if let Err(error) = prepare() {
        journal.append("build", &id, "failed", json!({"keep":true}))?;
        return Err(io::Error::other(error));
    }
    journal.append("build", &id, "created", json!({}))?;
    match super::start::start_domain(commands, &build.start, socket_exists, wait) {
        Ok(super::StartOutcome::Ready) => Ok(id),
        Ok(super::StartOutcome::EndedBeforeAgent) => {
            journal.append("build", &id, "failed", json!({"keep":true}))?;
            Err(io::Error::other(
                "support builder ended before the guest agent answered",
            ))
        }
        Err(error) => {
            journal.append("build", &id, "failed", json!({"keep":true}))?;
            Err(error)
        }
    }
}
