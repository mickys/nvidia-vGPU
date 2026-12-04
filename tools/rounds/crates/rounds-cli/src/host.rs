use rounds_core::host::{self, Live};
use serde_json::{Value, json};
use std::ffi::OsString;
use std::path::Path;
use std::{fs, io};

pub fn run(args: &[OsString], json_mode: bool) -> u8 {
    let root = Path::new("/mnt/vgpu");
    let args: Vec<_> = args.iter().map(|arg| arg.to_str().unwrap_or_default()).collect();
    let result = dispatch(root, &args, &mut Live);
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

fn dispatch(root: &Path, args: &[&str], commands: &mut impl host::Commands) -> io::Result<(u8, Value)> {
    match args {
        ["gc"] | ["gc", "--apply"] => match if args.len() == 1 {
            host::plan_runner_inputs(root).map(|ids| {
                let removals = ids
                    .into_iter()
                    .map(|id| json!({"id": id, "reason": "no pending build names runner input"}))
                    .collect::<Vec<_>>();
                json!({ "removals": removals })
            })
        } else {
            host::gc_runner_inputs(root).map(|removed| json!({ "removed": removed }))
        } {
            Ok(data) => Ok((0, data)),
            Err(error) if error.kind() == io::ErrorKind::PermissionDenied => {
                Ok((2, json!({ "refused_reason": error.to_string() })))
            }
            Err(error) => Err(error),
        },
        ["custody", "check"] => host::custody_check(root, commands)
            .map(|findings| (if findings.is_empty() { 0 } else { 2 }, json!({"findings": findings}))),
        ["child", "status", slot] if host::SLOTS.contains(slot) => fs::read_to_string(root.join("ledger.jsonl"))
            .and_then(|contents| host::ledger(&contents))
            .and_then(|state| host::status(commands, &state, slot))
            .map(|status| (0, json!(status))),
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
        ["child", "reset" | "start" | "stop", slot, ..] if host::SLOTS[1..].contains(slot) => mutation_preflight(root),
        ["base", "build" | "publish", ..] => mutation_preflight(root),
        _ => Err(io::Error::other("unsupported host command")),
    }
}

// The state-changing port waits for the deployed tool's lifecycle recordings.
fn mutation_preflight(root: &Path) -> io::Result<(u8, Value)> {
    let state = host::ledger(&fs::read_to_string(root.join("ledger.jsonl"))?)?;
    if !host::custody_taken(&state) {
        return Ok((2, json!({"refused_reason":"custody not taken (10.2)"})));
    }
    Err(io::Error::other("host lifecycle mutation requires the lifecycle port"))
}

#[cfg(test)]
mod tests {
    use super::*;
    use rounds_core::exchange::Exchange;

    struct Domains;

    impl host::Commands for Domains {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            assert_eq!(argv[..2], ["virsh", "domstate"]);
            Ok(Exchange {
                argv: argv.iter().map(|arg| (*arg).into()).collect(),
                exit: Some(0),
                stdout: Some("shut off\n".into()),
                ..Exchange::default()
            })
        }
    }

    #[test]
    fn host_gc_dry_run_dispatches_without_writes() {
        let root = std::env::temp_dir().join(format!("pt33-host-gc-cli-{}", std::process::id()));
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
        let (exit, plan) = dispatch(&root, &["gc"], &mut Domains).unwrap();
        assert_eq!(exit, 0);
        assert_eq!(plan["removals"][0]["id"], "input/runner/tool-1");
        assert!(plan["removals"][0]["reason"].is_string());
        assert_eq!(fs::read_to_string(&ledger).unwrap(), body);
        assert!(!root.join("ledger.lock").exists());
        assert!(runner.exists());
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn host_cli_status_and_mutation_refusal() {
        let root = std::env::temp_dir().join(format!("pt18-host-cli-{}", std::process::id()));
        fs::create_dir(&root).unwrap();
        fs::write(
            root.join("ledger.jsonl"),
            r#"{"id":"child/r0010/c04","kind":"child","op":"created"}"#,
        )
        .unwrap();
        let mut domains = Domains;
        let child = dispatch(&root, &["child", "status", "c04"], &mut domains).unwrap();
        let status = dispatch(&root, &["status"], &mut domains).unwrap();
        let refusal = dispatch(&root, &["child", "start", "c04"], &mut domains).unwrap();
        let unknown = dispatch(&root, &["child", "status", "c99"], &mut domains);
        fs::remove_dir_all(&root).unwrap();
        assert_eq!(child.0, 0);
        assert_eq!(child.1["child"]["id"], "child/r0010/c04");
        assert_eq!(child.1["domain_state"], "shut off");
        assert_eq!(status.0, 0);
        assert_eq!(status.1["slots"].as_array().unwrap().len(), 5);
        assert_eq!(status.1["slots"][4], child.1);
        assert_eq!(refusal, (2, json!({"refused_reason":"custody not taken (10.2)"})));
        assert!(unknown.is_err());
    }
}
