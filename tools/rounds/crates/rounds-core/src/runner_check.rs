//! Offline-testable runner-check plan for the service-crash case (DESIGN §9.7).

use crate::runner_session::{Hello, WorkVolume};
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use std::io;

pub const EXEC_SERVICE_KILL: &str = "exec-service-kill";
const TASK: &str = "RoundsCheckServiceKill";
const SYSTEM32: &str = r"C:\Windows\System32";
const EMPTY_TASKLIST: &str = "INFO: No tasks are running which match the specified criteria.";

#[derive(Debug, PartialEq, Eq)]
pub struct Call {
    pub op: &'static str,
    pub args: Value,
    pub timeout_ms: u64,
}

fn exec(program: &str, args: &[&str], session: &str, timeout_ms: u64) -> Call {
    Call {
        op: "exec",
        args: json!({
            "path": format!(r"{SYSTEM32}\{program}"),
            "args": args,
            "env": {},
            "cwd": SYSTEM32,
            "session": session,
            "stdin": null
        }),
        timeout_ms,
    }
}

#[derive(Debug, PartialEq, Eq)]
pub struct ServiceKillPlan {
    /// Upload the task XML on stream 0 before registering it.
    pub put: Call,
    pub task_xml: Vec<u8>,
    pub create: Call,
    pub run: Call,
    /// Accept runner-lost or timeout and close the old session in either case.
    pub interrupt: Call,
    /// Require this boot ID in the new hello before fetching the evidence.
    pub expected_boot_id: String,
    pub get: Call,
    /// Delete the scheduled task even when evidence evaluation fails.
    pub delete: Call,
}

/// Returns `None` when the initial hello reports no console.
pub fn service_kill_plan(hello: &Hello, job_id: &str) -> io::Result<Option<ServiceKillPlan>> {
    if hello.session_ids.console.is_none() {
        return Ok(None);
    }
    // The path goes inside a cmd.exe action. Only literal safe path characters
    // are accepted in the dynamic component.
    if job_id.is_empty() || job_id.len() > 31 || !job_id.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-') {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            "invalid runner-check job ID",
        ));
    }
    let work = match hello.work_volume {
        WorkVolume::W => r"W:\rounds",
        WorkVolume::C => r"C:\ProgramData\rounds\work",
    };
    let directory = format!(r"{work}\tests\{job_id}\service-kill");
    let out = format!(r"{directory}\out");
    let csv = format!(r"{out}\tasklist.csv");
    let xml_path = format!(r"{directory}\task.xml");
    // Interpolated paths contain only fixed characters and the validated job ID.
    let xml = format!(
        r#"<?xml version="1.0" encoding="UTF-16"?>
<Task version="1.2" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
  <Principals>
    <Principal>
      <UserId>S-1-5-18</UserId>
      <RunLevel>HighestAvailable</RunLevel>
    </Principal>
  </Principals>
  <Settings>
    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
    <ExecutionTimeLimit>PT5M</ExecutionTimeLimit>
    <Enabled>true</Enabled>
  </Settings>
  <Actions>
    <Exec>
      <Command>{SYSTEM32}\cmd.exe</Command>
      <Arguments>/c mkdir "{out}" 2&gt;NUL &amp; ping -n 6 127.0.0.1 &gt;NUL &amp; taskkill.exe /f /fi "SERVICES eq RoundsRunner" &amp; ping -n 3 127.0.0.1 &gt;NUL &amp; tasklist.exe /fi "imagename eq ping.exe" /v /fo csv /nh &gt; "{csv}" &amp; sc.exe start RoundsRunner</Arguments>
    </Exec>
  </Actions>
</Task>
"#
    );
    let task_xml: Vec<u8> = std::iter::once(0xfeff)
        .chain(xml.encode_utf16())
        .flat_map(u16::to_le_bytes)
        .collect();
    let task = |args: &[&str]| exec("schtasks.exe", args, "system", 30_000);
    Ok(Some(ServiceKillPlan {
        put: Call {
            op: "put",
            args: json!({
                "guest_path": xml_path,
                "bytes": task_xml.len(),
                "sha256": format!("{:x}", Sha256::digest(&task_xml)),
            }),
            timeout_ms: 30_000,
        },
        task_xml,
        create: task(&["/create", "/f", "/tn", TASK, "/xml", &xml_path]),
        run: task(&["/run", "/tn", TASK]),
        interrupt: exec(
            "cmd.exe",
            &["/c", "ping", "-n", "60", "127.0.0.1", ">NUL"],
            "interactive",
            90_000,
        ),
        expected_boot_id: hello.boot_id.clone(),
        get: Call {
            op: "get",
            args: json!({"guest_path": csv, "max_bytes": 1_048_576}),
            timeout_ms: 30_000,
        },
        delete: task(&["/delete", "/f", "/tn", TASK]),
    }))
}

fn invalid_csv() -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, "invalid tasklist CSV")
}

fn quoted_fields(mut line: &str) -> io::Result<Vec<String>> {
    let mut fields = Vec::new();
    loop {
        line = line.strip_prefix('"').ok_or_else(invalid_csv)?;
        let mut field = String::new();
        loop {
            let (part, tail) = line.split_once('"').ok_or_else(invalid_csv)?;
            field.push_str(part);
            if let Some(after_escape) = tail.strip_prefix('"') {
                field.push('"');
                line = after_escape;
            } else {
                line = tail;
                break;
            }
        }
        fields.push(field);
        if line.is_empty() {
            return Ok(fields);
        }
        line = line.strip_prefix(',').ok_or_else(invalid_csv)?;
    }
}

/// Evaluates the verbose, headerless tasklist CSV. Malformed or absent output
/// fails the case rather than passing it on the basis of missing evidence.
pub fn no_console_ping(csv: &str, console_user: &str) -> io::Result<bool> {
    let csv = csv.trim_end_matches(['\r', '\n']);
    if console_user.trim().is_empty() || csv.is_empty() {
        return Err(invalid_csv());
    }
    if csv == EMPTY_TASKLIST {
        return Ok(true);
    }

    let console_user = console_user.to_lowercase();
    let mut found = false;
    for line in csv.lines() {
        let fields = quoted_fields(line)?;
        if fields.len() != 9 || !fields[0].eq_ignore_ascii_case("ping.exe") {
            return Err(invalid_csv());
        }
        let row_user = fields[6].to_lowercase();
        if row_user.is_empty() || row_user == "n/a" {
            return Err(invalid_csv());
        }
        let row_user = if console_user.contains('\\') {
            &row_user
        } else {
            row_user.rsplit('\\').next().unwrap_or(&row_user)
        };
        found |= row_user == console_user;
    }
    Ok(!found)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::runner_session::SessionIds;

    fn child<'a, 'input>(node: roxmltree::Node<'a, 'input>, name: &str) -> roxmltree::Node<'a, 'input> {
        node.children().find(|child| child.has_tag_name(name)).unwrap()
    }

    const JOB: &str = "child-20261203T201200Z-1234abcd";

    #[test]
    fn builds_service_kill_plan_and_skips_without_console() {
        assert_eq!(JOB.len(), 31);
        let mut hello = Hello {
            protocol: 1,
            runner_tool_id: "runner".into(),
            runner_sha256: "0".repeat(64),
            windows_build: "26100.1".into(),
            boot_id: "1".repeat(32),
            session_ids: SessionIds { console: None },
            work_volume: WorkVolume::W,
        };
        assert_eq!(service_kill_plan(&hello, JOB).unwrap(), None);
        hello.session_ids.console = Some(1);
        for (volume, work, golden_sha256) in [
            (
                WorkVolume::W,
                r"W:\rounds",
                "363c5da5c099782bcd7c4b2f127adbbf1d895f0ff9d8cf772b0b9f32987dc983",
            ),
            (
                WorkVolume::C,
                r"C:\ProgramData\rounds\work",
                "06f2d6ce9ac5946da0c4cfcf8f8b5bffafa5824d39b2161dc2dae714b9049dc6",
            ),
        ] {
            hello.work_volume = volume;
            let plan = service_kill_plan(&hello, JOB).unwrap().unwrap();
            let out = format!(r"{work}\tests\{JOB}\service-kill\out");
            let csv = format!(r"{out}\tasklist.csv");
            let action = [
                format!(r#"/c mkdir "{out}" 2>NUL"#),
                "ping -n 6 127.0.0.1 >NUL".into(),
                r#"taskkill.exe /f /fi "SERVICES eq RoundsRunner""#.into(),
                "ping -n 3 127.0.0.1 >NUL".into(),
                format!(r#"tasklist.exe /fi "imagename eq ping.exe" /v /fo csv /nh > "{csv}""#),
                "sc.exe start RoundsRunner".into(),
            ]
            .join(" & ");
            assert_eq!(plan.create.args["path"], r"C:\Windows\System32\schtasks.exe");
            assert_eq!(plan.create.args["session"], "system");
            for call in [&plan.create, &plan.run, &plan.delete, &plan.interrupt] {
                for arg in call.args["args"].as_array().unwrap() {
                    let arg = arg.as_str().unwrap();
                    assert!(!arg.eq_ignore_ascii_case("/tr"), "task registration must not use /tr");
                    assert!(arg.encode_utf16().count() <= 260, "argv element exceeds 260 characters");
                }
            }

            let bytes = &plan.task_xml;
            assert_eq!(&bytes[..2], &[0xff, 0xfe]);
            assert_eq!(bytes.len() % 2, 0);
            let xml = String::from_utf16(
                &bytes[2..]
                    .as_chunks::<2>()
                    .0
                    .iter()
                    .map(|pair| u16::from_le_bytes(*pair))
                    .collect::<Vec<_>>(),
            )
            .unwrap();
            assert!(xml.starts_with(r#"<?xml version="1.0" encoding="UTF-16"?>"#));
            let doc = roxmltree::Document::parse(&xml).unwrap();
            let root = doc.root_element();
            assert_eq!(root.tag_name().name(), "Task");
            assert_eq!(
                root.tag_name().namespace(),
                Some("http://schemas.microsoft.com/windows/2004/02/mit/task")
            );
            assert_eq!(root.attribute("version"), Some("1.2"));
            assert!(!root.children().any(|node| node.has_tag_name("Triggers")));
            let principal = child(child(root, "Principals"), "Principal");
            assert_eq!(child(principal, "UserId").text(), Some("S-1-5-18"));
            assert_eq!(child(principal, "RunLevel").text(), Some("HighestAvailable"));
            let settings = child(root, "Settings");
            for (name, value) in [
                ("MultipleInstancesPolicy", "IgnoreNew"),
                ("DisallowStartIfOnBatteries", "false"),
                ("StopIfGoingOnBatteries", "false"),
                ("ExecutionTimeLimit", "PT5M"),
                ("Enabled", "true"),
            ] {
                assert_eq!(child(settings, name).text(), Some(value));
            }
            let actions = child(root, "Actions");
            assert_eq!(actions.children().filter(roxmltree::Node::is_element).count(), 1);
            let exec = child(actions, "Exec");
            assert_eq!(child(exec, "Command").text(), Some(r"C:\Windows\System32\cmd.exe"));
            let decoded = child(exec, "Arguments").text().unwrap();
            assert!(
                decoded.encode_utf16().count() <= 8_191,
                "decoded Arguments exceeds 8,191 characters"
            );
            assert_eq!(decoded, action);
            assert_eq!(format!("{:x}", Sha256::digest(bytes)), golden_sha256);

            let xml_path = format!(r"{work}\tests\{JOB}\service-kill\task.xml");
            assert_eq!(plan.put.op, "put");
            assert_eq!(
                plan.put.args,
                json!({
                    "guest_path": xml_path,
                    "bytes": bytes.len(),
                    "sha256": golden_sha256,
                })
            );
            assert_eq!(
                plan.create.args["args"],
                json!(["/create", "/f", "/tn", "RoundsCheckServiceKill", "/xml", xml_path])
            );
            assert_eq!(plan.run.args["args"], json!(["/run", "/tn", "RoundsCheckServiceKill"]));
            assert_eq!(plan.interrupt.args["path"], r"C:\Windows\System32\cmd.exe");
            assert_eq!(
                plan.interrupt.args["args"],
                json!(["/c", "ping", "-n", "60", "127.0.0.1", ">NUL"])
            );
            assert_eq!(plan.interrupt.args["session"], "interactive");
            assert_eq!(plan.interrupt.timeout_ms, 90_000);
            assert_eq!(plan.expected_boot_id, hello.boot_id);
            assert_eq!(plan.get.op, "get");
            assert_eq!(plan.get.args["guest_path"], csv);
            assert_eq!(
                plan.delete.args["args"],
                json!(["/delete", "/f", "/tn", "RoundsCheckServiceKill"])
            );
        }
        assert!(service_kill_plan(&hello, "job&exit").is_err());
        assert!(service_kill_plan(&hello, &"a".repeat(32)).is_err());
    }

    // Specification vectors shaped like tasklist.exe /v /fo csv /nh output.
    #[test]
    fn evaluates_tasklist_csv_spec_vectors() {
        let system = r#""ping.exe","4108","Services","0","1,452 K","Unknown","NT AUTHORITY\SYSTEM","0:00:00","N/A""#;
        let console =
            r#""PING.EXE","4192","Console","1","1,536 K","Running","DESKTOP\Runner","0:00:00","A ""quoted"", title""#;
        let mixed = format!("{system}\r\n{console}\r\n");
        assert!(no_console_ping(&format!("{EMPTY_TASKLIST}\r\n"), "runner").unwrap());
        assert!(no_console_ping(system, "runner").unwrap());
        assert!(!no_console_ping(&mixed, "runner").unwrap());
        assert!(!no_console_ping(&mixed, r"desktop\RUNNER").unwrap());
        assert!(no_console_ping(&mixed, r"other\runner").unwrap());
        assert!(no_console_ping(&system.replace(r"NT AUTHORITY\SYSTEM", "N/A"), "runner").is_err());
        assert!(no_console_ping(&system.replace(r"NT AUTHORITY\SYSTEM", ""), "runner").is_err());
        assert!(no_console_ping(&system.replace("ping.exe", "cmd.exe"), "runner").is_err());
        for malformed in ["", "ERROR: Access is denied.", "\"ping.exe\",\"4192\"", "\"ping.exe\","] {
            assert!(no_console_ping(malformed, "runner").is_err());
        }
    }
}

#[cfg(unix)]
pub mod suite;
