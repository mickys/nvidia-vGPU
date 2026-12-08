pub mod xid;
use crate::base::WINDOWS_UPDATE_VALUES;
use crate::exchange::{Exchange, Replay, ReplayEnd, process};
use serde::Serialize;
use serde_json::{Value, json};
use std::collections::{BTreeMap, BTreeSet};
use std::fs::{self, File, TryLockError};
use std::io;
use std::os::unix::{fs::MetadataExt, net::SocketAddr};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::Duration;

pub mod admission;
pub mod guest;
pub mod lifecycle;
pub mod snapshot;
mod start;
pub use start::{StartCleanup, StartConfig, StartFailure, StartFailureKind, StartOutcome, start_child};
mod stop;
pub use stop::stop_child;
mod base_guest;
mod define;
pub use define::{define_slot, display_slot, gc_defines, plan_gc_defines};
mod recipe_build;
pub use base_guest::{apply_update_policy, bootstrap_runner, configure_base_guest, verify_update_policy};
pub use recipe_build::{build_recipe, publish_base};

pub const SLOTS: [&str; 5] = ["c00", "c01", "c02", "c03", "c04"];
const LEFTOVERS: [&str; 4] = ["disk.qcow2", "nvram.fd", "tpm-state", "work.qcow2"];
const OLD_PROCESSES: [&str; 4] = ["vgpu-rounds", "vgpu_c04_broker", "run_broker.py", "qemu-agent-command"];
const OLD_TRIGGERS: [&str; 3] = ["run_forced.py", "vgpu-rounds", "vgpu_c04_broker"];

pub type Ledger = BTreeMap<String, Value>;

pub fn ledger(input: &str) -> io::Result<Ledger> {
    parse_ledger(input, |_| {})
}

fn parse_ledger(input: &str, mut observe: impl FnMut(&Value)) -> io::Result<Ledger> {
    fn merge(state: &mut Ledger, event: &Value) -> io::Result<()> {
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
            observe(&event);
            for entry in event["events"]
                .as_array()
                .ok_or_else(|| io::Error::other("invalid ledger snapshot"))?
            {
                merge(&mut state, entry)?;
                observe(entry);
            }
        } else {
            merge(&mut state, &event)?;
            observe(&event);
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

/// Retire runner inputs once no pending base build names them.
pub fn gc_runner_inputs(root: &Path) -> io::Result<Vec<String>> {
    use std::fs::OpenOptions;
    use std::io::Write;

    let lock = OpenOptions::new()
        .append(true)
        .create(true)
        .open(root.join("ledger.lock"))?;
    let deadline = std::time::Instant::now() + Duration::from_secs(600);
    loop {
        match lock.try_lock() {
            Ok(()) => break,
            Err(TryLockError::WouldBlock) if std::time::Instant::now() < deadline => {
                std::thread::sleep(Duration::from_secs(1));
            }
            Err(TryLockError::WouldBlock) => {
                return Err(io::Error::new(io::ErrorKind::TimedOut, "host ledger lock timed out"));
            }
            Err(TryLockError::Error(error)) => return Err(error),
        }
    }
    let path = root.join("ledger.jsonl");
    let source = fs::read_to_string(&path)?;
    let candidates = runner_input_candidates(root, &source)?;
    let mut seq = source
        .lines()
        .filter(|line| !line.trim().is_empty())
        .map(serde_json::from_str::<Value>)
        .collect::<Result<Vec<_>, _>>()?
        .iter()
        .filter_map(|row| row["seq"].as_u64())
        .max()
        .unwrap_or(0);
    let mut file = OpenOptions::new().append(true).open(path)?;
    let mut append = |op: &str, id: &str| -> io::Result<()> {
        seq = seq
            .checked_add(1)
            .ok_or_else(|| io::Error::other("host ledger sequence overflow"))?;
        let mut bytes = serde_json::to_vec(&serde_json::json!({
            "seq": seq, "ts": crate::state::utc_now(), "op": op, "kind": "input", "id": id
        }))?;
        bytes.push(b'\n');
        file.write_all(&bytes)?;
        file.sync_all()
    };
    let mut removed = Vec::new();
    for RunnerInput { id, removing, dirs } in candidates {
        let runner = dirs[2].join("rounds-runner.exe");
        if !removing {
            append("removing", &id)?;
        }
        match fs::remove_file(&runner) {
            Ok(()) => File::open(&dirs[2])?.sync_all()?,
            Err(error) if error.kind() == io::ErrorKind::NotFound => {}
            Err(error) => return Err(error),
        }
        for directory in dirs.iter().rev() {
            match fs::remove_dir(directory) {
                Ok(()) => File::open(directory.parent().unwrap())?.sync_all()?,
                Err(error) if error.kind() == io::ErrorKind::NotFound => {}
                Err(error) if error.kind() == io::ErrorKind::DirectoryNotEmpty => break,
                Err(error) => return Err(error),
            }
        }
        append("removed", &id)?;
        removed.push(id);
    }
    Ok(removed)
}

/// Read-only advisory plan over the Edi ledger. Snapshot and job-evidence
/// entries stay held until their reference providers can prove eligibility.
pub fn plan_runner_inputs(root: &Path) -> io::Result<Vec<String>> {
    let source = fs::read_to_string(root.join("ledger.jsonl"))?;
    Ok(runner_input_candidates(root, &source)?
        .into_iter()
        .map(|input| input.id)
        .collect())
}

struct RunnerInput {
    id: String,
    removing: bool,
    dirs: [PathBuf; 3],
}

fn runner_input_candidates(root: &Path, source: &str) -> io::Result<Vec<RunnerInput>> {
    let records = ledger(source)?;
    if !custody_taken(&records) {
        return Err(io::Error::new(
            io::ErrorKind::PermissionDenied,
            "custody not taken (10.2)",
        ));
    }
    let root = root.canonicalize()?;
    let mut candidates = Vec::new();
    for (id, event) in &records {
        let Some(tool) = id.strip_prefix("input/runner/") else {
            continue;
        };
        if event["kind"] != "input"
            || !matches!(event["op"].as_str(), Some("created" | "removing"))
            || records
                .values()
                .any(|build| pending_build(build) && build["runner_input"] == id.as_str())
        {
            continue;
        }
        if tool.is_empty() || !tool.bytes().all(|byte| byte.is_ascii_alphanumeric() || byte == b'-') {
            return Err(io::Error::other("invalid runner input ID"));
        }
        let dirs = [
            root.join("inputs"),
            root.join("inputs/runner"),
            root.join("inputs/runner").join(tool),
        ];
        let relative = Path::new("inputs/runner").join(tool).join("rounds-runner.exe");
        let deployed = Path::new("/mnt/vgpu").join(&relative);
        let runner = root.join(&relative);
        let matches_runner = |value: &Value| {
            value
                .as_str()
                .is_some_and(|path| Path::new(path) == runner || Path::new(path) == deployed)
        };
        // Older input records can lack path metadata. In that case the deployed
        // tool ID identifies the file, and removal still uses only the derived path.
        let deployed_id = tool.len() == 40 && tool.bytes().all(|byte| matches!(byte, b'0'..=b'9' | b'a'..=b'f'));
        let valid_paths = match event.get("paths") {
            None => event.get("path").map_or(deployed_id, matches_runner),
            Some(Value::Array(paths)) if paths.is_empty() => event.get("path").map_or(deployed_id, matches_runner),
            Some(Value::Array(paths)) => {
                paths.len() == 1 && matches_runner(&paths[0]) && event.get("path").is_none_or(matches_runner)
            }
            _ => false,
        };
        if !valid_paths {
            return Err(io::Error::other("runner path does not match ledger ID"));
        }
        for directory in &dirs {
            match fs::symlink_metadata(directory) {
                Ok(metadata) if !metadata.is_dir() => return Err(io::Error::other("invalid runner input directory")),
                Ok(_) => {}
                Err(error) if error.kind() == io::ErrorKind::NotFound => break,
                Err(error) => return Err(error),
            }
        }
        candidates.push(RunnerInput {
            id: id.clone(),
            removing: event["op"] == "removing",
            dirs,
        });
    }
    Ok(candidates)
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

    fn run_with_timeout(&mut self, argv: &[&str], _timeout: Duration) -> io::Result<Exchange> {
        self.run(argv)
    }

    fn run_with_input(&mut self, _argv: &[&str], _input: &[u8], _timeout: Duration) -> io::Result<Exchange> {
        Err(io::Error::new(
            io::ErrorKind::Unsupported,
            "host command input is unavailable",
        ))
    }

    /// Reconcile host state after a failed or cancelled command.
    fn cleanup(&mut self, argv: &[&str], timeout: Duration) -> io::Result<Exchange> {
        self.run_with_timeout(argv, timeout)
    }
}

impl Commands for Replay {
    fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
        self.run(&argv.iter().map(|arg| (*arg).into()).collect::<Vec<_>>(), b"")
    }
}

pub struct Live;

impl Commands for Live {
    fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
        self.run_with_timeout(argv, Duration::from_secs(30))
    }

    fn run_with_timeout(&mut self, argv: &[&str], timeout: Duration) -> io::Result<Exchange> {
        self.run_with_input(argv, b"", timeout)
    }

    fn run_with_input(&mut self, argv: &[&str], input: &[u8], timeout: Duration) -> io::Result<Exchange> {
        let mut command = Command::new(argv[0]);
        command.args(&argv[1..]).env("LC_ALL", "C");
        process::run(command, argv.iter().map(|arg| (*arg).into()).collect(), input, timeout)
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
    checked_output(commands.run(argv)?, argv)
}

fn checked_output(result: Exchange, argv: &[&str]) -> io::Result<String> {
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
    let pending_xml: Vec<_> = state
        .iter()
        .filter_map(|(id, event)| define::pending_xml(root, id, event))
        .collect();
    let owned = state
        .iter()
        .filter(|(id, v)| {
            (live(v) && v["external"] != true)
                || pending_build(v)
                || (v["op"] == "failed" && v["keep"] == true)
                || define::pending_xml(root, id, v).is_some()
        })
        .flat_map(|(_, v)| paths(v))
        .chain(pending_xml.iter().map(PathBuf::as_path))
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

/// Read the host fields attached to a leased child's binding.
pub fn binding_host(commands: &mut impl Commands, root: &Path, slot: &str) -> io::Result<crate::result::BoundHost> {
    let config: Value = serde_json::from_slice(&fs::read(root.join("config.json"))?)?;
    let uuid = config["slots"][slot]["mdev"]
        .as_str()
        .ok_or_else(|| io::Error::other("missing slot mdev"))?;
    let argv = ["mdevctl", "list", "-d"];
    let devices = checked_output(commands.run_with_timeout(&argv, Duration::from_secs(10))?, &argv)?;
    let mdev_type = devices
        .lines()
        .find_map(|line| {
            let mut fields = line.split_whitespace();
            if fields.next()? != uuid {
                return None;
            }
            fields.nth(1).filter(|kind| kind.starts_with("nvidia-"))
        })
        .ok_or_else(|| io::Error::other("missing NVIDIA mdev type"))?;
    let argv = [
        "nvidia-smi",
        "--query-gpu=driver_version",
        "--format=csv,noheader,nounits",
    ];
    let versions = checked_output(commands.run_with_timeout(&argv, Duration::from_secs(10))?, &argv)?;
    let mut lines = versions.lines().map(str::trim);
    let version = lines
        .next()
        .filter(|version| !version.is_empty())
        .ok_or_else(|| io::Error::other("missing NVIDIA driver version"))?;
    if lines.any(|line| line != version) {
        return Err(io::Error::other("NVIDIA driver versions differ"));
    }
    // The vGPU Manager release for the Linux host is identified by its NVIDIA driver version.
    Ok(crate::result::BoundHost {
        nvidia_driver_version: version.into(),
        vgpu_manager_version: version.into(),
        mdev_type: mdev_type.into(),
    })
}

/// Sample while the caller holds the host slot lock. Missing disks are part
/// of the identity too, including on a slot that has never been reset.
pub fn child_fingerprint(
    root: &Path,
    commands: &mut impl Commands,
    slot: &str,
    ledger: &Ledger,
) -> io::Result<(String, bool)> {
    let dir = lifecycle::slot_dir(root, slot)?;
    let child = ledger.get(&format!("child/rounds/{slot}"));
    let seq = child
        .map(|event| {
            event["seq"]
                .as_u64()
                .ok_or_else(|| io::Error::other("child ledger sequence missing"))
        })
        .transpose()?;
    let domain = format!("vgpu-round-{slot}");
    let xml = output(commands, &["virsh", "dumpxml", "--inactive", &domain])?;
    if xml.trim().is_empty() {
        return Err(io::Error::other("missing inactive domain XML"));
    }
    let base = child
        .and_then(|event| event["base"].as_str())
        .filter(|id| {
            ledger
                .get(*id)
                .is_some_and(|event| event["op"] == "published" && event["kind"] == "base")
        })
        .map(|id| lifecycle::base_dir(root, id))
        .transpose()?;
    let mut disks = Vec::new();
    let mut valid_backing = true;
    for name in ["disk.qcow2", "work.qcow2"] {
        let path = dir.join(name);
        let identity = match fs::symlink_metadata(&path) {
            Ok(meta) if meta.is_file() => {
                let parent = backing(commands, &path)?;
                let expected = base.as_ref().map(|base| base.join(name));
                valid_backing &= parent.is_some() && parent == expected;
                json!({"inode":meta.ino(), "backing":parent})
            }
            Ok(_) => return Err(io::Error::other(format!("unexpected child disk type: {name}"))),
            Err(error) if error.kind() == io::ErrorKind::NotFound => Value::Null,
            Err(error) => return Err(error),
        };
        disks.push(json!({"path":path, "identity":identity}));
    }
    let fingerprint = serde_json::to_string(&json!({
        "child_seq": seq, "inactive_xml_sha256": crate::sha256(xml.as_bytes())?, "disks": disks
    }))?;
    Ok((fingerprint, valid_backing))
}

const RUNNER_CHANNEL: &str = concat!(
    "    <channel type='unix'>\n",
    "      <target type='virtio' name='org.osvgpu.runner.0'/>\n",
    "      <address type='virtio-serial' controller='0' bus='0' port='2'/>\n",
    "    </channel>\n",
);

/// Extend the inactive PT-18 definition without rewriting UUID or device addresses.
pub fn runner_domain_xml(xml: &str) -> io::Result<String> {
    const AGENT: &str = concat!(
        "      <target type='virtio' name='org.qemu.guest_agent.0'/>\n",
        "      <address type='virtio-serial' controller='0' bus='0' port='1'/>\n",
        "    </channel>\n",
    );
    let (before, after) = xml
        .split_once(AGENT)
        .ok_or_else(|| io::Error::other("inactive domain XML lacks the PT-18 guest agent channel"))?;
    if xml.contains(RUNNER_CHANNEL) && xml.matches("<channel ").count() == 2 {
        return Ok(xml.to_owned());
    }
    if xml.matches("<channel ").count() != 1 || xml.contains("org.osvgpu.runner.0") || after.contains(AGENT) {
        return Err(io::Error::other("unexpected channel in inactive domain XML"));
    }
    Ok(format!("{before}{AGENT}{RUNNER_CHANNEL}{after}"))
}

pub fn inactive_runner_domain(commands: &mut impl Commands, slot: &str) -> io::Result<String> {
    if !SLOTS.contains(&slot) {
        return Err(io::Error::other("unknown slot"));
    }
    runner_domain_xml(&output(
        commands,
        &["virsh", "dumpxml", "--inactive", &format!("vgpu-round-{slot}")],
    )?)
}

/// Prepare domain XML after the scheduler has checked (and reserved) the slot.
pub fn prepare_runner_domain(
    commands: &mut impl Commands,
    state: &Ledger,
    slot: &str,
    leased: bool,
) -> io::Result<Result<String, &'static str>> {
    if !custody_taken(state) {
        return Ok(Err("custody not taken (10.2)"));
    }
    let builder = slot == "c00";
    if leased {
        return Ok(Err(if builder { "c01 is leased" } else { "slot is leased" }));
    }
    let checked = status(commands, state, if builder { "c01" } else { slot })?;
    if checked.domain_state != "shut off" {
        return Ok(Err(if builder {
            "c01 is not shut off"
        } else {
            "slot is not shut off"
        }));
    }
    if !builder && checked.child.is_some() {
        return Ok(Err("slot has a child"));
    }
    inactive_runner_domain(commands, slot).map(Ok)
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

/// Take exclusive host custody after checking the old route under the slot and ledger locks.
pub fn custody_take(
    root: &Path,
    commands: &mut impl Commands,
    reason: &str,
    agent: &str,
    cancelled: &impl Fn() -> bool,
) -> io::Result<Value> {
    custody_take_with(
        root,
        commands,
        reason,
        agent,
        cancelled,
        |commands, state| match state {
            Some(state) => custody_findings(
                root,
                state,
                Path::new("/proc"),
                Path::new("/root/.ssh/authorized_keys"),
                Path::new("/etc"),
                commands,
                |path| fs::read(path),
            ),
            None => custody_check(root, commands),
        },
    )
}

fn custody_take_with<C: Commands>(
    root: &Path,
    commands: &mut C,
    reason: &str,
    agent: &str,
    cancelled: &impl Fn() -> bool,
    check: impl Fn(&mut C, Option<&Ledger>) -> io::Result<BTreeSet<String>>,
) -> io::Result<Value> {
    let deadline = std::time::Instant::now() + Duration::from_secs(120);
    let remaining = || deadline.saturating_duration_since(std::time::Instant::now());
    let busy = |commands: &mut _| {
        let mut findings = check(commands, None)?;
        findings.insert("ledger.lock is held".into());
        Ok(json!({"findings": findings}))
    };
    let path = root.join("ledger.lock");
    let ledger_lock = File::open(path)?;
    match ledger_lock.try_lock() {
        Ok(()) => ledger_lock.unlock()?,
        Err(TryLockError::WouldBlock) => return busy(commands),
        Err(TryLockError::Error(err)) => return Err(err),
    }
    // Other host mutations acquire slot locks before ledger.lock.
    let mut slot_locks = Vec::new();
    for slot in &SLOTS[1..] {
        let path = lifecycle::slot_dir(root, slot)?.join("slot.json");
        slot_locks.push(lifecycle::lock(&path, remaining(), cancelled)?);
    }
    match ledger_lock.try_lock() {
        Ok(()) => (),
        Err(TryLockError::WouldBlock) => return busy(commands),
        Err(TryLockError::Error(err)) => return Err(err),
    }
    lifecycle::check_cancel(cancelled)?;
    let mut journal = lifecycle::Journal::open(root)?;
    let id = "custody/rounds";
    if let Some(event) = journal.state.get(id).filter(|event| live(event)) {
        if event["agent"] != agent {
            return Ok(json!({"findings": ["custody already held by another agent"]}));
        }
        let seq = event["seq"]
            .as_u64()
            .ok_or_else(|| io::Error::other("custody event lacks seq"))?;
        return Ok(json!({"seq": seq, "already": true}));
    }
    let findings = check(commands, Some(&journal.state))?;
    if !findings.is_empty() {
        return Ok(json!({"findings": findings}));
    }
    lifecycle::check_cancel(cancelled)?;
    if remaining().is_zero() {
        return Err(io::Error::new(io::ErrorKind::TimedOut, "custody take timed out"));
    }
    journal.append(
        "custody",
        id,
        "created",
        json!({"agent": agent, "reason": reason, "slots": &SLOTS[1..], "builder": SLOTS[0]}),
    )?;
    Ok(json!({"seq": journal.state[id]["seq"], "already": false}))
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
    let mut findings = custody_findings(root, &state, proc_root, keys_path, etc, commands, read_cmdline)?;
    if held {
        findings.insert("ledger.lock is held".into());
    }
    Ok(findings)
}

fn custody_findings(
    root: &Path,
    state: &Ledger,
    proc_root: &Path,
    keys_path: &Path,
    etc: &Path,
    commands: &mut impl Commands,
    read_cmdline: impl Fn(&Path) -> io::Result<Vec<u8>>,
) -> io::Result<BTreeSet<String>> {
    let mut findings = ledger_findings(state);
    for slot in SLOTS {
        for path in optional_entries(&root.join("slots").join(slot))? {
            let name = path.file_name().and_then(|name| name.to_str()).unwrap_or_default();
            if LEFTOVERS.contains(&name) || (slot == "c00" && name == "domain.xml.tmp") {
                findings.insert(format!("leftover: {}", path.display()));
            }
        }
        match status(commands, state, slot) {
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
    let config = audit(root, state, commands, &mut findings)?;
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
    fn runner_extension_preserves_recorded_pci_balloon_and_uuid() {
        let header = INVENTORY.lines().next().unwrap();
        for slot in SLOTS {
            let capture = INVENTORY
                .lines()
                .find(|line| {
                    serde_json::from_str::<Value>(line).unwrap()["argv"]
                        == json!(["virsh", "dumpxml", "--inactive", format!("vgpu-round-{slot}")])
                })
                .unwrap();
            let baseline = serde_json::from_str::<Exchange>(capture).unwrap().stdout.unwrap();
            let mut replay = Replay::read(Cursor::new(format!("{header}\n{capture}\n"))).unwrap();
            let xml = inactive_runner_domain(&mut replay, slot).unwrap();
            replay.finish().unwrap();
            let channel = concat!(
                "    <channel type='unix'>\n",
                "      <target type='virtio' name='org.osvgpu.runner.0'/>\n",
                "      <address type='virtio-serial' controller='0' bus='0' port='2'/>\n",
                "    </channel>\n",
            );
            assert_eq!(xml.matches("<channel ").count(), 2);
            assert_eq!(xml.matches(channel).count(), 1);
            assert_eq!(xml.replacen(channel, "", 1), baseline);
            let balloon = xml
                .split_once("<memballoon model='virtio'>")
                .unwrap()
                .1
                .split_once("</memballoon>")
                .unwrap()
                .0;
            assert!(balloon.contains("<stats period='5'/>"));
            assert!(balloon.contains("bus='0x05'"));
            assert!(xml.contains("<memory unit='KiB'>8388608</memory>"));
            assert!(xml.contains("<currentMemory unit='KiB'>8388608</currentMemory>"));
            assert_eq!(runner_domain_xml(&xml).unwrap(), xml);
        }
    }

    #[test]
    fn old_source_domains_only_gain_the_runner_channel() {
        for baseline in [
            include_str!("../../../tests/fixtures/base/old-builder.xml"),
            include_str!("../../../tests/fixtures/base/old-slot.xml"),
        ] {
            let extended = runner_domain_xml(baseline).unwrap();
            assert_eq!(extended.replacen(RUNNER_CHANNEL, "", 1), baseline);
            assert_eq!(extended.matches("org.osvgpu.runner.0").count(), 1);
            assert_eq!(
                extended.matches("<address type='pci'").count(),
                baseline.matches("<address type='pci'").count()
            );
            assert!(extended.contains("<stats period='5'/>"));
        }
    }

    #[test]
    fn runner_domain_preflight_refuses_before_reading_xml() {
        let header = INVENTORY.lines().next().unwrap();
        let reply = |stdout: &str| {
            json!({
                "argv":["virsh", "domstate", "vgpu-round-c01"],
                "call":"1234567890abcdef",
                "stdin_sha256":null,
                "exit":0,
                "signal":null,
                "cancelled":null,
                "stdout":stdout,
                "stderr":"",
                "duration_ms":0,
                "depth":0
            })
        };
        let mut no_commands = Replay::read(Cursor::new(format!("{header}\n"))).unwrap();
        let mut state = Ledger::new();
        assert_eq!(
            prepare_runner_domain(&mut no_commands, &state, "c00", false).unwrap(),
            Err("custody not taken (10.2)")
        );
        state = ledger(r#"{"kind":"custody","id":"custody/rounds","op":"created"}"#).unwrap();
        assert_eq!(
            prepare_runner_domain(&mut no_commands, &state, "c00", true).unwrap(),
            Err("c01 is leased")
        );
        no_commands.finish().unwrap();
        let mut busy = Replay::read(Cursor::new(format!("{header}\n{}\n", reply("running\n")))).unwrap();
        assert_eq!(
            prepare_runner_domain(&mut busy, &state, "c00", false).unwrap(),
            Err("c01 is not shut off")
        );
        busy.finish().unwrap();
    }

    #[test]
    fn offline_domain_and_base_record_are_byte_identical_across_directories() {
        use crate::base::{Record, fixture_components, recipe::Recipe};
        use crate::state::State;

        let (sandbox, _) = clean_custody_sandbox();
        let generate = |name| {
            let workspace = sandbox.0.join(name);
            fs::create_dir_all(workspace.join("src/.git")).unwrap();
            fs::create_dir(workspace.join("tmp")).unwrap();
            let state = State::open(&workspace).unwrap();
            let recipe = Recipe::parse("fake", include_str!("../../../tests/fixtures/base/fake-recipe.toml")).unwrap();
            let record = Record::new(
                "b0004".into(),
                "fake".into(),
                &recipe,
                fixture_components(),
                json!({"result":"pass"}),
            )
            .unwrap();
            record.write(&state, Path::new("base.json")).unwrap();
            let baseline = include_str!("../../../tests/fixtures/base/old-builder.xml");
            state
                .write("domain.xml", runner_domain_xml(baseline).unwrap().as_bytes())
                .unwrap();
            (
                fs::read(state.tmp().join("domain.xml")).unwrap(),
                fs::read(state.tmp().join("base.json")).unwrap(),
            )
        };
        assert_eq!(generate("a"), generate("b"));
    }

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
    fn custody_take_checks_exclusivity_and_keeps_the_first_holder() {
        const ISOLATED: &str = "ROUNDS_TEST_CUSTODY_TAKE_ISOLATED";
        if std::env::var_os(ISOLATED).is_none() {
            // A concurrent fork can inherit a locked file description before exec
            // and keep the lock alive after custody_take_with drops its File.
            let output = Command::new(std::env::current_exe().unwrap())
                .args([
                    "--exact",
                    "host::tests::custody_take_checks_exclusivity_and_keeps_the_first_holder",
                ])
                .env(ISOLATED, "1")
                .output()
                .unwrap();
            assert!(
                output.status.success(),
                "isolated custody test exited {}:\n{}{}",
                output.status,
                String::from_utf8_lossy(&output.stdout),
                String::from_utf8_lossy(&output.stderr)
            );
            return;
        }

        let (sandbox, _) = clean_custody_sandbox();
        let root = sandbox.0.join("vgpu");
        let ledger_path = root.join("ledger.jsonl");
        let initial = SLOTS[1..].iter().enumerate().fold(
            fs::read_to_string(&ledger_path).unwrap() + "\n",
            |mut text, (index, slot)| {
                let dir = root.join("slots").join(slot);
                fs::create_dir(&dir).unwrap();
                let path = dir.join("slot.json");
                fs::write(&path, "{}").unwrap();
                text.push_str(&format!(
                    "{}\n",
                    json!({"id":format!("slot/{slot}"),"kind":"slot","op":"created","path":path,"seq":index+1})
                ));
                text
            },
        );
        fs::write(&ledger_path, &initial).unwrap();
        let take = |fake: &mut Fake, reason, agent| {
            custody_take_with(&root, fake, reason, agent, &|| false, |commands, state| {
                let state = state.expect("take must hold ledger.lock while checking");
                for path in std::iter::once(root.join("ledger.lock")).chain(
                    SLOTS[1..]
                        .iter()
                        .map(|slot| root.join("slots").join(slot).join("slot.json")),
                ) {
                    assert!(matches!(File::open(path)?.try_lock(), Err(TryLockError::WouldBlock)));
                }
                custody_findings(
                    &root,
                    state,
                    &sandbox.0.join("proc"),
                    &sandbox.0.join("authorized_keys"),
                    &sandbox.0.join("etc"),
                    commands,
                    |path| fs::read(path),
                )
            })
            .unwrap()
        };
        let mut fake = Fake {
            busy: true,
            ..Fake::default()
        };
        let refused = take(&mut fake, "cutover", "first");
        assert!(
            refused["findings"]
                .as_array()
                .unwrap()
                .iter()
                .any(|finding| finding.as_str().unwrap().starts_with("enabled old-route trigger:"))
        );
        assert_eq!(fs::read_to_string(&ledger_path).unwrap(), initial);
        fake.busy = false;
        assert_eq!(take(&mut fake, "cutover", "first"), json!({"seq":5,"already":false}));
        let taken = fs::read_to_string(&ledger_path).unwrap();
        let event = ledger(&taken).unwrap().remove("custody/rounds").unwrap();
        assert_eq!(event["agent"], "first");
        assert_eq!(event["reason"], "cutover");
        assert_eq!(event["slots"], json!(&SLOTS[1..]));
        assert_eq!(event["builder"], "c00");
        assert_eq!(event["tool"], "rounds");
        fake.busy = true;
        assert_eq!(take(&mut fake, "repeat", "first"), json!({"seq":5,"already":true}));
        assert_eq!(
            take(&mut fake, "second take", "second")["findings"],
            json!(["custody already held by another agent"])
        );
        assert_eq!(fs::read_to_string(&ledger_path).unwrap(), taken);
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

fn observe_base_created(created: &mut BTreeMap<String, Value>, event: &Value) {
    if event["op"] == "snapshot" {
        created.clear();
        if let Some(timestamps) = event["base_created_utc"].as_object() {
            created.extend(timestamps.iter().map(|(id, ts)| (id.clone(), ts.clone())));
        }
    } else if event["kind"] == "base"
        && event["op"] == "created"
        && let Some(id) = event["id"].as_str().filter(|id| id.starts_with("base/"))
    {
        created.insert(id.to_owned(), event["ts"].as_str().map_or(Value::Null, |ts| json!(ts)));
    }
}

/// Format the read-only base inventory in ledger ID order.
pub fn base_list(root: &Path, input: &str) -> io::Result<Value> {
    let mut created = BTreeMap::new();
    let state = parse_ledger(input, |event| observe_base_created(&mut created, event))?;
    let bases: Vec<_> = state
        .iter()
        .filter_map(|(key, event)| {
            let id = key.strip_prefix("base/")?;
            (event["kind"] == "base" && live(event) && crate::base::base_id(id)).then_some((id, event))
        })
        .collect();
    let current = bases
        .iter()
        .filter(|(_, event)| event["op"] == "published")
        .max_by_key(|(_, event)| event["seq"].as_u64())
        .map(|(id, _)| *id);
    let bases = bases
        .into_iter()
        .map(|(id, event)| {
            let record = crate::base::read_record(root, id)?.unwrap_or(Value::Null);
            let recipe = &record["recipe"];
            Ok(serde_json::json!({
                "base_id": id,
                "parent": record["parent"].as_str().or_else(|| event["parent"].as_str()),
                "published": event["op"] == "published",
                "current": current == Some(id),
                "recorded": !record.is_null(),
                "recipe": recipe,
                "recipe_sha256": record["recipe_sha256"],
                "components": if recipe.is_null() { &Value::Null } else { &record["components"] },
                "created_utc": created.get(&format!("base/{id}")).and_then(Value::as_str),
            }))
        })
        .collect::<io::Result<Vec<_>>>()?;
    Ok(serde_json::json!({"schema": "rounds.base-list/1", "bases": bases, "exit_code": 0}))
}

pub trait BalloonProbe {
    fn open(&mut self, path: &str) -> io::Result<Option<u64>>;
    fn ping(&mut self) -> io::Result<()>;
    fn close(&mut self, handle: u64) -> io::Result<()>;
}

pub struct BuilderBalloonProbe<'a, C>(pub &'a mut C);

fn builder_qga_call(commands: &mut impl Commands, timeout: u64, request: Value) -> io::Result<Option<Value>> {
    builder_qga_call_bounded(commands, timeout, Duration::from_secs(timeout + 30), request)
}

fn builder_qga_call_bounded(
    commands: &mut impl Commands,
    timeout: u64,
    process_limit: Duration,
    request: Value,
) -> io::Result<Option<Value>> {
    let budget = timeout.to_string();
    let body = request.to_string();
    let argv = [
        "virsh",
        "qemu-agent-command",
        "vgpu-round-c00",
        "--timeout",
        &budget,
        &body,
    ];
    let result = commands.run_with_timeout(&argv, process_limit)?;
    if command_exit(&result, &argv)? != 0 {
        return Ok(None);
    }
    let reply: Value = serde_json::from_str(result.stdout.as_deref().unwrap_or_default())?;
    reply
        .get("return")
        .cloned()
        .map(Some)
        .ok_or_else(|| io::Error::other("QGA reply lacks return"))
}

impl<C: Commands> BalloonProbe for BuilderBalloonProbe<'_, C> {
    fn open(&mut self, path: &str) -> io::Result<Option<u64>> {
        builder_qga_call(
            self.0,
            30,
            serde_json::json!({"execute":"guest-file-open","arguments":{"path":path,"mode":"rb"}}),
        )?
        .map(|handle| {
            handle
                .as_u64()
                .ok_or_else(|| io::Error::other("QGA returned invalid file handle"))
        })
        .transpose()
    }

    fn ping(&mut self) -> io::Result<()> {
        builder_qga_call(self.0, 5, serde_json::json!({"execute":"guest-ping"}))?
            .ok_or_else(|| io::Error::other("guest-ping failed"))?;
        Ok(())
    }

    fn close(&mut self, handle: u64) -> io::Result<()> {
        builder_qga_call(
            self.0,
            30,
            serde_json::json!({"execute":"guest-file-close","arguments":{"handle":handle}}),
        )?
        .ok_or_else(|| io::Error::other("guest-file-close failed"))?;
        Ok(())
    }
}

pub fn balloon_locate(probe: &mut impl BalloonProbe) -> io::Result<String> {
    let mut hits = Vec::new();
    for letter in 'D'..='Z' {
        for suffix in [r"Balloon\w11\amd64", r"Balloon\w10\amd64", ""] {
            let directory = format!(r"{letter}:\{suffix}");
            let path = format!(r"{}\balloon.inf", directory.trim_end_matches('\\'));
            if let Some(handle) = probe.open(&path)? {
                probe.close(handle)?;
                hits.push(directory);
                break;
            }
            probe.ping()?;
        }
    }

    if hits.len() != 1 {
        return Err(io::Error::other(format!("balloon media not found ({})", hits.len())));
    }
    Ok(hits.pop().expect("exactly one balloon disk"))
}

fn builder_exec(
    commands: &mut impl Commands,
    program: &str,
    args: &[&str],
    timeout: Duration,
) -> io::Result<(i64, Value)> {
    let path = if program.contains('\\') {
        program.into()
    } else {
        format!(r"C:\Windows\System32\{program}")
    };
    let exec = builder_qga_call(
        commands,
        30,
        serde_json::json!({
            "execute": "guest-exec",
            "arguments": {
                "path": path, "arg": args, "capture-output": true
            }
        }),
    )?;
    let pid = exec
        .and_then(|reply| reply["pid"].as_u64())
        .ok_or_else(|| io::Error::other(format!("QGA {program} launch failed or returned no PID")))?;
    let deadline = std::time::Instant::now() + timeout;
    loop {
        let remaining = deadline.saturating_duration_since(std::time::Instant::now());
        if remaining.is_zero() {
            return Err(io::Error::new(io::ErrorKind::TimedOut, "QGA guest-exec timed out"));
        }
        let reply = builder_qga_call_bounded(
            commands,
            remaining.as_secs().clamp(1, 30),
            remaining.min(Duration::from_secs(60)),
            serde_json::json!({
                "execute": "guest-exec-status", "arguments": {"pid": pid}
            }),
        )?
        .ok_or_else(|| io::Error::other(format!("QGA {program} status failed")))?;
        match reply["exited"].as_bool() {
            Some(true) => {
                let exit = reply["exitcode"]
                    .as_i64()
                    .ok_or_else(|| io::Error::other(format!("QGA {program} terminated without an exit code")))?;
                return Ok((exit, reply));
            }
            Some(false) if std::time::Instant::now() < deadline => {
                std::thread::sleep(
                    deadline
                        .saturating_duration_since(std::time::Instant::now())
                        .min(Duration::from_secs(1)),
                );
            }
            Some(false) => {
                return Err(io::Error::new(
                    io::ErrorKind::TimedOut,
                    format!("QGA {program} timed out"),
                ));
            }
            None => return Err(io::Error::other("QGA guest-exec status lacks exited")),
        }
    }
}

fn builder_reg(commands: &mut impl Commands, args: &[&str]) -> io::Result<(i64, Value)> {
    builder_exec(commands, r"C:\Windows\System32\reg.exe", args, Duration::from_secs(60))
}

/// Apply the mandatory base policy, run the builder's cold restart, then verify the policy.
/// A flow without a restart can supply a no-op callback.
pub fn builder_disable_windows_update<C: Commands>(
    commands: &mut C,
    restart: impl FnOnce(&mut C) -> io::Result<()>,
) -> io::Result<()> {
    write_update_registry(commands)?;
    restart(commands)?;
    verify_update_registry(commands)
}

fn write_update_registry(commands: &mut impl Commands) -> io::Result<()> {
    for (key, name, value) in WINDOWS_UPDATE_VALUES {
        // reg add creates the key if it doesn't exist.
        let (exit, _) = builder_reg(
            commands,
            &[
                "add",
                key,
                "/v",
                name,
                "/t",
                "REG_DWORD",
                "/d",
                &value.to_string(),
                "/f",
            ],
        )?;
        if exit != 0 {
            return Err(io::Error::other(format!("reg add {key} {name} exited {exit}")));
        }
    }
    Ok(())
}

fn verify_update_registry(commands: &mut impl Commands) -> io::Result<()> {
    for (key, name, value) in WINDOWS_UPDATE_VALUES {
        let (exit, reply) = builder_reg(commands, &["query", key, "/v", name])?;
        let actual = if exit == 0 && reply["out-truncated"] != true {
            let encoded = reply["out-data"].as_str().unwrap_or_default();
            let bytes = crate::exchange::decode_qga_output(encoded)?;
            let output = String::from_utf8_lossy(&bytes);
            output.lines().find_map(|line| {
                let mut fields = line.split_whitespace();
                let (Some(observed_name), Some(kind), Some(data), None) =
                    (fields.next(), fields.next(), fields.next(), fields.next())
                else {
                    return None;
                };
                if !observed_name.eq_ignore_ascii_case(name) || kind != "REG_DWORD" {
                    return None;
                }
                u32::from_str_radix(data.strip_prefix("0x")?, 16).ok()
            })
        } else {
            None
        };
        if actual != Some(value) {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                format!("{key} {name}: expected REG_DWORD {value}, read back {actual:?} (reg query exit {exit})"),
            ));
        }
    }
    Ok(())
}

pub fn slot_define_argv<'a>(slot: &'a str, job: &'a str) -> io::Result<[&'a str; 6]> {
    if !SLOTS[1..].contains(&slot) || crate::result::job_id_kind(job) != Some("child") {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            "expected slot and child job ID",
        ));
    }
    Ok(["slot", "define", "--slot", slot, "--job", job])
}

#[cfg(test)]
mod base_tests {
    use super::*;

    #[derive(Default)]
    struct Probe {
        opens: Vec<String>,
        pings: usize,
        closes: Vec<u64>,
        second_hit: bool,
        dead: bool,
    }

    impl BalloonProbe for Probe {
        fn open(&mut self, path: &str) -> io::Result<Option<u64>> {
            self.opens.push(path.into());
            Ok(
                (path == r"E:\Balloon\w11\amd64\balloon.inf" || (self.second_hit && path == r"Z:\balloon.inf"))
                    .then_some(17),
            )
        }

        fn ping(&mut self) -> io::Result<()> {
            self.pings += 1;
            if self.dead {
                return Err(io::Error::other("QGA stopped responding"));
            }
            Ok(())
        }

        fn close(&mut self, handle: u64) -> io::Result<()> {
            self.closes.push(handle);
            Ok(())
        }
    }

    #[derive(Default)]
    struct FakeQga {
        opens: usize,
        pings: usize,
        closes: usize,
        registry: BTreeMap<String, BTreeMap<String, u32>>,
        pending_reg: Option<Value>,
        reg_failure: Option<&'static str>,
    }

    impl FakeQga {
        fn reg(&mut self, arguments: &Value) -> Value {
            assert_eq!(arguments["path"], r"C:\Windows\System32\reg.exe");
            assert_eq!(arguments["capture-output"], true);
            let args: Vec<&str> = arguments["arg"]
                .as_array()
                .unwrap()
                .iter()
                .map(|arg| arg.as_str().unwrap())
                .collect();
            match args.as_slice() {
                ["add", key, "/v", name, "/t", "REG_DWORD", "/d", data, "/f"] => {
                    if self.reg_failure == Some("add") {
                        return serde_json::json!({"exited":true,"exitcode":5});
                    }
                    self.registry
                        .entry((*key).into())
                        .or_default()
                        .insert((*name).into(), data.parse().unwrap());
                    serde_json::json!({"exited":true,"exitcode":0})
                }
                ["query", key, "/v", name] => {
                    if let Some(data) = self.registry.get(*key).and_then(|values| values.get(*name)) {
                        let kind = if self.reg_failure == Some("type") {
                            "REG_SZ"
                        } else {
                            "REG_DWORD"
                        };
                        let output = format!("\r\n{key}\r\n    {name}    {kind}    {data:#x}\r\n");
                        serde_json::json!({"exited":true,"exitcode":0,
                            "out-data":crate::exchange::encode_qga_output(output.as_bytes()),
                            "out-truncated":self.reg_failure == Some("truncated")})
                    } else {
                        serde_json::json!({"exited":true,"exitcode":1})
                    }
                }
                _ => panic!("unexpected reg.exe argv {args:?}"),
            }
        }
    }

    impl Commands for FakeQga {
        fn run(&mut self, _: &[&str]) -> io::Result<Exchange> {
            panic!("builder requests must set explicit process limits");
        }

        fn run_with_timeout(&mut self, argv: &[&str], timeout: Duration) -> io::Result<Exchange> {
            assert_eq!(
                argv[..4],
                ["virsh", "qemu-agent-command", "vgpu-round-c00", "--timeout"]
            );
            let request: Value = serde_json::from_str(argv[5]).unwrap();
            let arguments = &request["arguments"];
            let (limit, reply) = match request["execute"].as_str().unwrap() {
                "guest-file-open" => {
                    self.opens += 1;
                    assert_eq!(arguments["mode"], "rb");
                    let hit = arguments["path"] == r"E:\Balloon\w11\amd64\balloon.inf";
                    (30, hit.then_some(serde_json::json!({"return":17})))
                }
                "guest-ping" => {
                    self.pings += 1;
                    (5, Some(serde_json::json!({"return":{}})))
                }
                "guest-file-close" => {
                    self.closes += 1;
                    assert_eq!(arguments["handle"], 17);
                    (30, Some(serde_json::json!({"return":{}})))
                }
                "guest-exec" => {
                    assert!(self.pending_reg.is_none());
                    self.pending_reg = Some(self.reg(arguments));
                    (30, Some(serde_json::json!({"return":{"pid":41}})))
                }
                "guest-exec-status" => {
                    if self.reg_failure == Some("timeout") {
                        return Err(io::Error::new(io::ErrorKind::TimedOut, "fake QGA timeout"));
                    }
                    assert_eq!(arguments["pid"], 41);
                    (30, Some(serde_json::json!({"return":self.pending_reg.take().unwrap()})))
                }
                other => panic!("unexpected QGA operation {other}"),
            };
            assert_eq!(argv[4], limit.to_string());
            if request["execute"] == "guest-exec-status" {
                assert!(!timeout.is_zero() && timeout <= Duration::from_secs(limit + 30));
            } else {
                assert_eq!(timeout, Duration::from_secs(limit + 30));
            }
            Ok(Exchange {
                exit: Some(i32::from(reply.is_none())),
                stdout: reply.map(|value| value.to_string()),
                ..Exchange::default()
            })
        }
    }

    #[test]
    fn windows_update_sets_all_values_before_restart() {
        let mut qga = FakeQga::default();
        builder_disable_windows_update(&mut qga, |qga| {
            assert_eq!(
                qga.registry,
                BTreeMap::from([
                    (
                        r"HKLM\SOFTWARE\Policies\Microsoft\Windows\WindowsUpdate\AU".into(),
                        BTreeMap::from([("NoAutoUpdate".into(), 1), ("AUOptions".into(), 1)])
                    ),
                    (
                        r"HKLM\SOFTWARE\Policies\Microsoft\Windows\WindowsUpdate".into(),
                        BTreeMap::from([
                            ("DisableWindowsUpdateAccess".into(), 1),
                            ("SetDisableUXWUAccess".into(), 1)
                        ])
                    ),
                    (
                        r"HKLM\SYSTEM\CurrentControlSet\Services\wuauserv".into(),
                        BTreeMap::from([("Start".into(), 4)])
                    ),
                    (
                        r"HKLM\SYSTEM\CurrentControlSet\Services\UsoSvc".into(),
                        BTreeMap::from([("Start".into(), 4)])
                    ),
                    (
                        r"HKLM\SYSTEM\CurrentControlSet\Services\WaaSMedicSvc".into(),
                        BTreeMap::from([("Start".into(), 4)])
                    ),
                ])
            );
            Ok(())
        })
        .unwrap();
    }

    #[test]
    fn windows_update_fails_if_readback_differs_after_restart() {
        let mut qga = FakeQga::default();
        let error = builder_disable_windows_update(&mut qga, |qga| {
            qga.registry
                .entry(r"HKLM\SYSTEM\CurrentControlSet\Services\UsoSvc".into())
                .or_default()
                .insert("Start".into(), 3);
            Ok(())
        })
        .unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::InvalidData);
        assert!(
            error
                .to_string()
                .contains(r"Services\UsoSvc Start: expected REG_DWORD 4, read back Some(3)")
        );
    }

    #[test]
    fn windows_update_fails_closed_on_qga_errors() {
        for failure in ["add", "type", "truncated", "timeout"] {
            let mut qga = FakeQga {
                reg_failure: Some(failure),
                ..FakeQga::default()
            };
            let mut restarted = false;
            let error = builder_disable_windows_update(&mut qga, |_| {
                restarted = true;
                Ok(())
            })
            .unwrap_err();
            assert_eq!(restarted, matches!(failure, "type" | "truncated"), "{failure}");
            if failure == "timeout" {
                assert_eq!(error.kind(), io::ErrorKind::TimedOut);
            }
        }
    }

    #[test]
    fn windows_update_creates_a_missing_policy_key_without_restart() {
        let key = r"HKLM\SOFTWARE\Policies\Microsoft\Windows\WindowsUpdate\AU";
        let mut qga = FakeQga::default();
        assert!(!qga.registry.contains_key(key));
        builder_disable_windows_update(&mut qga, |_| Ok(())).unwrap();
        assert_eq!(
            qga.registry.get(key).and_then(|values| values.get("NoAutoUpdate")),
            Some(&1)
        );
    }

    #[test]
    fn balloon_qga_passes_exact_timeouts_and_open_mode() {
        let mut qga = FakeQga::default();
        assert_eq!(
            balloon_locate(&mut BuilderBalloonProbe(&mut qga)).unwrap(),
            r"E:\Balloon\w11\amd64"
        );
        assert_eq!((qga.opens, qga.pings, qga.closes), (67, 66, 1));
    }

    #[test]
    fn balloon_probes_every_letter_and_stops_at_first_hit_per_letter() {
        let mut probe = Probe::default();
        assert_eq!(balloon_locate(&mut probe).unwrap(), r"E:\Balloon\w11\amd64");
        assert_eq!(probe.opens.len(), 67);
        assert_eq!(probe.pings, 66);
        assert_eq!(probe.closes, [17]);
        assert_eq!(probe.opens.last().unwrap(), r"Z:\balloon.inf");
    }

    #[test]
    fn balloon_probe_distinguishes_agent_failure_from_a_miss() {
        let mut probe = Probe {
            dead: true,
            ..Probe::default()
        };
        assert_eq!(
            balloon_locate(&mut probe).unwrap_err().to_string(),
            "QGA stopped responding"
        );
        assert_eq!(probe.opens.len(), 1);
    }

    #[test]
    fn balloon_refuses_more_than_one_matching_letter() {
        let mut probe = Probe {
            second_hit: true,
            ..Probe::default()
        };
        assert_eq!(
            balloon_locate(&mut probe).unwrap_err().to_string(),
            "balloon media not found (2)"
        );
    }

    #[test]
    fn base_list_keeps_order_creation_time_and_legacy_records() {
        let root = std::env::temp_dir().join(format!("pt29-base-list-{}", std::process::id()));
        fs::create_dir_all(root.join("bases/b0003")).unwrap();
        fs::write(root.join("bases/b0003/base.json"), r#"{"id":"b0003","parent":"b0002"}"#).unwrap();
        let input = concat!(
            r#"{"id":"base/b0003","kind":"base","op":"created","seq":1,"ts":"created"}"#,
            "\n",
            r#"{"id":"base/b0003","kind":"base","op":"published","seq":2,"ts":"published"}"#,
            "\n",
            r#"{"id":"base/b0002","kind":"base","op":"published","seq":3}"#,
            "\n",
            r#"{"id":"base/b0005","kind":"base","op":"published","seq":4}"#,
            "\n",
            r#"{"id":"base/b0004","kind":"base","op":"published","seq":5}"#,
            "\n",
            r#"{"id":"base/b0006","kind":"base","op":"created","seq":6}"#,
            "\n",
        );
        let state = ledger(input).unwrap();
        assert!(state["base/b0003"].get("created_utc").is_none());
        let list = base_list(&root, input).unwrap();
        fs::remove_dir_all(&root).unwrap();
        assert_eq!(list["schema"], "rounds.base-list/1");
        let bases = list["bases"].as_array().unwrap();
        assert_eq!(
            bases
                .iter()
                .map(|base| base["base_id"].as_str().unwrap())
                .collect::<Vec<_>>(),
            ["b0002", "b0003", "b0004", "b0005", "b0006"]
        );
        assert_eq!(
            bases
                .iter()
                .filter(|base| base["current"] == true)
                .map(|base| base["base_id"].as_str().unwrap())
                .collect::<Vec<_>>(),
            ["b0004"]
        );
        assert_eq!(list["bases"][0]["recorded"], false);
        assert_eq!(
            list["bases"][1],
            serde_json::json!({
                "base_id":"b0003", "parent":"b0002", "published":true, "current":false,
                "recorded":true, "recipe":null, "recipe_sha256":null, "components":null,
                "created_utc":"created"
            })
        );
    }

    #[test]
    fn define_uses_single_slot_and_job_operands() {
        let id = "child-20261204T161500Z-12345678";
        assert_eq!(
            slot_define_argv("c02", id).unwrap(),
            ["slot", "define", "--slot", "c02", "--job", id]
        );
        assert!(slot_define_argv("c00", id).is_err());
    }
}

/// Resolve the runner socket from the active domain, while holding the same
/// slot lock used by lifecycle operations.
pub fn runner_socket(root: &Path, commands: &mut impl Commands, slot: &str) -> io::Result<(File, PathBuf)> {
    if !SLOTS[1..].contains(&slot) {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "unknown runner slot"));
    }
    let lock = File::open(root.join("slots").join(slot).join("slot.json"))?;
    let started = std::time::Instant::now();
    loop {
        match lock.try_lock() {
            Ok(()) => break,
            Err(std::fs::TryLockError::WouldBlock) if started.elapsed() < Duration::from_secs(30) => {
                std::thread::sleep(Duration::from_millis(100));
            }
            Err(error) => return Err(error.into()),
        }
    }
    let state = ledger(&fs::read_to_string(root.join("ledger.jsonl"))?)?;
    if !custody_taken(&state) {
        return Err(io::Error::new(
            io::ErrorKind::PermissionDenied,
            "custody not taken (10.2)",
        ));
    }
    let xml = output(commands, &["virsh", "dumpxml", &format!("vgpu-round-{slot}")])?;
    Ok((lock, runner_socket_path(&xml)?))
}

fn runner_socket_path(xml: &str) -> io::Result<PathBuf> {
    let document = roxmltree::Document::parse(xml).map_err(io::Error::other)?;
    let mut sockets = document
        .root_element()
        .children()
        .filter(|node| node.has_tag_name("devices"))
        .flat_map(|node| node.children())
        .filter(|node| node.has_tag_name("channel") && node.attribute("type") == Some("unix"))
        .filter(|node| {
            node.children().any(|target| {
                target.has_tag_name("target")
                    && target.attribute("type") == Some("virtio")
                    && target.attribute("name") == Some("org.osvgpu.runner.0")
            })
        })
        .flat_map(|node| node.children())
        .filter(|node| node.has_tag_name("source") && node.attribute("mode") == Some("bind"))
        .filter_map(|node| node.attribute("path"))
        .map(PathBuf::from);
    match (sockets.next(), sockets.next()) {
        (Some(path), None) if path.is_absolute() => {
            SocketAddr::from_pathname(&path).map_err(|error| {
                io::Error::new(
                    io::ErrorKind::InvalidData,
                    format!("invalid runner socket path: {error}"),
                )
            })?;
            Ok(path)
        }
        _ => Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "expected one absolute runner socket path",
        )),
    }
}

/// A split byte transport lets the relay forward both directions concurrently.
pub trait RunnerRelay {
    type Input: io::Read;
    type Output: io::Write + Send + 'static;
    fn close(output: Self::Output);
    fn split(self) -> io::Result<(Self::Input, Self::Output)>;
}

impl RunnerRelay for std::os::unix::net::UnixStream {
    type Input = Self;
    type Output = Self;

    fn close(output: Self) {
        let _ = output.shutdown(std::net::Shutdown::Both);
    }

    fn split(self) -> io::Result<(Self, Self)> {
        Ok((self.try_clone()?, self))
    }
}

/// The upload thread is owned by the one-session host subprocess. If the
/// socket closes first, process exit ends the outstanding stdin read.
pub fn relay_runner<T: RunnerRelay>(
    transport: T,
    mut input: impl io::Read + Send + 'static,
    mut output: impl io::Write,
) -> io::Result<()> {
    let (mut from_runner, mut to_runner) = transport.split()?;
    std::thread::spawn(move || {
        let _ = io::copy(&mut input, &mut to_runner);
        // Keep the host lock only until either direction terminates.
        // The socket implementation closes both halves below on stdin EOF.
        T::close(to_runner);
    });
    let mut buffer = [0; 16 * 1024];
    loop {
        match std::io::Read::read(&mut from_runner, &mut buffer) {
            Ok(0) => break,
            Ok(count) => {
                output.write_all(&buffer[..count])?;
                output.flush()?;
            }
            Err(error) if error.kind() == io::ErrorKind::Interrupted => (),
            Err(error) => return Err(error),
        }
    }
    output.flush()
}

#[cfg(test)]
mod runner_relay_tests {
    use super::*;
    use std::io::{Read, Write};
    use std::os::unix::net::UnixStream;

    #[test]
    fn active_xml_selects_only_runner_channel() {
        let xml = r#"<domain><devices>
          <channel type='unix'><source path='/wrong' mode='bind'/><target type='virtio' name='org.qemu.guest_agent.0'/></channel>
          <channel type='unix'><source path='/run/runner&amp;1' mode='bind'/><target type='virtio' name='org.osvgpu.runner.0'/></channel>
        </devices></domain>"#;
        assert_eq!(runner_socket_path(xml).unwrap(), Path::new("/run/runner&1"));
        assert!(runner_socket_path(&xml.replace("org.qemu.guest_agent.0", "org.osvgpu.runner.0")).is_err());
    }

    #[test]
    fn active_xml_rejects_runner_socket_path_over_limit() {
        let path = format!("/{}", "s".repeat(106));
        let xml = format!(
            "<domain><devices><channel type='unix'><source path='{path}' mode='bind'/><target type='virtio' name='org.osvgpu.runner.0'/></channel></devices></domain>"
        );
        assert_eq!(runner_socket_path(&xml).unwrap(), Path::new(&path));
        let error = runner_socket_path(&xml.replace(&path, &format!("{path}s"))).unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::InvalidData);
        assert!(error.to_string().contains("invalid runner socket path:"));
    }

    #[test]
    fn runner_relay_copies_opaque_bytes_in_both_directions() {
        let (mut client, stdio) = UnixStream::pair().unwrap();
        let (transport, mut runner) = UnixStream::pair().unwrap();
        for stream in [&client, &stdio, &transport, &runner] {
            stream.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
            stream.set_write_timeout(Some(Duration::from_secs(2))).unwrap();
        }
        let relay = std::thread::spawn(move || {
            relay_runner(transport, stdio.try_clone().unwrap(), stdio).unwrap();
        });
        let input = b"\0\xffrequest\n";
        client.write_all(input).unwrap();
        let mut bytes = vec![0; input.len()];
        runner.read_exact(&mut bytes).unwrap();
        assert_eq!(bytes, input);
        let output = b"\x80reply\0";
        runner.write_all(output).unwrap();
        let mut bytes = vec![0; output.len()];
        client.read_exact(&mut bytes).unwrap();
        assert_eq!(bytes, output);
        drop(client);
        relay.join().unwrap();
    }
}
