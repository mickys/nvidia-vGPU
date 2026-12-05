use super::*;
use rounds_core::exchange::Exchange;
use serde::{Deserialize, Serialize};
use std::time::{SystemTime, UNIX_EPOCH};

const NAMESPACE: &str = "rounds-child-release";
const PRINCIPAL: &str = "rounds-scheduler";
const SIGNERS: &str = "/etc/rounds/scheduler-signers";

pub(super) fn preflight(commands: &mut impl Commands) -> io::Result<()> {
    let reply = commands.run_with_timeout(
        &["ssh-keygen", "-Y", "match-principals", "-I", PRINCIPAL, "-f", SIGNERS],
        CRYPTO_TIMEOUT,
    )?;
    if reply.exit != Some(0) {
        return Err(lifecycle::refuse(
            "configure the rounds-scheduler principal in /etc/rounds/scheduler-signers",
        ));
    }
    Ok(())
}

const TTL_US: u64 = 60_000_000;
pub(super) const CRYPTO_TIMEOUT: Duration = Duration::from_secs(10);

#[derive(Debug, Deserialize, Eq, PartialEq, Serialize)]
pub(crate) struct Scope {
    child: String,
    seq: u64,
    hold_seq: Option<u64>,
}

impl Scope {
    pub(super) fn read(state: &host::Ledger, slot: &str) -> Self {
        let child = format!("child/rounds/{slot}");
        let seq = state
            .get(&child)
            .and_then(|row| row["seq"].as_u64())
            .unwrap_or_default();
        let hold_seq = active_hold(state, slot).and_then(|row| row["seq"].as_u64());
        Self { child, seq, hold_seq }
    }
}

fn active_hold<'a>(state: &'a host::Ledger, slot: &str) -> Option<&'a Value> {
    state
        .get(&format!("stop-hold/{slot}"))
        .filter(|row| row["op"] == "held")
}

#[derive(Deserialize, Serialize)]
struct Permit {
    slot: String,
    scope: Scope,
    action: String,
    issued_us: u64,
    released_utc: Option<String>,
}

fn now_us() -> io::Result<u64> {
    u64::try_from(
        SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map_err(io::Error::other)?
            .as_micros(),
    )
    .map_err(io::Error::other)
}

#[cfg(target_os = "linux")]
pub(crate) fn issue(
    slot: &str,
    action: &str,
    scope: Scope,
    released_utc: Option<&str>,
) -> io::Result<(String, String)> {
    let key = std::env::home_dir()
        .ok_or_else(|| io::Error::other("scheduler home missing"))?
        .join(".ssh/rounds-edi");
    issue_with_key(slot, action, scope, released_utc, &key)
}

#[cfg(target_os = "linux")]
pub(crate) fn issue_with_key(
    slot: &str,
    action: &str,
    scope: Scope,
    released_utc: Option<&str>,
    key: &Path,
) -> io::Result<(String, String)> {
    let permit = serde_json::to_string(&Permit {
        slot: slot.into(),
        scope,
        action: action.into(),
        issued_us: now_us()?,
        released_utc: released_utc.map(str::to_owned),
    })?;
    let key = key.to_str().ok_or_else(usage_path)?;
    let signature = Live.run_with_input(
        &["ssh-keygen", "-Y", "sign", "-f", key, "-n", NAMESPACE],
        permit.as_bytes(),
        CRYPTO_TIMEOUT,
    )?;
    if signature.exit != Some(0) {
        return Err(io::Error::other("scheduler could not sign child release permit"));
    }
    Ok((
        permit,
        signature
            .stdout
            .filter(|sig| !sig.is_empty())
            .ok_or_else(|| io::Error::other("missing release signature"))?,
    ))
}

pub(super) fn consume(
    commands: &mut impl Commands,
    dir: &Path,
    journal: &mut lifecycle::Journal,
    slot: &str,
    action: &str,
    authorization: Option<(&str, &str)>,
) -> io::Result<()> {
    let denied = || lifecycle::refuse("valid scheduler release permit required");
    let (body, signature) = authorization.ok_or_else(denied)?;
    let permit: Permit = serde_json::from_str(body).map_err(|_| denied())?;
    let key = format!("release-permit/{slot}");
    let used = journal
        .state
        .get(&key)
        .and_then(|row| row["issued_us"].as_u64())
        .unwrap_or_default();
    if permit.slot != slot
        || permit.scope != Scope::read(&journal.state, slot)
        || permit.action != action
        || permit.issued_us <= used
        || !fresh(permit.issued_us)?
        || signature.len() > 4096
    {
        return Err(denied());
    }
    if let Some(hold) = active_hold(&journal.state, slot) {
        let held = hold["ts"].as_str().ok_or_else(denied)?;
        if permit.released_utc.as_deref().is_none_or(|released| released < held) {
            return Err(denied());
        }
    }
    let path = dir.join("release-permit.sig");
    match fs::remove_file(&path) {
        Ok(()) => (),
        Err(error) if error.kind() == io::ErrorKind::NotFound => (),
        Err(error) => return Err(error),
    }
    use std::{io::Write, os::unix::fs::OpenOptionsExt};
    let mut file = fs::OpenOptions::new()
        .create_new(true)
        .write(true)
        .mode(0o600)
        .open(&path)?;
    let result = file
        .write_all(signature.as_bytes())
        .and_then(|()| verify(commands, &path, body));
    fs::remove_file(&path)?;
    if result?.exit != Some(0) || !fresh(permit.issued_us)? {
        return Err(denied());
    }
    journal.append(
        "release-permit",
        &key,
        "consumed",
        json!({"issued_us":permit.issued_us}),
    )
}

fn fresh(issued_us: u64) -> io::Result<bool> {
    Ok(now_us()?.checked_sub(issued_us).is_some_and(|age| age < TTL_US))
}

fn verify(commands: &mut impl Commands, signature: &Path, body: &str) -> io::Result<Exchange> {
    commands.run_with_input(
        &[
            "ssh-keygen",
            "-Y",
            "verify",
            "-f",
            SIGNERS,
            "-I",
            PRINCIPAL,
            "-n",
            NAMESPACE,
            "-s",
            signature.to_str().ok_or_else(usage_path)?,
        ],
        body.as_bytes(),
        CRYPTO_TIMEOUT,
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;

    struct Fake<'a> {
        body: &'a str,
        verified: Cell<u32>,
    }

    impl Commands for Fake<'_> {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            panic!("mutation reached host transport: {argv:?}");
        }

        fn run_with_input(&mut self, argv: &[&str], input: &[u8], timeout: Duration) -> io::Result<Exchange> {
            assert_eq!(timeout, CRYPTO_TIMEOUT);
            assert_eq!(&argv[..3], ["ssh-keygen", "-Y", "verify"]);
            self.verified.set(self.verified.get() + 1);
            let signature = fs::read(argv.last().unwrap())?;
            Ok(Exchange {
                exit: Some(i32::from(
                    input != self.body.as_bytes() || signature != b"scheduler signature",
                )),
                ..Exchange::default()
            })
        }
    }

    #[test]
    fn host_refuses_manual_reset_and_release_and_consumes_only_bound_permits() {
        let root = std::env::temp_dir().join(format!("pt506-permit-{}", std::process::id()));
        let dir = root.join("slots/c01");
        fs::create_dir_all(&dir).unwrap();
        for path in [root.join("ledger.lock"), dir.join("slot.json")] {
            fs::write(path, b"").unwrap();
        }
        let ledger = root.join("ledger.jsonl");
        fs::write(
            &ledger,
            concat!(
                "{\"id\":\"custody/rounds\",\"kind\":\"custody\",\"op\":\"created\",\"seq\":1}\n",
                "{\"id\":\"child/rounds/c01\",\"kind\":\"child\",\"op\":\"created\",\"seq\":2}\n",
                "{\"id\":\"stop-hold/c01\",\"kind\":\"stop-hold\",\"op\":\"held\",\"seq\":3,\"ts\":\"2026-12-05T00:00:00Z\"}\n"
            ),
        )
        .unwrap();
        let body = serde_json::to_string(&Permit {
            slot: "c01".into(),
            scope: Scope {
                child: "child/rounds/c01".into(),
                seq: 2,
                hold_seq: Some(3),
            },
            action: "reset".into(),
            issued_us: now_us().unwrap(),
            released_utc: Some("2026-12-05T00:01:00Z".into()),
        })
        .unwrap();
        let mut fake = Fake {
            body: &body,
            verified: Cell::new(0),
        };
        let before = fs::read(&ledger).unwrap();
        for action in ["reset", "release"] {
            let error = dispatch(&root, &["child", action, "c01"], &mut fake, &|| false).unwrap_err();
            assert!(
                error.to_string().contains("valid scheduler release permit required"),
                "{error}"
            );
        }
        assert_eq!(fs::read(&ledger).unwrap(), before);
        let mut journal = lifecycle::Journal::open(&root).unwrap();
        let valid = Some((body.as_str(), "scheduler signature"));
        for (slot, action, auth) in [
            ("c02", "reset", valid),
            ("c01", "release", valid),
            ("c01", "reset", Some((body.as_str(), "forged signature"))),
        ] {
            assert_eq!(
                consume(&mut fake, &dir, &mut journal, slot, action, auth)
                    .unwrap_err()
                    .kind(),
                io::ErrorKind::PermissionDenied
            );
        }
        for (field, value) in [
            ("issued_us", json!(now_us().unwrap().saturating_sub(TTL_US))),
            ("released_utc", Value::Null),
            ("scope", json!({"child":"child/rounds/c01","seq":1,"hold_seq":3})),
            ("scope", json!({"child":"child/rounds/c01","seq":2,"hold_seq":null})),
        ] {
            let mut altered: Value = serde_json::from_str(&body).unwrap();
            altered[field] = value;
            let altered = altered.to_string();
            assert_eq!(
                consume(
                    &mut fake,
                    &dir,
                    &mut journal,
                    "c01",
                    "reset",
                    Some((&altered, "scheduler signature"))
                )
                .unwrap_err()
                .kind(),
                io::ErrorKind::PermissionDenied
            );
        }
        assert_eq!(fake.verified.get(), 1);
        consume(&mut fake, &dir, &mut journal, "c01", "reset", valid).unwrap();
        assert_eq!(fake.verified.get(), 2);
        // Reopening reproduces a process restart after consuming the token.
        let mut journal = lifecycle::Journal::open(&root).unwrap();
        assert_eq!(
            consume(&mut fake, &dir, &mut journal, "c01", "reset", valid)
                .unwrap_err()
                .kind(),
            io::ErrorKind::PermissionDenied
        );
        assert_eq!(fake.verified.get(), 2);
        fs::remove_dir_all(root).unwrap();
    }
}
