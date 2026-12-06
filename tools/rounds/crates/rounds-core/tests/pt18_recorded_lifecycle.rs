#![cfg(unix)]

use rounds_core::exchange::{Exchange, Replay, stdin_digest};
use rounds_core::host::{
    self,
    guest::{ExecResult, Guest},
};
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::path::{Component, Path, PathBuf};
use std::time::Duration;

const EXPORT_SHA: &str = "53fbb18338447d326c9a8cbb39ad19b0a869b3fb6c472ec7724b2016a3e2e29f";
const INSTALLED: &str = "/usr/local/sbin/vgpu-rounds@a1aba0805ed373a574630c3efdb762aaa348c65c434b62a956e630797ed56419";

// Input program from the pinned legacy console-ready helper.
const CONSOLE_PROBE: &str = r#"
$ErrorActionPreference = 'Stop'
Add-Type -Name Console -Namespace Osvgpu -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("kernel32.dll")]
public static extern uint WTSGetActiveConsoleSessionId();
'@
$session = [Osvgpu.Console]::WTSGetActiveConsoleSessionId()
$desktop = @(Get-Process -Name explorer,dwm -ErrorAction SilentlyContinue |
    Where-Object { $_.SessionId -eq $session })
$ready = ($session -ne [uint32]::MaxValue) -and
    ($desktop.ProcessName -contains 'explorer') -and ($desktop.ProcessName -contains 'dwm')
[pscustomobject]@{ SessionId = $session; ExplorerAndDwmReady = $ready } | ConvertTo-Json -Compress
if (-not $ready) { exit 2 }
exit 0
"#;

struct Export {
    root: PathBuf,
    sums: BTreeMap<String, String>,
}

impl Export {
    fn open() -> Self {
        let root = PathBuf::from(
            std::env::var_os("ROUNDS_PT18_RECORDINGS").expect("point at the read-only R1 recordings directory"),
        );
        let sums = fs::read(root.join("SHA256SUMS.export")).unwrap();
        assert_eq!(stdin_digest(&sums), EXPORT_SHA);
        let sums = std::str::from_utf8(&sums)
            .unwrap()
            .lines()
            .map(|line| {
                let (digest, path) = line.split_once("  ./").unwrap();
                assert!(
                    Path::new(path)
                        .components()
                        .all(|part| matches!(part, Component::Normal(_)))
                );
                (path.to_owned(), digest.to_owned())
            })
            .collect();
        Self { root, sums }
    }

    fn read(&self, path: &str) -> Vec<u8> {
        let bytes = fs::read(self.root.join(path)).unwrap_or_else(|error| panic!("{path}: {error}"));
        assert_eq!(stdin_digest(&bytes), self.sums[path], "{path}");
        bytes
    }

    fn replay(&self, row: &str) -> Replay {
        let log = self.read(&format!("rec/{row}/log.jsonl"));
        let replay = Replay::read(log.as_slice()).unwrap();
        assert_eq!(replay.header.old_tool, INSTALLED, "{row}");
        let header: serde_json::Value =
            serde_json::from_slice(log.split(|byte| *byte == b'\n').next().unwrap()).unwrap();
        assert_eq!(
            replay.header.recorder_tool_id,
            "b1647a1b1a3d763789babd118a25045a7033b35e9dc3381f33add07355da07b8"
        );
        if row.starts_with('g') && row.as_bytes()[1].is_ascii_digit() {
            let approved = include_str!("../../../tests/fixtures/guest/APPROVED.txt").trim();
            assert_eq!(
                header["transport_adapter"],
                serde_json::json!({"sha256": approved, "bytes": 801})
            );
            assert_eq!(
                header["helpers"],
                serde_json::json!([
                    {"path": "windrivers2/tools/check_wddm_media.py", "sha256": "0723f063012bd23bf59d4bc1d203acc0439ab77c05eafaf5477061a812b4a9e0"},
                    {"path": "windrivers2/tools/w11_guest.py", "sha256": "1dfb12b1d9c0952ce4d9d8bbc82afa0675b40fa497b296596500b8147d823f73"}
                ])
            );
        } else {
            assert!(header.get("helpers").is_none());
            assert!(header.get("transport_adapter").is_none());
        }
        replay
    }
}

#[test]
#[ignore = "requires the original PT-18 R1 export (ROUNDS_PT18_RECORDINGS)"]
fn export_contains_every_recorded_exchange() {
    let export = Export::open();
    assert_eq!(export.sums.len(), 1039);
    for path in export.sums.keys() {
        export.read(path);
    }

    let mut rows = 0;
    let mut calls = 0;
    for path in export.sums.keys().filter(|path| path.ends_with("/log.jsonl")) {
        let row = path.strip_prefix("rec/").unwrap().strip_suffix("/log.jsonl").unwrap();
        let log = export.read(path);
        let mut replay = export.replay(row);
        let mut payloads = BTreeSet::new();
        let mut lines = std::str::from_utf8(&log).unwrap().lines();
        lines.next().unwrap();
        for line in lines {
            let call: Exchange = serde_json::from_str(line).unwrap();
            calls += 1;
            for payload in &call.payloads {
                assert_eq!(payload.location, "stdout", "{row}");
                if payloads.insert(payload.sha256.clone()) {
                    let bytes = export.read(&format!("rec/{row}/payloads/{}", payload.sha256));
                    assert_eq!(bytes.len(), payload.size, "{row}");
                    replay.supply_payload(bytes);
                }
            }
            if call.depth == 0 {
                replay
                    .run(&call.argv, b"")
                    .unwrap_or_else(|error| panic!("{row}: {error}"));
            }
        }
        replay.finish().unwrap();
        rows += 1;
    }
    assert_eq!((rows, calls), (40, 1011));
}

#[test]
#[ignore = "requires the original PT-18 R1 export (ROUNDS_PT18_RECORDINGS)"]
fn recorded_slot_states_and_domain_definitions() {
    let export = Export::open();
    let mut ledger = fs::read(export.root.join("../r0010/c04/ledger.jsonl")).unwrap();
    assert_eq!(
        stdin_digest(&ledger),
        "50fe759217230c918de43e4e2d1a279edc3eb49d934ed30524757516cc5ac867"
    );
    for row in export
        .sums
        .keys()
        .filter_map(|path| path.strip_prefix("rec/")?.strip_suffix("/ledger.new"))
    {
        if ["01-status", "08-status-running", "27-status-final"].contains(&row) {
            let state = host::ledger(std::str::from_utf8(&ledger).unwrap()).unwrap();
            let mut replay = export.replay(row);
            let stdout = String::from_utf8(export.read(&format!("rec/{row}/stdout"))).unwrap();
            for slot in &host::SLOTS[1..] {
                let status = host::status(&mut replay, &state, slot).unwrap();
                let child = status.child.as_ref().map_or_else(
                    || "idle".to_owned(),
                    |child| format!("holds {}", child["id"].as_str().unwrap()),
                );
                let line = format!("  {slot}: {}, {child}", status.domain_state);
                assert!(stdout.lines().any(|actual| actual == line), "{row}: {line}");
            }
            replay.finish().unwrap();
        }
        ledger.extend(export.read(&format!("rec/{row}/ledger.new")));
    }
    // This compares old-tool snapshots. c01–c03 were idle during recording.
    for slot in host::SLOTS {
        let xml = |row, side| export.read(&format!("rec/{row}/obs-{side}/vgpu-round-{slot}.inactive.xml"));
        let before = xml("06-child-reset-c04", "before");
        let after = xml("09-child-stop-c04-require-clean", "after");
        assert_eq!(before, after, "{slot}");
        let domain = std::str::from_utf8(&after).unwrap();
        let doc = roxmltree::Document::parse(domain).unwrap();
        let root = doc.root_element();
        let node = |name| root.children().find(|child| child.has_tag_name(name)).unwrap();
        assert_eq!(node("name").text().unwrap(), format!("vgpu-round-{slot}"));
        assert_eq!(node("memory").text(), node("currentMemory").text());
        assert_eq!(
            node("memory").attribute("unit"),
            node("currentMemory").attribute("unit")
        );
        if slot != "c00" {
            let balloon = doc
                .descendants()
                .find(|element| element.has_tag_name("memballoon"))
                .unwrap();
            assert_eq!(balloon.attribute("model"), Some("virtio"));
            assert!(
                balloon
                    .children()
                    .any(|element| element.has_tag_name("stats") && element.attribute("period") == Some("5"))
            );
        }
    }
}

#[test]
#[ignore = "requires the original PT-18 R1 export (ROUNDS_PT18_RECORDINGS)"]
fn recorded_guest_commands_and_evtx() {
    let export = Export::open();
    for (row, digest) in [
        (
            "g01-console-ready",
            "f02e2cec6ffa756a1bf2eb2f24e2ff5c57981e44b7f6a56c6a4d182c352a5f2b",
        ),
        (
            "g02-exec-pnputil",
            "0be99b4822eef3a64f6dc52d201b9ead248f6650e1c9d9f3b2d32329d4f50188",
        ),
        (
            "g03-device-id",
            "8bd0cdc81326f49a3d5555f00121bfe4d10ad29e0843ccc49067458ceaf6c820",
        ),
        (
            "g04-exec-videocontroller",
            "df458f503a2135b5c8de316ff8c6f5a5b65a11dc380160c2b6f7ae38b3b34fce",
        ),
        (
            "g05-restart-device",
            "f3beeefac5f0e5fab36668e5da6d34a9b78cfab197a5a7c4a4149be821266a5b",
        ),
        (
            "g06-exec-videocontroller-after",
            "8314fcd7eae2ee20e9341d3c16861b433e27525ce825c8aceec710b57f3389b6",
        ),
        (
            "g07-exec-problem-code",
            "9e758d574487a3bc5e3aef61136eb76fc3853f179c7a762ecfa77074e998d4f3",
        ),
        (
            "g08-exec-wevtutil",
            "513e0a1a113400503091527c4763ef1cc2c84b57be32be016c9be725e0960f56",
        ),
    ] {
        let mut replay = export.replay(row);
        let cmd = replay.header.command[5..].to_vec();
        let mut guest = Guest::new(&mut replay, "c04").unwrap();
        let report = |result: ExecResult| {
            assert_eq!(result.exit, Some(0), "{row}");
            assert!(!result.truncated, "{row}");
            format!("exitcode=0\nstdout:\n{}\nstderr:\n{}\n", result.stdout, result.stderr)
        };
        let stdout = match cmd[0].as_str() {
            "console-ready" => report(
                guest
                    .exec(
                        r"C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe",
                        &["-NoProfile", "-NonInteractive", "-Command", CONSOLE_PROBE],
                        Duration::from_secs(30),
                    )
                    .unwrap(),
            ),
            "exec" => {
                let args = cmd[3..].iter().map(String::as_str).collect::<Vec<_>>();
                report(guest.exec(&cmd[2], &args, Duration::from_secs(180)).unwrap())
            }
            "device-id" => format!("{}\n", guest.device_id().unwrap().unwrap()),
            "restart-device" => {
                let (id, result) = guest.restart_device().unwrap();
                format!("instance={id}\n{}", report(result))
            }
            other => panic!("unexpected command {other}"),
        };
        assert_eq!(stdin_digest(stdout.as_bytes()), digest, "{row}");
        replay.finish().unwrap();
    }

    let row = "g09-pull-evtx";
    let mut replay = export.replay(row);
    let prefix = format!("rec/{row}/payloads/");
    for path in export.sums.keys().filter(|path| path.starts_with(&prefix)) {
        replay.supply_payload(export.read(path));
    }
    let source = replay.header.command[7].clone();
    let mut bytes = Vec::new();
    let size = Guest::new(&mut replay, "c04")
        .unwrap()
        .pull(&source, &mut bytes)
        .unwrap();
    assert_eq!(size, 69_632);
    assert_eq!(bytes, export.read("PT-18-system.evtx"));
    replay.finish().unwrap();
}

#[test]
#[ignore = "requires the original PT-18 R1 export (ROUNDS_PT18_RECORDINGS)"]
fn recorded_stop_paths() {
    let export = Export::open();
    for (row, require_clean) in [
        ("05-child-stop-c04-off", false),
        ("09-child-stop-c04-require-clean", true),
        ("11-child-stop-c04", false),
    ] {
        let mut replay = export.replay(row);
        let message = host::stop_child(&mut replay, "c04", require_clean, Duration::from_secs(300), |_| {}).unwrap();
        let stdout = message.map_or_else(String::new, |line| format!("{line}\n"));
        assert_eq!(stdout.as_bytes(), export.read(&format!("rec/{row}/stdout")));
        assert!(export.read(&format!("rec/{row}/ledger.new")).is_empty());
        assert_eq!(
            export
                .read(&format!("rec/{row}/obs-after/domstate"))
                .split(|byte| *byte == b'\n')
                .find(|line| line.starts_with(b"c04")),
            Some(b"c04 shut off".as_slice())
        );
        replay.finish().unwrap();
    }
}

#[test]
#[ignore = "requires the original PT-18 R1 export (ROUNDS_PT18_RECORDINGS)"]
fn recorded_start_and_retry_paths() {
    use host::{StartConfig, StartOutcome};
    let export = Export::open();
    let config = StartConfig {
        slot: "c04",
        mdev: "6f73ca47-45cd-4d06-ba4c-318e9c42bacc",
        root: Path::new("/mnt/vgpu"),
        swtpm_root: Path::new("/mnt/ssd4tb1/machines/testing/Windows-11-grid/tpm-runtime"),
        agent_timeout: Duration::from_secs(900),
    };
    for row in [
        "07-child-start-c04",
        "07b-child-start-c04-retry",
        "10b-child-start-c04-retry",
        "25-child-start-c04",
        "25b-child-start-c04-retry",
    ] {
        let mut replay = export.replay(row);
        let result = host::start_child(
            &mut replay,
            &config,
            |path| {
                assert_eq!(path, Path::new("/run/vgpu-round-c04-tpm/swtpm.sock"));
                true
            },
            |_| {},
        )
        .unwrap();
        let exit = match result {
            StartOutcome::Ready => 0,
            StartOutcome::EndedBeforeAgent => 3,
        };
        let meta: serde_json::Value = serde_json::from_slice(&export.read(&format!("rec/{row}/meta.json"))).unwrap();
        assert_eq!(meta["exit"], exit, "{row}");
        replay.finish().unwrap();
    }
}

mod mutations {
    use super::*;
    use host::{Commands, lifecycle as ops};
    use serde_json::{Value, json};
    use std::io;

    const LEGACY: &str = "/mnt/vgpu";
    const ROWS: &[&str] = &[
        "02-audit",
        "03-base-build-refused",
        "04-round-open-refused",
        "06-child-reset-c04",
        "10-child-reset-c04-start",
        "12-child-release-c04-evidence",
        "13-child-start-c04-missing",
        "14-child-reset-c04-missing",
        "15-child-release-c04-missing",
        "16-round-close",
        "17-child-start-c04-noround",
        "18-child-reset-c04-noround",
        "19-child-release-c04-noround",
        "20-base-build",
        "21-gc-dry-run",
        "22-gc-apply",
        "23-audit-after-gc",
        "24-round-open",
        "26-child-release-c04-failed",
        "28-round-close-final",
    ];

    struct Row<'a> {
        export: &'a Export,
        name: &'static str,
        root: PathBuf,
        before: Vec<u8>,
        before_count: usize,
    }

    impl<'a> Row<'a> {
        fn new(export: &'a Export, name: &'static str) -> Self {
            let root = std::env::temp_dir().join(format!("pt18-r9-{}-{name}", std::process::id()));
            fs::create_dir(&root).unwrap();
            let before_count = String::from_utf8(export.read(&format!("rec/{name}/obs-before/ledger.lines")))
                .unwrap()
                .trim()
                .parse::<usize>()
                .unwrap();
            let expected = export.read(&format!("rec/{name}/obs-before/ledger.sha256"));
            let full = fs::read(export.root.join("../final-precondition1/ledger.jsonl")).unwrap();
            let before: Vec<u8> = full
                .split_inclusive(|byte| *byte == b'\n')
                .take(before_count)
                .flatten()
                .copied()
                .collect();
            assert_eq!(
                stdin_digest(&before),
                String::from_utf8(expected).unwrap().split_whitespace().next().unwrap()
            );
            let prefix = String::from_utf8(before.clone())
                .unwrap()
                .replace(LEGACY, root.to_str().unwrap());
            fs::write(root.join("ledger.jsonl"), &prefix).unwrap();
            fs::write(root.join("ledger.lock"), "").unwrap();
            fs::write(root.join("config.json"), r#"{"evidence_cap_mib":10,"budget_gib":1}"#).unwrap();
            for dir in [
                "slots/c00",
                "slots/c01",
                "slots/c02",
                "slots/c03",
                "slots/c04",
                "bases",
                "evidence",
            ] {
                fs::create_dir_all(root.join(dir)).unwrap();
            }
            for event in host::ledger(&prefix).unwrap().values() {
                if event["external"] == true
                    || !(matches!(event["op"].as_str(), Some("created" | "published"))
                        || event["op"] == "failed" && event["keep"] == true)
                {
                    continue;
                }
                let paths = event["path"].as_str().into_iter().chain(
                    event["paths"]
                        .as_array()
                        .into_iter()
                        .flatten()
                        .filter_map(Value::as_str),
                );
                for path in paths {
                    let path = Path::new(path);
                    if !path.starts_with(&root) {
                        continue;
                    }
                    match event["kind"].as_str().unwrap() {
                        "base" => {
                            fs::create_dir_all(path.join("tpm-state")).unwrap();
                            fs::write(path.join("tpm-state/template"), "base tpm").unwrap();
                            for name in ["disk.qcow2", "work.qcow2", "nvram.fd"] {
                                fs::write(path.join(name), format!("base {name}")).unwrap();
                            }
                        }
                        "evidence" => fs::create_dir_all(path).unwrap(),
                        _ if path.ends_with("tpm-state") || path.ends_with("media") => {
                            fs::create_dir_all(path).unwrap()
                        }
                        _ => {
                            fs::create_dir_all(path.parent().unwrap()).unwrap();
                            fs::write(path, "retained").unwrap();
                        }
                    }
                }
            }
            Self {
                export,
                name,
                root,
                before,
                before_count,
            }
        }

        fn read(&self, file: &str) -> Vec<u8> {
            self.export.read(&format!("rec/{}/{file}", self.name))
        }

        fn check(&self, exit: u8) {
            let meta: Value = serde_json::from_slice(&self.read("meta.json")).unwrap();
            assert_eq!(meta["exit"], exit, "{}", self.name);
            let normalize = |text: &[u8]| {
                String::from_utf8_lossy(text)
                    .replace(self.root.to_str().unwrap(), LEGACY)
                    .lines()
                    .map(|line| {
                        let mut row: Value = serde_json::from_str(line).unwrap();
                        for key in ["tool", "ts"] {
                            row.as_object_mut().unwrap().remove(key);
                        }
                        row
                    })
                    .collect::<Vec<_>>()
            };
            // Keep the verified legacy export intact and account for the snapshot
            // bookkeeping fields written by the current host on these transitions.
            let mut expected = normalize(&self.read("ledger.new"));
            for event in &mut expected {
                if event["kind"] != "child" || event["op"] != "created" {
                    continue;
                }
                match self.name {
                    "06-child-reset-c04" | "10-child-reset-c04-start" if event["resetting"] == false => {
                        event["restoring_snapshot"] = json!(false);
                    }
                    "24-round-open" => {
                        event["resetting"] = json!(false);
                        event["restoring_snapshot"] = json!(false);
                    }
                    _ => {}
                }
            }
            let output = fs::read_to_string(self.root.join("ledger.jsonl")).unwrap();
            assert_eq!(
                normalize(
                    output
                        .lines()
                        .skip(self.before_count)
                        .collect::<Vec<_>>()
                        .join("\n")
                        .as_bytes()
                ),
                expected,
                "{}",
                self.name
            );
            let restored = output.lines().take(self.before_count).collect::<Vec<_>>().join("\n") + "\n";
            assert_eq!(
                restored.replace(self.root.to_str().unwrap(), LEGACY).as_bytes(),
                self.before
            );
        }

        fn strict(&self) -> DiskReplay<'_> {
            DiskReplay {
                replay: self.export.replay(self.name),
                root: &self.root,
            }
        }

        fn replay_subset(&self, calls: &[Exchange]) -> DiskReplay<'_> {
            let header = self.read("log.jsonl");
            let mut tape = header.split_inclusive(|byte| *byte == b'\n').next().unwrap().to_vec();
            for call in calls {
                serde_json::to_writer(&mut tape, call).unwrap();
                tape.push(b'\n');
            }
            DiskReplay {
                replay: Replay::read(tape.as_slice()).unwrap(),
                root: &self.root,
            }
        }

        fn exchange_subset(&self, mut include: impl FnMut(&Exchange) -> bool) -> Vec<Exchange> {
            self.read("log.jsonl")
                .split(|b| *b == b'\n')
                .skip(1)
                .filter(|line| !line.is_empty())
                .map(|line| serde_json::from_slice::<Exchange>(line).unwrap())
                .filter(|exchange| exchange.depth == 0 && include(exchange))
                .collect()
        }
    }

    impl Drop for Row<'_> {
        fn drop(&mut self) {
            fs::remove_dir_all(&self.root).unwrap();
        }
    }

    struct DiskReplay<'a> {
        replay: Replay,
        root: &'a Path,
    }

    impl Commands for DiskReplay<'_> {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            let translated = argv
                .iter()
                .map(|arg| arg.replace(self.root.to_str().unwrap(), LEGACY))
                .collect::<Vec<_>>();
            let reply = self.replay.run(&translated, b"")?;
            if reply.exit == Some(0) {
                match argv {
                    ["qemu-img", "create", ..] => fs::write(argv.last().unwrap(), "new overlay")?,
                    ["qemu-img", "convert", ..] => fs::write(argv.last().unwrap(), "flat work disk")?,
                    _ => {}
                }
            }
            Ok(reply)
        }
    }

    #[test]
    #[ignore = "requires PT-18 R1 recordings"]
    fn recorded_refusals() {
        let export = Export::open();
        for &name in &ROWS[1..3] {
            let row = Row::new(&export, name);
            let state = ops::read_state(&row.root).unwrap();
            let result = if name.starts_with("03") {
                ops::builder_preflight(&state)
            } else {
                let mut commands = AuditReplay {
                    calls: row.exchange_subset(|_| true),
                    root: &row.root,
                };
                let result =
                    ops::round_open(&mut commands, &row.root, &mut ops::Journal::open(&row.root).unwrap()).map(|_| ());
                assert!(commands.calls.is_empty());
                result
            };
            refusal(&row, result.unwrap_err());
        }
        for &name in ROWS
            .iter()
            .filter(|name| matches!(&name[..2], "13" | "14" | "15" | "17" | "18" | "19"))
        {
            let row = Row::new(&export, name);
            let mut replay = row.strict();
            let mut journal = ops::Journal::open(&row.root).unwrap();
            let result = match &name[..2] {
                "13" | "17" => ops::child_id(&journal.state, "c04"),
                "14" | "18" => ops::reset(&mut replay, &row.root, &mut journal, "c04"),
                _ => ops::release(&mut replay, &row.root, &mut journal, "c04", &[], false),
            };
            refusal(&row, result.unwrap_err());
            replay.replay.finish().unwrap();
        }
    }

    fn refusal(row: &Row<'_>, error: io::Error) {
        assert_eq!(error.kind(), io::ErrorKind::PermissionDenied, "{}", row.name);
        assert_eq!(format!("refused: {error}\n").as_bytes(), row.read("stderr"));
        row.check(2);
    }

    #[test]
    #[ignore = "requires PT-18 R1 recordings"]
    fn recorded_reset_and_reset_start() {
        let export = Export::open();
        for &name in &ROWS[3..5] {
            let row = Row::new(&export, name);
            let mut replay = row.strict();
            let mut journal = ops::Journal::open(&row.root).unwrap();
            assert_eq!(
                ops::reset(&mut replay, &row.root, &mut journal, "c04").unwrap(),
                "child/r0010/c04"
            );
            let disk = row.root.join("slots/c04");
            assert_eq!(fs::read(disk.join("work.qcow2")).unwrap(), b"retained");
            assert_eq!(fs::read(disk.join("disk.qcow2")).unwrap(), b"new overlay");
            assert_eq!(fs::read(disk.join("nvram.fd")).unwrap(), b"base nvram.fd");
            assert_eq!(fs::read(disk.join("tpm-state/template")).unwrap(), b"base tpm");
            let exit = if name.starts_with("10") {
                let config = host::StartConfig {
                    slot: "c04",
                    root: &row.root,
                    mdev: "6f73ca47-45cd-4d06-ba4c-318e9c42bacc",
                    swtpm_root: Path::new("/mnt/ssd4tb1/machines/testing/Windows-11-grid/tpm-runtime"),
                    agent_timeout: Duration::from_secs(900),
                };
                assert_eq!(
                    host::start_child(&mut replay, &config, |_| true, |_| {}).unwrap(),
                    host::StartOutcome::EndedBeforeAgent
                );
                3
            } else {
                0
            };
            row.check(exit);
            replay.replay.finish().unwrap();
        }
    }

    #[test]
    #[ignore = "requires PT-18 R1 recordings"]
    fn recorded_releases_and_round_changes() {
        let export = Export::open();
        for &name in ROWS
            .iter()
            .filter(|name| matches!(&name[..2], "12" | "16" | "24" | "26" | "28"))
        {
            let row = Row::new(&export, name);
            let mut journal = ops::Journal::open(&row.root).unwrap();
            let prefix = &name[..2];
            if prefix == "24" {
                let mut commands = AuditReplay {
                    calls: row.exchange_subset(|_| true),
                    root: &row.root,
                };
                assert_eq!(
                    ops::round_open(&mut commands, &row.root, &mut journal).unwrap(),
                    "round/r0011"
                );
                assert!(row.root.join("slots/c01/work.qcow2").is_file());
                assert!(commands.calls.is_empty());
            } else {
                let mut replay = row.strict();
                if prefix == "12" || prefix == "26" {
                    let evidence = if prefix == "12" {
                        let source = row.root.join("PT-18-system.evtx");
                        fs::write(&source, export.read("PT-18-system.evtx")).unwrap();
                        vec![source]
                    } else {
                        Vec::new()
                    };
                    ops::release(&mut replay, &row.root, &mut journal, "c04", &evidence, prefix == "26").unwrap();
                    for name in ["disk.qcow2", "nvram.fd", "tpm-state", "work.qcow2"] {
                        assert!(!row.root.join("slots/c04").join(name).exists(), "{name}");
                    }
                    if prefix == "12" {
                        assert_eq!(
                            fs::read(row.root.join("evidence/r0010/c04/PT-18-system.evtx")).unwrap(),
                            export.read("PT-18-system.evtx")
                        );
                    }
                } else {
                    ops::round_close(&mut replay, &row.root, &mut journal).unwrap();
                    for slot in ["c01", "c02", "c03", "c04"] {
                        assert!(!row.root.join("slots").join(slot).join("disk.qcow2").exists());
                    }
                }
                replay.replay.finish().unwrap();
            }
            row.check(0);
        }
    }

    // Audit groups image queries differently from legacy. Consume one recorded
    // reply per exact argv and check that all captured calls were used.
    struct AuditReplay<'a> {
        calls: Vec<Exchange>,
        root: &'a Path,
    }

    impl Commands for AuditReplay<'_> {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            let translated = argv
                .iter()
                .map(|arg| arg.replace(self.root.to_str().unwrap(), LEGACY))
                .collect::<Vec<_>>();
            let index = self
                .calls
                .iter()
                .position(|call| call.argv == translated)
                .unwrap_or_else(|| panic!("no recorded query: {translated:?}"));
            let mut call = self.calls.remove(index);
            if let Some(text) = &mut call.stdout {
                *text = text.replace(LEGACY, self.root.to_str().unwrap());
            }
            if argv.starts_with(&["qemu-img", "create"]) && call.exit == Some(0) {
                fs::write(argv.last().unwrap(), "new overlay")?;
            }
            Ok(call)
        }
    }

    #[test]
    #[ignore = "requires PT-18 R1 recordings"]
    fn recorded_audit_and_failed_builder_gc() {
        let export = Export::open();
        for &name in ROWS
            .iter()
            .filter(|name| matches!(&name[..2], "02" | "21" | "22" | "23"))
        {
            let row = Row::new(&export, name);
            let audit = matches!(&name[..2], "02" | "23");
            let mut commands = AuditReplay {
                root: &row.root,
                calls: row.exchange_subset(|_| true),
            };
            if audit {
                assert!(ops::audit(&row.root, &mut commands).unwrap().is_empty());
                assert_eq!(row.read("stdout"), b"audit: clean\n");
            } else {
                let apply = name.starts_with("22");
                let mut journal = ops::Journal::open(&row.root).unwrap();
                let actions = ops::gc_builds(&mut commands, &row.root, &mut journal, apply).unwrap();
                let findings = ops::audit(&row.root, &mut commands).unwrap();
                if apply {
                    assert!(findings.is_empty(), "{findings:?}");
                } else {
                    assert_eq!(findings.len(), 1, "{findings:?}");
                }
                let out = String::from_utf8(row.read("stdout")).unwrap();
                assert_eq!(
                    actions,
                    [out.lines().next().unwrap().replace(LEGACY, row.root.to_str().unwrap())]
                );
                for path in [
                    "disk.qcow2",
                    "nvram.fd",
                    "tpm-state",
                    "work.qcow2",
                    "domain.xml.tmp",
                    "media",
                ] {
                    assert_eq!(row.root.join("slots/c00").join(path).exists(), !apply, "{path}");
                }
            }
            assert!(
                commands.calls.is_empty(),
                "{}: {} leftover queries",
                row.name,
                commands.calls.len()
            );
            row.check(0);
        }
    }

    #[test]
    #[ignore = "requires PT-18 R1 recordings"]
    fn recorded_support_build_failure() {
        // This capture preserves the legacy failure and its cleanup. FU-537
        // replays exit 259 through the recipe build in host_base_replay.rs.
        let export = Export::open();
        let row = Row::new(&export, "20-base-build");
        let exchanges = row.exchange_subset(|_| true);
        let boundary = exchanges
            .iter()
            .rposition(|exchange| exchange.argv.get(1).is_some_and(|arg| arg == "qemu-agent-command"))
            .unwrap();
        let launch = exchanges
            .iter()
            .position(|exchange| {
                exchange.argv.get(1).is_some_and(|arg| arg == "qemu-agent-command")
                    && exchange
                        .argv
                        .last()
                        .is_some_and(|request| request.contains(r#""execute": "guest-exec""#))
            })
            .unwrap();
        let launch_reply: Value = serde_json::from_str(exchanges[launch].stdout.as_ref().unwrap()).unwrap();
        let exchange = &exchanges[boundary];
        let request: Value = serde_json::from_str(exchange.argv.last().unwrap()).unwrap();
        assert_eq!(request["execute"], "guest-exec-status");
        let reply: Value = serde_json::from_str(exchange.stdout.as_ref().unwrap()).unwrap();
        assert_eq!(reply["return"]["exited"], true);
        assert_eq!(reply["return"]["exitcode"], 1);
        let stderr = rounds_core::exchange::decode_qga_output(reply["return"]["err-data"].as_str().unwrap()).unwrap();
        let stderr = String::from_utf8(stderr).unwrap();
        // The legacy PowerShell wrapper returned 1 and reported the native pnputil
        // status in CLIXML. DESIGN 16.1 invokes pnputil directly.
        let exit = stderr
            .split_once(">pnputil ")
            .unwrap()
            .1
            .split('_')
            .next()
            .unwrap()
            .parse()
            .unwrap();
        struct SupportReplay<'a> {
            host: DiskReplay<'a>,
            pid: Value,
            exit: u32,
            calls: u8,
        }

        impl Commands for SupportReplay<'_> {
            fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
                self.host.run(argv)
            }
            fn run_with_timeout(&mut self, argv: &[&str], timeout: Duration) -> io::Result<Exchange> {
                assert_eq!(
                    argv[..5],
                    ["virsh", "qemu-agent-command", "vgpu-round-c00", "--timeout", "30"]
                );
                assert_eq!(timeout, Duration::from_secs(60));
                let request: Value = serde_json::from_str(argv[5]).unwrap();
                self.calls += 1;
                let reply = match self.calls {
                    1 => {
                        assert_eq!(
                            request,
                            json!({"execute":"guest-exec","arguments":{
                                "path":r"C:\Windows\System32\pnputil.exe",
                                "arg":["/add-driver", r"E:\Balloon\w11\amd64\balloon.inf", "/install"],
                                "capture-output":true
                            }})
                        );
                        json!({"return":{"pid":self.pid}})
                    }
                    2 => {
                        assert_eq!(
                            request,
                            json!({"execute":"guest-exec-status","arguments":{"pid":self.pid}})
                        );
                        json!({"return":{"exited":true,"exitcode":self.exit}})
                    }
                    _ => panic!("unexpected balloon request"),
                };
                Ok(Exchange {
                    exit: Some(0),
                    stdout: Some(reply.to_string()),
                    ..Exchange::default()
                })
            }
        }

        assert_eq!(launch_reply["return"]["pid"], request["arguments"]["pid"]);
        let mut setup = row.replay_subset(&exchanges[..launch]);
        let dir = row.root.join("slots/c00");
        let mut journal = ops::Journal::open(&row.root).unwrap();
        let xml = String::from_utf8(row.read("obs-after/vgpu-round-c00.inactive.xml"))
            .unwrap()
            .replace(LEGACY, row.root.to_str().unwrap());
        let iso = row.root.join("support.iso");
        fs::write(&iso, "simulated support media").unwrap();
        fs::write(
            row.root.join("config.json"),
            r#"{"base_reserve_gib":0,"overlay_reserve_gib":0,"budget_gib":1}"#,
        )
        .unwrap();
        let mdev = journal.state["slot/c01"]["mdev"].as_str().unwrap().to_owned();
        let build = ops::prepare_support_build(
            &mut setup,
            &mut journal,
            &ops::SupportBuild {
                start: host::StartConfig {
                    slot: "c00",
                    root: &row.root,
                    mdev: &mdev,
                    swtpm_root: Path::new("/mnt/ssd4tb1/machines/testing/Windows-11-grid/tpm-runtime"),
                    agent_timeout: Duration::from_secs(900),
                },
                iso: &iso,
                domain_xml: &xml,
            },
            |socket| {
                assert_eq!(socket, Path::new("/run/vgpu-round-c00-tpm/swtpm.sock"));
                true
            },
            |_| {},
        )
        .unwrap();
        setup.replay.finish().unwrap();
        assert_eq!(build, "build/b0005");
        assert_eq!(fs::read(dir.join("work.qcow2")).unwrap(), b"flat work disk");
        assert_eq!(
            fs::read(dir.join("media/support.iso")).unwrap(),
            b"simulated support media"
        );
        let actual_xml = fs::read_to_string(dir.join("domain.xml.tmp")).unwrap();
        assert_eq!(actual_xml, host::runner_domain_xml(&xml).unwrap());

        let mut commands = SupportReplay {
            host: row.replay_subset(&exchanges[boundary + 1..]),
            pid: request["arguments"]["pid"].clone(),
            exit,
            calls: 0,
        };
        let error =
            ops::install_balloon_driver(&mut commands, &mut journal, &build, r"E:\Balloon\w11\amd64").unwrap_err();
        assert_eq!(error.to_string(), "vgpu-round-c00: pnputil exited 259");
        assert_eq!(commands.calls, 2);
        commands.host.replay.finish().unwrap();
        for path in [
            "disk.qcow2",
            "nvram.fd",
            "tpm-state",
            "work.qcow2",
            "domain.xml.tmp",
            "media",
        ] {
            assert!(dir.join(path).exists(), "{path}");
        }
        row.check(1);
    }

    #[test]
    fn cancelled_lock_wait_does_not_acquire_lock() {
        let path = std::env::temp_dir().join(format!("pt18-cancel-lock-{}", std::process::id()));
        fs::write(&path, "").unwrap();
        let held = ops::lock(&path, Duration::ZERO, &|| false).unwrap();
        let cancelled = ops::lock(&path, Duration::ZERO, &|| true).unwrap_err();
        assert_eq!(cancelled.kind(), io::ErrorKind::Interrupted);
        drop(held);
        fs::remove_file(path).unwrap();
    }

    #[test]
    fn custody_uses_rounds_child_and_disables_legacy_round() {
        let ledger = BTreeMap::from([
            ("custody/rounds".to_owned(), json!({"op":"created"})),
            ("child/rounds/c04".to_owned(), json!({"op":"created"})),
        ]);
        assert_eq!(ops::child_id(&ledger, "c04").unwrap(), "child/rounds/c04");
        assert_eq!(
            ops::replay_round(&ledger).unwrap_err().kind(),
            io::ErrorKind::PermissionDenied
        );
    }
}

struct FailedStart {
    state_after_start: Option<&'static str>,
    reason_after_start: &'static str,
    started: bool,
    tpm_running: bool,
    reads_after_start: usize,
    tpm_argv: Vec<String>,
}

impl host::Commands for FailedStart {
    fn run(&mut self, argv: &[&str]) -> std::io::Result<Exchange> {
        let (exit, stdout) = match argv {
            ["virsh", "list", "--all", "--name"] => (0, "vgpu-round-c04"),
            ["virsh", "domstate", "vgpu-round-c04"] if !self.started => (0, "shut off"),
            ["virsh", "domstate", "vgpu-round-c04"] => {
                self.reads_after_start += 1;
                self.state_after_start.map_or((1, ""), |state| (0, state))
            }
            ["virsh", "domstate", "vgpu-round-c04", "--reason"] => (0, self.reason_after_start),
            ["systemctl", "is-active", "--quiet", _] => (3, ""),
            ["systemctl", "reset-failed", _] => (0, ""),
            ["systemd-run", ..] => {
                self.tpm_running = true;
                self.tpm_argv = argv.iter().map(|arg| (*arg).into()).collect();
                (0, "")
            }
            ["virsh", "start", "vgpu-round-c04"] => {
                assert!(self.tpm_running);
                self.started = true;
                (1, "")
            }
            ["systemctl", "stop", _] => {
                self.tpm_running = false;
                (0, "")
            }
            _ => panic!("unexpected argv {argv:?}"),
        };
        Ok(Exchange {
            exit: Some(exit),
            stdout: Some(stdout.into()),
            ..Exchange::default()
        })
    }
}

#[test]
fn failed_virsh_start_rechecks_domain_and_only_stops_tpm_when_off() {
    let config = host::StartConfig {
        slot: "c04",
        root: Path::new("/mnt/vgpu"),
        mdev: "unused",
        swtpm_root: Path::new("/fixture/swtpm"),
        agent_timeout: Duration::from_secs(900),
    };
    for (state_after_start, reason_after_start, expected, settled_state) in [
        (Some("shut off"), "shut off (failed)", "tpm-stopped", Some("shut off")),
        (Some("shut off"), "running (booted)", "left", None),
        (Some("running"), "", "kept-running", Some("running")),
        (Some("paused"), "", "left", Some("paused")),
        (None, "", "left", None),
    ] {
        let mut commands = FailedStart {
            state_after_start,
            reason_after_start,
            started: false,
            tpm_running: false,
            reads_after_start: 0,
            tpm_argv: Vec::new(),
        };
        let error = host::start_child(&mut commands, &config, |_| true, |_| {}).unwrap_err();
        let failure = error.get_ref().unwrap().downcast_ref::<host::StartFailure>().unwrap();
        assert_eq!(failure.outcome.cleanup, expected);
        assert_eq!(failure.outcome.settled_state.as_deref(), settled_state);
        assert_eq!(
            commands.reads_after_start,
            if state_after_start.is_some() { 1 } else { 3 }
        );
        assert_eq!(commands.tpm_running, expected != "tpm-stopped");
    }
}

#[test]
fn test_tpm_unit_runs_in_project_slice_on_provisioned_root() {
    let root = std::env::temp_dir().join(format!("pt18-tpm-slice-{}", std::process::id()));
    std::fs::create_dir_all(root.join(".admission")).unwrap();
    let config = host::StartConfig {
        slot: "c04",
        root: &root,
        mdev: "unused",
        swtpm_root: Path::new("/fixture/swtpm"),
        agent_timeout: Duration::from_secs(900),
    };
    let mut commands = FailedStart {
        state_after_start: Some("shut off"),
        reason_after_start: "shut off (failed)",
        started: false,
        tpm_running: false,
        reads_after_start: 0,
        tpm_argv: Vec::new(),
    };
    assert!(host::start_child(&mut commands, &config, |_| true, |_| {}).is_err());
    let fixture: serde_json::Value =
        serde_json::from_str(include_str!("../../../tests/fixtures/host/pt18-c503-legacy-fake.json")).unwrap();
    let expected = fixture["provisioned_tpm"][1].as_array().unwrap();
    let placement = expected
        .windows(2)
        .find(|pair| pair[0] == "-p" && pair[1].as_str().is_some_and(|value| value.starts_with("Slice=")))
        .unwrap();
    assert!(
        commands
            .tpm_argv
            .windows(2)
            .any(|args| args[0] == "-p" && args[1] == placement[1].as_str().unwrap())
    );
    std::fs::remove_dir_all(&root).unwrap();
}

#[test]
fn test_start_refuses_a_domain_that_is_not_shut_off_before_any_tpm() {
    struct Preflight {
        state: Option<String>,
        mutations: Vec<Vec<String>>,
    }

    impl host::Commands for Preflight {
        fn run(&mut self, argv: &[&str]) -> std::io::Result<Exchange> {
            let (exit, stdout) = match argv {
                ["virsh", "list", "--all", "--name"] => (0, "vgpu-round-c01"),
                ["virsh", "domstate", "vgpu-round-c01"] => self.state.as_deref().map_or((1, ""), |state| (0, state)),
                _ => {
                    self.mutations
                        .push(argv.iter().map(|operand| (*operand).to_owned()).collect());
                    (0, "")
                }
            };
            Ok(Exchange {
                exit: Some(exit),
                stdout: Some(stdout.into()),
                ..Exchange::default()
            })
        }
    }

    #[derive(serde::Deserialize)]
    struct Case {
        state: Option<String>,
        legacy_refusal: String,
        mutations: Vec<Vec<String>>,
    }

    let cases: Vec<Case> =
        serde_json::from_str(include_str!("../../../tests/fixtures/host/pt39-start-preflight.json")).unwrap();
    let config = host::StartConfig {
        slot: "c01",
        mdev: "unused",
        root: Path::new("/fixture/vgpu"),
        swtpm_root: Path::new("/fixture/swtpm"),
        agent_timeout: Duration::ZERO,
    };
    for case in cases {
        let mut commands = Preflight {
            state: case.state,
            mutations: Vec::new(),
        };
        let result = host::start_child(&mut commands, &config, |_| true, |_| {});
        let error = result.expect_err(&case.legacy_refusal);
        assert_eq!(commands.mutations, case.mutations, "{}", case.legacy_refusal);
        if commands.state.is_some() {
            assert_eq!(error.kind(), std::io::ErrorKind::PermissionDenied);
            assert!(error.to_string().contains("child must be shut off"));
        } else {
            assert!(error.to_string().contains("domstate"));
        }
    }
}

#[test]
fn test_slot_mdev_in_use_elsewhere_blocks_round() {
    // The legacy round-open fake reported this running domain and exact c01 mdev.
    const MDEV: &str = "8de4b9d9-50d8-413d-82e6-1562d3f03743";
    struct ForeignDomain {
        xml_reads: usize,
    }

    impl host::Commands for ForeignDomain {
        fn run(&mut self, argv: &[&str]) -> std::io::Result<Exchange> {
            let stdout = match argv {
                ["virsh", "list", "--all", "--name"] => "vgpu-round-c01\nwindrivers-w11-01".into(),
                ["virsh", "domstate", "vgpu-round-c01"] => "shut off".into(),
                ["virsh", "domstate", "windrivers-w11-01"] => "running".into(),
                ["virsh", "dumpxml", "windrivers-w11-01"] => {
                    self.xml_reads += 1;
                    format!(
                        "<domain><devices><hostdev type='mdev'><source><address uuid='{MDEV}'/></source></hostdev></devices></domain>"
                    )
                }
                _ => panic!("unexpected command after foreign mdev conflict: {argv:?}"),
            };
            Ok(Exchange {
                exit: Some(0),
                stdout: Some(stdout),
                ..Exchange::default()
            })
        }
    }

    let config = host::StartConfig {
        slot: "c01",
        mdev: MDEV,
        root: Path::new("/fixture/vgpu"),
        swtpm_root: Path::new("/fixture/swtpm"),
        agent_timeout: Duration::ZERO,
    };
    let mut commands = ForeignDomain { xml_reads: 0 };
    let error = host::start_child(
        &mut commands,
        &config,
        |_| panic!("unexpected TPM socket probe"),
        |_| panic!("unexpected start wait"),
    )
    .unwrap_err();
    assert_eq!(error.kind(), std::io::ErrorKind::PermissionDenied);
    assert_eq!(error.to_string(), "mdev in use by windrivers-w11-01");
    assert_eq!(commands.xml_reads, 1);
}

#[test]
fn test_remove_exact_refuses_outside_root() {
    struct OffBuilder;

    impl host::Commands for OffBuilder {
        fn run(&mut self, argv: &[&str]) -> std::io::Result<Exchange> {
            let stdout = match argv {
                ["virsh", "list", "--all", "--name"] => "vgpu-round-c00",
                ["virsh", "domstate", "vgpu-round-c00"] => "shut off",
                ["systemctl", "stop" | "reset-failed", "vgpu-round-c00-tpm"] => "",
                _ => panic!("unexpected builder command {argv:?}"),
            };
            Ok(Exchange {
                exit: Some(0),
                stdout: Some(stdout.into()),
                ..Exchange::default()
            })
        }
    }

    let scratch = std::env::temp_dir().join(format!("pt39-gc-boundary-{}", std::process::id()));
    fs::create_dir(&scratch).unwrap();
    let root = scratch.join("managed");
    fs::create_dir_all(root.join("slots/c00")).unwrap();
    let outside = scratch.join("disk.qcow2");
    let inside = root.join("slots/c00/disk.qcow2");
    fs::write(&outside, b"outside root").unwrap();
    fs::write(&inside, b"managed disk").unwrap();

    let ledger = root.join("ledger.jsonl");
    for target in [&outside, &root] {
        fs::write(&ledger, b"").unwrap();
        let mut journal = host::lifecycle::Journal::open(&root).unwrap();
        journal
            .append(
                "build",
                "build/b0001",
                "intent",
                serde_json::json!({"paths": [&inside, target]}),
            )
            .unwrap();
        let before = fs::read(&ledger).unwrap();
        let error = host::lifecycle::gc_builds(&mut OffBuilder, &root, &mut journal, true).unwrap_err();
        assert_eq!(error.to_string(), "invalid failed build path", "{target:?}");
        assert_eq!(fs::read(&outside).unwrap(), b"outside root");
        assert_eq!(fs::read(&inside).unwrap(), b"managed disk");
        assert_eq!(fs::read(&ledger).unwrap(), before);
    }
    fs::remove_dir_all(scratch).unwrap();
}

mod pt39_capacity {
    use super::*;
    use serde_json::{Value, json};

    struct Host {
        gpu_free: u64,
    }

    impl host::Commands for Host {
        fn run(&mut self, argv: &[&str]) -> std::io::Result<Exchange> {
            let stdout = match argv {
                [
                    "systemctl",
                    "show",
                    "machine-vgpuwork.slice",
                    "-p",
                    "ActiveState",
                    "-p",
                    "ControlGroup",
                ] => "ActiveState=active\nControlGroup=/machine.slice/machine-vgpuwork.slice\n".into(),
                ["virsh", "list", "--name"] => String::new(),
                ["virsh", "dumpxml", "vgpu-round-c04"] => concat!(
                    "<domain><resource><partition>/machine/vgpuwork</partition></resource>",
                    "<vcpu>1</vcpu><memory unit=\"KiB\">524288</memory>",
                    "<currentMemory unit=\"KiB\">524288</currentMemory></domain>"
                )
                .into(),
                ["nvidia-smi", "--query-gpu=memory.free", "--format=csv,noheader,nounits"] => self.gpu_free.to_string(),
                _ => panic!("unexpected command {argv:?}"),
            };
            Ok(Exchange {
                exit: Some(0),
                stdout: Some(stdout),
                ..Exchange::default()
            })
        }
    }

    fn fixture() -> Value {
        serde_json::from_str(include_str!("../../../tests/fixtures/host/pt39-capacity.json")).unwrap()
    }

    fn config(fixture: &Value) -> Value {
        let caps = &fixture["approved_caps"];
        json!({
            "cpu_quota": 2 * caps[0].as_u64().unwrap(),
            "cpu_period": caps[1],
            "memory_high": caps[2],
            "memory_max": caps[3],
            "min_disk_gib": fixture["disk_floor_gib"],
            "min_gpu_mib": fixture["gpu_floor"],
        })
    }

    #[test]
    #[ignore = "requires private cgroup and exact-size disk fixtures under PT39_CAPACITY_ROOT"]
    fn test_capacity_checks_reviewed_gpu_and_disk_floors() {
        let fixture = fixture();
        let root = PathBuf::from(std::env::var_os("PT39_CAPACITY_ROOT").unwrap());
        let approved = config(&fixture);
        for case in fixture["capacity"].as_array().unwrap() {
            let gpu = case[0].as_u64().unwrap();
            let disk_gib = case[1].as_u64().unwrap();
            let disk_root = root.join(disk_gib.to_string());
            let (admitted, details) =
                host::admission::check(&mut Host { gpu_free: gpu }, &disk_root, &approved, "c04").unwrap();
            assert_eq!(details["disk_free"], disk_gib << 30, "{case}");
            assert_eq!(details["gpu_free_mib"], gpu, "{case}");
            assert_eq!(admitted, case[2].as_bool().unwrap(), "{case}");
        }
    }

    #[test]
    #[ignore = "requires a private cgroup fixture mount and PT39_CAPACITY_ROOT"]
    fn test_effective_caps_must_match_approved_live_limits() {
        let fixture = fixture();
        let root = PathBuf::from(std::env::var_os("PT39_CAPACITY_ROOT").unwrap());
        let mut host = Host {
            gpu_free: fixture["gpu_floor"].as_u64().unwrap(),
        };
        let approved = config(&fixture);
        let disk_root = root.join(fixture["disk_floor_gib"].as_u64().unwrap().to_string());
        assert!(
            host::admission::check(&mut host, &disk_root, &approved, "c04")
                .unwrap()
                .0
        );

        let mut mismatched = approved;
        let delta = fixture["mismatched_quota"].as_u64().unwrap() - fixture["approved_caps"][0].as_u64().unwrap();
        mismatched["cpu_quota"] = json!(mismatched["cpu_quota"].as_u64().unwrap() + delta);
        let error = host::admission::check(&mut host, &disk_root, &mismatched, "c04").unwrap_err();
        assert_eq!(error.kind(), std::io::ErrorKind::PermissionDenied);
        assert!(error.to_string().contains("effective kernel caps differ"));
    }
}
