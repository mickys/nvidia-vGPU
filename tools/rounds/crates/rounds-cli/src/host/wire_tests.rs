use super::*;
use rounds_core::base::build::HostReply;
use rounds_core::exchange::Exchange;
use std::process::Command;

const SLOT: &str = "c04";
const TIMEOUT: Duration = Duration::from_secs(10);

pub(crate) struct HostFixture(PathBuf);

impl HostFixture {
    pub(crate) fn new() -> Self {
        use std::sync::atomic::AtomicUsize;
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let root = std::env::temp_dir().join(format!(
            "w506-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        let slot = root.join("slots/c04");
        let base = root.join("bases/b0003");
        fs::create_dir_all(&slot).unwrap();
        fs::create_dir_all(&base).unwrap();
        for path in [
            root.join("ledger.lock"),
            slot.join("slot.json"),
            base.join("nvram.fd"),
            base.join("tpm-state"),
        ] {
            fs::write(path, b"").unwrap();
        }
        let ledger = [
            json!({"id":"custody/rounds","kind":"custody","op":"created","seq":1}),
            json!({"id":"base/b0003","kind":"base","op":"published","seq":2}),
            json!({"id":"child/rounds/c04","kind":"child","op":"created","seq":3,"base":"base/b0003"}),
        ];
        fs::write(
            root.join("ledger.jsonl"),
            ledger.iter().map(|row| format!("{row}\n")).collect::<String>(),
        )
        .unwrap();
        fs::write(
            root.join("config.json"),
            json!({"slots":{"c04":{"mdev":"d09191a1-9f2a-4b1e-aa85-1eb870637d73"}}}).to_string(),
        )
        .unwrap();
        Self(root)
    }

    fn key(&self) -> PathBuf {
        self.0.join("scheduler")
    }

    fn configure_signer(&self) {
        let result = Command::new("/usr/bin/ssh-keygen")
            .args(["-q", "-t", "ed25519", "-N", "", "-f"])
            .arg(self.key())
            .output()
            .unwrap();
        assert!(result.status.success(), "{result:?}");
        let public = fs::read_to_string(self.0.join("scheduler.pub")).unwrap();
        fs::write(self.0.join("allowed"), format!("rounds-scheduler {public}")).unwrap();
    }

    pub(crate) fn request(&self, args: &[&str], timeout: Duration) -> io::Result<HostReply> {
        self.guarded_request(args, None, timeout)
    }

    fn guarded_request(&self, args: &[&str], fingerprint: Option<&str>, timeout: Duration) -> io::Result<HostReply> {
        let input = serde_json::to_vec(&ChildInvocation {
            args: args.iter().map(|arg| (*arg).into()).collect(),
            fingerprint: fingerprint.map(str::to_owned),
        })?;
        crate::run::request_input(self.command()?, args, input, &[], timeout)
    }

    fn command(&self) -> io::Result<Command> {
        let design = include_str!("../../../../DESIGN.md");
        let forced = design
            .split_once("command=\"/usr/local/libexec/rounds/current/rounds ")
            .unwrap()
            .1
            .split_once('"')
            .unwrap()
            .0;
        // The helper exits through the host CLI before libtest can print a result.
        // On stdout the harness contributes only its blank line and running count.
        let mut command = Command::new("/usr/bin/bash");
        command
            .args(["-c", r#"set -o pipefail; "$@" | /usr/bin/sed '1,2d'"#, "host-entry"])
            .env("PATH", "/usr/bin:/bin")
            .current_dir(&self.0)
            .arg(std::env::current_exe()?)
            .args(["--exact", "host::wire_tests::host_entry_child", "--nocapture"])
            .env("PT506_HOST_FIXTURE", &self.0)
            .env("PT506_FORCED_ARGS", forced);
        Ok(command)
    }

    fn mutate(
        &self,
        slot: &str,
        action: &str,
        released: Option<&str>,
        expected: Option<&str>,
        timeout: Duration,
    ) -> io::Result<HostReply> {
        let mut fingerprint = expected.map(str::to_owned);
        crate::run::mutate_child_with(
            slot,
            action,
            released,
            std::time::Instant::now() + timeout,
            |args, timeout| {
                let reply = self.guarded_request(args, fingerprint.as_deref(), timeout)?;
                if let Some(after) = rounds_core::queue::child_step_fingerprint(fingerprint.as_deref(), &reply)? {
                    fingerprint = Some(after.to_owned());
                }
                Ok(reply)
            },
            |slot, action, scope, released, timeout| {
                // Keep the production signer and give only its fixture process a host PATH.
                let input = serde_json::to_vec(&(slot, action, scope, released))?;
                let mut command = self.command()?;
                command.env("PT506_SIGN_PERMIT", "1");
                let reply = rounds_core::exchange::process::run(command, vec![], &input, timeout.min(TIMEOUT))?;
                if reply.exit != Some(0) {
                    return Err(io::Error::other(format!("fixture signer failed: {:?}", reply.stderr)));
                }
                Ok(serde_json::from_str(reply.stdout.as_deref().unwrap_or_default())?)
            },
        )
    }
}

impl Drop for HostFixture {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}

struct Fake(PathBuf);

impl Commands for Fake {
    fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
        let stdout = match argv {
            ["virsh", "domstate", "vgpu-round-c04"] => if self.0.join("running").is_file() {
                "running"
            } else {
                "shut off"
            }
            .to_owned(),
            ["virsh", "dumpxml", "--inactive", "vgpu-round-c04"] => if self.0.join("foreign-xml").is_file() {
                "<changed/>"
            } else {
                "<domain/>"
            }
            .into(),
            ["qemu-img", "info", "-U", "--output=json", path] => {
                let name = Path::new(path).file_name().unwrap();
                let backing = fs::read_to_string(Path::new(path).with_extension("backing"))
                    .map(PathBuf::from)
                    .unwrap_or_else(|_| self.0.join("bases/b0003").join(name));
                json!({"full-backing-filename":backing}).to_string()
            }
            ["virsh", "dumpxml", "vgpu-round-c04"] => concat!(
                "<domain><devices><channel type='unix'><source mode='bind' path='/proc/self/cwd/r'/>",
                "<target type='virtio' name='org.osvgpu.runner.0'/></channel></devices></domain>",
            )
            .into(),
            ["journalctl", ..] => fs::read_to_string(self.0.join("journal"))?,
            ["virsh", "shutdown" | "destroy", "vgpu-round-c04"] => {
                fs::remove_file(self.0.join("running"))?;
                String::new()
            }
            ["qemu-img", "create", .., "-b", backing, target] => {
                fs::write(target, b"reset")?;
                fs::write(Path::new(target).with_extension("backing"), backing)?;
                String::new()
            }
            [
                "qemu-img",
                "rebase",
                "-f",
                "qcow2",
                "-F",
                "qcow2",
                "-b",
                backing,
                target,
            ] => {
                assert!(Path::new(target).is_file());
                fs::write(Path::new(target).with_extension("backing"), backing)?;
                String::new()
            }
            ["chown" | "systemctl", ..] => String::new(),
            ["ssh-keygen" | "/usr/bin/ssh-keygen", ..] => return self.run_with_input(argv, b"", TIMEOUT),
            _ => panic!("unexpected host transport call {argv:?}"),
        };
        Ok(Exchange {
            exit: Some(0),
            stdout: Some(stdout),
            ..Exchange::default()
        })
    }

    fn run_with_input(&mut self, argv: &[&str], input: &[u8], timeout: Duration) -> io::Result<Exchange> {
        assert!(matches!(argv[0], "ssh-keygen" | "/usr/bin/ssh-keygen"));
        let allowed = self.0.join("allowed");
        let mut args = argv.to_vec();
        args[0] = "/usr/bin/ssh-keygen";
        // Keep this mapping so reverting to match-principals still exercises
        // the fixture with the modern executable.
        for arg in &mut args[1..] {
            if *arg == "/etc/rounds/scheduler-signers" {
                *arg = allowed.to_str().unwrap();
            }
        }
        if self.0.join("ssh81").is_file() {
            if matches!(&args[1..], ["-Y", "match-principals" | "find-principals", ..]) {
                return Ok(Exchange {
                    exit: Some(1),
                    stderr: Some("Too few arguments for sign/verify: missing namespace".into()),
                    ..Exchange::default()
                });
            }
            if args.starts_with(&["/usr/bin/ssh-keygen", "-Y", "verify"]) {
                fs::write(self.0.join("verified"), b"")?;
            }
        }
        Live.run_with_input(&args, input, timeout)
    }
}

#[test]
fn host_entry_child() {
    let Some(root) = std::env::var_os("PT506_HOST_FIXTURE").map(PathBuf::from) else {
        return;
    };
    if std::env::var_os("PT506_SIGN_PERMIT").is_some() {
        let (slot, action, scope, released): (String, String, permit::Scope, Option<String>) =
            serde_json::from_reader(io::stdin().lock()).unwrap();
        let reply = permit::issue_with_key(
            &slot,
            &action,
            scope,
            released.as_deref(),
            &root.join("scheduler"),
            TIMEOUT,
        )
        .unwrap();
        println!("{}", serde_json::to_string(&reply).unwrap());
        std::process::exit(0);
    }
    let args: Vec<OsString> = std::env::var("PT506_FORCED_ARGS")
        .unwrap()
        .split_whitespace()
        .map(Into::into)
        .collect();
    let exit = crate::host_entry(&args, |args, json| run_at(args, json, &root, &mut Fake(root.clone())));
    std::process::exit(exit.into());
}

#[test]
fn slot_display_stdin_eof_cancels_while_waiting_for_slot() {
    let host = HostFixture::new();
    let _slot = lifecycle::lock(&host.0.join("slots/c04/slot.json"), TIMEOUT, &|| false).unwrap();
    let ledger = host.0.join("ledger.jsonl");
    let before = fs::read(&ledger).unwrap();
    let mut input = Vec::new();
    write_operands(&mut input, &["slot", "display", SLOT, "vga"]).unwrap();
    let reply = rounds_core::exchange::process::run(host.command().unwrap(), vec![], &input, TIMEOUT).unwrap();
    assert_eq!(reply.exit, Some(1), "{reply:?}");
    let result: Value = serde_json::from_str(reply.stdout.as_deref().unwrap()).unwrap();
    assert_eq!(result["error"], "host command cancelled");
    assert_eq!(fs::read(ledger).unwrap(), before);
    assert!(!host.0.join("slots/c04/domain.xml.tmp").exists());
}

#[test]
fn init_and_adopt_stdin_eof_cancel_while_waiting_for_ledger() {
    let host = HostFixture::new();
    let _ledger = lifecycle::lock(&host.0.join("ledger.lock"), TIMEOUT, &|| false).unwrap();
    let config = host.0.join("config.json");
    let before = fs::read(&config).unwrap();
    for verb in ["init", "adopt"] {
        for args in [vec![verb], vec![verb, "--min-disk-gib", "30", "--min-gpu-mib", "6144"]] {
            let mut input = Vec::new();
            write_operands(&mut input, &args).unwrap();
            let reply = rounds_core::exchange::process::run(host.command().unwrap(), vec![], &input, TIMEOUT).unwrap();
            assert_eq!(reply.exit, Some(1), "{args:?}: {reply:?}");
            let result: Value = serde_json::from_str(reply.stdout.as_deref().unwrap()).unwrap();
            assert_eq!(result["error"], "host command cancelled", "{args:?}");
            assert_eq!(fs::read(&config).unwrap(), before);
        }
    }
}

#[test]
fn documented_host_entry_completes_signed_reset() {
    let host = HostFixture::new();
    let missing = host.request(&["child", "permit-scope", SLOT], TIMEOUT).unwrap();
    assert_eq!(missing.exit, 2);
    assert!(missing.refused_reason.unwrap().contains("scheduler-signers"));
    host.configure_signer();
    fs::write(host.0.join("slots/c04/disk.qcow2"), b"pre-reboot").unwrap();
    let expected = legacy_baseline(&host);
    let reset = host.mutate(SLOT, "reset", None, Some(&expected), TIMEOUT).unwrap();
    assert_eq!(reset.exit, 0, "{reset:?}");
    assert_eq!(fs::read(host.0.join("slots/c04/disk.qcow2")).unwrap(), b"reset");
}

#[test]
fn signed_reset_adopts_current_base_and_keeps_work_disk_contents() {
    for published in [None, Some("b0004")] {
        let host = HostFixture::new();
        host.configure_signer();
        let slot = host.0.join("slots/c04");
        fs::write(slot.join("disk.qcow2"), b"pre-reset").unwrap();
        fs::write(slot.join("work.qcow2"), b"retained").unwrap();
        let expected = baseline(&host).unwrap();
        let base = published.unwrap_or("b0003");
        let template = host.0.join("bases").join(base);
        if published.is_some() {
            fs::create_dir(&template).unwrap();
            fs::write(template.join("nvram.fd"), b"new nvram").unwrap();
            fs::write(template.join("tpm-state"), b"new tpm").unwrap();
            lifecycle::Journal::open(&host.0)
                .unwrap()
                .append("base", "base/b0004", "published", json!({}))
                .unwrap();
        }

        let scope = host.request(&["child", "permit-scope", SLOT], TIMEOUT).unwrap();
        assert_eq!(scope.data["reset_base"], format!("base/{base}"));
        let reset = host.mutate(SLOT, "reset", None, Some(&expected), TIMEOUT).unwrap();
        assert_eq!(reset.exit, 0, "{reset:?}");
        let state = lifecycle::read_state(&host.0).unwrap();
        assert_eq!(state["child/rounds/c04"]["base"], format!("base/{base}"));
        assert_eq!(fs::read(slot.join("disk.qcow2")).unwrap(), b"reset");
        assert_eq!(fs::read(slot.join("work.qcow2")).unwrap(), b"retained");
        assert_eq!(slot.join("work.backing").exists(), published.is_some());
        assert_eq!(
            fs::read(slot.join("nvram.fd")).unwrap(),
            fs::read(template.join("nvram.fd")).unwrap()
        );
        assert_eq!(
            fs::read(slot.join("tpm-state")).unwrap(),
            fs::read(template.join("tpm-state")).unwrap()
        );
        let fingerprint: Value = serde_json::from_str(reset.data["edi_fingerprint"].as_str().unwrap()).unwrap();
        for (disk, name) in ["disk.qcow2", "work.qcow2"].into_iter().enumerate() {
            assert_eq!(
                fingerprint["disks"][disk]["identity"]["backing"],
                json!(template.join(name))
            );
        }
        let status = host.request(&["child", "status", SLOT], TIMEOUT).unwrap();
        assert_eq!(status.data["child"]["base"], format!("base/{base}"));
    }
}

#[test]
fn ssh81_preflight_and_signed_reset() {
    let host = HostFixture::new();
    fs::write(host.0.join("ssh81"), b"").unwrap();
    host.configure_signer();
    let scope = host.request(&["child", "permit-scope", SLOT], TIMEOUT).unwrap();
    assert_eq!(scope.exit, 0, "{scope:?}");
    let reset = host.mutate(SLOT, "reset", None, None, TIMEOUT).unwrap();
    assert_eq!(reset.exit, 0, "{reset:?}");
    assert!(host.0.join("verified").is_file(), "reset skipped SSHSIG verification");
    assert_eq!(fs::read(host.0.join("slots/c04/disk.qcow2")).unwrap(), b"reset");
}

#[test]
fn ssh81_preflight_refuses_invalid_signer_files() {
    use std::os::unix::fs::PermissionsExt;

    let host = HostFixture::new();
    fs::write(host.0.join("ssh81"), b"").unwrap();
    host.configure_signer();
    let public = fs::read_to_string(host.0.join("scheduler.pub")).unwrap();
    let allowed = host.0.join("allowed");
    for (name, contents, mode) in [
        ("absent principal", "# no signers\n".into(), 0o644),
        ("wrong principal", format!("other {public}"), 0o644),
        (
            "malformed key",
            "rounds-scheduler ssh-ed25519 not-a-key\n".into(),
            0o644,
        ),
        (
            "malformed extra line",
            format!("rounds-scheduler {public}invalid\n"),
            0o644,
        ),
        ("writable mode", format!("rounds-scheduler {public}"), 0o664),
        ("unreadable mode", format!("rounds-scheduler {public}"), 0o000),
    ] {
        if allowed.exists() {
            fs::remove_file(&allowed).unwrap();
        }
        fs::write(&allowed, contents).unwrap();
        fs::set_permissions(&allowed, fs::Permissions::from_mode(mode)).unwrap();
        let reply = host.request(&["child", "permit-scope", SLOT], TIMEOUT).unwrap();
        assert_eq!(reply.exit, 2, "{name}: {reply:?}");
        assert!(reply.refused_reason.unwrap().contains("scheduler-signers"), "{name}");
    }
}

#[test]
fn preflight_refuses_duplicate_scheduler_records() {
    let host = HostFixture::new();
    host.configure_signer();
    let allowed = host.0.join("allowed");
    let record = fs::read_to_string(&allowed).unwrap();
    fs::write(&allowed, record.repeat(2)).unwrap();

    let reply = host.request(&["child", "permit-scope", SLOT], TIMEOUT).unwrap();
    assert_eq!(reply.exit, 2, "duplicate scheduler record: {reply:?}");
    assert!(reply.refused_reason.unwrap().contains("scheduler-signers"));
}

#[test]
fn preflight_only_accepts_space_and_tab_field_separators() {
    let host = HostFixture::new();
    host.configure_signer();
    let allowed = host.0.join("allowed");
    let record = fs::read_to_string(&allowed).unwrap();
    let (_, key) = record.split_once(' ').unwrap();

    fs::write(&allowed, format!("rounds-scheduler\t{key}")).unwrap();
    let reply = host.request(&["child", "permit-scope", SLOT], TIMEOUT).unwrap();
    assert_eq!(reply.exit, 0, "tab separator: {reply:?}");

    fs::write(&allowed, format!("rounds-scheduler\x0c{key}")).unwrap();
    let reply = host.request(&["child", "permit-scope", SLOT], TIMEOUT).unwrap();
    assert_eq!(reply.exit, 2, "form-feed separator: {reply:?}");
    assert!(reply.refused_reason.unwrap().contains("scheduler-signers"));
}

#[test]
fn audited_release_issues_the_release_permit_before_slot_reopens() {
    use rounds_core::{
        queue,
        result::{Document, Role},
        state::State,
    };
    let host = HostFixture::new();
    host.configure_signer();
    let site = host.0.join("site");
    fs::create_dir_all(site.join("src/.git")).unwrap();
    fs::create_dir(site.join("tmp")).unwrap();
    let state = State::open(&site).unwrap();
    let disk = host.0.join("slots/c04/disk.qcow2");
    fs::write(&disk, b"evidence").unwrap();
    let expected = legacy_baseline(&host);
    let record = json!({
        "schema":"rounds.slot/1", "slot":SLOT, "state":"quarantined",
        "updated_utc":"2026-12-05T00:00:00Z",
        "edi_fingerprint":expected,
        "quarantine":{"reason":"foreign-change","at_utc":"2026-12-05T00:00:00Z"}
    });
    state.json("state/slots/c04.json", &record).unwrap();
    let mut caller = Document::decode(include_bytes!("../../../../tests/fixtures/results/run.json"))
        .unwrap()
        .caller;
    caller.role = Role::Coordinator;
    queue::quarantine_release(
        &state,
        &caller,
        SLOT,
        "capture verified",
        |slot, released, fingerprint| {
            assert_eq!(fingerprint, Some(expected.as_str()));
            let audit = fs::read_to_string(state.path("state/audit.jsonl")?)?;
            assert!(audit.contains("capture verified"));
            crate::run::release_child_with(slot, released, |slot, action, released, timeout| {
                host.mutate(slot, action, Some(released), fingerprint, timeout)
            })
        },
    )
    .unwrap();
    assert!(!disk.exists());
    assert_eq!(
        lifecycle::read_state(&host.0).unwrap()["child/rounds/c04"]["op"],
        "removed"
    );
    let slot: Value = serde_json::from_slice(&fs::read(state.path("state/slots/c04.json").unwrap()).unwrap()).unwrap();
    assert_eq!(slot["state"], "needs-reset");
}

#[test]
fn documented_host_entry_relays_runner_bytes_after_argv() {
    use std::{io::Write, os::fd::AsRawFd, os::unix::net::UnixListener};
    let host = HostFixture::new();
    // Resolve the socket inside the fixture directory without putting its
    // potentially long absolute path in sun_path. The child uses its own cwd.
    let directory = fs::File::open(&host.0).unwrap();
    let socket = UnixListener::bind(format!("/proc/self/fd/{}/r", directory.as_raw_fd())).unwrap();
    // Bound the fake accept even if CLI routing regresses before it connects.
    socket.set_nonblocking(true).unwrap();
    let runner = std::thread::spawn(move || {
        let began = std::time::Instant::now();
        let mut peer = loop {
            match socket.accept() {
                Ok((peer, _)) => break peer,
                Err(error) if error.kind() == io::ErrorKind::WouldBlock && began.elapsed() < TIMEOUT => {
                    std::thread::sleep(Duration::from_millis(10));
                }
                Err(error) => panic!("fake runner accept: {error}"),
            }
        };
        peer.set_read_timeout(Some(TIMEOUT)).unwrap();
        let mut bytes = [0; 5];
        peer.read_exact(&mut bytes).unwrap();
        assert_eq!(&bytes, b"hello");
        peer.write_all(b"runner").unwrap();
    });
    let mut input = Vec::new();
    write_operands(&mut input, &["runner", SLOT]).unwrap();
    input.extend_from_slice(b"hello");
    let reply = rounds_core::exchange::process::run_with_input(host.command().unwrap(), vec![], &input, TIMEOUT, true);
    runner.join().unwrap();
    let reply = reply.unwrap();
    assert_eq!(reply.exit, Some(0), "{reply:?}");
    assert_eq!(reply.stdout.as_deref(), Some("runner"));
}

fn baseline(host: &HostFixture) -> io::Result<String> {
    let ledger = lifecycle::read_state(&host.0)?;
    let (fingerprint, valid) = host::child_fingerprint(&host.0, &mut Fake(host.0.clone()), SLOT, &ledger)?;
    assert!(valid);
    Ok(fingerprint)
}

fn legacy_baseline(host: &HostFixture) -> String {
    let mut fingerprint: Value = serde_json::from_str(&baseline(host).unwrap()).unwrap();
    fingerprint["disks"][0]["identity"]["device"] = json!(66307);
    fingerprint.to_string()
}

#[test]
fn guarded_child_step_replays_c04_reboot() {
    let capture: Value =
        serde_json::from_str(include_str!("../../../../tests/fixtures/host/fu541-c04-reboot.json")).unwrap();
    let expected = capture["expected"].as_str().unwrap();
    let observed = capture["observed"].as_str().unwrap();
    let replay = |expected: &str, observed: &str| {
        let mut dispatched = false;
        let (exit, result) = guarded_child_step(
            &mut dispatched,
            Some(expected),
            false,
            |_| Ok((observed.to_owned(), true)),
            |dispatched| {
                *dispatched = true;
                Ok((0, json!({})))
            },
        )
        .unwrap();
        (dispatched, exit, result)
    };

    // Every guarded child mutation passes through this step before dispatch.
    assert_eq!(
        replay(expected, observed),
        (true, 0, json!({"edi_fingerprint":observed}))
    );

    let mut without_device: Value = serde_json::from_str(observed).unwrap();
    for disk in without_device["disks"].as_array_mut().unwrap() {
        disk["identity"].as_object_mut().unwrap().remove("device");
    }
    let fresh = without_device.to_string();
    assert_eq!(replay(expected, &fresh), (true, 0, json!({"edi_fingerprint":fresh})));

    for field in [
        "/disks/0/identity/inode",
        "/disks/0/identity/backing",
        "/inactive_xml_sha256",
    ] {
        let mut changed = without_device.clone();
        let value = changed.pointer_mut(field).unwrap();
        *value = if field.ends_with("inode") {
            json!(11797390)
        } else {
            json!("changed")
        };
        let observed = changed.to_string();
        let (dispatched, exit, result) = replay(expected, &observed);
        assert!(!dispatched, "{field}");
        assert_eq!(exit, 2, "{field}");
        assert_eq!(result["refused_reason"], "foreign-change", "{field}");
        assert_eq!(
            result["foreign_change"],
            json!({"expected":expected,"observed":observed})
        );
    }
}

#[test]
fn guarded_hard_stop_refuses_foreign_change_before_xid_check() {
    let host = HostFixture::new();
    let fingerprint = baseline(&host).unwrap();
    fs::write(host.0.join("running"), b"").unwrap();
    fs::write(host.0.join("foreign-xml"), b"").unwrap();
    fs::write(
        host.0.join("journal"),
        format!(
            "{}\n",
            json!({
                "__REALTIME_TIMESTAMP":"12", "MESSAGE":"NVRM: Xid 43"
            })
        ),
    )
    .unwrap();
    let args = ["child", "stop", SLOT, "--since-us", "10", "--hard"];
    let refusal = host.guarded_request(&args, Some(&fingerprint), TIMEOUT).unwrap();
    assert_eq!(refusal.refused_reason.as_deref(), Some("foreign-change"));
    assert!(refusal.data["stop_fault"].is_null());
    assert!(!lifecycle::read_state(&host.0).unwrap().contains_key("stop-hold/c04"));
    fs::remove_file(host.0.join("foreign-xml")).unwrap();

    let veto = host.guarded_request(&args, Some(&fingerprint), TIMEOUT).unwrap();
    assert_eq!(veto.data["stop_fault"]["fault"]["xid"], 43);
    assert_eq!(veto.data["edi_fingerprint"], fingerprint);
    assert!(host.0.join("running").is_file());
}

pub(crate) fn stop_veto(host: &HostFixture) -> io::Result<host::xid::StopFault> {
    fs::write(host.0.join("running"), b"")?;
    let row = |msg: &str| format!("{}\n", json!({"__REALTIME_TIMESTAMP":"12","MESSAGE":msg}));
    fs::write(
        host.0.join("journal"),
        [
            row("nvidia-vgpu-mgr[321]: start d09191a1-9f2a-4b1e-aa85-1eb870637d73"),
            row("NVRM: Xid 43, pid=321"),
        ]
        .concat(),
    )?;
    let fingerprint = baseline(host)?;
    let reply = host.guarded_request(
        &["child", "stop", SLOT, "--since-us", "10", "--require-clean"],
        Some(&fingerprint),
        TIMEOUT,
    )?;
    let fault = crate::run::stop_fault(reply)?.expect("real host CLI must deliver data.stop_fault");
    assert_eq!(fault.fault.xid, 43);
    assert!(
        host.0.join("running").is_file(),
        "host powered off before scheduler capture"
    );
    Ok(fault)
}
