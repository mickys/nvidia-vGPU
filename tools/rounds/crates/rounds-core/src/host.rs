use crate::exchange::{Exchange, Replay, ReplayEnd, process};
use serde::Serialize;
use serde_json::Value;
use std::collections::{BTreeMap, BTreeSet};
use std::fs::{self, File, TryLockError};
use std::io;
use std::os::unix::fs::MetadataExt;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::Duration;

pub const SLOTS: [&str; 5] = ["c00", "c01", "c02", "c03", "c04"];
const LEFTOVERS: [&str; 4] = ["disk.qcow2", "nvram.fd", "tpm-state", "work.qcow2"];
const OLD_PROCESSES: [&str; 4] = ["vgpu-rounds", "vgpu_c04_broker", "run_broker.py", "qemu-agent-command"];
const OLD_TRIGGERS: [&str; 3] = ["run_forced.py", "vgpu-rounds", "vgpu_c04_broker"];

pub type Ledger = BTreeMap<String, Value>;

pub fn ledger(input: &str) -> io::Result<Ledger> {
    fn merge(state: &mut Ledger, event: Value) -> io::Result<()> {
        let id = event["id"]
            .as_str()
            .ok_or_else(|| io::Error::other("ledger event lacks id"))?
            .to_owned();
        if event["kind"].as_str().is_none() || event["op"].as_str().is_none() {
            return Err(io::Error::other(format!("invalid ledger event {id}")));
        }
        let current = state.entry(id).or_insert_with(|| Value::Object(Default::default()));
        current
            .as_object_mut()
            .expect("ledger object")
            .extend(event.as_object().expect("event object").clone());
        Ok(())
    }

    let mut state = Ledger::new();
    for line in input.lines().filter(|line| !line.trim().is_empty()) {
        let event: Value = serde_json::from_str(line)?;
        if event["op"] == "snapshot" {
            state.clear();
            for entry in event["events"]
                .as_array()
                .ok_or_else(|| io::Error::other("invalid ledger snapshot"))?
            {
                merge(&mut state, entry.clone())?;
            }
        } else {
            merge(&mut state, event)?;
        }
    }
    Ok(state)
}

fn live(event: &Value) -> bool {
    matches!(event["op"].as_str(), Some("created" | "published"))
}

pub fn custody_taken(state: &Ledger) -> bool {
    state.get("custody/rounds").is_some_and(live)
}

fn pending_build(event: &Value) -> bool {
    event["kind"] == "build"
        && (matches!(event["op"].as_str(), Some("intent" | "created" | "removing"))
            || (event["op"] == "failed" && event["keep"] == true))
}

pub fn ledger_findings(state: &Ledger) -> BTreeSet<String> {
    let mut findings = BTreeSet::new();
    for (id, event) in state {
        if live(event) && (id.starts_with("round/") || id.starts_with("child/")) {
            findings.insert(format!("live ledger entry: {id}"));
        }
        if pending_build(event) {
            findings.insert(format!("pending build: {id}"));
        }
        if let Some(op @ ("intent" | "removing")) = event["op"].as_str() {
            findings.insert(format!("unresolved {op}: {id}"));
        }
        if live(event) && event["kind"] == "child" && event["resetting"] == true {
            findings.insert(format!("interrupted reset: {id}"));
        }
    }
    findings
}

pub trait Commands {
    fn run(&mut self, argv: &[&str]) -> io::Result<Exchange>;
}

impl Commands for Replay {
    fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
        self.run(&argv.iter().map(|arg| (*arg).into()).collect::<Vec<_>>(), b"")
    }
}

pub struct Live;

impl Commands for Live {
    fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
        let mut command = Command::new(argv[0]);
        command.args(&argv[1..]).env("LC_ALL", "C");
        process::run(
            command,
            argv.iter().map(|arg| (*arg).into()).collect(),
            b"",
            Duration::from_secs(30),
        )
    }
}

fn command_exit(result: &Exchange, argv: &[&str]) -> io::Result<i32> {
    match result.end()? {
        ReplayEnd::Exit(exit) => Ok(exit),
        ReplayEnd::Signal(signal) => Err(io::Error::other(format!("{argv:?} died from signal {signal}"))),
        ReplayEnd::Cancelled(cancelled) => Err(io::Error::new(
            io::ErrorKind::Interrupted,
            format!("{argv:?} cancelled: {}", cancelled.cause),
        )),
    }
}

fn output(commands: &mut impl Commands, argv: &[&str]) -> io::Result<String> {
    let result = commands.run(argv)?;
    match command_exit(&result, argv)? {
        0 => Ok(result.stdout.unwrap_or_default()),
        exit => Err(io::Error::other(format!(
            "{argv:?} exited {exit}: {}",
            result.stderr.as_deref().unwrap_or_default().trim()
        ))),
    }
}

fn entries(path: &Path) -> io::Result<Vec<PathBuf>> {
    let mut result = fs::read_dir(path)?
        .map(|entry| entry.map(|entry| entry.path()))
        .collect::<io::Result<Vec<_>>>()?;
    result.sort();
    Ok(result)
}

fn optional_entries(path: &Path) -> io::Result<Vec<PathBuf>> {
    match entries(path) {
        Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(Vec::new()),
        result => result,
    }
}

fn paths(event: &Value) -> impl Iterator<Item = &Path> {
    event["path"]
        .as_str()
        .into_iter()
        .chain(
            event["paths"]
                .as_array()
                .into_iter()
                .flatten()
                .filter_map(Value::as_str),
        )
        .map(Path::new)
}

fn tree(root: &Path, dir: &Path, owned: &BTreeSet<&Path>, findings: &mut BTreeSet<String>) -> io::Result<u64> {
    const CONTROL: [&str; 8] = [
        "ledger.jsonl",
        "ledger.jsonl.1",
        "ledger.lock",
        "config.json",
        "bases",
        "slots",
        "evidence",
        "dumps",
    ];
    let mut bytes = 0u64;
    for path in entries(dir)? {
        let meta = fs::symlink_metadata(&path)?;
        if meta.is_dir() {
            bytes = bytes.saturating_add(tree(root, &path, owned, findings)?);
        } else {
            bytes = bytes.saturating_add(meta.blocks().saturating_mul(512));
        }
        let relative = path.strip_prefix(root).expect("walked beneath root");
        let control =
            relative.components().count() == 1 && relative.to_str().is_some_and(|name| CONTROL.contains(&name));
        if !control
            && relative != Path::new("slots/c00")
            && !owned.iter().any(|p| p.starts_with(&path) || path.starts_with(p))
        {
            findings.insert(format!("orphan: {}", path.display()));
        }
    }
    Ok(bytes)
}

fn backing(commands: &mut impl Commands, path: &Path) -> io::Result<Option<PathBuf>> {
    let path = path.to_str().ok_or_else(|| io::Error::other("non-UTF-8 image path"))?;
    let info: Value = serde_json::from_str(&output(commands, &["qemu-img", "info", "-U", "--output=json", path])?)?;
    Ok(info["full-backing-filename"]
        .as_str()
        .or_else(|| info["backing-filename"].as_str())
        .map(PathBuf::from))
}

fn audit(
    root: &Path,
    state: &Ledger,
    commands: &mut impl Commands,
    findings: &mut BTreeSet<String>,
) -> io::Result<Value> {
    let config: Value = serde_json::from_str(&fs::read_to_string(root.join("config.json"))?)?;
    let owned = state
        .values()
        .filter(|v| {
            (live(v) && v["external"] != true) || pending_build(v) || (v["op"] == "failed" && v["keep"] == true)
        })
        .flat_map(paths)
        .collect();
    let bytes = tree(root, root, &owned, findings)?;
    let limit = config["budget_gib"]
        .as_u64()
        .ok_or_else(|| io::Error::other("config lacks budget_gib"))?;
    if bytes > limit.saturating_mul(1 << 30) {
        findings.insert(format!("root uses {bytes} bytes, budget {limit} GiB"));
    }
    let bases: BTreeSet<_> = state
        .values()
        .filter(|v| live(v) && v["kind"] == "base")
        .filter_map(|v| v["path"].as_str().map(PathBuf::from))
        .collect();
    for (id, event) in state.iter().filter(|(_, v)| live(v) && v["external"] != true) {
        for p in paths(event) {
            if !p.try_exists()? {
                findings.insert(format!("missing: {id} {}", p.display()));
                continue;
            }
            if matches!(event["kind"].as_str(), Some("child" | "build"))
                && let Some(file @ ("disk.qcow2" | "work.qcow2")) = p.file_name().and_then(|name| name.to_str())
                && (file == "disk.qcow2" || event["kind"] == "child")
            {
                match backing(commands, p) {
                    Ok(Some(parent)) if bases.iter().any(|base| base.join(file) == parent) => (),
                    result => {
                        findings.insert(format!("bad backing: {id} {} ({result:?})", p.display()));
                    }
                }
            }
        }
        if event["kind"] == "base"
            && let Some(path) = event["path"].as_str()
        {
            for file in ["disk.qcow2", "work.qcow2"] {
                let image = Path::new(path).join(file);
                match backing(commands, &image) {
                    Ok(None) => (),
                    result => {
                        findings.insert(format!("bad backing: {id} {} ({result:?})", image.display()));
                    }
                }
            }
        }
    }
    Ok(config)
}

fn old_trigger(line: &str) -> bool {
    OLD_TRIGGERS.iter().any(|name| line.contains(name))
}

pub fn trigger_findings(keys: &str, units: &[(String, String)]) -> BTreeSet<String> {
    let mut findings = BTreeSet::new();
    for (index, line) in keys.lines().enumerate() {
        let line = line.trim_start();
        if line.starts_with('#') {
            continue;
        }
        if let Some((_, rest)) = line.split_once("command=\"")
            && let Some(command) = rest.split('"').next()
            && old_trigger(command)
        {
            findings.insert(format!("root authorized_keys forced command at line {}", index + 1));
        }
    }
    for (unit, text) in units {
        if old_trigger(unit)
            || text
                .lines()
                .any(|line| !line.trim_start().starts_with(['#', ';']) && old_trigger(line))
        {
            findings.insert(format!("enabled old-route trigger: {unit}"));
        }
    }
    findings
}

#[derive(Serialize)]
pub struct SlotStatus {
    pub slot: String,
    pub domain_state: String,
    pub child: Option<Value>,
}

pub fn status(commands: &mut impl Commands, state: &Ledger, slot: &str) -> io::Result<SlotStatus> {
    if !SLOTS.contains(&slot) {
        return Err(io::Error::other("unknown slot"));
    }
    let domain_state = output(commands, &["virsh", "domstate", &format!("vgpu-round-{slot}")])?;
    let child = state
        .iter()
        .find(|(id, event)| id.starts_with("child/") && id.ends_with(&format!("/{slot}")) && live(event))
        .map(|(_, event)| event.clone());
    Ok(SlotStatus {
        slot: slot.into(),
        domain_state: domain_state.trim().into(),
        child,
    })
}

pub fn custody_check(root: &Path, commands: &mut impl Commands) -> io::Result<BTreeSet<String>> {
    custody_check_with(
        root,
        Path::new("/proc"),
        Path::new("/root/.ssh/authorized_keys"),
        Path::new("/etc"),
        commands,
    )
}

fn custody_check_with(
    root: &Path,
    proc_root: &Path,
    keys_path: &Path,
    etc: &Path,
    commands: &mut impl Commands,
) -> io::Result<BTreeSet<String>> {
    custody_check_with_proc_reader(root, proc_root, keys_path, etc, commands, |path| fs::read(path))
}

fn custody_check_with_proc_reader(
    root: &Path,
    proc_root: &Path,
    keys_path: &Path,
    etc: &Path,
    commands: &mut impl Commands,
    read_cmdline: impl Fn(&Path) -> io::Result<Vec<u8>>,
) -> io::Result<BTreeSet<String>> {
    let lock = File::open(root.join("ledger.lock"))?;
    let held = match lock.try_lock() {
        Ok(()) => false,
        Err(TryLockError::WouldBlock) => true,
        Err(TryLockError::Error(err)) => return Err(err),
    };
    let contents = fs::read_to_string(root.join("ledger.jsonl"))?;
    drop(lock);
    let state = ledger(&contents)?;
    let mut findings = ledger_findings(&state);
    if held {
        findings.insert("ledger.lock is held".into());
    }
    for slot in SLOTS {
        for path in optional_entries(&root.join("slots").join(slot))? {
            let name = path.file_name().and_then(|name| name.to_str()).unwrap_or_default();
            if LEFTOVERS.contains(&name) || (slot == "c00" && name == "domain.xml.tmp") {
                findings.insert(format!("leftover: {}", path.display()));
            }
        }
        match status(commands, &state, slot) {
            Ok(status) if status.domain_state == "shut off" => (),
            Ok(status) => {
                findings.insert(format!("{slot}: {}", status.domain_state));
            }
            Err(err) => {
                findings.insert(format!("{slot}: unable to determine domain state: {err}"));
            }
        }
    }
    for path in optional_entries(&root.join(".admission"))? {
        findings.insert(format!("admission fence: {}", path.display()));
    }
    let config = audit(root, &state, commands, &mut findings)?;
    let domains = output(commands, &["virsh", "list", "--all", "--name"])?;
    let running = output(commands, &["virsh", "list", "--state-running", "--name"])?;
    for domain in domains.lines().filter(|domain| domain.starts_with("vgpu-round-")) {
        if !state.get(&format!("domain/{domain}")).is_some_and(live) {
            findings.insert(format!("unledgered domain: {domain}"));
        }
    }
    for domain in state
        .keys()
        .filter_map(|id| id.strip_prefix("domain/").filter(|_| live(&state[id])))
    {
        if !domains.lines().any(|name| name == domain) {
            findings.insert(format!("ledgered domain missing from libvirt: {domain}"));
        }
    }
    for domain in running
        .lines()
        .filter(|name| !name.is_empty() && !name.starts_with("vgpu-round-"))
    {
        let xml = output(commands, &["virsh", "dumpxml", domain])?;
        for slot in &SLOTS[1..] {
            if let Some(mdev) = config["slots"][slot]["mdev"].as_str()
                && xml.contains(mdev)
            {
                findings.insert(format!("{slot} mdev {mdev} attached to running {domain}"));
            }
        }
    }
    for path in entries(proc_root)?.into_iter().filter(|path| {
        path.file_name()
            .is_some_and(|name| name.to_str().is_some_and(|name| name.parse::<u32>().is_ok()))
    }) {
        let cmdline = match read_cmdline(&path.join("cmdline")) {
            Ok(bytes) => String::from_utf8_lossy(&bytes).replace('\0', " "),
            Err(err) if err.kind() == io::ErrorKind::NotFound || err.raw_os_error() == Some(libc::ESRCH) => continue,
            Err(err) => return Err(err),
        };
        if let Some(name) = OLD_PROCESSES.iter().find(|name| cmdline.contains(**name)) {
            findings.insert(format!("old-route process {}: {name}", path.display()));
        }
        if let Some((_, state_dir)) = cmdline.split_once("tpmstate dir=")
            && let Some((slot_dir, _)) = state_dir.split_once("/tpm-state")
            && let Ok(relative) = Path::new(slot_dir).strip_prefix(root.join("slots"))
            && !running
                .lines()
                .any(|domain| domain == format!("vgpu-round-{}", relative.display()))
        {
            findings.insert(format!("swtpm running for {slot_dir} without running domain"));
        }
    }
    let keys = match fs::read_to_string(keys_path) {
        Ok(keys) => keys,
        Err(err) if err.kind() == io::ErrorKind::NotFound => String::new(),
        Err(err) => return Err(err),
    };
    let files = output(
        commands,
        &[
            "systemctl",
            "list-unit-files",
            "--state=enabled,enabled-runtime",
            "--no-legend",
            "--no-pager",
        ],
    )?;
    let mut unit_names = BTreeSet::new();
    for unit in files.lines().filter_map(|line| line.split_whitespace().next()) {
        unit_names.insert(unit.to_owned());
        if [".timer", ".path", ".socket"]
            .iter()
            .any(|suffix| unit.ends_with(suffix))
        {
            let targets = output(
                commands,
                &["systemctl", "show", "--property=Triggers", "--value", "--", unit],
            )?;
            unit_names.extend(targets.split_whitespace().map(str::to_owned));
        }
    }
    let units = unit_names
        .into_iter()
        .map(|unit| {
            let text = output(commands, &["systemctl", "cat", "--", &unit])?;
            Ok((unit, text))
        })
        .collect::<io::Result<Vec<_>>>()?;
    findings.extend(trigger_findings(&keys, &units));
    cron_findings(etc, commands, &mut findings)?;
    Ok(findings)
}

fn cron_findings(etc: &Path, commands: &mut impl Commands, findings: &mut BTreeSet<String>) -> io::Result<()> {
    fn check(text: &str, source: &str, findings: &mut BTreeSet<String>) {
        for (index, line) in text.lines().enumerate() {
            if !line.trim_start().starts_with('#') && old_trigger(line) {
                findings.insert(format!("old-route cron trigger: {source}:{}", index + 1));
            }
        }
    }

    let argv = ["crontab", "-u", "root", "-l"];
    let cron = commands.run(&argv)?;
    let stderr = cron.stderr.as_deref().unwrap_or_default().trim();
    match command_exit(&cron, &argv)? {
        0 => check(cron.stdout.as_deref().unwrap_or_default(), "root crontab", findings),
        1 if stderr == "no crontab for root" => (),
        _ => {
            return Err(io::Error::other(format!("unable to list root crontab: {}", stderr)));
        }
    }

    for path in optional_entries(etc)? {
        let name = path.file_name().and_then(|name| name.to_str()).unwrap_or_default();
        if name == "crontab" {
            check(&fs::read_to_string(&path)?, &path.display().to_string(), findings);
        } else if name.starts_with("cron.") && path.is_dir() {
            for entry in entries(&path)? {
                let metadata = match entry.metadata() {
                    Ok(metadata) => metadata,
                    Err(error) if error.kind() == io::ErrorKind::NotFound => {
                        findings.insert(format!("missing cron target: {}", entry.display()));
                        continue;
                    }
                    Err(error) => return Err(error),
                };
                if metadata.is_file() {
                    let source = entry.display().to_string();
                    let text = String::from_utf8_lossy(&fs::read(&entry)?).into_owned();
                    check(&text, &source, findings);
                }
            }
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;
    use std::io::Cursor;
    use std::sync::atomic::{AtomicUsize, Ordering};

    const INVENTORY: &str = include_str!("../../../tests/fixtures/host/edi-inventory.jsonl");

    #[test]
    fn replays_edi_inventory_in_order() {
        let header: Value = serde_json::from_str(INVENTORY.lines().next().unwrap()).unwrap();
        let snapshot = json!({"op":"snapshot","events":header["live_ledger_entries"]});
        let state = ledger(&snapshot.to_string()).unwrap();
        let findings = ledger_findings(&state);
        assert_eq!(findings.len(), 5);
        assert!(findings.contains("live ledger entry: round/r0010"));
        let mut replay = Replay::read(Cursor::new(INVENTORY)).unwrap();
        let first = vec![
            "virsh".into(),
            "list".into(),
            "--all".into(),
            "--state-shutoff".into(),
            "--name".into(),
        ];
        assert!(replay.run(&first, b"wrong stdin").is_err());
        assert!(replay.run(&["wrong".into()], b"").is_err());
        let reply = replay.run(&first, b"").unwrap();
        for slot in SLOTS {
            assert!(
                reply
                    .stdout
                    .as_deref()
                    .unwrap()
                    .lines()
                    .any(|name| name == format!("vgpu-round-{slot}"))
            );
        }
        let mut xml_count = 0;
        for line in INVENTORY.lines().skip(2) {
            let expected: Exchange = serde_json::from_str(line).unwrap();
            let reply = replay.run(&expected.argv, b"").unwrap();
            if reply.argv[1] == "dumpxml" {
                let stdout = reply.stdout.as_deref().unwrap();
                assert!(stdout.contains("<currentMemory unit='KiB'>8388608</currentMemory>"));
                assert!(stdout.contains("<memory unit='KiB'>8388608</memory>"));
                let balloon = stdout
                    .split_once("<memballoon model='virtio'>")
                    .unwrap()
                    .1
                    .split_once("</memballoon>")
                    .unwrap()
                    .0;
                assert!(balloon.contains("bus='0x05'"));
                assert!(balloon.contains("<stats period='5'/>"));
                xml_count += 1;
            }
        }
        assert_eq!(xml_count, 5);
        replay.finish().unwrap();
    }

    #[test]
    fn host_replay_maps_cancellation_to_interrupted_command() {
        let header = INVENTORY.lines().next().unwrap();
        let line = json!({
            "argv":["virsh", "domstate", "vgpu-round-c04"],
            "call":"1234567890abcdef",
            "stdin_sha256":null,
            "exit":null,
            "signal":null,
            "cancelled":{"cause":"wrapper-ended","pgid":2048,"term_sent":true,
                "kill_sent":false,"survivors":[],"units":[]},
            "stdout":null,
            "stderr":null,
            "duration_ms":100,
            "depth":0
        });
        let mut replay = Replay::read(Cursor::new(format!("{header}\n{line}\n"))).unwrap();
        let error = output(&mut replay, &["virsh", "domstate", "vgpu-round-c04"]).unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::Interrupted);
        assert!(error.to_string().contains("cancelled: wrapper-ended"));
        replay.finish().unwrap();
    }

    #[test]
    fn trigger_unit_name_counts_even_without_matching_contents() {
        let findings = trigger_findings("", &[("vgpu-rounds.service".into(), "ExecStart=/bin/true".into())]);
        assert_eq!(
            findings,
            BTreeSet::from(["enabled old-route trigger: vgpu-rounds.service".into()])
        );
    }

    #[derive(Default)]
    struct Fake {
        busy: bool,
        builder_running: bool,
        domstate_fails: bool,
        crontab_fails: bool,
        probe_lock: Option<PathBuf>,
    }

    impl Commands for Fake {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            if let Some(path) = &self.probe_lock {
                // A child forked by a concurrent test can briefly inherit a locked open file
                // description; only a lock that stays held for the bound means the check kept it.
                let probe = File::open(path)?;
                let deadline = std::time::Instant::now() + std::time::Duration::from_secs(10);
                loop {
                    match probe.try_lock() {
                        Ok(()) => break,
                        Err(TryLockError::WouldBlock) if std::time::Instant::now() < deadline => {
                            std::thread::sleep(std::time::Duration::from_millis(10));
                        }
                        Err(error) => panic!("ledger lock held during external command: {error:?}"),
                    }
                }
            }
            let (exit, stderr) = match argv {
                ["virsh", "domstate", "vgpu-round-c02"] if self.domstate_fails => (1, "domain unavailable"),
                ["crontab", "-u", "root", "-l"] if self.crontab_fails => (1, "permission denied"),
                _ => (0, ""),
            };
            let stdout = match argv {
                ["virsh", "domstate", "vgpu-round-c00"] if self.builder_running => "running\n".into(),
                ["virsh", "domstate", "vgpu-round-c02"] if self.domstate_fails => String::new(),
                ["virsh", "domstate", "vgpu-round-c04"] if self.busy => "running\n".into(),
                ["virsh", "domstate", _] => "shut off\n".into(),
                ["virsh", "list", "--all", "--name"] => SLOTS.map(|s| format!("vgpu-round-{s}\n")).concat(),
                ["virsh", "list", "--state-running", "--name"] => String::new(),
                ["systemctl", "list-unit-files", ..] if self.busy => {
                    "old.timer enabled enabled\nold.path enabled enabled\nold.socket enabled enabled\n".into()
                }
                ["systemctl", "list-unit-files", ..] => String::new(),
                ["systemctl", "show", .., "old.timer"] => "legacy.service\n".into(),
                ["systemctl", "show", .., "old.path"] => "path-target.service\n".into(),
                ["systemctl", "show", .., "old.socket"] => "socket-target.service\n".into(),
                ["systemctl", "cat", "--", "old.path" | "old.socket"] => String::new(),
                ["systemctl", "cat", "--", "old.timer"] => "[Timer]\nUnit=legacy.service\n".into(),
                [
                    "systemctl",
                    "cat",
                    "--",
                    "legacy.service" | "path-target.service" | "socket-target.service",
                ] => "ExecStart=/usr/local/sbin/vgpu-rounds status\n".into(),
                ["crontab", "-u", "root", "-l"] if self.busy => "@reboot /usr/local/sbin/vgpu-rounds status\n".into(),
                ["crontab", "-u", "root", "-l"] => String::new(),
                ["qemu-img", "info", "-U", "--output=json", _] => "{}".into(),
                _ => panic!("unexpected command: {argv:?}"),
            };
            Ok(Exchange {
                argv: argv.iter().map(|arg| (*arg).into()).collect(),
                stdin_sha256: Some(crate::exchange::stdin_digest(b"")),
                exit: Some(exit),
                stdout: Some(stdout),
                stderr: Some(stderr.into()),
                ..Exchange::default()
            })
        }
    }

    struct Sandbox(PathBuf);

    impl Drop for Sandbox {
        fn drop(&mut self) {
            fs::remove_dir_all(&self.0).unwrap();
        }
    }

    fn clean_custody_sandbox() -> (Sandbox, String) {
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let sandbox = Sandbox(std::env::temp_dir().join(format!(
            "pt18-custody-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        )));
        let root = sandbox.0.join("vgpu");
        let proc = sandbox.0.join("proc");
        fs::create_dir_all(root.join("slots/c00")).unwrap();
        fs::create_dir_all(&proc).unwrap();
        fs::write(root.join("config.json"), r#"{"budget_gib":1}"#).unwrap();
        let lock_path = root.join("ledger.lock");
        File::create(&lock_path).unwrap();
        let ledger_path = root.join("ledger.jsonl");
        let input = SLOTS
            .iter()
            .map(|slot| json!({"id":format!("domain/vgpu-round-{slot}"),"kind":"domain","op":"created"}).to_string())
            .collect::<Vec<_>>()
            .join("\n");
        fs::write(&ledger_path, &input).unwrap();
        (sandbox, input)
    }

    #[test]
    fn custody_blocks_running_builder_domain() {
        let (sandbox, _) = clean_custody_sandbox();
        let mut fake = Fake {
            builder_running: true,
            ..Fake::default()
        };
        let findings = custody_check_with(
            &sandbox.0.join("vgpu"),
            &sandbox.0.join("proc"),
            &sandbox.0.join("authorized_keys"),
            &sandbox.0.join("etc"),
            &mut fake,
        )
        .unwrap();
        assert_eq!(findings, BTreeSet::from(["c00: running".into()]));
    }

    #[test]
    fn custody_blocks_failed_domstate() {
        let (sandbox, _) = clean_custody_sandbox();
        let mut fake = Fake {
            domstate_fails: true,
            ..Fake::default()
        };
        let findings = custody_check_with(
            &sandbox.0.join("vgpu"),
            &sandbox.0.join("proc"),
            &sandbox.0.join("authorized_keys"),
            &sandbox.0.join("etc"),
            &mut fake,
        )
        .unwrap();
        assert_eq!(findings.len(), 1, "{findings:?}");
        let finding = findings.first().unwrap();
        assert!(
            finding.starts_with("c02: unable to determine domain state:"),
            "{finding}"
        );
        assert!(finding.contains("domain unavailable"), "{finding}");
    }

    #[test]
    fn custody_fails_when_root_crontab_is_unreadable() {
        let (sandbox, _) = clean_custody_sandbox();
        let error = custody_check_with(
            &sandbox.0.join("vgpu"),
            &sandbox.0.join("proc"),
            &sandbox.0.join("authorized_keys"),
            &sandbox.0.join("etc"),
            &mut Fake {
                crontab_fails: true,
                ..Fake::default()
            },
        )
        .unwrap_err();
        assert_eq!(error.to_string(), "unable to list root crontab: permission denied");
    }

    #[test]
    fn custody_tolerates_process_exiting_during_cmdline_read() {
        let (sandbox, _) = clean_custody_sandbox();
        let proc = sandbox.0.join("proc");
        fs::create_dir(proc.join("42")).unwrap();
        fs::create_dir(proc.join("43")).unwrap();
        let findings = custody_check_with_proc_reader(
            &sandbox.0.join("vgpu"),
            &proc,
            &sandbox.0.join("authorized_keys"),
            &sandbox.0.join("etc"),
            &mut Fake::default(),
            |path| {
                if path == proc.join("42/cmdline") {
                    Err(io::Error::from_raw_os_error(libc::ESRCH))
                } else {
                    assert_eq!(path, proc.join("43/cmdline"));
                    Ok(b"vgpu_c04_broker".to_vec())
                }
            },
        )
        .unwrap();
        assert_eq!(
            findings,
            BTreeSet::from([format!(
                "old-route process {}: vgpu_c04_broker",
                proc.join("43").display()
            )])
        );
    }

    #[test]
    fn custody_reports_all_blockers_and_accepts_clean_host() {
        let (sandbox, mut input) = clean_custody_sandbox();
        let root = sandbox.0.join("vgpu");
        let proc = sandbox.0.join("proc");
        let keys = sandbox.0.join("authorized_keys");
        let lock_path = root.join("ledger.lock");
        let ledger_path = root.join("ledger.jsonl");
        let mut fake = Fake {
            probe_lock: Some(lock_path.clone()),
            ..Fake::default()
        };
        fs::create_dir_all(proc.join("42")).unwrap();
        assert!(
            custody_check_with(&root, &proc, &keys, &sandbox.0.join("etc"), &mut fake)
                .unwrap()
                .is_empty()
        );

        for event in [
            json!({"id":"round/r1","kind":"round","op":"created"}),
            json!({"id":"child/r1/c04","kind":"child","op":"created","paths":[root.join("slots/c04/disk.qcow2"),root.join("slots/c04/nvram.fd")]}),
            json!({"id":"build/b1","kind":"build","op":"intent","keep":true}),
            json!({"id":"build/b1","kind":"build","op":"failed"}),
            json!({"id":"child/r1/c03","kind":"child","op":"removing"}),
        ] {
            input.push('\n');
            input.push_str(&event.to_string());
        }
        fs::write(&ledger_path, &input).unwrap();
        fs::write(root.join("slots/c00/domain.xml.tmp"), "").unwrap();
        fs::create_dir(root.join("slots/c04")).unwrap();
        fs::write(root.join("slots/c04/disk.qcow2"), "").unwrap();
        fs::create_dir(root.join(".admission")).unwrap();
        fs::write(root.join(".admission/fence"), "").unwrap();
        fs::create_dir_all(sandbox.0.join("etc/cron.d")).unwrap();
        fs::write(
            sandbox.0.join("etc/cron.d/legacy"),
            "@reboot root /usr/local/sbin/vgpu-rounds audit\n",
        )
        .unwrap();
        std::os::unix::fs::symlink("missing", sandbox.0.join("etc/cron.d/dangling")).unwrap();
        fs::create_dir_all(sandbox.0.join("etc/cron.daily")).unwrap();
        fs::write(
            sandbox.0.join("etc/cron.daily/legacy"),
            "/usr/local/bin/vgpu_c04_broker\n",
        )
        .unwrap();
        fs::write(proc.join("42/cmdline"), b"python3\0/usr/local/sbin/vgpu-rounds\0status").unwrap();
        fs::write(
            &keys,
            "command=\"/usr/local/libexec/vgpu-c04/run_forced.py\" ssh-ed25519 key",
        )
        .unwrap();
        let lock = File::open(&lock_path).unwrap();
        // A child forked by a concurrent test can briefly inherit the open file description
        // that the clean check above locked; wait (bounded) for it to exec and drop it.
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(10);
        loop {
            match lock.try_lock() {
                Ok(()) => break,
                Err(std::fs::TryLockError::WouldBlock) if std::time::Instant::now() < deadline => {
                    std::thread::sleep(std::time::Duration::from_millis(10));
                }
                Err(error) => panic!("ledger.lock: {error:?}"),
            }
        }
        fake.probe_lock = None;
        fake.busy = true;
        let findings = custody_check_with(&root, &proc, &keys, &sandbox.0.join("etc"), &mut fake).unwrap();
        for expected in [
            "live ledger entry: round/r1",
            "live ledger entry: child/r1/c04",
            "pending build: build/b1",
            "unresolved removing: child/r1/c03",
            "c04: running",
            "ledger.lock is held",
            "domain.xml.tmp",
            "leftover:",
            "admission fence:",
            "old-route process:",
            "authorized_keys",
            "enabled old-route trigger: legacy.service",
            "enabled old-route trigger: path-target.service",
            "enabled old-route trigger: socket-target.service",
            "cron.d/dangling",
            "old-route cron trigger: root crontab",
            "cron.d/legacy:1",
            "cron.daily/legacy:1",
            "missing:",
            "bad backing:",
            "orphan:",
        ] {
            assert!(
                findings.iter().any(|finding| finding.contains(expected)
                    || (expected == "old-route process:" && finding.starts_with("old-route process "))),
                "{expected}: {findings:?}"
            );
        }
        assert_eq!(fs::read_to_string(ledger_path).unwrap(), input);
    }
}
