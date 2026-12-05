use super::*;
use rounds_core::exchange::Exchange;
use rounds_core::host::xid::{Attribution, Event, StopFault, journal_row};
use std::collections::BTreeMap;

pub(super) struct Guard<'a, C> {
    pub(super) root: &'a Path,
    pub(super) slot: &'a str,
    pub(super) since_us: Option<u64>,
    pub(super) commands: C,
}

impl<C: Commands> Guard<'_, C> {
    fn check(&mut self, timeout: Duration) -> io::Result<()> {
        let _ledger = lifecycle::lock(&self.root.join("ledger.lock"), timeout, &|| false)?;
        let mut journal = lifecycle::Journal::open(self.root)?;
        let key = format!("stop-hold/{}", self.slot);
        if let Some(record) = journal.state.get(&key)
            && record["op"] == "held"
        {
            return Err(io::Error::other(serde_json::from_value::<StopFault>(
                record["fault"].clone(),
            )?));
        }
        let since_us = if let Some(since) = self.since_us {
            since
        } else if let Ok(child) = lifecycle::child_id(&journal.state, self.slot) {
            let seconds = journal.state[&child]["ts"]
                .as_str()
                .and_then(rounds_core::state::parse_utc_seconds);
            u64::try_from(
                seconds
                    .ok_or_else(|| io::Error::other("missing child journal boundary"))?
                    .as_micros(),
            )
            .map_err(io::Error::other)?
        } else {
            // Reconciliation can stop an unledgered domain. It has no managed child evidence.
            return Ok(());
        };
        let config: Value = serde_json::from_slice(&fs::read(self.root.join("config.json"))?)?;
        let slots = host::SLOTS[1..]
            .iter()
            .filter_map(|slot| {
                config["slots"][slot]["mdev"]
                    .as_str()
                    .map(|uuid| ((*slot).to_owned(), uuid.to_ascii_lowercase()))
            })
            .collect::<BTreeMap<_, _>>();
        if !slots.contains_key(self.slot) {
            return Err(io::Error::other("missing slot mdev for shutdown check"));
        }
        let reply = self.commands.run_with_timeout(
            &[
                "journalctl",
                "--boot",
                "--no-pager",
                "--output=json",
                "--output-fields=MESSAGE,SYSLOG_IDENTIFIER,SYSLOG_PID,_PID",
                "--grep=NVRM:.*Xid|[Ss]tart",
                "_TRANSPORT=kernel",
                "+",
                "SYSLOG_IDENTIFIER=nvidia-vgpu-mgr",
            ],
            timeout.min(Duration::from_secs(15)),
        )?;
        let rows = reply
            .stdout
            .as_deref()
            .ok_or_else(|| io::Error::other("missing shutdown journal output"))?;
        // journalctl --grep exits 1 with empty output when there are no matches.
        if reply.exit != Some(0)
            && !(reply.exit == Some(1) && rows.is_empty() && reply.stderr.as_deref().unwrap_or("").is_empty())
        {
            return Err(io::Error::other("cannot sample Edi journal before shutdown"));
        }
        let mut attribution = Attribution::default();
        for line in rows.lines() {
            if let Some(row) = journal_row(&serde_json::from_str(line)?, since_us)?
                && let Some(Event::Fault(fault)) = attribution.observe(&row.message, &slots)
                && let Some(timestamp_us) = row.timestamp_us.filter(|_| !row.historical)
                && fault.slot.as_deref().is_none_or(|slot| slot == self.slot)
            {
                let fault = StopFault {
                    fault,
                    timestamp_us,
                    journal: rows.into(),
                };
                journal.append("stop-hold", &key, "held", json!({"fault":fault}))?;
                return Err(io::Error::other(fault));
            }
        }
        Ok(())
    }
}

impl<C: Commands> Commands for Guard<'_, C> {
    fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
        self.run_with_timeout(argv, Duration::from_secs(30))
    }

    fn run_with_timeout(&mut self, argv: &[&str], timeout: Duration) -> io::Result<Exchange> {
        let began = std::time::Instant::now();
        if matches!(argv, ["virsh", "shutdown" | "destroy", _]) {
            self.check(timeout)?;
        }
        let remaining = timeout.saturating_sub(began.elapsed());
        if remaining.is_zero() {
            return Err(io::Error::new(
                io::ErrorKind::TimedOut,
                "shutdown check exhausted command budget",
            ));
        }
        self.commands.run_with_timeout(argv, remaining)
    }
}

pub(super) fn clear(journal: &mut lifecycle::Journal, slot: &str) -> io::Result<()> {
    let key = format!("stop-hold/{slot}");
    if journal.state.get(&key).is_some_and(|record| record["op"] == "held") {
        journal.append("stop-hold", &key, "cleared", json!({"fault":null}))?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Fake {
        lock: PathBuf,
        journal: String,
        calls: Vec<String>,
        running: bool,
    }

    impl Commands for Fake {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            let what = argv.get(1).copied().unwrap_or_default();
            self.calls.push(what.into());
            let stdout = match argv {
                ["virsh", "domstate", "vgpu-round-c01"] if self.running => "running",
                ["virsh", "domstate", "vgpu-round-c01"] => "shut off",
                ["journalctl", ..] => {
                    let lock = fs::File::open(&self.lock)?;
                    assert!(matches!(lock.try_lock(), Err(fs::TryLockError::WouldBlock)));
                    &self.journal
                }
                ["virsh", "shutdown" | "destroy", "vgpu-round-c01"] => {
                    self.running = false;
                    ""
                }
                ["systemctl", "stop" | "reset-failed", _] => "",
                _ => panic!("unexpected command: {argv:?}"),
            };
            Ok(Exchange {
                exit: Some(0),
                stdout: Some(stdout.into()),
                ..Exchange::default()
            })
        }
    }

    #[test]
    fn host_stop_checks_for_xid_after_running_check_and_holds_guest() {
        let root = std::env::temp_dir().join(format!("pt506-stop-{}", std::process::id()));
        let dir = root.join("slots/c01");
        fs::create_dir_all(&dir).unwrap();
        let lock = dir.join("slot.json");
        for path in [root.join("ledger.lock"), lock.clone()] {
            fs::write(path, b"").unwrap();
        }
        let ledger = root.join("ledger.jsonl");
        fs::write(
            &ledger,
            "{\"id\":\"custody/rounds\",\"kind\":\"custody\",\"op\":\"created\",\"seq\":1}\n",
        )
        .unwrap();
        let uuid = "00000000-0000-0000-0000-000000000001";
        let other_uuid = "00000000-0000-0000-0000-000000000002";
        fs::write(
            root.join("config.json"),
            json!({"slots":{"c01":{"mdev":uuid},"c02":{"mdev":other_uuid}}}).to_string(),
        )
        .unwrap();
        let row = |time: &str, msg: &str| format!("{}\n", json!({"__REALTIME_TIMESTAMP":time, "MESSAGE":msg}));
        let history = [
            row("1", &format!("nvidia-vgpu-mgr[321]: start {uuid}")),
            row("2", &format!("nvidia-vgpu-mgr[456]: start {other_uuid}")),
            row("3", "NVRM: Xid 43, pid=321"),
            row("11", "NVRM: Xid 43, pid=456"),
        ]
        .concat();
        let args = ["child", "stop", "c01", "--since-us", "10", "--require-clean"];
        let mut fake = Fake {
            lock,
            journal: history.clone(),
            calls: vec![],
            running: true,
        };
        assert_eq!(dispatch(&root, &args, &mut fake, &|| false).unwrap().0, 0);
        assert!(!fake.running);
        fake.calls.clear();
        fake.running = true;
        fake.journal.push_str(&row("12", "NVRM: Xid 43, pid=321"));
        let (exit, result) = dispatch(&root, &args, &mut fake, &|| false).unwrap();
        assert_eq!(exit, 2, "Xid after the scheduler boundary must veto host shutdown");
        assert_eq!(fake.calls, ["domstate", "--boot"]);
        assert!(fake.running);
        assert_eq!(result["stop_fault"]["fault"]["xid"], 43);
        assert_eq!(result["stop_fault"]["fault"]["slot"], "c01");
        assert!(result["stop_fault"]["journal"].as_str().unwrap().contains("pid=321"));
        assert_eq!(lifecycle::read_state(&root).unwrap()["stop-hold/c01"]["op"], "held");
        fake.journal = history;
        let hard = ["child", "stop", "c01", "--hard"];
        assert_eq!(dispatch(&root, &hard, &mut fake, &|| false).unwrap().0, 2);
        assert!(fake.running);
        fs::remove_dir_all(root).unwrap();
    }
}
