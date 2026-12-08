use super::{Commands, builder_exec, builder_qga_call, verify_update_registry, write_update_registry};
use crate::base::{RegistryObservation, recipe::Recipe};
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

fn write_file(commands: &mut impl Commands, path: &str, contents: &[u8]) -> io::Result<()> {
    with_file(commands, path, "wb", |commands, handle| {
        for chunk in contents.chunks(CHUNK) {
            let reply = file_call(
                commands,
                "guest-file-write",
                json!({"handle":handle,"buf-b64":encode_qga_output(chunk)}),
            )?;
            if reply["count"].as_u64() != Some(chunk.len() as u64) {
                return Err(io::Error::other("short QGA file write"));
            }
        }
        Ok(())
    })
}

const FIREFOX_MSI: &str = r"C:\Windows\Temp\rounds-firefox.msi";
const POWERSHELL: &str = r"C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe";
/// Enterprise policy read from `<install dir>\distribution\policies.json`: no application updates.
const FIREFOX_POLICIES: &[u8] = b"{\"policies\":{\"DisableAppUpdate\":true}}\n";

/// Deliver the host-verified Firefox MSI over QGA (the runner's delivery path), install it
/// silently and disable its updater. `firefox` is the guest path of the installed executable.
/// Returns the msiexec exit code: 0, or 3010 when Windows wants the restart that follows anyway.
pub(super) fn install_firefox(commands: &mut impl Commands, msi: &[u8], firefox: &str) -> io::Result<i64> {
    let directory = firefox
        .rsplit_once('\\')
        .map(|(directory, _)| format!(r"{directory}\distribution"))
        .ok_or_else(|| io::Error::other("Firefox path has no directory"))?;
    if msi.is_empty() {
        return Err(io::Error::other("empty Firefox installer"));
    }
    write_file(commands, FIREFOX_MSI, msi)?;
    let (exit, _) = guest(
        commands,
        "msiexec.exe",
        &["/i", FIREFOX_MSI, "/qn", "/norestart"],
        900,
        |code| matches!(code, 0 | 3010),
    )?;
    let script = format!(
        "$ErrorActionPreference = 'Stop'; Remove-Item -LiteralPath '{FIREFOX_MSI}' -Force; \
         [void][IO.Directory]::CreateDirectory('{}')",
        directory.replace('\'', "''")
    );
    guest(
        commands,
        POWERSHELL,
        &["-NoProfile", "-NonInteractive", "-Command", &script],
        120,
        |code| code == 0,
    )?;
    write_file(commands, &format!(r"{directory}\policies.json"), FIREFOX_POLICIES)?;
    Ok(exit)
}

/// Install the pinned PT-19 executable and verify its installed bytes before
/// registering the automatic LocalSystem service.
pub fn bootstrap_runner(commands: &mut impl Commands, runner: &[u8]) -> io::Result<()> {
    if runner.is_empty() {
        return Err(io::Error::other("empty runner executable"));
    }
    write_file(commands, RUNNER_TEMP, runner)?;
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

const NOTIFICATION_CENTER: &str = r"SOFTWARE\Policies\Microsoft\Windows\Explorer";
const PUSH_NOTIFICATIONS: &str = r"SOFTWARE\Policies\Microsoft\Windows\CurrentVersion\PushNotifications";
const CLOUD_CONTENT: &str = r"SOFTWARE\Policies\Microsoft\Windows\CloudContent";
const MACHINE_NOTIFICATION_POLICIES: &[(&str, &str, u32)] = &[
    (NOTIFICATION_CENTER, "DisableNotificationCenter", 1),
    (PUSH_NOTIFICATIONS, "NoToastApplicationNotification", 1),
    // `Dsh\AllowNewsAndInterests` and `Windows Feeds\EnableFeeds` are omitted: Windows 26300 denies
    // SYSTEM write access to both keys (base builds b0017 and b0018, 2026-12-07). Toasts and
    // Notification Center are the policies that matter.
    (CLOUD_CONTENT, "DisableWindowsConsumerFeatures", 1),
    (CLOUD_CONTENT, "DisableSoftLanding", 1),
];
const USER_NOTIFICATION_POLICIES: &[(&str, &str, u32)] = &[
    (NOTIFICATION_CENTER, "DisableNotificationCenter", 1),
    (PUSH_NOTIFICATIONS, "NoToastApplicationNotification", 1),
];

fn registry_field<'a>(output: &'a str, name: &str, kind: &str) -> Option<&'a str> {
    output.lines().find_map(|line| {
        let (field, rest) = line.trim().split_once(char::is_whitespace)?;
        let (observed_kind, data) = rest.trim_start().split_once(char::is_whitespace)?;
        (field.eq_ignore_ascii_case(name) && observed_kind == kind).then_some(data.trim())
    })
}

fn autologon_hive(
    reg: &mut impl FnMut(&[&str]) -> io::Result<(i64, String)>,
    user: &str,
) -> io::Result<Option<String>> {
    let (exit, listing) = reg(&["query", "HKU"])?;
    if exit != 0 {
        return Err(io::Error::other(format!("reg query HKU: exit {exit}")));
    }
    let mut matched = None;
    for sid in listing
        .lines()
        .filter_map(|line| line.trim().strip_prefix(r"HKEY_USERS\"))
    {
        // Ignore system accounts and the separate *_Classes keys.
        if !sid.starts_with("S-1-5-21-") || !sid[2..].bytes().all(|byte| byte.is_ascii_digit() || byte == b'-') {
            continue;
        }
        let hive = format!(r"HKU\{sid}");
        let (exit, output) = reg(&["query", &format!(r"{hive}\Volatile Environment"), "/v", "USERNAME"])?;
        if exit == 0
            && registry_field(&output, "USERNAME", "REG_SZ").is_some_and(|name| name.eq_ignore_ascii_case(user))
        {
            if matched.is_some() {
                return Err(io::Error::other(format!(
                    "multiple loaded hives for autologon user {user}"
                )));
            }
            matched = Some(hive);
        }
    }
    Ok(matched)
}

fn notification_policies(
    reg: &mut impl FnMut(&[&str]) -> io::Result<(i64, String)>,
    user_hive: &str,
    write: bool,
) -> io::Result<Vec<RegistryObservation>> {
    let mut observations = Vec::new();
    for (hive, policies) in [
        ("HKLM", MACHINE_NOTIFICATION_POLICIES),
        (user_hive, USER_NOTIFICATION_POLICIES),
    ] {
        for &(key, name, expected) in policies {
            let path = format!(r"{hive}\{key}");
            if write {
                let (exit, _) = reg(&[
                    "add",
                    &path,
                    "/v",
                    name,
                    "/t",
                    "REG_DWORD",
                    "/d",
                    &expected.to_string(),
                    "/f",
                ])?;
                if exit != 0 {
                    return Err(io::Error::other(format!("reg add {path} {name}: exit {exit}")));
                }
            } else {
                let (exit, output) = reg(&["query", &path, "/v", name])?;
                let actual = registry_field(&output, name, "REG_DWORD")
                    .and_then(|value| u32::from_str_radix(value.strip_prefix("0x")?, 16).ok());
                if exit != 0 || actual != Some(expected) {
                    return Err(io::Error::new(
                        io::ErrorKind::InvalidData,
                        format!(
                            "{path} {name}: expected REG_DWORD {expected}, read back {actual:?} (reg query exit {exit})"
                        ),
                    ));
                }
                let (hive, key) = path.split_once('\\').expect("registry path has a hive");
                observations.push(RegistryObservation {
                    hive: hive.into(),
                    key: key.into(),
                    name: name.into(),
                    kind: Some("REG_DWORD".into()),
                    value: json!(actual),
                });
            }
        }
    }
    Ok(observations)
}

fn apply_or_verify_notifications(
    commands: &mut impl Commands,
    user: &str,
    write: bool,
) -> io::Result<Vec<RegistryObservation>> {
    let deadline = std::time::Instant::now() + Duration::from_secs(60);
    let mut reg = |args: &[&str]| guest(commands, "reg.exe", args, 10, |code| matches!(code, 0 | 1));
    loop {
        if let Some(hive) = autologon_hive(&mut reg, user)? {
            return notification_policies(&mut reg, &hive, write);
        }
        if std::time::Instant::now() >= deadline {
            return Err(io::Error::new(
                io::ErrorKind::TimedOut,
                format!("no loaded hive for autologon user {user}"),
            ));
        }
        std::thread::sleep(Duration::from_secs(1));
    }
}

/// Guest-side build sequence. Restart callbacks must return as soon as QGA is
/// available. Use a clean shutdown for each restart and for the final copy.
pub fn configure_base_guest<C: Commands>(
    commands: &mut C,
    runner: &[u8],
    recipe: &Recipe,
    record_sddl: impl FnOnce(&str) -> io::Result<()>,
    install_balloon_and_restart: Option<impl FnOnce(&mut C) -> io::Result<()>>,
    final_restart: impl FnOnce(&mut C) -> io::Result<()>,
) -> io::Result<Vec<RegistryObservation>> {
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
    if recipe.disable_notifications {
        apply_or_verify_notifications(commands, &recipe.autologon.user, true)?;
    }
    final_restart(commands)?;
    verify_update_policy(commands)?;
    if recipe.disable_notifications {
        apply_or_verify_notifications(commands, &recipe.autologon.user, false)
    } else {
        Ok(Vec::new())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn notification_policies_target_the_autologon_hive_and_record_each_value() {
        let sid = r"HKU\S-1-5-21-1-2-3-1001";
        let mut values = std::collections::BTreeMap::new();
        let mut reg = |args: &[&str]| {
            let response = match args {
                ["query", "HKU"] => (
                    0,
                    concat!(
                        "HKEY_USERS\\.DEFAULT\r\n",
                        "HKEY_USERS\\S-1-5-21-1-2-3-1000\r\n",
                        "HKEY_USERS\\S-1-5-21-1-2-3-1001\r\n",
                        "HKEY_USERS\\S-1-5-21-1-2-3-1001_Classes\r\n",
                    )
                    .into(),
                ),
                [
                    "query",
                    r"HKU\S-1-5-21-1-2-3-1000\Volatile Environment",
                    "/v",
                    "USERNAME",
                ] => (0, "    USERNAME    REG_SZ    other\r\n".into()),
                [
                    "query",
                    r"HKU\S-1-5-21-1-2-3-1001\Volatile Environment",
                    "/v",
                    "USERNAME",
                ] => (0, "    USERNAME    REG_SZ    Micky\r\n".into()),
                ["add", path, "/v", name, "/t", "REG_DWORD", "/d", data, "/f"] => {
                    values.insert((path.to_string(), name.to_string()), data.parse::<u32>().unwrap());
                    (0, String::new())
                }
                ["query", path, "/v", name] => {
                    let value = values[&(path.to_string(), name.to_string())];
                    (0, format!("    {name}    REG_DWORD    0x{value:x}\r\n"))
                }
                _ => panic!("unexpected registry command {args:?}"),
            };
            Ok(response)
        };
        let hive = autologon_hive(&mut reg, "micky").unwrap().unwrap();
        assert_eq!(hive, sid);
        notification_policies(&mut reg, &hive, true).unwrap();
        let observed = notification_policies(&mut reg, &hive, false).unwrap();
        let actual: Vec<_> = observed
            .iter()
            .map(|row| (row.hive.as_str(), row.name.as_str(), row.value.as_u64().unwrap()))
            .collect();
        assert_eq!(
            actual,
            [
                ("HKLM", "DisableNotificationCenter", 1),
                ("HKLM", "NoToastApplicationNotification", 1),
                ("HKLM", "DisableWindowsConsumerFeatures", 1),
                ("HKLM", "DisableSoftLanding", 1),
                ("HKU", "DisableNotificationCenter", 1),
                ("HKU", "NoToastApplicationNotification", 1),
            ]
        );
        assert_eq!(observed[5].key, format!(r"S-1-5-21-1-2-3-1001\{PUSH_NOTIFICATIONS}"));
        assert_eq!(values.len(), 6);
        assert!(values.contains_key(&(
            format!(r"{sid}\{PUSH_NOTIFICATIONS}"),
            "NoToastApplicationNotification".into()
        )));
    }

    #[test]
    fn notification_verification_fails_closed_on_missing_wrong_type_or_drift() {
        for (exit, field) in [(1, ""), (0, "REG_SZ 0x1"), (0, "REG_DWORD 0x0")] {
            let error = notification_policies(
                &mut |_| Ok((exit, format!("    DisableNotificationCenter    {field}\r\n"))),
                r"HKU\S-1-5-21-1-2-3-1001",
                false,
            )
            .err()
            .unwrap();
            assert!(
                error
                    .to_string()
                    .contains("DisableNotificationCenter: expected REG_DWORD 1"),
                "{error}"
            );
        }
    }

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

    struct FirefoxQga {
        steps: Vec<Value>,
        open: Option<String>,
        pending: Option<Value>,
        msiexec: i64,
    }

    impl Commands for FirefoxQga {
        fn run(&mut self, _: &[&str]) -> io::Result<crate::exchange::Exchange> {
            panic!("QGA calls need a timeout")
        }

        fn run_with_timeout(&mut self, argv: &[&str], _: Duration) -> io::Result<crate::exchange::Exchange> {
            let request: Value = serde_json::from_str(argv[5]).unwrap();
            let args = &request["arguments"];
            let reply = match request["execute"].as_str().unwrap() {
                "guest-file-open" => {
                    assert_eq!(args["mode"], "wb");
                    assert!(self.open.replace(args["path"].as_str().unwrap().into()).is_none());
                    json!(7)
                }
                "guest-file-write" => {
                    let data = decode_qga_output(args["buf-b64"].as_str().unwrap()).unwrap();
                    let digest = format!("{:x}", Sha256::digest(&data));
                    self.steps
                        .push(json!({"write":self.open,"bytes":data.len(),"sha256":digest}));
                    json!({"count":data.len()})
                }
                "guest-file-close" => {
                    self.open.take().unwrap();
                    json!({})
                }
                "guest-exec" => {
                    assert!(self.open.is_none());
                    self.steps.push(json!({"path":args["path"],"arg":args["arg"]}));
                    let exit = if args["path"] == r"C:\Windows\System32\msiexec.exe" {
                        self.msiexec
                    } else {
                        0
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
    fn firefox_install_runs_the_exact_msiexec_argv_then_writes_the_update_policy() {
        let msi = vec![0x4d; CHUNK + 5];
        let digest = |bytes: &[u8]| format!("{:x}", Sha256::digest(bytes));
        for exit in [0, 3010] {
            let mut qga = FirefoxQga {
                steps: Vec::new(),
                open: None,
                pending: None,
                msiexec: exit,
            };
            let result = install_firefox(&mut qga, &msi, r"C:\Program Files\Mozilla Firefox\firefox.exe").unwrap();
            assert_eq!(result, exit);
            assert_eq!(
                json!(qga.steps),
                json!([
                    {"write":r"C:\Windows\Temp\rounds-firefox.msi","bytes":CHUNK,"sha256":digest(&msi[..CHUNK])},
                    {"write":r"C:\Windows\Temp\rounds-firefox.msi","bytes":5,"sha256":digest(&msi[CHUNK..])},
                    {
                        "path":r"C:\Windows\System32\msiexec.exe",
                        "arg":["/i", r"C:\Windows\Temp\rounds-firefox.msi", "/qn", "/norestart"]
                    },
                    {
                        "path":r"C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe",
                        "arg":[
                            "-NoProfile", "-NonInteractive", "-Command",
                            concat!(
                                r"$ErrorActionPreference = 'Stop'; ",
                                r"Remove-Item -LiteralPath 'C:\Windows\Temp\rounds-firefox.msi' -Force; ",
                                r"[void][IO.Directory]::CreateDirectory('C:\Program Files\Mozilla Firefox\distribution')"
                            )
                        ]
                    },
                    {
                        "write":r"C:\Program Files\Mozilla Firefox\distribution\policies.json",
                        "bytes":39,
                        "sha256":digest(b"{\"policies\":{\"DisableAppUpdate\":true}}\n")
                    },
                ])
            );
            assert!(qga.open.is_none());
        }
    }

    #[test]
    fn firefox_install_stops_on_any_other_msiexec_exit() {
        let mut qga = FirefoxQga {
            steps: Vec::new(),
            open: None,
            pending: None,
            msiexec: 1603,
        };
        let error = install_firefox(&mut qga, b"msi", r"C:\Program Files\Mozilla Firefox\firefox.exe").unwrap_err();
        assert!(error.to_string().contains("msiexec.exe"), "{error}");
        assert!(error.to_string().contains("exit 1603"), "{error}");
        // Nothing after the failed installer: no policy file and no clean-up script.
        assert_eq!(qga.steps.len(), 2);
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
