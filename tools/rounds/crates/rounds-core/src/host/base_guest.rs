use super::{Commands, builder_exec, builder_qga_call, verify_update_registry, write_update_registry};
use crate::exchange::{decode_qga_output, encode_qga_output};
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use std::io;
use std::time::Duration;

const UPDATE_FOLDERS: [&str; 2] = [
    r"\Microsoft\Windows\UpdateOrchestrator\",
    r"\Microsoft\Windows\WindowsUpdate\",
];
const STORE_TASKS: [&str; 3] = [
    r"\Microsoft\Windows\InstallService\ScanForUpdates",
    r"\Microsoft\Windows\InstallService\ScanForUpdatesAsUser",
    r"\Microsoft\Windows\InstallService\SmartRetry",
];
const SERVICES: [&str; 3] = ["wuauserv", "UsoSvc", "WaaSMedicSvc"];
const RUNNER_TEMP: &str = r"C:\Windows\Temp\rounds-runner.exe";
const RUNNER_PATH: &str = r"C:\ProgramData\rounds\bin\rounds-runner.exe";
const CHUNK: usize = 32768;

fn guest(
    commands: &mut impl Commands,
    program: &str,
    args: &[&str],
    seconds: u64,
    accepts: impl FnOnce(i64) -> bool,
) -> io::Result<(i64, String)> {
    let (exit, reply) = builder_exec(commands, program, args, Duration::from_secs(seconds))?;
    if !accepts(exit) || reply["out-truncated"] == true || reply["err-truncated"] == true {
        return Err(io::Error::other(format!(
            "{program} {args:?}: exit {exit} or truncated output"
        )));
    }
    let bytes = decode_qga_output(reply["out-data"].as_str().unwrap_or_default())?;
    let output = if bytes.starts_with(&[0xff, 0xfe]) {
        let (words, remainder) = bytes[2..].as_chunks::<2>();
        if !remainder.is_empty() {
            return Err(io::Error::other("odd-length UTF-16 guest output"));
        }
        String::from_utf16(&words.iter().copied().map(u16::from_le_bytes).collect::<Vec<_>>())
            .map_err(io::Error::other)?
    } else {
        String::from_utf8_lossy(&bytes).into_owned()
    };
    Ok((exit, output))
}

fn update_tasks(listing: &str) -> io::Result<Vec<String>> {
    let mut tasks: Vec<_> = listing
        .lines()
        .filter_map(|line| line.trim_start_matches('\u{feff}').strip_prefix('"')?.split_once("\","))
        .map(|(path, _)| path)
        .filter(|path| UPDATE_FOLDERS.iter().any(|folder| path.starts_with(folder)) || STORE_TASKS.contains(path))
        .map(str::to_owned)
        .collect();
    tasks.sort_unstable();
    tasks.dedup();
    if UPDATE_FOLDERS
        .iter()
        .any(|folder| !tasks.iter().any(|task| task.starts_with(folder)))
        || STORE_TASKS.iter().any(|name| !tasks.iter().any(|task| task == name))
    {
        return Err(io::Error::other("Windows Update task inventory is incomplete"));
    }
    Ok(tasks)
}

fn tasks(commands: &mut impl Commands) -> io::Result<Vec<String>> {
    let (_, listing) = guest(commands, "schtasks.exe", &["/query", "/fo", "CSV", "/nh"], 60, |code| {
        code == 0
    })?;
    update_tasks(&listing)
}

fn task_disabled(xml: &str) -> bool {
    let Ok(document) = roxmltree::Document::parse(xml.trim().trim_start_matches('\u{feff}')) else {
        return false;
    };
    document.root_element().tag_name().name() == "Task"
        && document
            .root_element()
            .children()
            .find(|node| node.has_tag_name("Settings"))
            .and_then(|settings| settings.children().find(|node| node.has_tag_name("Enabled")))
            .and_then(|enabled| enabled.text())
            .is_some_and(|enabled| matches!(enabled.trim(), "false" | "0"))
}

fn service_sddl(commands: &mut impl Commands) -> io::Result<String> {
    let (_, output) = guest(commands, "sc.exe", &["sdshow", "wuauserv"], 60, |code| code == 0)?;
    output
        .lines()
        .map(str::trim)
        .find(|line| line.starts_with("D:"))
        .map(str::to_owned)
        .ok_or_else(|| io::Error::other("sc sdshow did not return a wuauserv DACL"))
}

/// Handle the ordinary service DACL ACE form recorded on b0009. Preserve every
/// other right and ACE and refuse unexpected encodings of the BA/SY allow ACEs.
fn hardened_dacl(sddl: &str) -> io::Result<String> {
    let dacl = sddl.split_once("S:").map_or(sddl, |(dacl, _)| dacl);
    let Some((prefix, aces)) = dacl.split_once('(') else {
        return Err(io::Error::other("missing wuauserv ACEs"));
    };
    let mut result = prefix.to_owned();
    let mut admins = false;
    let mut system = false;
    for ace in aces.split('(') {
        let ace = ace
            .strip_suffix(')')
            .ok_or_else(|| io::Error::other("malformed wuauserv ACE"))?;
        let mut fields: Vec<_> = ace.split(';').collect();
        if fields.len() != 6 {
            return Err(io::Error::other("unexpected wuauserv ACE format"));
        }
        let mut rights = String::new();
        if fields[0] == "A" && matches!(fields[5], "BA" | "SY") {
            admins |= fields[5] == "BA";
            system |= fields[5] == "SY";
            if !fields[2].is_ascii()
                || fields[2].len() % 2 != 0
                || fields[2].as_bytes().as_chunks::<2>().0.iter().any(|right| {
                    !matches!(
                        right,
                        b"CC"
                            | b"DC"
                            | b"LC"
                            | b"SW"
                            | b"RP"
                            | b"WP"
                            | b"DT"
                            | b"LO"
                            | b"CR"
                            | b"SD"
                            | b"RC"
                            | b"WD"
                            | b"WO"
                    )
                })
            {
                return Err(io::Error::other("unexpected wuauserv BA/SY access mask"));
            }
            for index in (0..fields[2].len()).step_by(2) {
                let right = &fields[2][index..index + 2];
                if right != "DC" {
                    rights.push_str(right);
                }
            }
            fields[2] = &rights;
        }
        result.push('(');
        result.push_str(&fields.join(";"));
        result.push(')');
    }
    if !admins || !system {
        return Err(io::Error::other("wuauserv DACL lacks BA or SY allow ACE"));
    }
    Ok(result)
}

/// Run immediately after QGA becomes available on each c00 build boot.
/// Persist the first observed SDDL before allowing the first mutation.
pub fn apply_update_policy(
    commands: &mut impl Commands,
    record_sddl: impl FnOnce(&str) -> io::Result<()>,
) -> io::Result<()> {
    let original = service_sddl(commands)?;
    let hardened = hardened_dacl(&original)?;
    record_sddl(&original)?;
    guest(commands, "sc.exe", &["sdset", "wuauserv", &hardened], 60, |code| {
        code == 0
    })?;
    write_update_registry(commands)?;
    for task in tasks(commands)? {
        guest(
            commands,
            "schtasks.exe",
            &["/change", "/tn", &task, "/disable"],
            60,
            |code| code == 0,
        )?;
    }
    for service in SERVICES {
        guest(commands, "sc.exe", &["stop", service], 60, |code| {
            matches!(code, 0 | 1062)
        })?;
    }
    Ok(())
}

fn service_is_stopped(output: &str) -> bool {
    output.lines().any(|line| {
        let Some((field, value)) = line.split_once(':') else {
            return false;
        };
        field.trim() == "STATE" && value.split_whitespace().next() == Some("1")
    })
}

/// Read back the fixed policy after the final cold boot and before publication.
pub fn verify_update_policy(commands: &mut impl Commands) -> io::Result<()> {
    verify_update_registry(commands)?;
    for service in SERVICES {
        let (_, output) = guest(commands, "sc.exe", &["query", service], 60, |code| code == 0)?;
        if !service_is_stopped(&output) {
            return Err(io::Error::other(format!("{service} is not stopped")));
        }
    }
    let observed = service_sddl(commands)?;
    let observed_dacl = observed.split_once("S:").map_or(observed.as_str(), |(dacl, _)| dacl);
    if observed_dacl != hardened_dacl(&observed)? {
        return Err(io::Error::other("wuauserv BA/SY still has SERVICE_CHANGE_CONFIG"));
    }
    for task in tasks(commands)? {
        let (_, xml) = guest(
            commands,
            "schtasks.exe",
            &["/query", "/tn", &task, "/xml"],
            60,
            |code| code == 0,
        )?;
        if !task_disabled(&xml) {
            return Err(io::Error::other(format!("Windows Update task is not disabled: {task}")));
        }
    }
    Ok(())
}

fn file_call(commands: &mut impl Commands, operation: &str, arguments: Value) -> io::Result<Value> {
    builder_qga_call(commands, 30, json!({"execute":operation,"arguments":arguments}))?
        .ok_or_else(|| io::Error::other(format!("{operation} failed")))
}

fn with_file<C: Commands, T>(
    commands: &mut C,
    path: &str,
    mode: &str,
    action: impl FnOnce(&mut C, u64) -> io::Result<T>,
) -> io::Result<T> {
    let handle = file_call(commands, "guest-file-open", json!({"path":path,"mode":mode}))?
        .as_u64()
        .ok_or_else(|| io::Error::other("invalid QGA file handle"))?;
    let result = action(commands, handle);
    let close = file_call(commands, "guest-file-close", json!({"handle":handle}));
    let value = result?;
    close?;
    Ok(value)
}

/// Install the pinned PT-19 executable and verify its installed bytes before
/// registering the automatic LocalSystem service.
pub fn bootstrap_runner(commands: &mut impl Commands, runner: &[u8]) -> io::Result<()> {
    if runner.is_empty() {
        return Err(io::Error::other("empty runner executable"));
    }
    with_file(commands, RUNNER_TEMP, "wb", |commands, handle| {
        for chunk in runner.chunks(CHUNK) {
            let reply = file_call(
                commands,
                "guest-file-write",
                json!({"handle":handle,"buf-b64":encode_qga_output(chunk)}),
            )?;
            if reply["count"].as_u64() != Some(chunk.len() as u64) {
                return Err(io::Error::other("short QGA runner write"));
            }
        }
        Ok(())
    })?;
    let (query, status) = guest(commands, "sc.exe", &["query", "RoundsRunner"], 60, |code| {
        matches!(code, 0 | 1060)
    })?;
    if query == 0 && !service_is_stopped(&status) {
        guest(commands, "sc.exe", &["stop", "RoundsRunner"], 60, |code| {
            matches!(code, 0 | 1062)
        })?;
        let deadline = std::time::Instant::now() + Duration::from_secs(10);
        loop {
            let (_, status) = guest(commands, "sc.exe", &["query", "RoundsRunner"], 10, |code| code == 0)?;
            if service_is_stopped(&status) {
                break;
            }
            if std::time::Instant::now() >= deadline {
                return Err(io::Error::new(io::ErrorKind::TimedOut, "RoundsRunner did not stop"));
            }
            std::thread::sleep(Duration::from_secs(1));
        }
    }
    guest(
        commands,
        "robocopy.exe",
        &[
            r"C:\Windows\Temp",
            r"C:\ProgramData\rounds\bin",
            "rounds-runner.exe",
            "/MOV",
            "/IS",
            "/R:3",
            "/W:2",
            "/NP",
            "/NJH",
            "/NJS",
        ],
        120,
        |code| (1..8).contains(&code) && code & 1 == 1,
    )?;
    with_file(commands, RUNNER_PATH, "rb", |commands, handle| {
        let mut hash = Sha256::new();
        let mut remaining = runner.len();
        loop {
            let reply = file_call(commands, "guest-file-read", json!({"handle":handle,"count":CHUNK}))?;
            let data = decode_qga_output(reply["buf-b64"].as_str().unwrap_or_default())?;
            if reply["count"].as_u64() != Some(data.len() as u64) || data.len() > CHUNK || data.len() > remaining {
                return Err(io::Error::other("invalid QGA runner read"));
            }
            remaining -= data.len();
            hash.update(&data);
            if reply["eof"] == true {
                break;
            }
            if data.is_empty() {
                return Err(io::Error::other("QGA runner read made no progress"));
            }
        }
        if remaining != 0 || hash.finalize() != Sha256::digest(runner) {
            return Err(io::Error::other("installed runner digest mismatch"));
        }
        Ok(())
    })?;
    guest(
        commands,
        "sc.exe",
        &[
            if query == 0 { "config" } else { "create" },
            "RoundsRunner",
            "binPath=",
            RUNNER_PATH,
            "start=",
            "auto",
            "obj=",
            "LocalSystem",
        ],
        60,
        |code| code == 0,
    )?;
    Ok(())
}

/// Guest-side build sequence. Restart callbacks must return as soon as QGA is
/// available. Use a clean shutdown for each restart and for the final copy.
pub fn configure_base_guest<C: Commands>(
    commands: &mut C,
    runner: &[u8],
    record_sddl: impl FnOnce(&str) -> io::Result<()>,
    install_balloon_and_restart: Option<impl FnOnce(&mut C) -> io::Result<()>>,
    final_restart: impl FnOnce(&mut C) -> io::Result<()>,
) -> io::Result<()> {
    apply_update_policy(commands, record_sddl)?;
    bootstrap_runner(commands, runner)?;
    if let Some(install) = install_balloon_and_restart {
        install(commands)?;
        apply_update_policy(commands, |_| Ok(()))?;
    }
    guest(
        commands,
        "reg.exe",
        &[
            "add",
            r"HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Power",
            "/v",
            "HiberbootEnabled",
            "/t",
            "REG_DWORD",
            "/d",
            "0",
            "/f",
        ],
        60,
        |code| code == 0,
    )?;
    final_restart(commands)?;
    apply_update_policy(commands, |_| Ok(()))?;
    verify_update_policy(commands)
}

#[cfg(test)]
mod tests {
    use super::*;

    const ORIGINAL: &str = "D:(A;;CCLCSWRPLORC;;;AU)(A;;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;BA)(A;;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;SY)S:(AU;FA;CCDCLCSWRPWPDTLOSDRCWDWO;;;WD)";
    const HARDENED: &str =
        "D:(A;;CCLCSWRPLORC;;;AU)(A;;CCLCSWRPWPDTLOCRSDRCWDWO;;;BA)(A;;CCLCSWRPWPDTLOCRSDRCWDWO;;;SY)";

    #[derive(Default)]
    struct RunnerQga {
        pending: Option<Value>,
        installed: Vec<u8>,
        offset: usize,
        service: bool,
        corrupt: bool,
        closes: usize,
    }

    impl Commands for RunnerQga {
        fn run(&mut self, _: &[&str]) -> io::Result<crate::exchange::Exchange> {
            panic!("QGA calls need a timeout")
        }

        fn run_with_timeout(&mut self, argv: &[&str], _: Duration) -> io::Result<crate::exchange::Exchange> {
            let request: Value = serde_json::from_str(argv[5]).unwrap();
            let args = &request["arguments"];
            let reply = match request["execute"].as_str().unwrap() {
                "guest-file-open" => {
                    let expected = if args["mode"] == "wb" { RUNNER_TEMP } else { RUNNER_PATH };
                    assert_eq!(args["path"], expected);
                    json!(7)
                }
                "guest-file-write" => {
                    let data = decode_qga_output(args["buf-b64"].as_str().unwrap()).unwrap();
                    self.installed.extend_from_slice(&data);
                    json!({"count":data.len()})
                }
                "guest-file-read" => {
                    let end = (self.offset + CHUNK).min(self.installed.len());
                    let data = &self.installed[self.offset..end];
                    self.offset = end;
                    json!({"count":data.len(), "buf-b64":encode_qga_output(data), "eof":end == self.installed.len()})
                }
                "guest-file-close" => {
                    self.closes += 1;
                    json!({})
                }
                "guest-exec" => {
                    let exit = match (args["path"].as_str().unwrap(), args["arg"][0].as_str().unwrap()) {
                        (r"C:\Windows\System32\sc.exe", "query") => 1060,
                        (r"C:\Windows\System32\robocopy.exe", _) => {
                            if self.corrupt {
                                self.installed[0] ^= 1;
                            }
                            1
                        }
                        (r"C:\Windows\System32\sc.exe", "create") => {
                            assert_eq!(
                                args["arg"],
                                json!([
                                    "create",
                                    "RoundsRunner",
                                    "binPath=",
                                    RUNNER_PATH,
                                    "start=",
                                    "auto",
                                    "obj=",
                                    "LocalSystem",
                                ])
                            );
                            self.service = true;
                            0
                        }
                        other => panic!("unexpected Windows command {other:?}"),
                    };
                    assert!(self.pending.replace(json!({"exited":true,"exitcode":exit})).is_none());
                    json!({"pid":23})
                }
                "guest-exec-status" => self.pending.take().unwrap(),
                other => panic!("unexpected QGA operation {other}"),
            };
            Ok(crate::exchange::Exchange {
                exit: Some(0),
                stdout: Some(json!({"return":reply}).to_string()),
                ..Default::default()
            })
        }
    }

    #[test]
    fn runner_service_requires_verified_multi_chunk_executable() {
        let runner = vec![0x5a; CHUNK + 23];
        let mut qga = RunnerQga::default();
        bootstrap_runner(&mut qga, &runner).unwrap();
        assert!(qga.service);
        assert_eq!(qga.installed, runner);
        assert_eq!(qga.closes, 2);

        let mut qga = RunnerQga {
            corrupt: true,
            ..Default::default()
        };
        let error = bootstrap_runner(&mut qga, &runner).unwrap_err();
        assert_eq!(error.to_string(), "installed runner digest mismatch");
        assert!(!qga.service);
        assert_eq!(qga.closes, 2);
    }

    #[test]
    fn b0009_dacl_removes_only_change_config_from_admin_and_system() {
        assert_eq!(hardened_dacl(ORIGINAL).unwrap(), HARDENED);
        assert_eq!(hardened_dacl(HARDENED).unwrap(), HARDENED);
        assert!(hardened_dacl("D:(A;;GA;;;BA)(A;;DC;;;SY)").is_err());
    }

    #[test]
    fn policy_requires_both_folders_and_all_three_store_tasks() {
        let listing = UPDATE_FOLDERS
            .iter()
            .map(|folder| format!("{folder}Test"))
            .chain(STORE_TASKS.into_iter().map(str::to_owned))
            .map(|task| format!("\"{task}\",\"N/A\",\"Ready\"\n"))
            .collect::<String>();
        assert_eq!(update_tasks(&listing).unwrap().len(), 5);
        for task in STORE_TASKS {
            assert!(update_tasks(&listing.replace(task, "unrelated")).is_err());
        }
        let markup = |value| {
            format!(
                "<Task xmlns='http://schemas.microsoft.com/windows/2004/02/mit/task'><Settings>{value}</Settings></Task>"
            )
        };
        assert!(task_disabled(&markup("<Enabled>false</Enabled>")));
        assert!(!task_disabled(&markup("<Enabled>true</Enabled>")));
        assert!(!task_disabled(&markup("")));
    }
}
