pub(crate) mod media;
#[cfg(test)]
mod media_tests;
pub(crate) mod permit;
mod stop_guard;
#[cfg(all(test, target_os = "linux"))]
pub(crate) mod wire_tests;

use rounds_core::host::{self, Commands, Live, lifecycle};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::ffi::OsString;
use std::io::{BufRead, Read, Write};
use std::path::{Path, PathBuf};
use std::sync::{
    Arc,
    atomic::{AtomicBool, Ordering},
};
use std::time::Duration;
use std::{fs, io};

pub fn run(args: &[OsString], json_mode: bool) -> u8 {
    run_at(args, json_mode, Path::new("/mnt/vgpu"), &mut Live)
}

fn run_at(args: &[OsString], json_mode: bool, root: &Path, commands: &mut impl Commands) -> u8 {
    let mut input = io::stdin().lock();
    let wire_mode = args == ["--stdin-argv"];
    let operands = invocation(args, &mut input);
    let mut streaming = false;
    let result = operands.and_then(|(operands, guard)| {
        let args: Vec<_> = operands.iter().map(String::as_str).collect();
        if guard.is_none()
            && let ["runner", slot] = args.as_slice()
        {
            streaming = true;
            if (json_mode && !wire_mode) || !host::SLOTS[1..].contains(slot) {
                return Err(io::Error::new(io::ErrorKind::InvalidInput, "invalid runner slot"));
            }
            drop(input);
            run_relay(root, slot, commands)?;
            return Ok((0, Value::Null));
        }
        if guard.is_none()
            && let ["journal", "follow", "--since", cursor] = args.as_slice()
        {
            streaming = true;
            drop(input);
            journal_follow(root, cursor)?;
            return Ok((0, Value::Null));
        }
        if let ["put", path, size, digest] = args.as_slice() {
            return match guard {
                Some(guard) => {
                    // The worker locks the same buffered stdin after argv parsing.
                    drop(input);
                    media::put(
                        root,
                        [path, size, digest],
                        || io::stdin().lock(),
                        commands,
                        guard.fingerprint.as_deref(),
                        media::TIMEOUT,
                    )
                }
                None => transfer_put(root, path, size, digest, &mut input),
            };
        }
        drop(input);
        let child_mutation = matches!(
            args.as_slice(),
            ["child", "start" | "stop" | "reset" | "release", ..]
                | ["slot", "define", ..]
                | ["media", "insert" | "eject", ..]
        );
        if child_mutation && guard.is_none() {
            return Err(lifecycle::refuse(
                "slot mutation requires the scheduler's Edi fingerprint check",
            ));
        }
        let cancelled = Arc::new(AtomicBool::new(false));
        if child_mutation
            || matches!(
                args.as_slice(),
                ["gc", "--apply"]
                    | ["init" | "adopt", ..]
                    | ["ledger", "compact"]
                    | ["custody", "take", ..]
                    | ["base", "build", ..]
                    | ["slot", "display", ..]
                    | ["snapshot", "create" | "restore" | "remove", ..]
            )
        {
            let cancelled = Arc::clone(&cancelled);
            std::thread::spawn(move || {
                let _ = io::copy(&mut io::stdin().lock(), &mut io::sink());
                cancelled.store(true, Ordering::Release);
            });
        }
        let cancelled = || cancelled.load(Ordering::Acquire);
        let (exit, mut value) = match guard {
            Some(guard) => guarded_dispatch(root, &args, commands, &cancelled, guard.fingerprint.as_deref()),
            None => dispatch(root, &args, commands, &cancelled),
        }?;
        if exit == 0 && args == ["status"] {
            let boot = fs::read_to_string("/proc/sys/kernel/random/boot_id")?;
            value["boot"] = json!(boot.trim());
            value["manager_state"] = json!(manager_state(commands)?);
        }
        Ok((exit, value))
    });
    if streaming {
        return match result {
            Ok((exit, _)) => exit,
            Err(error) => {
                eprintln!("{error}");
                match error.kind() {
                    io::ErrorKind::InvalidInput => 64,
                    io::ErrorKind::PermissionDenied => 2,
                    _ => 1,
                }
            }
        };
    }
    let (exit, reply) = response(result);
    let data = &reply["data"];
    let error = reply["error"].as_str();
    if json_mode {
        println!("{reply}");
    } else if let Some(error) = error {
        eprintln!("error: {error}");
    } else if let Some(reason) = data["refused_reason"].as_str() {
        eprintln!("refused: {reason}");
    } else if let Some(actions) = data["actions"].as_array() {
        for line in gc_text(data, actions) {
            println!("{line}");
        }
    } else if let Some(findings) = data["findings"].as_array() {
        for finding in findings.iter().filter_map(Value::as_str) {
            println!("{finding}");
        }
        if let Some(summary) = data["message"].as_str() {
            println!("{summary}");
        }
    } else if let Some(message) = data["message"].as_str() {
        println!("{message}");
    } else if !data.is_null() {
        println!("{data}");
    }
    exit
}

fn manager_state(commands: &mut impl Commands) -> io::Result<Option<String>> {
    let timeout = Duration::from_secs(10);
    let unit = commands.run_with_timeout(
        &[
            "systemctl",
            "show",
            "nvidia-vgpu-mgr.service",
            "--property=ActiveState,LoadState",
        ],
        timeout,
    )?;
    if unit.exit != Some(0) {
        return Ok(None);
    }
    let properties = unit.stdout.as_deref().unwrap_or_default();
    let state = properties.lines().find_map(|line| line.strip_prefix("ActiveState="));
    if state != Some("active") && properties.lines().any(|line| line == "LoadState=not-found") {
        // Per-VM managers are children of the daemon. Match only children of PID 1.
        let processes = commands.run_with_timeout(
            &[
                "pgrep",
                "-P",
                "1",
                "-f",
                r"^([^[:space:]]*/)?nvidia-vgpu-mgr([[:space:]]|$)",
            ],
            timeout,
        )?;
        if processes.exit == Some(0)
            && processes
                .stdout
                .as_deref()
                .is_some_and(|pids| pids.lines().count() == 1)
        {
            return Ok(Some("active".into()));
        }
    }
    Ok(state.map(str::to_owned))
}

// The sampled cursor must also be visible in the follower's stream.
const JOURNAL_MATCHES: [&str; 3] = ["_TRANSPORT=kernel", "+", "SYSLOG_IDENTIFIER=nvidia-vgpu-mgr"];

fn journal_tail_argv() -> Vec<&'static str> {
    let mut argv = vec![
        "journalctl",
        "--boot",
        "--no-pager",
        "--output=json",
        "--lines=1",
        "--output-fields=__CURSOR",
    ];
    argv.extend(JOURNAL_MATCHES);
    argv
}

fn journal_follower(cursor: &str) -> std::process::Command {
    use std::process::Command;
    let mut command = Command::new("journalctl");
    command.args(["--boot", "--follow", "--no-pager", "--output=json", "--lines=all"]);
    if cursor != "boot" {
        command.arg(format!("--after-cursor={cursor}"));
    }
    command.args(JOURNAL_MATCHES);
    command
}

fn journal_follow(root: &Path, cursor: &str) -> io::Result<()> {
    use std::process::Stdio;
    if cursor != "boot"
        && (cursor.is_empty()
            || cursor.len() > 1024
            || !cursor
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || b";=_-".contains(&b)))
    {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "invalid journal cursor"));
    }
    let config: Value = serde_json::from_slice(&fs::read(root.join("config.json"))?)?;
    let slots = host::SLOTS[1..]
        .iter()
        .map(|slot| {
            let uuid = config["slots"][slot]["mdev"]
                .as_str()
                .ok_or_else(|| io::Error::other("missing slot mdev"))?;
            Ok((*slot, uuid.to_ascii_lowercase()))
        })
        .collect::<io::Result<std::collections::BTreeMap<_, _>>>()?;
    let boot = fs::read_to_string("/proc/sys/kernel/random/boot_id")?;
    let tail = Live.run_with_timeout(&journal_tail_argv(), Duration::from_secs(15))?;
    if tail.exit != Some(0) {
        return Err(io::Error::other("cannot read journal tail"));
    }
    let tail = tail.stdout.as_deref().unwrap_or_default().trim();
    let tail = if tail.is_empty() {
        None
    } else {
        Some(
            serde_json::from_str::<Value>(tail)?["__CURSOR"]
                .as_str()
                .ok_or_else(|| io::Error::other("missing journal tail cursor"))?
                .to_owned(),
        )
    };
    let mut command = journal_follower(cursor);
    // Read-only journal stream. EOF on SSH stdin ends the remote follower.
    let mut child = command.stdin(Stdio::null()).stdout(Stdio::piped()).spawn()?;
    println!("{}", json!({"slots": slots, "boot": boot.trim(), "tail": tail}));
    let mut rows = child.stdout.take().expect("piped journal output");
    let forward = std::thread::spawn(move || io::copy(&mut rows, &mut io::stdout().lock()));
    let closed = Arc::new(AtomicBool::new(false));
    let eof = Arc::clone(&closed);
    std::thread::spawn(move || {
        let _ = io::copy(&mut io::stdin().lock(), &mut io::sink());
        eof.store(true, Ordering::Release);
    });
    loop {
        if let Some(status) = child.try_wait()? {
            forward
                .join()
                .map_err(|_| io::Error::other("journal relay panicked"))??;
            return if status.success() {
                Ok(())
            } else {
                Err(io::Error::other("journalctl exited unsuccessfully"))
            };
        }
        if closed.load(Ordering::Acquire) {
            let _ = child.kill();
            child.wait()?;
            return Ok(());
        }
        std::thread::sleep(Duration::from_millis(100));
    }
}

fn gc_text(data: &Value, actions: &[Value]) -> Vec<String> {
    let mut lines: Vec<_> = actions.iter().filter_map(Value::as_str).map(str::to_owned).collect();
    for removal in data["removals"].as_array().into_iter().flatten() {
        if let (Some(id), Some(reason)) = (removal["id"].as_str(), removal["reason"].as_str()) {
            lines.push(format!("remove {id}: {reason}"));
        }
    }
    for id in data["removed"]
        .as_array()
        .into_iter()
        .flatten()
        .filter_map(Value::as_str)
    {
        lines.push(format!("removed {id}"));
    }
    lines.extend(
        data["orphans"]
            .as_array()
            .into_iter()
            .flatten()
            .filter_map(Value::as_str)
            .map(str::to_owned),
    );
    if data["dry_run"] == true {
        lines.push("dry run; pass --apply to act".into());
    }
    lines
}

fn run_relay(root: &Path, slot: &str, commands: &mut impl Commands) -> io::Result<()> {
    let (_lock, socket) = host::runner_socket(root, commands, slot)?;
    let stream = std::os::unix::net::UnixStream::connect(socket)?;
    host::relay_runner(stream, io::stdin(), io::stdout().lock())
}

fn response(result: io::Result<(u8, Value)>) -> (u8, Value) {
    let (exit, mut data, mut error) = match result {
        Ok((exit, data)) => (exit, data, None),
        Err(error) if error.kind() == io::ErrorKind::PermissionDenied => {
            (2, json!({"refused_reason":error.to_string(),"admission":null}), None)
        }
        Err(error) if error.kind() == io::ErrorKind::InvalidInput => (64, Value::Null, Some(error.to_string())),
        Err(error) => (1, Value::Null, Some(error.to_string())),
    };
    if error.is_none()
        && let Some(message) = data.as_object_mut().and_then(|object| object.remove("error"))
    {
        error = message.as_str().map(str::to_owned);
    }
    let reply = json!({"schema":"rounds.host/1","ok":exit == 0,"exit":exit,
        "refused_reason": data["refused_reason"].as_str().or_else(|| (exit == 2).then_some("custody check failed")),
        "error":error,"tail":[],"data":data});
    (exit, reply)
}

pub(crate) const MACHINE_ARGS: [&str; 3] = ["host", "--json", "--stdin-argv"];

pub(crate) fn write_operands(mut output: impl io::Write, args: &[&str]) -> io::Result<()> {
    serde_json::to_writer(&mut output, args)?;
    output.write_all(b"\n")
}

#[derive(Deserialize, Serialize)]
pub(crate) struct ChildInvocation {
    pub args: Vec<String>,
    pub fingerprint: Option<String>,
}

#[derive(Deserialize)]
#[serde(untagged)]
enum Invocation {
    Args(Vec<String>),
    Child(ChildInvocation),
}

fn invocation(args: &[OsString], input: &mut impl BufRead) -> io::Result<(Vec<String>, Option<ChildInvocation>)> {
    if args == ["--stdin-argv"] {
        let mut line = Vec::new();
        input.take(1 << 20).read_until(b'\n', &mut line)?;
        let invocation =
            serde_json::from_slice(&line).map_err(|error| io::Error::new(io::ErrorKind::InvalidInput, error))?;
        return Ok(match invocation {
            Invocation::Args(args) => (args, None),
            Invocation::Child(mut child) => (std::mem::take(&mut child.args), Some(child)),
        });
    }
    let args = args
        .iter()
        .map(|arg| {
            arg.clone()
                .into_string()
                .map_err(|_| io::Error::new(io::ErrorKind::InvalidInput, "host arguments must be UTF-8"))
        })
        .collect::<io::Result<_>>()?;
    Ok((args, None))
}

#[cfg(test)]
fn operands(args: &[OsString], input: &mut impl BufRead) -> io::Result<Vec<String>> {
    invocation(args, input).map(|(args, _)| args)
}

struct Cancellable<'a, C, F> {
    commands: &'a mut C,
    cancelled: &'a F,
    start_lock: Option<fs::File>,
}

impl<C: Commands, F: Fn() -> bool> Commands for Cancellable<'_, C, F> {
    fn run(&mut self, argv: &[&str]) -> io::Result<rounds_core::exchange::Exchange> {
        lifecycle::check_cancel(self.cancelled)?;
        let result = self.commands.run(argv);
        if argv.starts_with(&["virsh", "start"]) {
            self.start_lock.take();
        }
        result
    }

    fn run_with_timeout(&mut self, argv: &[&str], timeout: Duration) -> io::Result<rounds_core::exchange::Exchange> {
        lifecycle::check_cancel(self.cancelled)?;
        self.commands.run_with_timeout(argv, timeout)
    }

    fn run_with_input(
        &mut self,
        argv: &[&str],
        input: &[u8],
        timeout: Duration,
    ) -> io::Result<rounds_core::exchange::Exchange> {
        lifecycle::check_cancel(self.cancelled)?;
        self.commands.run_with_input(argv, input, timeout)
    }

    fn cleanup(&mut self, argv: &[&str], timeout: Duration) -> io::Result<rounds_core::exchange::Exchange> {
        self.commands.cleanup(argv, timeout)
    }
}

fn dispatch(
    root: &Path,
    args: &[&str],
    commands: &mut impl Commands,
    cancelled: &impl Fn() -> bool,
) -> io::Result<(u8, Value)> {
    dispatch_inner(root, args, commands, cancelled, false)
}

fn guarded_dispatch(
    root: &Path,
    args: &[&str],
    commands: &mut impl Commands,
    cancelled: &impl Fn() -> bool,
    expected: Option<&str>,
) -> io::Result<(u8, Value)> {
    match args {
        ["media", "insert", slot, iso, digest] => {
            return media::change(root, slot, Some((iso, digest)), commands, cancelled, expected);
        }
        ["media", "eject", slot] => return media::change(root, slot, None, commands, cancelled, expected),
        _ => (),
    }
    let (slot, timeout, read_only) = match args {
        ["child", "status", slot, "--binding"] | ["child", "status" | "permit-scope", slot] => {
            (*slot, Duration::from_secs(30), true)
        }
        [
            "child",
            action @ ("reset" | "start" | "stop" | "release"),
            slot,
            options @ ..,
        ] => (*slot, child_timeout(action, options), false),
        ["snapshot", "create" | "restore", slot, _] => (*slot, Duration::from_secs(900), false),
        ["slot", "define", "--slot", slot, "--job", _] => (*slot, Duration::from_secs(120), false),
        _ => {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "invalid guarded child step",
            ));
        }
    };
    if !host::SLOTS[1..].contains(&slot) {
        return Err(io::Error::new(io::ErrorKind::InvalidInput, "invalid guarded slot"));
    }
    let dir = lifecycle::slot_dir(root, slot)?;
    let _slot = lifecycle::lock(&dir.join("slot.json"), timeout, cancelled)?;
    guarded_child_step(
        commands,
        expected,
        read_only,
        |commands| sample_child(root, commands, cancelled, slot),
        |commands| dispatch_inner(root, args, commands, cancelled, true),
    )
}

// A Linux device number can change on reboot. Strip it only from overlay
// identities so a stored pre-upgrade fingerprint still protects the child.
fn same_child_identity(expected: &str, observed: &str) -> bool {
    fn stable_identity(fingerprint: &str) -> Option<Value> {
        let mut value: Value = serde_json::from_str(fingerprint).ok()?;
        for disk in value.get_mut("disks")?.as_array_mut()? {
            if let Some(identity) = disk.get_mut("identity").and_then(Value::as_object_mut) {
                identity.remove("device");
            }
        }
        Some(value)
    }

    match (stable_identity(expected), stable_identity(observed)) {
        (Some(expected), Some(observed)) => expected == observed,
        _ => false,
    }
}

fn guarded_child_step<C>(
    commands: &mut C,
    expected: Option<&str>,
    read_only: bool,
    mut sample: impl FnMut(&mut C) -> io::Result<(String, bool)>,
    dispatch: impl FnOnce(&mut C) -> io::Result<(u8, Value)>,
) -> io::Result<(u8, Value)> {
    let refusal = |observed: String| {
        (
            2,
            json!({"refused_reason":"foreign-change","admission":null,
            "foreign_change":{"expected":expected,"observed":observed}}),
        )
    };
    let (before, valid_backing) = sample(commands)?;
    if !valid_backing || expected.is_some_and(|expected| !same_child_identity(expected, &before)) {
        return Ok(refusal(before));
    }
    let (exit, mut data) = match dispatch(commands) {
        Ok(result) => result,
        Err(error) => {
            let (exit, envelope) = response(Err(error));
            let mut data = envelope["data"].as_object().cloned().unwrap_or_default();
            if envelope["error"].is_string() {
                data.insert("error".into(), envelope["error"].clone());
            }
            (exit, Value::Object(data))
        }
    };
    let after = if read_only || exit == 64 {
        before
    } else {
        let (after, valid_backing) = sample(commands)?;
        if !valid_backing {
            return Ok(refusal(after));
        }
        after
    };
    data["edi_fingerprint"] = json!(after);
    Ok((exit, data))
}

fn sample_child(
    root: &Path,
    commands: &mut impl Commands,
    cancelled: &impl Fn() -> bool,
    slot: &str,
) -> io::Result<(String, bool)> {
    let ledger = {
        let _lock = lifecycle::lock(&root.join("ledger.lock"), Duration::from_secs(30), cancelled)?;
        lifecycle::read_state(root)?
    };
    host::child_fingerprint(root, commands, slot, &ledger)
}

fn dispatch_inner(
    root: &Path,
    args: &[&str],
    commands: &mut impl Commands,
    cancelled: &impl Fn() -> bool,
    slot_locked: bool,
) -> io::Result<(u8, Value)> {
    match args {
        ["init" | "adopt", options @ ..] => {
            let usage = || {
                io::Error::new(
                    io::ErrorKind::InvalidInput,
                    "expected host init|adopt [--min-disk-gib N] [--min-gpu-mib N]",
                )
            };
            let mut min_disk_gib = None;
            let mut min_gpu_mib = None;
            let mut options = options.iter();
            while let Some(flag) = options.next() {
                let target = match *flag {
                    "--min-disk-gib" if min_disk_gib.is_none() => &mut min_disk_gib,
                    "--min-gpu-mib" if min_gpu_mib.is_none() => &mut min_gpu_mib,
                    _ => return Err(usage()),
                };
                *target = Some(options.next().ok_or_else(usage)?.parse().map_err(|_| usage())?);
            }
            host::admission::adopt(commands, root, [min_disk_gib, min_gpu_mib], cancelled)
                .map(|admission| (0, json!({"admission":admission})))
        }
        ["audit"] => lifecycle::audit(root, commands).map(|findings| {
            let message = if findings.is_empty() {
                "audit: clean".into()
            } else {
                format!("audit: {} problem(s)", findings.len())
            };
            (
                u8::from(!findings.is_empty()),
                json!({"findings":findings,"message":message}),
            )
        }),
        ["ledger", "compact"] => {
            if let Some(error) = lifecycle::compact_ledger(root, cancelled)? {
                let _ = writeln!(
                    io::stderr(),
                    "warning: ledger compacted, but directory sync failed: {error}"
                );
            }
            Ok((0, Value::Null))
        }
        ["gc"] | ["gc", "--apply"] => {
            let apply = args.len() == 2;
            if apply && let Some(refusal) = mutation_preflight(root)? {
                return Ok(refusal);
            }
            let timeout = Duration::from_secs(600);
            let _slot = if apply {
                Some(lifecycle::lock(&root.join("slots/c01/slot.json"), timeout, cancelled)?)
            } else {
                None
            };
            let mut commands = Cancellable {
                commands,
                cancelled,
                start_lock: None,
            };
            let (actions, removed, removals) =
                if apply {
                    let ledger_lock = lifecycle::lock(&root.join("ledger.lock"), timeout, cancelled)?;
                    let mut journal = lifecycle::Journal::open(root)?;
                    let mut actions = lifecycle::gc_builds(&mut commands, root, &mut journal, true)?;
                    actions.extend(host::gc_defines(root, &mut journal)?);
                    let mut removed = Vec::new();
                    for key in host::snapshot::gc_keys(&journal.state) {
                        lifecycle::check_cancel(cancelled)?;
                        if host::snapshot::apply(
                            &mut commands,
                            root,
                            &mut journal,
                            host::snapshot::Action::Remove,
                            "c01",
                            &key,
                        )? {
                            removed.push(format!("snapshot/{key}"));
                        }
                    }
                    drop(ledger_lock);
                    lifecycle::check_cancel(cancelled)?;
                    removed.extend(host::gc_runner_inputs(root)?);
                    (actions, removed, Vec::new())
                } else {
                    // Both plans are advisory. Apply recomputes eligibility under its locks.
                    let mut actions = lifecycle::plan_gc_builds(&mut commands, root)?;
                    actions.extend(host::plan_gc_defines(root, &lifecycle::read_state(root)?));
                    let mut removals: Vec<_> = host::plan_runner_inputs(root)?
                        .into_iter()
                        .map(|id| json!({"id": id, "reason": "no pending build names runner input"}))
                        .collect();
                    removals.extend(host::snapshot::gc_keys(&lifecycle::read_state(root)?).into_iter().map(
                        |key| json!({"id":format!("snapshot/{key}"),"reason":"unfinished snapshot or retired base"}),
                    ));
                    (actions, Vec::new(), removals)
                };
            let orphans: Vec<_> = lifecycle::audit(root, &mut commands)?
                .into_iter()
                .filter(|finding| finding.starts_with("orphan:"))
                .map(|finding| format!("{finding} (not in ledger; gc will not remove it)"))
                .collect();
            Ok((
                0,
                json!({"actions":actions,"removed":removed,"removals":removals,"orphans":orphans,
                "dry_run":!apply && (!actions.is_empty() || !removals.is_empty())}),
            ))
        }
        ["custody", "check"] => host::custody_check(root, commands)
            .map(|findings| (if findings.is_empty() { 0 } else { 2 }, json!({"findings": findings}))),
        ["custody", "take", "--reason", reason, "--agent", agent]
            if !reason.trim().is_empty() && !agent.trim().is_empty() =>
        {
            let mut commands = Cancellable {
                commands,
                cancelled,
                start_lock: None,
            };
            host::custody_take(root, &mut commands, reason, agent, cancelled)
                .map(|data| (if data["findings"].is_array() { 2 } else { 0 }, data))
        }
        ["snapshot", action @ ("create" | "restore" | "remove"), slot, key] if host::SLOTS[1..].contains(slot) => {
            use host::snapshot::Action;
            if let Some(refusal) = mutation_preflight(root)? {
                return Ok(refusal);
            }
            let (action, timeout) = match *action {
                "create" => (Action::Create, 900),
                "restore" => (Action::Restore, 900),
                _ => (Action::Remove, 300),
            };
            let timeout = Duration::from_secs(timeout);
            let dir = lifecycle::slot_dir(root, slot)?;
            let _slot = (!slot_locked)
                .then(|| lifecycle::lock(&dir.join("slot.json"), timeout, cancelled))
                .transpose()?;
            let _ledger = lifecycle::lock(&root.join("ledger.lock"), timeout, cancelled)?;
            let mut journal = lifecycle::Journal::open(root)?;
            let mut commands = Cancellable {
                commands,
                cancelled,
                start_lock: None,
            };
            let found = host::snapshot::apply(&mut commands, root, &mut journal, action, slot, key)?;
            Ok((0, json!({"found":found})))
        }
        ["child", "permit-scope", slot] if host::SLOTS[1..].contains(slot) => {
            if let Some(refusal) = mutation_preflight(root)? {
                return Ok(refusal);
            }
            let dir = lifecycle::slot_dir(root, slot)?;
            let _slot = (!slot_locked)
                .then(|| lifecycle::lock(&dir.join("slot.json"), Duration::from_secs(30), cancelled))
                .transpose()?;
            let _ledger = lifecycle::lock(&root.join("ledger.lock"), Duration::from_secs(30), cancelled)?;
            permit::preflight(root, commands)?;
            let state = lifecycle::read_state(root)?;
            Ok((0, json!(permit::Scope::read(&state, slot))))
        }
        ["child", "status", slot, rest @ ..] if host::SLOTS.contains(slot) && matches!(rest, [] | ["--binding"]) => {
            let lock_slot = if *slot == "c00" { "c01" } else { slot };
            let dir = lifecycle::slot_dir(root, lock_slot)?;
            let _slot = (!slot_locked)
                .then(|| lifecycle::lock(&dir.join("slot.json"), Duration::from_secs(30), cancelled))
                .transpose()?;
            let mut status = json!(host::status(commands, &lifecycle::read_state(root)?, slot)?);
            if rest == ["--binding"] {
                status["host"] = json!(host::binding_host(commands, root, slot)?);
            }
            Ok((0, status))
        }
        ["child", "status", _] => Err(io::Error::other("unsupported host command")),
        ["base", "list"] => fs::read_to_string(root.join("ledger.jsonl"))
            .and_then(|contents| host::base_list(root, &contents))
            .map(|bases| (0, bases)),
        ["status"] => fs::read_to_string(root.join("ledger.jsonl"))
            .and_then(|contents| host::ledger(&contents))
            .and_then(|state| {
                host::SLOTS
                    .into_iter()
                    .map(|slot| host::status(commands, &state, slot))
                    .collect::<io::Result<Vec<_>>>()
            })
            .map(|slots| (0, json!({"slots": slots}))),
        ["child", "reset" | "start" | "stop" | "release", slot, ..] if host::SLOTS[1..].contains(slot) => {
            let [_, action, _, options @ ..] = args else {
                unreachable!()
            };
            child(root, commands, cancelled, slot, action, options, slot_locked)
        }
        ["round", "open" | "close"] => {
            lifecycle::replay_round(&lifecycle::read_state(root)?)?;
            Err(lifecycle::refuse("legacy round operations are replay-only"))
        }
        [
            "base",
            "build",
            "--recipe-json",
            canonical,
            "--runner-sha256",
            digest,
            "--recipe-name",
            name,
            options @ ..,
        ] if options.is_empty() || *options == ["--publish"] => {
            let recipe = rounds_core::base::recipe::Recipe::parse_canonical(name, canonical.as_bytes())
                .map_err(|error| lifecycle::refuse(error.to_string()))?;
            let limit = Duration::from_secs(7200);
            let dir = lifecycle::slot_dir(root, "c01")?;
            let _slot = lifecycle::lock(&dir.join("slot.json"), limit, cancelled)?;
            let _ledger = lifecycle::lock(&root.join("ledger.lock"), limit, cancelled)?;
            let mut journal = lifecycle::Journal::open(root)?;
            let mut commands = Cancellable {
                commands,
                cancelled,
                start_lock: None,
            };
            host::build_recipe(
                root,
                &mut commands,
                &mut journal,
                name,
                &recipe,
                digest,
                !options.is_empty(),
            )
        }
        ["base", "publish", id] => {
            if let Some(refusal) = mutation_preflight(root)? {
                return Ok(refusal);
            }
            let _ledger = lifecycle::lock(&root.join("ledger.lock"), Duration::from_secs(1800), cancelled)?;
            let mut commands = Cancellable {
                commands,
                cancelled,
                start_lock: None,
            };
            host::publish_base(root, &mut commands, &mut lifecycle::Journal::open(root)?, id)?;
            Ok((0, json!({"message":format!("published {id}")})))
        }
        ["slot", "display", slot, display] => {
            if !matches!(*display, "vga" | "ramfb") {
                return Err(io::Error::new(io::ErrorKind::InvalidInput, "expected vga or ramfb"));
            }
            if !host::SLOTS[1..].contains(slot) {
                return Err(lifecycle::refuse("unknown slot"));
            }
            let limit = Duration::from_secs(120);
            let _slot = (|| {
                let dir = lifecycle::slot_dir(root, slot)?;
                lifecycle::lock(&dir.join("slot.json"), limit, cancelled)
            })()
            .map_err(|error| {
                if error.kind() == io::ErrorKind::NotFound {
                    lifecycle::refuse("slot is not defined")
                } else {
                    error
                }
            })?;
            let _ledger = lifecycle::lock(&root.join("ledger.lock"), limit, cancelled)?;
            let mut commands = Cancellable {
                commands,
                cancelled,
                start_lock: None,
            };
            host::display_slot(
                root,
                &mut commands,
                &mut lifecycle::Journal::open(root)?,
                slot,
                display,
                cancelled,
            )
            .map(|data| (0, data))
        }
        ["slot", "define", "--slot", slot, "--job", job] => {
            host::slot_define_argv(slot, job)?;
            let limit = Duration::from_secs(120);
            let dir = lifecycle::slot_dir(root, slot)?;
            let _slot = (!slot_locked)
                .then(|| lifecycle::lock(&dir.join("slot.json"), limit, cancelled))
                .transpose()?;
            let _ledger = lifecycle::lock(&root.join("ledger.lock"), limit, cancelled)?;
            let mut commands = Cancellable {
                commands,
                cancelled,
                start_lock: None,
            };
            host::define_slot(root, &mut commands, &mut lifecycle::Journal::open(root)?, slot, job)
                .map(|data| (0, data))
        }
        ["get", path] => {
            let relative = path
                .strip_prefix("/mnt/vgpu/")
                .ok_or_else(|| lifecycle::refuse("invalid evidence path"))?;
            let path = root.join(relative);
            let real = path.canonicalize()?;
            if !real.starts_with(root.canonicalize()?.join("evidence")) || !real.is_file() {
                return Err(lifecycle::refuse("invalid evidence path"));
            }
            let data = fs::read(real)?;
            let digest = rounds_core::sha256(data.as_slice())?;
            let payload = match String::from_utf8(data) {
                Ok(text) => json!({"sha256":digest,"contents":text}),
                Err(error) => {
                    json!({"sha256":digest,"base64":rounds_core::exchange::encode_qga_output(error.as_bytes())})
                }
            };
            Ok((0, payload))
        }
        _ => Err(io::Error::new(io::ErrorKind::InvalidInput, "unsupported host command")),
    }
}

fn transfer_put(root: &Path, path: &str, size: &str, digest: &str, input: &mut impl Read) -> io::Result<(u8, Value)> {
    let relative = path
        .strip_prefix("/mnt/vgpu/")
        .ok_or_else(|| lifecycle::refuse("invalid runner input path"))?;
    let tool = relative
        .strip_prefix("inputs/runner/")
        .and_then(|path| path.strip_suffix("/rounds-runner.exe"))
        .filter(|tool| tool.len() == 40 && tool.bytes().all(|byte| matches!(byte, b'0'..=b'9' | b'a'..=b'f')))
        .ok_or_else(|| lifecycle::refuse("invalid runner input path"))?;
    let size = size
        .parse::<usize>()
        .ok()
        .filter(|size| (1..=64 * 1024 * 1024).contains(size))
        .ok_or_else(|| lifecycle::refuse("invalid runner input size"))?;
    let mut bytes = vec![0; size];
    input.read_exact(&mut bytes)?;
    if rounds_core::sha256(bytes.as_slice())? != digest {
        return Err(lifecycle::refuse("runner input digest differs"));
    }
    let _ledger = lifecycle::lock(&root.join("ledger.lock"), Duration::from_secs(120), &|| false)?;
    let mut journal = lifecycle::Journal::open(root)?;
    if !host::custody_taken(&journal.state) {
        return Err(lifecycle::refuse("custody not taken (10.2)"));
    }
    let id = format!("input/runner/{tool}");
    let root = root.canonicalize()?;
    let directories = [
        root.join("inputs"),
        root.join("inputs/runner"),
        root.join("inputs/runner").join(tool),
    ];
    for dir in &directories {
        match fs::symlink_metadata(dir) {
            Ok(meta) if meta.is_dir() => (),
            Ok(_) => return Err(lifecycle::refuse("unexpected runner input directory")),
            Err(error) if error.kind() == io::ErrorKind::NotFound => (),
            Err(error) => return Err(error),
        }
    }
    let path = root.join(relative);
    let exists = match fs::symlink_metadata(&path) {
        Ok(meta) if meta.is_file() && rounds_core::sha256_file(&path)? == digest => true,
        Ok(_) => return Err(lifecycle::refuse("existing runner input digest differs")),
        Err(error) if error.kind() == io::ErrorKind::NotFound => false,
        Err(error) => return Err(error),
    };
    if journal.state.get(&id).is_some_and(|entry| entry["op"] == "created") && exists {
        return Ok((0, json!({"sha256":digest})));
    }
    journal.append("input", &id, "intent", json!({"paths":[path]}))?;
    if !exists {
        use std::io::Write;
        for dir in &directories {
            match fs::create_dir(dir) {
                Ok(()) => fs::File::open(dir.parent().unwrap())?.sync_all()?,
                Err(error) if error.kind() == io::ErrorKind::AlreadyExists => (),
                Err(error) => return Err(error),
            }
        }
        let dir = &directories[2];
        let temp = dir.join("rounds-runner.exe.tmp");
        match fs::remove_file(&temp) {
            Ok(()) => (),
            Err(error) if error.kind() == io::ErrorKind::NotFound => (),
            Err(error) => return Err(error),
        }
        let mut file = fs::OpenOptions::new().create_new(true).write(true).open(&temp)?;
        file.write_all(&bytes)?;
        file.sync_all()?;
        fs::rename(temp, &path)?;
        fs::File::open(dir)?.sync_all()?;
    }
    journal.append("input", &id, "created", json!({}))?;
    Ok((0, json!({"sha256":digest})))
}

fn mutation_preflight(root: &Path) -> io::Result<Option<(u8, Value)>> {
    let state = lifecycle::read_state(root)?;
    Ok((!host::custody_taken(&state))
        .then(|| (2, json!({"refused_reason":"custody not taken (10.2)","admission":null}))))
}

fn child_timeout(action: &str, options: &[&str]) -> Duration {
    let options = match options {
        ["--permit", _, _, rest @ ..] | ["--since-us", _, rest @ ..] => rest,
        _ => options,
    };
    Duration::from_secs(match action {
        "start" => 1080,
        "reset" if !options.is_empty() => 1380,
        "release" => 120,
        "stop" if options == ["--hard"] => 120,
        _ => 300,
    })
}

fn child(
    root: &Path,
    commands: &mut impl Commands,
    cancelled: &impl Fn() -> bool,
    slot: &str,
    action: &str,
    options: &[&str],
    slot_locked: bool,
) -> io::Result<(u8, Value)> {
    let usage = || io::Error::new(io::ErrorKind::InvalidInput, "invalid host child arguments");
    let (authorization, options) = match options {
        ["--permit", body, signature, rest @ ..] if matches!(action, "reset" | "release") => {
            (Some((*body, *signature)), rest)
        }
        _ => (None, options),
    };
    let (since_us, options) = match options {
        ["--since-us", since, rest @ ..] if action == "stop" => {
            (Some(since.parse::<u64>().map_err(|_| usage())?), rest)
        }
        _ => (None, options),
    };
    let mut failed = false;
    let mut evidence = Vec::<PathBuf>::new();
    match (action, options) {
        ("reset", [] | ["--start"]) | ("start", []) | ("stop", [] | ["--hard"] | ["--require-clean"]) => (),
        ("start", ["--job", job, "--attempt", "1" | "2" | "3"]) => {
            if rounds_core::result::job_id_kind(job).is_none() {
                return Err(lifecycle::refuse("invalid job ID"));
            }
        }
        ("release", mut args) => {
            while !args.is_empty() {
                match args {
                    ["--failed", rest @ ..] if !failed => {
                        failed = true;
                        args = rest;
                    }
                    ["--evidence", file, rest @ ..] if !file.starts_with("--") => {
                        evidence.push(file.into());
                        args = rest;
                    }
                    _ => return Err(usage()),
                }
            }
        }
        _ => return Err(usage()),
    }
    if let Some(refusal) = mutation_preflight(root)? {
        return Ok(refusal);
    }
    let timeout = child_timeout(action, options);
    let dir = lifecycle::slot_dir(root, slot)?;
    let _slot = (!slot_locked)
        .then(|| lifecycle::lock(&dir.join("slot.json"), timeout, cancelled))
        .transpose()?;
    let mut commands = Cancellable {
        commands,
        cancelled,
        start_lock: None,
    };
    if action == "stop" {
        let mut commands = stop_guard::Guard {
            root,
            slot,
            since_us,
            commands,
        };
        let stop = (|| {
            if options == ["--hard"] {
                lifecycle::discard_boot(&mut commands, slot)?;
                if host::status(&mut commands, &host::Ledger::new(), slot)?.domain_state != "shut off" {
                    return Err(io::Error::other("domain is still active after hard stop"));
                }
                Ok(Some(format!("vgpu-round-{slot}: powered off (hard); disks kept")))
            } else {
                let config: Value = serde_json::from_slice(&fs::read(root.join("config.json"))?)?;
                let budget = config["shutdown_timeout_s"].as_u64().unwrap_or(300).min(300);
                host::stop_child(
                    &mut commands,
                    slot,
                    options == ["--require-clean"],
                    Duration::from_secs(budget),
                    std::thread::sleep,
                )
            }
        })();
        let message = match stop {
            Ok(message) => message,
            Err(error) => {
                if let Some(fault) = error
                    .get_ref()
                    .and_then(|error| error.downcast_ref::<host::xid::StopFault>())
                {
                    return Ok((2, json!({"refused_reason":fault.to_string(),"stop_fault":fault})));
                }
                return Err(error);
            }
        };
        lifecycle::check_cancel(cancelled)?;
        return Ok((0, json!({"message":message})));
    }
    let ledger_lock = lifecycle::lock(&root.join("ledger.lock"), timeout, cancelled)?;
    let mut journal = lifecycle::Journal::open(root)?;
    if matches!(action, "reset" | "release") {
        permit::consume(&mut commands, root, &dir, &mut journal, slot, action, authorization)?;
    }
    if action == "release" {
        let id = format!("child/rounds/{slot}");
        if journal.state.get(&id).is_none_or(|record| record["op"] != "removed") {
            lifecycle::release(&mut commands, root, &mut journal, slot, &evidence, failed)?;
        }
        stop_guard::clear(&mut journal, slot)?;
        lifecycle::check_cancel(cancelled)?;
        return Ok((0, json!({"child":id})));
    }
    let reset = action == "reset";
    let start = !reset || options == ["--start"];
    let config: Value = if start {
        serde_json::from_slice(&fs::read(root.join("config.json"))?)?
    } else {
        Value::Null
    };
    let seconds = config["agent_timeout_s"].as_u64().unwrap_or(900);
    if start && seconds > 900 {
        return Err(lifecycle::refuse(format!("agent_timeout_s {seconds} exceeds 900")));
    }
    let id = if reset {
        let id = lifecycle::reset(&mut commands, root, &mut journal, slot)?;
        stop_guard::clear(&mut journal, slot)?;
        id
    } else {
        lifecycle::child_id(&journal.state, slot)?
    };
    if !start {
        lifecycle::check_cancel(cancelled)?;
        return Ok((0, json!({"child":id})));
    }
    host::snapshot::discard_stage(&dir)?;
    if journal.state[&id]["restoring_snapshot"] == true {
        return Err(lifecycle::refuse("child snapshot restore is incomplete"));
    }
    let (admitted, admission) = host::admission::check(&mut commands, root, &config["admission"], slot)?;
    if !admitted {
        return Ok((
            2,
            json!({"refused_reason":"insufficient Edi CPU, memory, disk or GPU capacity","admission":admission}),
        ));
    }
    let required = |value: &Value| {
        value
            .as_str()
            .map(str::to_owned)
            .ok_or_else(|| io::Error::other("missing start configuration"))
    };
    let mdev = required(&config["slots"][slot]["mdev"])?;
    let swtpm = required(&config["swtpm_root"])?;
    drop(journal);
    commands.start_lock = Some(ledger_lock);
    let outcome = host::start_child(
        &mut commands,
        &host::StartConfig {
            slot,
            root,
            mdev: &mdev,
            swtpm_root: Path::new(&swtpm),
            agent_timeout: Duration::from_secs(seconds),
        },
        Path::exists,
        std::thread::sleep,
    );
    drop(commands.start_lock.take());
    if let ["--job", job, "--attempt", attempt] = options {
        start_response_with_capture(outcome, &id, admission, cancelled, |start| {
            capture_start(root, &mut commands, job, slot, attempt, start)
        })
    } else {
        start_response(outcome, &id, admission, cancelled)
    }
}

fn start_response_with_capture(
    outcome: io::Result<host::StartOutcome>,
    id: &str,
    admission: Value,
    cancelled: &impl Fn() -> bool,
    capture: impl FnOnce(&mut Value) -> io::Result<()>,
) -> io::Result<(u8, Value)> {
    let (exit, mut reply) = start_response(outcome, id, admission, cancelled)?;
    if exit != 0 {
        lifecycle::check_cancel(cancelled)?;
        capture(&mut reply["start"])?;
    }
    Ok((exit, reply))
}

fn capture_start(
    root: &Path,
    commands: &mut impl Commands,
    job: &str,
    slot: &str,
    attempt: &str,
    start: &mut Value,
) -> io::Result<()> {
    let relative = format!("evidence/jobs/{job}");
    let job_dir = root.join(&relative);
    let dir = job_dir.join(slot).join(format!("start-{attempt}"));
    {
        let _lock = lifecycle::lock(&root.join("ledger.lock"), Duration::from_secs(30), &|| false)?;
        let mut journal = lifecycle::Journal::open(root)?;
        if journal
            .state
            .get(&relative)
            .is_none_or(|entry| entry["op"] != "created")
        {
            journal.append("evidence", &relative, "intent", json!({"paths":[job_dir]}))?;
            if let Err(error) = fs::create_dir_all(&dir) {
                journal.append("evidence", &relative, "failed", json!({}))?;
                return Err(error);
            }
            journal.append("evidence", &relative, "created", json!({}))?;
        } else {
            fs::create_dir_all(&dir)?;
        }
    }

    let domain = format!("vgpu-round-{slot}");
    let reason = match start["reason"].as_str() {
        Some(reason) => reason.to_owned(),
        None => commands
            .run_with_timeout(&["virsh", "domstate", &domain, "--reason"], Duration::from_secs(10))
            .ok()
            .filter(|reply| reply.exit == Some(0))
            .and_then(|reply| reply.stdout)
            .unwrap_or_else(|| "unreadable".into()),
    };
    fs::write(dir.join("domstate.txt"), format!("{}\n", reason.trim()))?;
    let log_path = format!("/var/log/libvirt/qemu/{domain}.log");
    let tail = match fs::read(&log_path) {
        Ok(bytes) => {
            let log = String::from_utf8_lossy(&bytes);
            let latest = log.rfind("starting up libvirt").map_or(log.as_ref(), |offset| {
                let beginning = log[..offset].rfind('\n').map_or(0, |line| line + 1);
                &log[beginning..]
            });
            let lines: Vec<_> = latest.lines().rev().take(12).collect();
            lines
                .iter()
                .rev()
                .map(|line| line.chars().take(300).collect::<String>())
                .collect::<Vec<_>>()
                .join("\n")
        }
        Err(error) => format!("(QEMU log unreadable: {error})"),
    };
    fs::write(dir.join("qemu-tail.txt"), tail)?;
    if start["cleanup"] == "kept-running" {
        let pending = dir.join("screenshot.pending");
        let result = (|| {
            let shot = commands.run_with_timeout(
                &["virsh", "screenshot", &domain, pending.to_str().ok_or_else(usage_path)?],
                Duration::from_secs(30),
            )?;
            if shot.exit != Some(0) || !pending.is_file() {
                return Err(io::Error::other(
                    shot.stderr.unwrap_or_else(|| "no screenshot produced".into()),
                ));
            }
            let mime = shot
                .stdout
                .as_deref()
                .unwrap_or_default()
                .split_whitespace()
                .find(|word| word.starts_with("image/"));
            let name = match mime {
                Some("image/x-portable-pixmap") => "screenshot.ppm",
                Some("image/png") => "screenshot.png",
                _ => "screenshot.bin",
            };
            fs::rename(&pending, dir.join(name))
                .map_err(|error| io::Error::other(format!("rename screenshot: {error}")))?;
            start["screenshot_mime"] = json!(mime);
            start["screenshot"] = json!(name);
            Ok(())
        })();
        if let Err(error) = result {
            let mut detail = error.to_string();
            if let Err(error) = fs::remove_file(pending)
                && error.kind() != io::ErrorKind::NotFound
            {
                detail.push_str(&format!(", remove partial screenshot: {error}"));
            }
            start["screenshot_error"] = json!(detail);
        }
    }
    Ok(())
}

fn usage_path() -> io::Error {
    io::Error::other("evidence path must be UTF-8")
}

fn start_response(
    outcome: io::Result<host::StartOutcome>,
    id: &str,
    admission: Value,
    cancelled: &impl Fn() -> bool,
) -> io::Result<(u8, Value)> {
    match outcome {
        Ok(host::StartOutcome::Ready) => {
            lifecycle::check_cancel(cancelled)?;
            Ok((0, json!({"child":id,"admission":admission})))
        }
        Ok(host::StartOutcome::EndedBeforeAgent) => Ok((
            3,
            json!({"child":id,
            "start":{"settled_state":"shut off","reason":"shut off (shutdown)",
                "cleanup":"tpm-stopped","done":"TPM unit stopped","waited_s":0}}),
        )),
        Err(error) => {
            if let Some(failure) = error
                .get_ref()
                .and_then(|cause| cause.downcast_ref::<host::StartFailure>())
            {
                let mut start = serde_json::to_value(&failure.outcome)?;
                start["failure_kind"] = json!(failure.kind);
                Ok((1, json!({"start":start,"error":error.to_string()})))
            } else {
                Err(error)
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use rounds_core::exchange::Exchange;

    #[test]
    fn host_status_manager_state_replay() {
        type Reply<'a> = (&'a [&'a str], i32, &'a str);
        struct ManagerReplay<'a> {
            replies: std::slice::Iter<'a, Reply<'a>>,
            unfiltered_pids: Option<&'a str>,
            used_unfiltered_pgrep: bool,
        }

        impl Commands for ManagerReplay<'_> {
            fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
                let (expected, exit, stdout) = self.replies.next().expect("unexpected manager health command");
                let stdout = if let Some(pids) = self.unfiltered_pids
                    && argv == ["pgrep", "-f", expected.last().unwrap()]
                {
                    self.used_unfiltered_pgrep = true;
                    pids
                } else {
                    assert_eq!(argv, *expected);
                    stdout
                };
                Ok(Exchange {
                    exit: Some(*exit),
                    stdout: Some(stdout.into()),
                    ..Exchange::default()
                })
            }
        }

        let show = &[
            "systemctl",
            "show",
            "nvidia-vgpu-mgr.service",
            "--property=ActiveState,LoadState",
        ][..];
        let pgrep = &[
            "pgrep",
            "-P",
            "1",
            "-f",
            r"^([^[:space:]]*/)?nvidia-vgpu-mgr([[:space:]]|$)",
        ][..];
        let missing = (show, 0, "LoadState=not-found\nActiveState=inactive\n");
        let active = [(show, 0, "ActiveState=active\nLoadState=loaded\n")];
        let one = [missing, (pgrep, 0, "1234\n")];
        let none = [missing, (pgrep, 1, "")];
        for (case, exchanges, unfiltered_pids, expected) in [
            (
                "no unit, daemon and two per-VM children",
                &one[..],
                Some("1234\n1235\n1236\n"),
                "active",
            ),
            ("unit active", &active[..], None, "active"),
            ("no unit, one process", &one[..], None, "active"),
            ("no unit, no process", &none[..], None, "inactive"),
        ] {
            let mut replay = ManagerReplay {
                replies: exchanges.iter(),
                unfiltered_pids,
                used_unfiltered_pgrep: false,
            };
            assert_eq!(manager_state(&mut replay).unwrap().as_deref(), Some(expected), "{case}");
            assert_eq!(replay.replies.len(), 0, "{case}");
            assert!(!replay.used_unfiltered_pgrep, "{case}: expected pgrep -P 1");
        }
    }

    #[test]
    fn host_init_and_adopt_require_existing_config() {
        let root = std::env::temp_dir().join(format!("rounds-host-no-config-{}", std::process::id()));
        fs::create_dir(&root).unwrap();
        for action in ["init", "adopt"] {
            let (exit, reply) = response(dispatch(&root, &[action], &mut Domains, &|| false));
            assert_eq!(exit, 2);
            assert_eq!(reply["refused_reason"], "host config.json is absent");
            let (exit, _) = response(dispatch(
                &root,
                &[action, "--min-gpu-mib", "invalid"],
                &mut Domains,
                &|| false,
            ));
            assert_eq!(exit, 64);
        }
        assert_eq!(fs::read_dir(&root).unwrap().count(), 0);
        fs::remove_dir(&root).unwrap();
    }

    #[test]
    fn journal_tail_and_follower_argv() {
        assert_eq!(
            journal_tail_argv(),
            [
                "journalctl",
                "--boot",
                "--no-pager",
                "--output=json",
                "--lines=1",
                "--output-fields=__CURSOR",
                "_TRANSPORT=kernel",
                "+",
                "SYSLOG_IDENTIFIER=nvidia-vgpu-mgr",
            ]
        );
        for cursor in ["boot", "s=abc;i=123"] {
            let command = journal_follower(cursor);
            let mut expected = vec!["--boot", "--follow", "--no-pager", "--output=json", "--lines=all"];
            if cursor != "boot" {
                expected.push("--after-cursor=s=abc;i=123");
            }
            expected.extend(["_TRANSPORT=kernel", "+", "SYSLOG_IDENTIFIER=nvidia-vgpu-mgr"]);
            assert_eq!(command.get_program(), "journalctl");
            assert_eq!(command.get_args().collect::<Vec<_>>(), expected);
        }
    }

    struct Domains;

    impl host::Commands for Domains {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            let stdout = match argv {
                ["virsh", "domstate", _] => "shut off\n",
                ["systemctl", "stop" | "reset-failed", _] => "",
                _ => panic!("unexpected command {argv:?}"),
            };
            Ok(Exchange {
                argv: argv.iter().map(|arg| (*arg).into()).collect(),
                exit: Some(0),
                stdout: Some(stdout.into()),
                ..Exchange::default()
            })
        }
    }

    #[test]
    fn clean_shutdown_at_readiness_deadline_replies_exit_three() {
        type Reply<'a> = (&'a [&'a str], &'a str);
        struct StartReplay<'a>(std::slice::Iter<'a, Reply<'a>>);

        impl host::Commands for StartReplay<'_> {
            fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
                let (expected, stdout) = self.0.next().expect("unexpected start command");
                assert_eq!(argv, *expected);
                Ok(Exchange {
                    exit: Some(0),
                    stdout: Some((*stdout).into()),
                    ..Exchange::default()
                })
            }

            fn run_with_timeout(&mut self, argv: &[&str], timeout: Duration) -> io::Result<Exchange> {
                let reply = self.run(argv)?;
                if argv[1] == "qemu-agent-command" {
                    std::thread::sleep(timeout);
                    return Err(io::Error::from(io::ErrorKind::TimedOut));
                }
                Ok(reply)
            }
        }

        let domain = "vgpu-round-c04";
        let unit = "vgpu-round-c04-tpm";
        let trace: &[Reply<'_>] = &[
            (&["virsh", "list", "--all", "--name"], ""),
            (&["virsh", "domstate", domain], "shut off"),
            (&["systemctl", "is-active", "--quiet", unit], ""),
            (&["virsh", "start", domain], ""),
            (
                &[
                    "virsh",
                    "qemu-agent-command",
                    domain,
                    "--timeout",
                    "1",
                    r#"{"execute": "guest-ping"}"#,
                ],
                "",
            ),
            (&["virsh", "domstate", domain], "shut off"),
            (&["virsh", "domstate", domain, "--reason"], "shut off (shutdown)"),
            (&["systemctl", "stop", unit], ""),
            (&["systemctl", "reset-failed", unit], ""),
        ];
        let mut replay = StartReplay(trace.iter());
        let config = host::StartConfig {
            slot: "c04",
            mdev: "",
            root: Path::new(""),
            swtpm_root: Path::new(""),
            agent_timeout: Duration::from_secs(1),
        };
        let outcome = host::start_child(
            &mut replay,
            &config,
            |_| panic!("unexpected TPM socket check"),
            |_| panic!("unexpected pause"),
        );
        let (exit, data) = start_response(outcome, "fixture", Value::Null, &|| false).unwrap();
        assert_eq!(exit, 3, "{data}");
        assert_eq!(data["start"]["cleanup"], "tpm-stopped");
        assert_eq!(data["start"]["reason"], "shut off (shutdown)");
        assert_eq!(replay.0.len(), 0);
    }

    pub(super) fn gc_fixture(name: &str) -> (PathBuf, String) {
        let root = std::env::temp_dir().join(format!("pt33-host-gc-{name}-{}", std::process::id()));
        let runner = root.join("inputs/runner/tool-1/rounds-runner.exe");
        fs::create_dir_all(runner.parent().unwrap()).unwrap();
        fs::write(&runner, b"runner").unwrap();
        let ledger = root.join("ledger.jsonl");
        let body = format!(
            "{}\n{}\n",
            json!({"seq": 1, "id": "custody/rounds", "kind": "custody", "op": "created"}),
            json!({"seq": 2, "id": "input/runner/tool-1", "kind": "input", "op": "created", "paths": [runner]}),
        );
        fs::write(&ledger, &body).unwrap();
        fs::write(root.join("ledger.lock"), b"").unwrap();
        fs::write(root.join("config.json"), br#"{"budget_gib": 100}"#).unwrap();
        (root, body)
    }

    const COMPACT_BEFORE: &str = include_str!("../../../tests/fixtures/host/ledger-compact/before.jsonl");
    const COMPACT_AFTER: &str = include_str!("../../../tests/fixtures/host/ledger-compact/after.jsonl");

    fn compact_fixture(run: u8) -> PathBuf {
        let root = std::env::temp_dir().join(format!("rounds-ledger-compact-{}-{run}", std::process::id()));
        fs::create_dir(&root).unwrap();
        root
    }

    #[test]
    fn test_ledger_compact_keeps_live_state() {
        let expected: Value = serde_json::from_str(COMPACT_AFTER).unwrap();
        let before = host::ledger(COMPACT_BEFORE).unwrap();
        let mut snapshots = Vec::new();
        for run in 0..2 {
            let root = compact_fixture(run);
            let root = root.as_path();
            let path = root.join("ledger.jsonl");
            fs::write(&path, COMPACT_BEFORE).unwrap();
            fs::write(root.join("ledger.lock"), "").unwrap();
            fs::write(root.join("ledger.jsonl.1"), "previous backup").unwrap();

            let (exit, reply) = response(dispatch(root, &["ledger", "compact"], &mut NoDomains, &|| false));
            assert_eq!(
                exit.to_string(),
                include_str!("../../../tests/fixtures/host/ledger-compact/exit").trim(),
                "{reply}"
            );
            assert_eq!(reply["data"], Value::Null);
            assert_eq!(fs::read_to_string(root.join("ledger.jsonl.1")).unwrap(), COMPACT_BEFORE);
            let compacted = fs::read_to_string(&path).unwrap();
            assert_eq!(compacted.lines().count(), 1);
            let mut snapshot: Value = serde_json::from_str(&compacted).unwrap();
            assert_eq!(snapshot["tool"], "rounds");
            assert!(snapshot["ts"].is_string());
            snapshot.as_object_mut().unwrap().remove("tool");
            assert_eq!(
                snapshot.as_object_mut().unwrap().remove("base_created_utc"),
                Some(json!({"base/b0001": "2026-12-05T00:00:00Z"}))
            );
            snapshot["ts"] = expected["ts"].clone();
            assert_eq!(snapshot, expected);
            snapshots.push(serde_json::to_vec(&snapshot).unwrap());

            let after = host::ledger(&compacted).unwrap();
            let live = |state: host::Ledger| {
                state
                    .into_iter()
                    .filter(|(_, row)| row["op"] == "published" || row["op"] == "created")
                    .collect::<host::Ledger>()
            };
            assert_eq!(live(after), live(before.clone()));

            // Compact again, then append. The discarded row had the highest sequence.
            assert_eq!(
                dispatch(root, &["ledger", "compact"], &mut NoDomains, &|| false)
                    .unwrap()
                    .0,
                0
            );
            let mut journal = lifecycle::Journal::open(root).unwrap();
            journal.append("input", "input/test", "created", json!({})).unwrap();
            assert_eq!(
                journal.state["input/test"]["seq"],
                expected["seq"].as_u64().unwrap() + 1
            );
            fs::remove_dir_all(root).unwrap();
        }
        assert_eq!(snapshots[0], snapshots[1]);
    }

    #[test]
    fn ledger_compact_refuses_overlapping_compaction() {
        let root = compact_fixture(2);
        let path = root.join("ledger.jsonl");
        let backup = root.join("ledger.jsonl.1");
        fs::write(&path, COMPACT_BEFORE).unwrap();
        fs::write(&backup, "previous backup").unwrap();
        fs::write(root.join("ledger.lock"), "").unwrap();
        let checks = std::cell::Cell::new(0);
        let cancelled = || {
            checks.set(checks.get() + 1);
            if checks.get() == 2 {
                let second_checks = std::cell::Cell::new(0);
                let cancel_retry = || {
                    second_checks.set(second_checks.get() + 1);
                    second_checks.get() > 1
                };
                let (exit, reply) = response(dispatch(&root, &["ledger", "compact"], &mut NoDomains, &cancel_retry));
                assert_eq!(exit, 2, "{reply}");
                assert_eq!(reply["refused_reason"], "ledger.lock is held");
                assert_eq!(fs::read_to_string(&path).unwrap(), COMPACT_BEFORE);
                assert_eq!(fs::read_to_string(&backup).unwrap(), "previous backup");
            }
            false
        };
        let (exit, reply) = response(dispatch(&root, &["ledger", "compact"], &mut NoDomains, &cancelled));
        assert_eq!(exit, 0, "{reply}");
        assert_eq!(checks.get(), 2);
        assert_eq!(fs::read_to_string(backup).unwrap(), COMPACT_BEFORE);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn ledger_compact_cancels_before_publication() {
        let root = compact_fixture(4);
        let path = root.join("ledger.jsonl");
        let backup = root.join("ledger.jsonl.1");
        fs::write(&path, COMPACT_BEFORE).unwrap();
        fs::write(&backup, "previous backup").unwrap();
        fs::write(root.join("ledger.lock"), "").unwrap();
        let checks = std::cell::Cell::new(0);
        let cancelled = || {
            checks.set(checks.get() + 1);
            checks.get() == 2
        };
        let (exit, reply) = response(dispatch(&root, &["ledger", "compact"], &mut NoDomains, &cancelled));
        assert_eq!(exit, 1, "{reply}");
        assert_eq!(reply["error"], "host command cancelled");
        assert_eq!(fs::read_to_string(path).unwrap(), COMPACT_BEFORE);
        assert_eq!(fs::read_to_string(backup).unwrap(), "previous backup");
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn ledger_compact_preserves_base_inventory_after_repeated_compaction() {
        let root = compact_fixture(5);
        let path = root.join("ledger.jsonl");
        let input = concat!(
            "{\"kind\":\"base\",\"id\":\"base/b0001\",\"op\":\"created\",\"seq\":1,\"ts\":\"2026-12-05T00:00:00Z\"}\n",
            "{\"kind\":\"base\",\"id\":\"base/b0001\",\"op\":\"published\",\"seq\":2,\"ts\":\"2026-12-05T01:00:00Z\"}\n",
        );
        fs::write(&path, input).unwrap();
        fs::write(root.join("ledger.lock"), "").unwrap();
        let expected = host::base_list(&root, input).unwrap();
        assert_eq!(expected["bases"][0]["created_utc"], "2026-12-05T00:00:00Z");
        for _ in 0..2 {
            let (exit, reply) = response(dispatch(&root, &["ledger", "compact"], &mut NoDomains, &|| false));
            assert_eq!(exit, 0, "{reply}");
            let compacted = fs::read_to_string(&path).unwrap();
            assert_eq!(host::base_list(&root, &compacted).unwrap(), expected);
            assert_eq!(host::ledger(&compacted).unwrap(), host::ledger(input).unwrap());
        }
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn ledger_compact_preserves_active_ledger_if_backup_fails() {
        let root = compact_fixture(3);
        let path = root.join("ledger.jsonl");
        fs::write(&path, COMPACT_BEFORE).unwrap();
        fs::write(root.join("ledger.lock"), "").unwrap();
        fs::create_dir(root.join("ledger.jsonl.1")).unwrap();

        let result = dispatch(&root, &["ledger", "compact"], &mut NoDomains, &|| false);
        assert!(result.unwrap_err().to_string().starts_with("publish ledger backup:"));
        assert_eq!(fs::read_to_string(path).unwrap(), COMPACT_BEFORE);
        fs::remove_dir_all(root).unwrap();
    }

    struct NoDomains;
    impl host::Commands for NoDomains {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            assert_eq!(argv, ["virsh", "list", "--all", "--name"], "unexpected command");
            Ok(Exchange {
                argv: argv.iter().map(|arg| (*arg).into()).collect(),
                exit: Some(0),
                stdout: Some(String::new()),
                ..Exchange::default()
            })
        }
    }

    // Adapted from the independent reviewer's probe. Both subprocesses use the
    // real directory exchange, with a rendezvous before the stale helper runs.
    #[cfg(target_os = "linux")]
    #[test]
    fn snapshot_retry_fences_late_exchange_and_verifies_active_files() {
        use std::{os::unix::process::CommandExt, process::Command, time::Instant};

        const TEST: &str = "host::tests::snapshot_retry_fences_late_exchange_and_verifies_active_files";
        const MEMBERS: [&str; 4] = ["disk.qcow2", "work.qcow2", "nvram.fd", "tpm-state/persistent"];
        let key = "a".repeat(64);

        fn wait_for_file(path: &Path) -> bool {
            let deadline = Instant::now() + Duration::from_secs(10);
            while Instant::now() < deadline {
                if path.exists() {
                    return true;
                }
                std::thread::sleep(Duration::from_millis(10));
            }
            false
        }

        fn exchange(stage: &Path, slot: &Path) -> io::Result<bool> {
            Command::new("mv")
                .args(["--exchange", "--no-copy", "-T", "--"])
                .arg(stage)
                .arg(slot)
                .status()
                .map(|status| status.success())
        }

        struct Probe<'a> {
            root: &'a Path,
            phase: &'a str,
            stage: Option<PathBuf>,
        }

        impl host::Commands for Probe<'_> {
            fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
                let stdout = match argv {
                    ["virsh", "list", "--all", "--name"]
                    | ["systemctl", "stop" | "reset-failed", "vgpu-round-c01-tpm"] => "",
                    ["virsh", "domstate", "vgpu-round-c01"] => "shut off",
                    ["cp", ..] => {
                        assert!(Command::new("cp").args(&argv[1..]).status()?.success());
                        ""
                    }
                    ["mv", "--exchange", "--no-copy", "-T", "--", stage, slot] => {
                        let (stage, slot) = (Path::new(stage), Path::new(slot));
                        self.stage = Some(stage.to_owned());
                        if self.phase == "interrupted" {
                            let mut helper = Command::new(std::env::current_exe()?)
                                .args(["--exact", TEST])
                                .env("ROUNDS_SNAPSHOT_HELPER_STAGE", stage)
                                .env("ROUNDS_SNAPSHOT_TEST_ROOT", self.root)
                                .process_group(0)
                                .spawn()?;
                            helper.wait()?;
                            panic!("interrupted parent survived");
                        }
                        if self.phase == "retry" {
                            fs::write(self.root.join("helper-go"), b"")?;
                            assert!(wait_for_file(&self.root.join("helper-done")));
                        }
                        assert!(exchange(stage, slot)?);
                        if self.phase == "wrong-active-files" {
                            assert!(exchange(stage, slot)?);
                        }
                        ""
                    }
                    _ => return Err(io::Error::other(format!("admission probe reached: {argv:?}"))),
                };
                Ok(Exchange {
                    exit: Some(0),
                    stdout: Some(stdout.into()),
                    ..Exchange::default()
                })
            }
        }

        let slot_dir = |root: &Path| root.join("slots/c01");
        let run = |root: &Path, action, phase| {
            let mut probe = Probe {
                root,
                phase,
                stage: None,
            };
            let result = dispatch(root, &["snapshot", action, "c01", &key], &mut probe, &|| false);
            (result, probe.stage)
        };

        if let Some(root) = std::env::var_os("ROUNDS_SNAPSHOT_TEST_ROOT") {
            let root = PathBuf::from(root);
            if let Some(stage) = std::env::var_os("ROUNDS_SNAPSHOT_HELPER_STAGE") {
                let stage = PathBuf::from(stage);
                fs::write(root.join("helper-ready"), stage.as_os_str().as_encoded_bytes()).unwrap();
                assert!(wait_for_file(&root.join("helper-go")));
                let swapped = exchange(&stage, &slot_dir(&root)).unwrap();
                fs::write(root.join("helper-done"), if swapped { b"yes" } else { b"no " }).unwrap();
            } else {
                let result = run(&root, "restore", "interrupted").0;
                panic!("restore returned before parent was killed: {result:?}");
            }
            return;
        }

        let (root, _) = gc_fixture("snapshot-retry");
        let slot = slot_dir(&root);
        fs::create_dir_all(slot.join("tpm-state")).unwrap();
        fs::create_dir_all(root.join("bases/b0003")).unwrap();
        let mut ledger = lifecycle::Journal::open(&root).unwrap();
        ledger.append("base", "base/b0003", "published", json!({})).unwrap();
        ledger
            .append("child", "child/rounds/c01", "created", json!({"base":"base/b0003"}))
            .unwrap();
        drop(ledger);
        fs::write(slot.join("slot.json"), b"{}").unwrap();
        let write_state = |bytes: &[u8]| {
            for member in MEMBERS {
                fs::write(slot.join(member), bytes).unwrap();
            }
        };
        let read_state = || MEMBERS.map(|member| fs::read(slot.join(member)).unwrap());
        let installed = || MEMBERS.map(|_| b"installed".to_vec());
        let guarded =
            || lifecycle::Journal::open(&root).unwrap().state["child/rounds/c01"]["restoring_snapshot"] == true;

        write_state(b"installed");
        assert_eq!(run(&root, "create", "").0.unwrap().1["found"], true);
        write_state(b"old");
        let mut parent = Command::new(std::env::current_exe().unwrap())
            .args(["--exact", TEST])
            .env("ROUNDS_SNAPSHOT_TEST_ROOT", &root)
            .spawn()
            .unwrap();
        let ready = root.join("helper-ready");
        let reached = wait_for_file(&ready);
        let kill = parent.kill();
        let status = parent.wait().unwrap();
        assert!(reached, "no helper before restore parent exited: {status}");
        kill.unwrap();
        assert!(!status.success());
        assert!(guarded());
        let old_stage = PathBuf::from(fs::read_to_string(ready).unwrap());
        let (retry, retry_stage) = run(&root, "restore", "retry");
        // Even when the post-exchange guard catches the corruption, a retry
        // must never offer the previous helper its old pathname again.
        assert_ne!(
            retry_stage.as_deref(),
            Some(old_stage.as_path()),
            "retry reused staging path"
        );
        match retry {
            Ok((0, value)) => {
                assert_eq!(value["found"], true);
                assert_eq!(read_state(), installed());
                assert!(!guarded());
            }
            Err(_) => assert!(guarded()),
            other => panic!("unexpected retry response: {other:?}"),
        }
        assert_eq!(fs::read(root.join("helper-done")).unwrap(), b"no ");

        write_state(b"old");
        let result = run(&root, "restore", "wrong-active-files").0;
        assert!(result.unwrap_err().to_string().contains("checksum"));
        assert!(guarded());
        assert_eq!(run(&root, "restore", "").0.unwrap().1["found"], true);
        assert_eq!(read_state(), installed());
        assert!(!guarded());
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn host_start_refuses_interrupted_snapshot_restore() {
        let (root, _) = gc_fixture("interrupted-restore");
        let slot = root.join("slots/c01");
        fs::create_dir_all(&slot).unwrap();
        fs::write(slot.join("slot.json"), "{}").unwrap();
        lifecycle::Journal::open(&root)
            .unwrap()
            .append(
                "child",
                "child/rounds/c01",
                "created",
                json!({"restoring_snapshot": true}),
            )
            .unwrap();
        let stale = slot.with_extension(format!("snapshot-restore-{}", "a".repeat(32)));
        fs::create_dir(&stale).unwrap();
        let other_slot = slot.with_file_name(format!("c02.snapshot-restore-{}", "a".repeat(32)));
        fs::create_dir(&other_slot).unwrap();
        let result = dispatch(&root, &["child", "start", "c01"], &mut NoDomains, &|| false);
        assert!(!stale.exists());
        assert!(other_slot.is_dir());
        fs::remove_dir_all(&root).unwrap();
        let error = result.unwrap_err();
        assert_eq!(error.to_string(), "child snapshot restore is incomplete");
        assert_eq!(response(Err(error)).0, 2);
    }

    #[test]
    fn host_gc_text_lists_runner_only_json_plan() {
        let (root, _) = gc_fixture("text");
        let (exit, reply) = response(dispatch(&root, &["gc"], &mut NoDomains, &|| false));
        fs::remove_dir_all(&root).unwrap();

        assert_eq!(exit, 0);
        let wire: Value = serde_json::from_str(&reply.to_string()).unwrap();
        let data = &wire["data"];
        assert_eq!(
            data["removals"],
            json!([{
                "id": "input/runner/tool-1",
                "reason": "no pending build names runner input",
            }])
        );
        let actions = data["actions"].as_array().unwrap();
        assert!(actions.is_empty());
        assert_eq!(data["dry_run"], true);
        let removal = &data["removals"][0];
        let id = removal["id"].as_str().unwrap();
        let reason = removal["reason"].as_str().unwrap();
        assert_eq!(
            gc_text(data, actions),
            [format!("remove {id}: {reason}"), "dry run; pass --apply to act".into()]
        );
    }

    #[test]
    #[ignore = "requires a private mount namespace"]
    fn host_gc_dry_run_on_read_only_bind() {
        use std::process::Command;

        let outer = std::env::var_os("ROUNDS_TEST_OUTER_MNT_NS").expect("record the outer mount namespace");
        assert_ne!(fs::read_link("/proc/self/ns/mnt").unwrap(), PathBuf::from(outer));
        let (root, body) = gc_fixture("read-only");
        assert!(
            Command::new("/usr/bin/mount")
                .arg("--bind")
                .arg(&root)
                .arg(&root)
                .status()
                .unwrap()
                .success()
        );
        let remount = Command::new("/usr/bin/mount")
            .args(["-o", "remount,bind,ro"])
            .arg(&root)
            .status()
            .unwrap();
        let result = remount.success().then(|| {
            // A read-only filesystem may still support an exclusive flock.
            let reader = fs::File::open(root.join("ledger.lock")).unwrap();
            reader.try_lock_shared().unwrap();
            let start = std::time::Instant::now();
            dispatch(&root, &["gc"], &mut NoDomains, &|| {
                start.elapsed() > Duration::from_secs(1)
            })
        });
        assert!(Command::new("/usr/bin/umount").arg(&root).status().unwrap().success());
        let ledger = fs::read_to_string(root.join("ledger.jsonl")).unwrap();
        let lock = fs::read(root.join("ledger.lock")).unwrap();
        let runner = fs::read(root.join("inputs/runner/tool-1/rounds-runner.exe")).unwrap();
        fs::remove_dir_all(&root).unwrap();

        let (exit, plan) = result
            .expect("read-only remount failed")
            .expect("dry run must work on a read-only host root");
        assert_eq!(exit, 0);
        assert_eq!(plan["removals"][0]["id"], "input/runner/tool-1");
        assert_eq!(ledger, body);
        assert_eq!(lock, b"");
        assert_eq!(runner, b"runner");
    }

    struct Running {
        state: &'static str,
        xml: &'static str,
        backing: Option<PathBuf>,
        mutations: Vec<Vec<String>>,
    }

    impl Commands for Running {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            let stdout = match argv {
                ["virsh", "domstate", "vgpu-round-c01"] => self.state,
                ["virsh", "dumpxml", "--inactive", "vgpu-round-c01"] => self.xml,
                ["qemu-img", "info", "-U", "--output=json", path] => {
                    let parent = self
                        .backing
                        .as_ref()
                        .unwrap()
                        .join(Path::new(path).file_name().unwrap());
                    return Ok(Exchange {
                        exit: Some(0),
                        stdout: Some(json!({"full-backing-filename": parent}).to_string()),
                        ..Exchange::default()
                    });
                }
                ["journalctl", ..] => "",
                ["virsh", "destroy", "vgpu-round-c01"] => {
                    self.state = "shut off";
                    self.mutations
                        .push(argv.iter().map(|operand| (*operand).to_owned()).collect());
                    ""
                }
                ["systemctl", "stop" | "reset-failed", "vgpu-round-c01-tpm"] => {
                    assert_eq!(self.state, "shut off");
                    self.mutations
                        .push(argv.iter().map(|operand| (*operand).to_owned()).collect());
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
    fn test_child_stop_hard_powers_off_at_once_and_keeps_the_disks() {
        let root = std::env::temp_dir().join(format!("pt39-hard-stop-{}", std::process::id()));
        let slot = root.join("slots/c01");
        fs::create_dir_all(&slot).unwrap();
        fs::write(slot.join("slot.json"), "{}").unwrap();
        fs::write(slot.join("disk.qcow2"), b"retained disk").unwrap();
        fs::write(root.join("ledger.lock"), b"").unwrap();
        fs::write(
            root.join("ledger.jsonl"),
            r#"{"id":"custody/rounds","kind":"custody","op":"created","seq":1}"#,
        )
        .unwrap();
        let mut commands = Running {
            state: "running",
            xml: "<domain/>",
            backing: None,
            mutations: Vec::new(),
        };
        let observed: [Vec<Vec<String>>; 3] =
            serde_json::from_str(include_str!("../../../tests/fixtures/host/pt39-hard-stop.json")).unwrap();
        let conflict = dispatch(
            &root,
            &["child", "stop", "c01", "--hard", "--require-clean"],
            &mut commands,
            &|| false,
        );
        assert_eq!(conflict.unwrap_err().kind(), io::ErrorKind::InvalidInput);
        assert_eq!(std::mem::take(&mut commands.mutations), observed[0]);
        for expected in &observed[1..] {
            let (exit, _) = dispatch(&root, &["child", "stop", "c01", "--hard"], &mut commands, &|| false).unwrap();
            assert_eq!(exit, 0);
            assert_eq!(commands.state, "shut off");
            assert_eq!(&std::mem::take(&mut commands.mutations), expected);
            assert_eq!(fs::read(slot.join("disk.qcow2")).unwrap(), b"retained disk");
        }
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn test_child_replacement_rejected_at_mutation() {
        let root = std::env::temp_dir().join(format!("pt18-child-replacement-{}", std::process::id()));
        let slot = root.join("slots/c01");
        fs::create_dir_all(&slot).unwrap();
        fs::write(slot.join("slot.json"), "{}").unwrap();
        fs::write(slot.join("disk.qcow2"), b"retained disk").unwrap();
        let ledger = root.join("ledger.jsonl");
        fs::write(root.join("ledger.lock"), b"").unwrap();
        let fixture: Value =
            serde_json::from_str(include_str!("../../../tests/fixtures/host/pt18-c503-legacy-fake.json")).unwrap();
        let recording = &fixture["replacement"];
        assert_eq!(recording["before"]["state"], "running");
        assert_eq!(recording["calls_before"], recording["calls_after"]);
        let base = root.join("bases/b0001");
        fs::create_dir_all(&base).unwrap();
        let published = json!({"id":"base/b0001","kind":"base","op":"published","seq":2,"path":base});
        fs::write(
            root.join("config.json"),
            json!({"slots":{"c01":{"mdev":"fixture"}}}).to_string(),
        )
        .unwrap();
        let initial_seq = &recording["before"]["child_sequence"];
        let replacement_seq = &recording["after"]["child_sequence"];
        let child = |seq: &Value| json!({"id":"child/rounds/c01","kind":"child","op":"created","seq":seq,"base":"base/b0001","ts":"2026-12-05T00:00:00Z"});
        let custody = json!({"id":"custody/rounds","kind":"custody","op":"created","seq":1});
        let body = format!("{custody}\n{published}\n{}\n", child(initial_seq));
        fs::write(&ledger, &body).unwrap();
        let mut commands = Running {
            state: "running",
            xml: "<domain/>",
            backing: Some(base),
            mutations: Vec::new(),
        };
        let status = ["child", "status", "c01"];
        let stop = ["child", "stop", "c01", "--hard"];
        let (_, baseline) = guarded_dispatch(&root, &status, &mut commands, &|| false, None).unwrap();
        let baseline = baseline["edi_fingerprint"].as_str().unwrap();
        // The legacy broker fake advances only child_sequence before clean.
        fs::write(&ledger, format!("{body}{}\n", child(replacement_seq))).unwrap();
        let (exit, refused) = guarded_dispatch(&root, &stop, &mut commands, &|| false, Some(baseline)).unwrap();
        assert_eq!(exit, 2);
        assert!(commands.mutations.is_empty());
        assert_eq!(refused["refused_reason"], "foreign-change");
        assert_eq!(refused["foreign_change"]["expected"], baseline);
        let observed = refused["foreign_change"]["observed"].as_str().unwrap();
        let mut observed_fields: Value = serde_json::from_str(observed).unwrap();
        assert_eq!(&observed_fields["child_seq"], replacement_seq);
        observed_fields["child_seq"] = initial_seq.clone();
        assert_eq!(observed_fields, serde_json::from_str::<Value>(baseline).unwrap());

        let (exit, stopped) = guarded_dispatch(&root, &stop, &mut commands, &|| false, Some(observed)).unwrap();
        assert_eq!(exit, 0);
        let after = stopped["edi_fingerprint"].as_str().unwrap();
        assert_eq!(after, observed);
        let (exit, _) = guarded_dispatch(&root, &status, &mut commands, &|| false, Some(after)).unwrap();
        assert_eq!(exit, 0);
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn child_fingerprint_allows_guest_write() {
        replay_child_identity(
            "write",
            |disk, _| {
                fs::write(disk, b"guest wrote more data").unwrap();
            },
            false,
        );
    }

    #[test]
    fn child_fingerprint_allows_planned_shutdown() {
        replay_child_identity("shutdown", |_, commands| commands.state = "shut off", false);
    }

    #[test]
    fn child_fingerprint_rejects_replaced_overlay() {
        replay_child_identity(
            "overlay",
            |disk, _| {
                let replacement = disk.with_extension("replacement");
                fs::write(&replacement, fs::read(disk).unwrap()).unwrap();
                fs::rename(replacement, disk).unwrap();
            },
            true,
        );
    }

    #[test]
    fn child_fingerprint_rejects_wrong_backing() {
        replay_child_identity(
            "backing",
            |_, commands| {
                commands.backing.as_mut().unwrap().set_file_name("b0002");
            },
            true,
        );
    }

    #[test]
    fn child_fingerprint_rejects_changed_inactive_xml() {
        replay_child_identity("xml", |_, commands| commands.xml = "<domain id='2'/>", true);
    }

    fn replay_child_identity(case: &str, change: impl FnOnce(&Path, &mut Running), foreign: bool) {
        let root = std::env::temp_dir().join(format!("pt18-child-{case}-{}", std::process::id()));
        let slot = root.join("slots/c01");
        let base = root.join("bases/b0001");
        fs::create_dir_all(&slot).unwrap();
        fs::create_dir_all(&base).unwrap();
        fs::write(slot.join("slot.json"), "{}").unwrap();
        fs::write(root.join("ledger.lock"), b"").unwrap();
        let disk = slot.join("disk.qcow2");
        fs::write(&disk, b"disk").unwrap();
        fs::write(slot.join("work.qcow2"), b"work").unwrap();
        let published = json!({"id":"base/b0001","kind":"base","op":"published","seq":2,"path":base});
        fs::write(
            root.join("ledger.jsonl"),
            format!(
                concat!(
                    r#"{{"id":"custody/rounds","kind":"custody","op":"created","seq":1}}"#,
                    "\n{}\n",
                    r#"{{"id":"child/rounds/c01","kind":"child","op":"created","seq":3,"base":"base/b0001"}}"#,
                    "\n"
                ),
                published
            ),
        )
        .unwrap();
        let mut commands = Running {
            state: "running",
            xml: "<domain/>",
            backing: Some(base),
            mutations: Vec::new(),
        };
        let status = ["child", "status", "c01"];
        let (exit, baseline) = guarded_dispatch(&root, &status, &mut commands, &|| false, None).unwrap();
        assert_eq!(exit, 0);
        let baseline = baseline["edi_fingerprint"].as_str().unwrap();
        change(&disk, &mut commands);
        let (exit, result) = guarded_dispatch(&root, &status, &mut commands, &|| false, Some(baseline)).unwrap();
        assert_eq!(exit, if foreign { 2 } else { 0 });
        if foreign {
            assert_eq!(result["refused_reason"], "foreign-change");
            assert_eq!(result["foreign_change"]["expected"], baseline);
            assert_ne!(result["foreign_change"]["observed"], baseline);
        } else {
            assert_eq!(result["edi_fingerprint"], baseline);
            assert_eq!(result["domain_state"], commands.state);
        }
        if case == "backing" {
            let (exit, result) = guarded_dispatch(&root, &status, &mut commands, &|| false, None).unwrap();
            assert_eq!(exit, 2);
            assert_eq!(result["refused_reason"], "foreign-change");
        }
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn test_unledgered_slot_domain_is_reported() {
        struct Unledgered;

        impl Commands for Unledgered {
            fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
                let stdout = match argv {
                    ["virsh", "list", "--all", "--name"] => "vgpu-round-c07",
                    ["virsh", "domstate", "vgpu-round-c07"] => "shut off",
                    _ => panic!("unexpected command {argv:?}"),
                };
                Ok(Exchange {
                    exit: Some(0),
                    stdout: Some(stdout.into()),
                    ..Exchange::default()
                })
            }
        }

        let root = std::env::temp_dir().join(format!("pt39-audit-{}", std::process::id()));
        fs::create_dir_all(&root).unwrap();
        fs::write(root.join("config.json"), r#"{"budget_gib":1}"#).unwrap();
        fs::write(root.join("ledger.jsonl"), "").unwrap();
        let (exit, report) = dispatch(&root, &["audit"], &mut Unledgered, &|| false).unwrap();
        let expected = include_str!("../../../tests/fixtures/host/pt39-audit.txt")
            .lines()
            .next()
            .unwrap();
        assert_eq!(exit, 1);
        assert_eq!(report["findings"], json!([expected]));
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn test_orphans_are_reported_not_removed() {
        let root = std::env::temp_dir().join(format!("pt39-orphans-{}", std::process::id()));
        let slot = root.join("slots/c01");
        fs::create_dir_all(&slot).unwrap();
        fs::write(root.join("config.json"), r#"{"budget_gib":1}"#).unwrap();
        fs::write(root.join("ledger.lock"), "").unwrap();
        fs::write(slot.join("slot.json"), "{}").unwrap();
        fs::write(
            root.join("ledger.jsonl"),
            format!(
                "{}\n{}\n",
                json!({"id":"custody/rounds","kind":"custody","op":"created","seq":1}),
                json!({"id":"slot/c01","kind":"slot","op":"created","seq":2,"path":slot.join("slot.json")}),
            ),
        )
        .unwrap();
        let paths: Vec<_> = include_str!("../../../tests/fixtures/host/pt39-audit.txt")
            .lines()
            .filter_map(|line| line.strip_prefix("orphan: "))
            .map(|path| root.join(path))
            .collect();
        for path in &paths {
            fs::write(path, b"orphan").unwrap();
        }

        struct NoDomains;
        impl Commands for NoDomains {
            fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
                assert_eq!(argv, ["virsh", "list", "--all", "--name"]);
                Ok(Exchange {
                    exit: Some(0),
                    stdout: Some(String::new()),
                    ..Exchange::default()
                })
            }
        }

        let (exit, report) = dispatch(&root, &["audit"], &mut NoDomains, &|| false).unwrap();
        let (gc, _) = dispatch(&root, &["gc", "--apply"], &mut NoDomains, &|| false).unwrap();
        assert_eq!(exit, 1);
        assert_eq!(gc, 0);
        let expected: Vec<_> = paths.iter().map(|path| format!("orphan: {}", path.display())).collect();
        assert_eq!(report["findings"], json!(expected));
        for path in paths {
            assert_eq!(fs::read(path).unwrap(), b"orphan");
        }
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn host_cli_status_and_mutation_refusal() {
        let root = std::env::temp_dir().join(format!("pt18-host-cli-{}", std::process::id()));
        fs::create_dir_all(root.join("slots/c04")).unwrap();
        fs::write(root.join("slots/c04/slot.json"), "{}").unwrap();
        fs::write(
            root.join("ledger.jsonl"),
            r#"{"id":"child/r0010/c04","kind":"child","op":"created"}"#,
        )
        .unwrap();
        let mut domains = Domains;
        let child = dispatch(&root, &["child", "status", "c04"], &mut domains, &|| false).unwrap();
        let status = dispatch(&root, &["status"], &mut domains, &|| false).unwrap();
        let refusal = dispatch(&root, &["child", "start", "c04"], &mut domains, &|| false).unwrap();
        let unknown = dispatch(&root, &["child", "status", "c99"], &mut domains, &|| false);
        let job = "child-20261204T161500Z-12345678";
        let invalid_id = dispatch(
            &root,
            &["child", "start", "c04", "--job", "invalid", "--attempt", "1"],
            &mut domains,
            &|| false,
        )
        .unwrap_err();
        let invalid_attempt = dispatch(
            &root,
            &["child", "start", "c04", "--job", job, "--attempt", "4"],
            &mut domains,
            &|| false,
        )
        .unwrap_err();
        assert_eq!(invalid_id.kind(), io::ErrorKind::PermissionDenied);
        assert_eq!(invalid_attempt.kind(), io::ErrorKind::InvalidInput);
        fs::write(
            root.join("ledger.jsonl"),
            "{\"id\":\"custody/rounds\",\"kind\":\"custody\",\"op\":\"created\",\"seq\":1,\"agent\":\"coordinator\"}\n",
        )
        .unwrap();
        let stop = dispatch(&root, &["child", "stop", "c04", "--hard"], &mut domains, &|| false).unwrap();
        fs::remove_dir_all(&root).unwrap();
        assert_eq!(stop.0, 0);
        assert!(stop.1["message"].as_str().unwrap().contains("powered off (hard)"));
        assert_eq!(child.0, 0);
        assert_eq!(child.1["child"]["id"], "child/r0010/c04");
        assert_eq!(child.1["domain_state"], "shut off");
        assert_eq!(status.0, 0);
        assert_eq!(status.1["slots"].as_array().unwrap().len(), 5);
        assert_eq!(status.1["slots"][4], child.1);
        assert_eq!(
            refusal,
            (2, json!({"refused_reason":"custody not taken (10.2)","admission":null}))
        );
        assert_eq!(unknown.unwrap_err().kind(), io::ErrorKind::Other);
    }
}

#[cfg(test)]
pub(crate) fn start_wire_fixture(outcome: io::Result<host::StartOutcome>) -> rounds_core::base::build::HostReply {
    let (exit, reply) = response(start_response(outcome, "child/rounds/c04", Value::Null, &|| false));
    let decoded: rounds_core::base::build::HostReply =
        serde_json::from_slice(&serde_json::to_vec(&reply).unwrap()).unwrap();
    assert_eq!(decoded.exit, exit);
    decoded
}

#[cfg(test)]
mod start_tests {
    use super::*;
    use rounds_core::exchange::Exchange;

    #[derive(Default)]
    struct Boot {
        started: bool,
        state: &'static str,
        reason: &'static str,
        fault: &'static str,
        destroyed: bool,
        confirmed_off: bool,
        stopped_tpm: bool,
        pings: usize,
    }

    impl Commands for Boot {
        fn run_with_timeout(&mut self, argv: &[&str], timeout: Duration) -> io::Result<Exchange> {
            if self.fault == "ready" && argv[1] == "qemu-agent-command" {
                assert_eq!(argv[4], "1");
                assert!(timeout > Duration::ZERO && timeout <= Duration::from_secs(1));
            }
            self.run(argv)
        }

        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            let (exit, stdout) = match argv {
                ["virsh", "list", ..] => (0, ""),
                ["virsh", "domstate", _, "--reason"] => (0, self.reason),
                ["virsh", "domstate", _] if self.destroyed && self.fault != "confirm" => {
                    self.confirmed_off = true;
                    (0, "shut off")
                }
                ["virsh", "domstate", _] if self.started => (0, self.state),
                ["virsh", "domstate", _] => (0, "shut off"),
                ["virsh", "start", _] => {
                    self.started = true;
                    (i32::from(matches!(self.fault, "rename" | "remove")), "")
                }
                ["virsh", "qemu-agent-command", ..] => {
                    self.pings += 1;
                    if self.fault == "ready" {
                        (0, r#"{"return":{}}"#)
                    } else {
                        (1, "")
                    }
                }
                ["virsh", "destroy", _] => {
                    self.destroyed = self.fault != "destroy";
                    (i32::from(!self.destroyed), "")
                }
                ["virsh", "screenshot", _, pending] => {
                    let pending = Path::new(pending);
                    if self.fault == "rename" {
                        fs::write(pending, b"shot")?;
                        fs::create_dir(pending.with_file_name("screenshot.png"))?;
                        (0, "image/png")
                    } else {
                        fs::create_dir(pending)?;
                        (1, "")
                    }
                }
                ["systemctl", "stop", _] => {
                    assert!(self.state == "shut off" || self.confirmed_off);
                    self.stopped_tpm = true;
                    (0, "")
                }
                ["systemctl", "is-active", ..] | ["systemctl", "reset-failed", _] => (0, ""),
                _ => panic!("unexpected command {argv:?}"),
            };
            Ok(Exchange {
                exit: Some(exit),
                stdout: Some(stdout.into()),
                ..Exchange::default()
            })
        }
    }

    fn boot(commands: &mut Boot, root: &Path, timeout: Duration) -> io::Result<host::StartOutcome> {
        host::start_child(
            commands,
            &host::StartConfig {
                slot: "c04",
                root,
                mdev: "unused",
                swtpm_root: root,
                agent_timeout: timeout,
            },
            |_| panic!("TPM is already active"),
            |wait| assert!(wait <= Duration::from_secs(2)),
        )
    }

    #[test]
    fn one_second_readiness_budget_pings_the_agent() {
        let mut commands = Boot {
            state: "running",
            fault: "ready",
            ..Boot::default()
        };
        let reply = start_wire_fixture(boot(&mut commands, Path::new("/fixture"), Duration::from_secs(1)));
        assert_eq!(commands.pings, 1);
        assert_eq!(reply.exit, 0);
    }

    #[test]
    fn expected_pause_cleanup_is_reported_by_host() {
        for (state, reason, fault, cleanup) in [
            ("paused", "paused (I/O error)", "", "destroyed"),
            ("paused", "paused (crashed)", "", "destroyed"),
            ("paused", "paused (unknown)", "", "destroyed"),
            ("crashed", "crashed (panicked)", "", "destroyed"),
            ("paused", "paused (user)", "", "left"),
            ("paused", "paused (crashed)", "destroy", "failed"),
            ("paused", "paused (crashed)", "confirm", "left"),
        ] {
            let mut commands = Boot {
                state,
                reason,
                fault,
                ..Boot::default()
            };
            let reply = start_wire_fixture(boot(&mut commands, Path::new("/fixture"), Duration::from_secs(5)));
            assert_eq!(reply.exit, 1);
            assert_eq!(reply.data["start"]["cleanup"], cleanup, "{reason}, {fault}");
            assert_eq!(reply.data["start"]["reason"], reason);
            assert_eq!(commands.stopped_tpm, cleanup == "destroyed");
            if cleanup == "destroyed" {
                assert_eq!(reply.data["start"]["settled_state"], "shut off");
            }
        }
    }

    #[test]
    fn screenshot_filesystem_errors_preserve_failed_start_reply() {
        for (fault, detail) in [("rename", "rename screenshot"), ("remove", "remove partial screenshot")] {
            let (root, _) = super::tests::gc_fixture(fault);
            let mut commands = Boot {
                state: "running",
                reason: "running (booted)",
                fault,
                ..Boot::default()
            };
            let outcome = boot(&mut commands, &root, Duration::from_secs(5));
            let (exit, reply) = response(start_response_with_capture(
                outcome,
                "child/rounds/c04",
                Value::Null,
                &|| false,
                |start| capture_start(&root, &mut commands, "job", "c04", "1", start),
            ));
            fs::remove_dir_all(&root).unwrap();
            assert_eq!(exit, 1);
            assert_eq!(reply["data"]["start"]["cleanup"], "kept-running");
            assert_eq!(reply["data"]["start"]["failure_kind"], "command");
            assert!(reply["error"].as_str().unwrap().contains(r#""virsh", "start""#));
            assert!(
                reply["data"]["start"]["screenshot_error"]
                    .as_str()
                    .unwrap()
                    .contains(detail)
            );
            assert!(reply["data"]["start"]["screenshot"].is_null());
        }
    }

    #[test]
    fn host_cli_json_reports_running_timeout_and_crashed_boot() {
        for (state, timeout, cleanup, reason) in [
            ("running", Duration::ZERO, "kept-running", Value::Null),
            (
                "shut off",
                Duration::from_secs(5),
                "tpm-stopped",
                json!("shut off (crashed)"),
            ),
        ] {
            let mut commands = Boot {
                state,
                reason: "shut off (crashed)",
                ..Boot::default()
            };
            let outcome = boot(&mut commands, Path::new("/fixture"), timeout);
            let (exit, reply) = response(start_response(outcome, "child/rounds/c04", Value::Null, &|| false));
            let reply: Value = serde_json::from_str(&reply.to_string()).unwrap();
            assert_eq!(exit, 1);
            assert_eq!(reply["exit"], 1);
            assert_eq!(reply["data"]["start"]["cleanup"], cleanup);
            assert_eq!(
                reply["data"]["start"]["failure_kind"],
                if timeout.is_zero() {
                    "readiness-deadline"
                } else {
                    "command"
                }
            );
            assert_eq!(reply["data"]["start"]["settled_state"], state);
            assert_eq!(reply["data"]["start"]["reason"], reason);
            assert_eq!(commands.stopped_tpm, state == "shut off");
        }
    }
}

#[cfg(test)]
#[path = "host_base_replay.rs"]
mod base_replay;
