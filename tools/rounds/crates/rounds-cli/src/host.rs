use rounds_core::host::{self, Commands, Live, lifecycle};
use serde_json::{Value, json};
use std::ffi::OsString;
use std::io::{BufRead, Read};
use std::path::{Path, PathBuf};
use std::sync::{
    Arc,
    atomic::{AtomicBool, Ordering},
};
use std::time::Duration;
use std::{fs, io};

pub fn run(args: &[OsString], json_mode: bool) -> u8 {
    let root = Path::new("/mnt/vgpu");
    // `host runner <slot>` (PT-19-8) relays the runner session over stdin and
    // stdout, so it is handled before operand parsing and never reads its
    // argv from stdin.
    if let [command, slot] = args
        && command == "runner"
    {
        let slot = slot.to_str().unwrap_or_default();
        if json_mode || !host::SLOTS[1..].contains(&slot) {
            return 64;
        }
        return match run_relay(root, slot) {
            Ok(()) => 0,
            Err(error) => {
                eprintln!("runner: {error}");
                if error.kind() == io::ErrorKind::PermissionDenied {
                    2
                } else {
                    1
                }
            }
        };
    }
    let mut input = io::stdin().lock();
    let result = operands(args, &mut input).and_then(|operands| {
        let args: Vec<_> = operands.iter().map(String::as_str).collect();
        if let ["put", path, size, digest] = args.as_slice() {
            return transfer_put(root, path, size, digest, &mut input);
        }
        drop(input);
        let cancelled = Arc::new(AtomicBool::new(false));
        if matches!(
            args.as_slice(),
            ["child", "start" | "stop" | "reset" | "release", ..]
                | ["gc", "--apply"]
                | ["custody", "take", ..]
                | ["base", "build", ..]
                | ["slot", "define", ..]
                | ["snapshot", "create" | "restore" | "remove", ..]
        ) {
            let cancelled = Arc::clone(&cancelled);
            std::thread::spawn(move || {
                let _ = io::copy(&mut io::stdin().lock(), &mut io::sink());
                cancelled.store(true, Ordering::Release);
            });
        }
        let cancelled = || cancelled.load(Ordering::Acquire);
        dispatch(root, &args, &mut Live, &cancelled)
    });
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
    } else {
        println!("{data}");
    }
    exit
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

fn run_relay(root: &Path, slot: &str) -> io::Result<()> {
    let (_lock, socket) = host::runner_socket(root, &mut Live, slot)?;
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

fn operands(args: &[OsString], input: &mut impl BufRead) -> io::Result<Vec<String>> {
    if args == ["--stdin-argv"] {
        let mut line = Vec::new();
        input.take(1 << 20).read_until(b'\n', &mut line)?;
        return serde_json::from_slice(&line).map_err(|error| io::Error::new(io::ErrorKind::InvalidInput, error));
    }
    args.iter()
        .map(|arg| {
            arg.clone()
                .into_string()
                .map_err(|_| io::Error::new(io::ErrorKind::InvalidInput, "host arguments must be UTF-8"))
        })
        .collect()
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
    match args {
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
                    let actions = lifecycle::gc_builds(&mut commands, root, &mut journal, true)?;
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
                    let actions = lifecycle::plan_gc_builds(&mut commands, root)?;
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
            let _slot = lifecycle::lock(&dir.join("slot.json"), timeout, cancelled)?;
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
        ["child", "status", slot] if host::SLOTS.contains(slot) => {
            let lock_slot = if *slot == "c00" { "c01" } else { slot };
            let dir = lifecycle::slot_dir(root, lock_slot)?;
            let _slot = lifecycle::lock(&dir.join("slot.json"), Duration::from_secs(30), cancelled)?;
            host::status(commands, &lifecycle::read_state(root)?, slot).map(|status| (0, json!(status)))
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
            child(root, commands, cancelled, slot, action, options)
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
            host::publish_base(root, &mut lifecycle::Journal::open(root)?, id)?;
            Ok((0, json!({"message":format!("published {id}")})))
        }
        ["slot", "define", "--slot", slot, "--job", job] => {
            host::slot_define_argv(slot, job)?;
            let limit = Duration::from_secs(120);
            let dir = lifecycle::slot_dir(root, slot)?;
            let _slot = lifecycle::lock(&dir.join("slot.json"), limit, cancelled)?;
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
            let data = fs::read_to_string(real)?;
            Ok((
                0,
                json!({"sha256":rounds_core::sha256(data.as_bytes())?,"contents":data}),
            ))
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

fn child(
    root: &Path,
    commands: &mut impl Commands,
    cancelled: &impl Fn() -> bool,
    slot: &str,
    action: &str,
    options: &[&str],
) -> io::Result<(u8, Value)> {
    let usage = || io::Error::new(io::ErrorKind::InvalidInput, "invalid host child arguments");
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
    let limit = match action {
        "start" => 1080,
        "reset" if !options.is_empty() => 1380,
        "release" => 120,
        "stop" if options == ["--hard"] => 120,
        _ => 300,
    };
    let timeout = Duration::from_secs(limit);
    let dir = lifecycle::slot_dir(root, slot)?;
    let _slot = lifecycle::lock(&dir.join("slot.json"), timeout, cancelled)?;
    let mut commands = Cancellable {
        commands,
        cancelled,
        start_lock: None,
    };
    if action == "stop" {
        let message = if options == ["--hard"] {
            lifecycle::discard_boot(&mut commands, slot)?;
            if host::status(&mut commands, &host::Ledger::new(), slot)?.domain_state != "shut off" {
                return Err(io::Error::other("domain is still active after hard stop"));
            }
            Some(format!("vgpu-round-{slot}: powered off (hard); disks kept"))
        } else {
            let config: Value = serde_json::from_slice(&fs::read(root.join("config.json"))?)?;
            let budget = config["shutdown_timeout_s"].as_u64().unwrap_or(300).min(300);
            host::stop_child(
                &mut commands,
                slot,
                options == ["--require-clean"],
                Duration::from_secs(budget),
                std::thread::sleep,
            )?
        };
        lifecycle::check_cancel(cancelled)?;
        return Ok((0, json!({"message":message})));
    }
    let ledger_lock = lifecycle::lock(&root.join("ledger.lock"), timeout, cancelled)?;
    let mut journal = lifecycle::Journal::open(root)?;
    if action == "release" {
        let id = lifecycle::release(&mut commands, root, &mut journal, slot, &evidence, failed)?;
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
        lifecycle::reset(&mut commands, root, &mut journal, slot)?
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
    start_response(outcome, &id, admission, cancelled)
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
                Ok((1, json!({"start":failure.outcome,"error":error.to_string()})))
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

    fn gc_fixture(name: &str) -> (PathBuf, String) {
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

    #[test]
    fn test_child_stop_hard_powers_off_at_once_and_keeps_the_disks() {
        struct Running {
            state: &'static str,
            mutations: Vec<Vec<String>>,
        }

        impl Commands for Running {
            fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
                let stdout = match argv {
                    ["virsh", "domstate", "vgpu-round-c01"] => self.state,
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

        let root = std::env::temp_dir().join(format!("pt39-hard-stop-{}", std::process::id()));
        let slot = root.join("slots/c01");
        fs::create_dir_all(&slot).unwrap();
        fs::write(slot.join("slot.json"), "{}").unwrap();
        fs::write(slot.join("disk.qcow2"), b"retained disk").unwrap();
        fs::write(
            root.join("ledger.jsonl"),
            r#"{"id":"custody/rounds","kind":"custody","op":"created","seq":1}"#,
        )
        .unwrap();
        let mut commands = Running {
            state: "running",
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
mod start_tests {
    use super::*;
    use rounds_core::exchange::Exchange;

    struct Boot {
        started: bool,
        state: &'static str,
        stopped_tpm: bool,
    }

    impl Commands for Boot {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            let (exit, stdout) = match argv {
                ["virsh", "list", ..] => (0, ""),
                ["virsh", "domstate", _, "--reason"] => (0, "shut off (crashed)"),
                ["virsh", "domstate", _] if self.started => (0, self.state),
                ["virsh", "domstate", _] => (0, "shut off"),
                ["virsh", "start", _] => {
                    self.started = true;
                    (0, "")
                }
                ["virsh", "qemu-agent-command", ..] => (1, ""),
                ["systemctl", "stop", _] => {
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
                started: false,
                state,
                stopped_tpm: false,
            };
            let outcome = host::start_child(
                &mut commands,
                &host::StartConfig {
                    slot: "c04",
                    root: Path::new("/fixture"),
                    mdev: "unused",
                    swtpm_root: Path::new("/fixture"),
                    agent_timeout: timeout,
                },
                |_| panic!("TPM is already active"),
                |_| panic!("no wait is needed"),
            );
            let (exit, reply) = response(start_response(outcome, "child/rounds/c04", Value::Null, &|| false));
            let reply: Value = serde_json::from_str(&reply.to_string()).unwrap();
            assert_eq!(exit, 1);
            assert_eq!(reply["exit"], 1);
            assert_eq!(reply["data"]["start"]["cleanup"], cleanup);
            assert_eq!(reply["data"]["start"]["settled_state"], state);
            assert_eq!(reply["data"]["start"]["reason"], reason);
            assert_eq!(commands.stopped_tpm, state == "shut off");
        }
    }
}

#[cfg(test)]
#[path = "host_base_replay.rs"]
mod base_replay;
