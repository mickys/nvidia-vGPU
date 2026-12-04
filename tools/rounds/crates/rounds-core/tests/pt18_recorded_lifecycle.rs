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
