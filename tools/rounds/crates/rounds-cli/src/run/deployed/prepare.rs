use rounds_core::base::build::HostReply;
use rounds_core::result::Snapshot;
use rounds_core::run::{Child, PulledEvidence, snapshot_key};
use rounds_core::runner_check::{Call, suite};
use rounds_core::runner_session::Hello;
use rounds_core::state::invalid;
use serde_json::{Value, json};
use std::io;
use std::time::{Duration, Instant};

pub(super) fn child(
    slot: &str,
    artifact: Option<&str>,
    timeout: Duration,
    mut request: impl FnMut(&[&str], Duration) -> io::Result<HostReply>,
) -> io::Result<Child> {
    let deadline = Instant::now() + timeout;
    let mut call = |args: &[&str], seconds| {
        let budget = remaining(deadline)?.min(Duration::from_secs(seconds));
        let reply = request(args, budget)?;
        if reply.exit != 0 {
            return Err(io::Error::other(format!("host {args:?} failed: {reply:?}")));
        }
        Ok(reply.data)
    };
    let bases = call(&["base", "list"], 120)?;
    let base = bases["bases"]
        .as_array()
        .into_iter()
        .flatten()
        .find(|row| row["current"] == true)
        .ok_or_else(|| invalid("no current published base"))?;
    let base_id = field(base, "base_id")?;
    let runner_sha = field(
        &crate::runner_check::recorded_base(&bases, base_id)?["components"],
        "runner_sha256",
    )?;
    if runner_sha.len() != 64
        || !runner_sha
            .bytes()
            .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
    {
        return Err(invalid("invalid recorded runner digest"));
    }
    let base_ref = format!("base/{base_id}");
    let mut snapshot = None;
    if let Some(artifact) = artifact {
        let status = call(&["child", "status", slot], 30)?;
        if status["domain_state"] == "shut off" && status["child"]["base"] == base_ref {
            let key = snapshot_key(artifact, base_id)?;
            let restore = call(&["snapshot", "restore", slot, &key], 900)?;
            snapshot = match restore["found"].as_bool() {
                Some(true) => Some(Snapshot { key, used: true }),
                Some(false) => None,
                None => return Err(invalid("missing snapshot restore result")),
            };
        }
    }
    if snapshot.is_none() {
        call(&["child", "reset", slot], 300)?;
    }
    let status = call(&["child", "status", slot, "--binding"], 30)?;
    if status["slot"] != slot || status["domain_state"] != "shut off" || status["child"]["base"] != base_ref {
        return Err(invalid(
            "prepared child status does not match the slot and recorded base",
        ));
    }
    let id = field(&status["child"], "id")?;
    if id != format!("child/rounds/{slot}") {
        return Err(invalid("prepared child is outside managed custody"));
    }
    Ok(Child {
        id: id.into(),
        base_id: base_id.into(),
        base_recorded: true,
        snapshot,
        // The guest supplies its actual PnP instance after start and install.
        instance_id: String::new(),
        runner_path: r"C:\ProgramData\rounds\bin\rounds-runner.exe".into(),
        expected_runner_sha256: runner_sha.into(),
        host: serde_json::from_value(status["host"].clone())?,
    })
}

fn field<'a>(row: &'a Value, name: &str) -> io::Result<&'a str> {
    row[name]
        .as_str()
        .filter(|value| !value.is_empty())
        .ok_or_else(|| invalid(format!("missing {name}")))
}

fn remaining(deadline: Instant) -> io::Result<Duration> {
    let remaining = deadline.saturating_duration_since(Instant::now());
    if remaining.is_zero() {
        return Err(io::Error::new(
            io::ErrorKind::TimedOut,
            "run host step budget exhausted",
        ));
    }
    Ok(remaining)
}

pub(super) fn pull_evidence(
    hello: &Hello,
    timeout: Duration,
    mut request: impl FnMut(Call, Instant, &mut Vec<u8>) -> io::Result<Value>,
) -> io::Result<Vec<PulledEvidence>> {
    let deadline = Instant::now() + timeout;
    remaining(deadline)?;
    let mut log = serde_json::to_vec(&json!({"hello":hello}))?;
    log.push(b'\n');
    let mut files = vec![PulledEvidence {
        path: "evidence/guest/runner.jsonl".into(),
        data: log,
        kind: "log".into(),
    }];
    if hello.session_ids.console.is_some() {
        let mut payload = Vec::new();
        let reply = request(suite::screenshot_request(), deadline, &mut payload)?;
        if !suite::valid_screenshot(&reply, &payload) {
            return Err(invalid("screenshot dimensions or PNG length differ"));
        }
        files.push(PulledEvidence {
            path: "evidence/guest/screenshot.png".into(),
            data: payload,
            kind: "screenshot".into(),
        });
    }
    Ok(files)
}

#[cfg(test)]
mod tests {
    use super::*;
    use rounds_core::runner_session::{SessionIds, WorkVolume};

    const ARTIFACT: &str = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    const RUNNER: &str = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";

    fn response(exit: u8, data: Value) -> HostReply {
        HostReply {
            exit,
            data,
            refused_reason: None,
            error: None,
        }
    }

    fn bases() -> Value {
        json!({"bases":[
            {"base_id":"b0004","current":false},
            {"base_id":"b0005","current":true,"recorded":true,"components":{"runner_sha256":RUNNER}}]})
    }

    fn status(base: &str) -> Value {
        json!({"slot":"c04","domain_state":"shut off",
            "child":{"id":"child/rounds/c04","base":format!("base/{base}")},
            "host":{"nvidia_driver_version":"580","vgpu_manager_version":"580","mdev_type":"nvidia-945"}})
    }

    #[test]
    fn current_base_snapshot_restores_or_resets_after_miss() {
        for (artifact, prior_base, restore, reset) in [
            (None, "b0005", false, true),
            (Some(ARTIFACT), "b0004", false, true),
            (Some(ARTIFACT), "b0005", false, true),
            (Some(ARTIFACT), "b0005", true, false),
        ] {
            let key = snapshot_key(ARTIFACT, "b0005").unwrap();
            let mut calls = vec!["base"];
            if artifact.is_some() {
                calls.push("status");
                if prior_base == "b0005" {
                    calls.push("restore");
                }
            }
            if reset {
                calls.push("reset");
            }
            calls.push("binding");
            let mut calls = calls.into_iter();
            let result = child("c04", artifact, Duration::from_secs(900), |args, timeout| {
                assert!(!timeout.is_zero() && timeout <= Duration::from_secs(900));
                let data = match (calls.next(), args) {
                    (Some("base"), ["base", "list"]) => bases(),
                    (Some("status"), ["child", "status", "c04"]) => status(prior_base),
                    (Some("restore"), ["snapshot", "restore", "c04", supplied]) if *supplied == key => {
                        json!({"found":restore})
                    }
                    (Some("reset"), ["child", "reset", "c04"]) => json!({}),
                    (Some("binding"), ["child", "status", "c04", "--binding"]) => status("b0005"),
                    step => panic!("unexpected host call {step:?}"),
                };
                Ok(response(0, data))
            })
            .unwrap();
            assert!(calls.next().is_none());
            assert_eq!(result.id, "child/rounds/c04");
            assert_eq!(result.base_id, "b0005");
            assert!(result.base_recorded);
            assert_eq!(result.expected_runner_sha256, RUNNER);
            assert_eq!(result.host.mdev_type, "nvidia-945");
            assert_eq!(
                result.snapshot.map(|snapshot| (snapshot.key, snapshot.used)),
                restore.then_some((key, true))
            );
        }
    }

    #[test]
    fn a_failed_restore_never_falls_back_to_reset() {
        let mut calls = 0;
        let error = child("c04", Some(ARTIFACT), Duration::from_secs(900), |args, _| {
            calls += 1;
            Ok(match args {
                ["base", "list"] => response(0, bases()),
                ["child", "status", "c04"] => response(0, status("b0005")),
                ["snapshot", "restore", "c04", _] => response(2, json!({"found":false})),
                _ => panic!("mutation after restore failure: {args:?}"),
            })
        })
        .err()
        .unwrap();
        assert_eq!(calls, 3);
        assert!(error.to_string().contains("restore"));
    }

    #[test]
    fn pull_evidence_checks_the_screenshot_and_preserves_hello() {
        let mut hello = Hello {
            protocol: 1,
            runner_tool_id: "tool".into(),
            runner_sha256: RUNNER.into(),
            windows_build: "26100".into(),
            boot_id: "boot".into(),
            session_ids: SessionIds { console: Some(1) },
            work_volume: WorkVolume::W,
        };
        let pull = |width| {
            pull_evidence(&hello, Duration::from_secs(600), |call, deadline, payload| {
                assert_eq!(call.op, "screenshot");
                assert!(deadline > Instant::now());
                rounds_core::png::write_bgrx(payload, 1, 1, &[0; 4])?;
                Ok(json!({"width":width,"height":1}))
            })
        };
        let files = pull(1).unwrap();
        assert_eq!(files[0].path, "evidence/guest/runner.jsonl");
        assert_eq!(
            serde_json::from_slice::<Value>(&files[0].data).unwrap(),
            json!({"hello":hello})
        );
        assert_eq!(files[1].path, "evidence/guest/screenshot.png");
        assert_eq!(pull(2).err().unwrap().kind(), io::ErrorKind::InvalidInput);
        hello.session_ids.console = None;
        assert_eq!(
            pull_evidence(&hello, Duration::from_secs(600), |_, _, _| panic!(
                "headless screenshot"
            ))
            .unwrap()
            .len(),
            1
        );
    }
}
