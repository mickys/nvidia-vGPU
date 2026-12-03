use rounds_core::host::{self, Live};
use serde_json::{Value, json};
use std::ffi::OsString;
use std::path::Path;
use std::{fs, io};

pub fn run(args: &[OsString], json_mode: bool) -> u8 {
    let root = Path::new("/mnt/vgpu");
    let args: Vec<_> = args.iter().map(|arg| arg.to_str().unwrap_or_default()).collect();
    let result: io::Result<(u8, Value)> = match args.as_slice() {
        ["custody", "check"] => host::custody_check(root, &mut Live)
            .map(|findings| (if findings.is_empty() { 0 } else { 2 }, json!({"findings": findings}))),
        ["child", "status", slot] if host::SLOTS.contains(slot) => fs::read_to_string(root.join("ledger.jsonl"))
            .and_then(|contents| host::ledger(&contents))
            .and_then(|state| host::status(&mut Live, &state, slot))
            .map(|status| (0, json!(status))),
        ["status"] => fs::read_to_string(root.join("ledger.jsonl"))
            .and_then(|contents| host::ledger(&contents))
            .and_then(|state| {
                host::SLOTS
                    .into_iter()
                    .map(|slot| host::status(&mut Live, &state, slot))
                    .collect::<io::Result<Vec<_>>>()
            })
            .map(|slots| (0, json!({"slots": slots}))),
        ["child", "reset" | "start" | "stop", slot, ..] if host::SLOTS[1..].contains(slot) => mutation_preflight(root),
        ["base", "build" | "publish", ..] => mutation_preflight(root),
        _ => Err(io::Error::other("unsupported host command")),
    };
    let (exit, data, error) = match result {
        Ok((exit, data)) => (exit, data, None),
        Err(error) => (1, Value::Null, Some(error.to_string())),
    };
    if json_mode {
        println!(
            "{}",
            json!({"schema":"rounds.host/1","ok":exit == 0,"exit":exit,
            "refused_reason": data["refused_reason"].as_str().or_else(|| (exit == 2).then_some("custody check failed")),"error":error,"tail":[],"data":data})
        );
    } else if let Some(error) = error {
        eprintln!("error: {error}");
    } else if let Some(reason) = data["refused_reason"].as_str() {
        eprintln!("refused: {reason}");
    } else if let Some(findings) = data["findings"].as_array() {
        for finding in findings.iter().filter_map(Value::as_str) {
            println!("{finding}");
        }
    } else {
        println!("{data}");
    }
    exit
}

// The state-changing port waits for the deployed tool's lifecycle recordings.
fn mutation_preflight(root: &Path) -> io::Result<(u8, Value)> {
    let state = host::ledger(&fs::read_to_string(root.join("ledger.jsonl"))?)?;
    if !host::custody_taken(&state) {
        return Ok((2, json!({"refused_reason":"custody not taken (10.2)"})));
    }
    Err(io::Error::other("host lifecycle mutation requires the lifecycle port"))
}
