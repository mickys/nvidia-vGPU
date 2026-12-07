use super::*;
use rounds_core::exchange::Exchange;
use serde::{Deserialize, Serialize};
use std::time::{SystemTime, UNIX_EPOCH};

const NAMESPACE: &str = "rounds-child-release";
const PRINCIPAL: &str = "rounds-scheduler";
const SIGNERS: &str = "/etc/rounds/scheduler-signers";

fn signers(root: &Path) -> PathBuf {
    #[cfg(test)]
    if root != Path::new("/mnt/vgpu") {
        return root.join("allowed");
    }
    let _ = root;
    PathBuf::from(SIGNERS)
}

pub(super) fn preflight(root: &Path, commands: &mut impl Commands) -> io::Result<()> {
    use std::os::unix::fs::MetadataExt;

    let denied = || lifecycle::refuse("configure the rounds-scheduler principal in /etc/rounds/scheduler-signers");
    let path = signers(root);
    let owner = if cfg!(test) && path != Path::new(SIGNERS) {
        fs::metadata(root)?.uid()
    } else {
        0
    };
    let metadata = fs::symlink_metadata(&path).map_err(|_| denied())?;
    if !metadata.is_file() || metadata.uid() != owner || metadata.mode() & 0o022 != 0 || metadata.mode() & 0o400 == 0 {
        return Err(denied());
    }
    let contents = fs::read_to_string(path).map_err(|_| denied())?;
    let mut found = false;
    for line in contents.lines().map(|line| line.trim_start_matches([' ', '\t'])) {
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let mut fields = line.split([' ', '\t']).filter(|field| !field.is_empty());
        let (Some(principal), Some(kind), Some(key)) = (fields.next(), fields.next(), fields.next()) else {
            return Err(denied());
        };
        // Accept literal principals and bare public keys. OpenSSH's fingerprint
        // command checks the key encoding and algorithm without SSHSIG discovery.
        if !principal
            .bytes()
            .all(|byte| byte.is_ascii_alphanumeric() || b"-_.@".contains(&byte))
            || kind.chars().chain(key.chars()).any(char::is_whitespace)
            || commands
                .run_with_input(
                    &["/usr/bin/ssh-keygen", "-l", "-f", "/dev/stdin"],
                    format!("{kind} {key}\n").as_bytes(),
                    CRYPTO_TIMEOUT,
                )?
                .exit
                != Some(0)
        {
            return Err(denied());
        }
        if found && principal == PRINCIPAL {
            return Err(denied());
        }
        found |= principal == PRINCIPAL;
    }
    if !found {
        return Err(denied());
    }
    Ok(())
}

const TTL_US: u64 = 60_000_000;
pub(crate) const CRYPTO_TIMEOUT: Duration = Duration::from_secs(10);

#[derive(Debug, Deserialize, Eq, PartialEq, Serialize)]
pub(crate) struct Scope {
    child: String,
    seq: u64,
    hold_seq: Option<u64>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    reset_base: Option<String>,
}

impl Scope {
    pub(super) fn read(state: &host::Ledger, slot: &str) -> Self {
        let child = format!("child/rounds/{slot}");
        let seq = state
            .get(&child)
            .and_then(|row| row["seq"].as_u64())
            .unwrap_or_default();
        let hold_seq = active_hold(state, slot).and_then(|row| row["seq"].as_u64());
        Self {
            child,
            seq,
            hold_seq,
            reset_base: lifecycle::current_base(state).ok(),
        }
    }

    fn for_action(mut self, action: &str) -> Self {
        if action != "reset" {
            self.reset_base = None;
        }
        self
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
    timeout: Duration,
) -> io::Result<(String, String)> {
    let key = std::env::home_dir()
        .ok_or_else(|| io::Error::other("scheduler home missing"))?
        .join(".ssh/rounds-edi");
    issue_with_key(slot, action, scope, released_utc, &key, timeout)
}

#[cfg(target_os = "linux")]
pub(crate) fn issue_with_key(
    slot: &str,
    action: &str,
    scope: Scope,
    released_utc: Option<&str>,
    key: &Path,
    timeout: Duration,
) -> io::Result<(String, String)> {
    let permit = serde_json::to_string(&Permit {
        slot: slot.into(),
        scope: scope.for_action(action),
        action: action.into(),
        issued_us: now_us()?,
        released_utc: released_utc.map(str::to_owned),
    })?;
    let key = key.to_str().ok_or_else(usage_path)?;
    let signature = Live.run_with_input(
        &["ssh-keygen", "-Y", "sign", "-f", key, "-n", NAMESPACE],
        permit.as_bytes(),
        timeout.min(CRYPTO_TIMEOUT),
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
    root: &Path,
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
    let scope = Scope::read(&journal.state, slot).for_action(action);
    if permit.slot != slot
        || (action == "reset" && scope.reset_base.is_none())
        || permit.scope != scope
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
    preflight(root, commands)?;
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
        .and_then(|()| verify(commands, &signers(root), &path, body));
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

fn verify(commands: &mut impl Commands, signers: &Path, signature: &Path, body: &str) -> io::Result<Exchange> {
    commands.run_with_input(
        &[
            "/usr/bin/ssh-keygen",
            "-Y",
            "verify",
            "-f",
            signers.to_str().ok_or_else(usage_path)?,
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
            if argv.get(1) == Some(&"-l") {
                return Live.run_with_input(argv, input, timeout);
            }
            assert_eq!(timeout, CRYPTO_TIMEOUT);
            assert_eq!(&argv[..3], ["/usr/bin/ssh-keygen", "-Y", "verify"]);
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
        fs::write(
            signers(&root),
            "rounds-scheduler ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIFthp6U1nBd8AS0CCbPIF0+CPMdCQknhwMk4P3I3yHio\n",
        )
        .unwrap();
        let ledger = root.join("ledger.jsonl");
        fs::write(
            &ledger,
            concat!(
                "{\"id\":\"custody/rounds\",\"kind\":\"custody\",\"op\":\"created\",\"seq\":1}\n",
                "{\"id\":\"child/rounds/c01\",\"kind\":\"child\",\"op\":\"created\",\"seq\":2}\n",
                "{\"id\":\"stop-hold/c01\",\"kind\":\"stop-hold\",\"op\":\"held\",\"seq\":3,\"ts\":\"2026-12-05T00:00:00Z\"}\n",
                "{\"id\":\"base/b0003\",\"kind\":\"base\",\"op\":\"published\",\"seq\":4}\n",
            ),
        )
        .unwrap();
        let body = serde_json::to_string(&Permit {
            slot: "c01".into(),
            scope: Scope {
                child: "child/rounds/c01".into(),
                seq: 2,
                hold_seq: Some(3),
                reset_base: Some("base/b0003".into()),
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
                consume(&mut fake, &root, &dir, &mut journal, slot, action, auth)
                    .unwrap_err()
                    .kind(),
                io::ErrorKind::PermissionDenied
            );
        }
        for (field, value) in [
            ("issued_us", json!(now_us().unwrap().saturating_sub(TTL_US))),
            ("released_utc", Value::Null),
            (
                "scope",
                json!({"child":"child/rounds/c01","seq":1,"hold_seq":3,"reset_base":"base/b0003"}),
            ),
            (
                "scope",
                json!({"child":"child/rounds/c01","seq":2,"hold_seq":null,"reset_base":"base/b0003"}),
            ),
        ] {
            let mut altered: Value = serde_json::from_str(&body).unwrap();
            altered[field] = value;
            let altered = altered.to_string();
            assert_eq!(
                consume(
                    &mut fake,
                    &root,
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
        let mut published = lifecycle::Journal::open(&root).unwrap();
        published
            .state
            .insert("base/b0004".into(), json!({"op":"published","seq":5}));
        assert_eq!(
            consume(&mut fake, &root, &dir, &mut published, "c01", "reset", valid)
                .unwrap_err()
                .kind(),
            io::ErrorKind::PermissionDenied
        );
        assert_eq!(fake.verified.get(), 1);
        consume(&mut fake, &root, &dir, &mut journal, "c01", "reset", valid).unwrap();
        assert_eq!(fake.verified.get(), 2);
        // Reopening reproduces a process restart after consuming the token.
        let mut journal = lifecycle::Journal::open(&root).unwrap();
        assert_eq!(
            consume(&mut fake, &root, &dir, &mut journal, "c01", "reset", valid)
                .unwrap_err()
                .kind(),
            io::ErrorKind::PermissionDenied
        );
        assert_eq!(fake.verified.get(), 2);
        fs::remove_dir_all(root).unwrap();
    }
}
