use super::*;
use rounds_core::base::{
    build::{BuildRequest, Host, HostReply},
    recipe::Recipe,
};
use rounds_core::exchange::{Exchange, decode_qga_output};
use rounds_core::runner_session::{Hello, SessionIds, WorkVolume, response as runner_response, runner_hello};
use rounds_core::runner_wire::Frame;
use std::collections::BTreeMap;
use std::os::fd::AsRawFd;
use std::os::unix::net::{UnixListener, UnixStream};
use std::sync::atomic::AtomicU32;

const INVENTORY: &str = include_str!("../../../tests/fixtures/host/edi-inventory.jsonl");
const TOOL: &str = "0123456789abcdef0123456789abcdef01234567";
const JOB: &str = "child-20261204T161500Z-12345678";
const MDEV: &str = "8de4b9d9-50d8-413d-82e6-1562d3f03743";
const RUNNER: &[u8] = b"offline runner";
const VERSION: &str = "100.103.104.30200";
const BASE_FIXTURE: &str = include_str!("../../../tests/fixtures/base/fake-recipe.toml");
const DACL: &str = "D:(A;;CCLCSWRPLORC;;;AU)(A;;CCLCSWRPWPDTLOCRSDRCWDWO;;;BA)(A;;CCLCSWRPWPDTLOCRSDRCWDWO;;;SY)";

struct Temp(PathBuf);

impl Temp {
    fn new() -> Self {
        static NEXT: AtomicU32 = AtomicU32::new(0);
        let path = std::env::temp_dir().join(format!(
            "p29-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        fs::create_dir(&path).unwrap();
        Self(path)
    }
}
impl Drop for Temp {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}

fn captured(slot: &str) -> String {
    INVENTORY
        .lines()
        .skip(1)
        .map(|line| serde_json::from_str::<Value>(line).unwrap())
        .find_map(|row| {
            (row["argv"] == json!(["virsh", "dumpxml", "--inactive", format!("vgpu-round-{slot}")]))
                .then(|| row["stdout"].as_str().unwrap().to_owned())
        })
        .unwrap()
}

fn reply(exit: i32, stdout: impl Into<String>) -> io::Result<Exchange> {
    Ok(Exchange {
        exit: Some(exit),
        stdout: Some(stdout.into()),
        ..Default::default()
    })
}

fn guest_reply(data: Value) -> io::Result<Exchange> {
    reply(0, json!({"return":data}).to_string())
}

struct Fake {
    xml: String,
    uuid: String,
    live_xml: String,
    running: bool,
    running_slot: Option<&'static str>,
    virsh_calls: Vec<Vec<String>>,
    shutdown_requested: bool,
    boots: usize,
    drift: bool,
    reboot_after_readback: bool,
    drift_repaired: bool,
    guest_failure: bool,
    final_writes: usize,
    balloon: bool,
    balloon_install_exit: i32,
    balloon_installed: bool,
    balloon_registered: bool,
    balloon_copied: bool,
    balloon_copy_fails: bool,
    balloon_destination_read_only: bool,
    gate_calls: usize,
    converts: usize,
    definitions: usize,
    redefine_xml: Option<fn(String) -> String>,
    fail_cleanup: bool,
    fail_if_converted: bool,
    pending: Value,
    guest_writes: Vec<(String, Vec<u8>)>,
    firefox_steps: Vec<Vec<String>>,
    msiexec_exit: i32,
    registry: BTreeMap<String, u32>,
    image_info: BTreeMap<PathBuf, (i32, String)>,
}

impl Fake {
    fn new(slot: &str) -> Self {
        let xml = captured(slot);
        let uuid = xml
            .split_once("<uuid>")
            .unwrap()
            .1
            .split_once("</uuid>")
            .unwrap()
            .0
            .to_owned();
        Self {
            xml,
            uuid,
            live_xml: String::new(),
            running: false,
            running_slot: None,
            virsh_calls: Vec::new(),
            shutdown_requested: false,
            boots: 0,
            drift: false,
            reboot_after_readback: false,
            drift_repaired: false,
            guest_failure: false,
            final_writes: 0,
            balloon: false,
            balloon_install_exit: 3010,
            balloon_installed: false,
            balloon_registered: false,
            balloon_copied: false,
            balloon_copy_fails: false,
            balloon_destination_read_only: false,
            gate_calls: 0,
            converts: 0,
            definitions: 0,
            redefine_xml: None,
            fail_cleanup: false,
            fail_if_converted: false,
            pending: Value::Null,
            guest_writes: Vec::new(),
            firefox_steps: Vec::new(),
            msiexec_exit: 0,
            registry: BTreeMap::new(),
            image_info: BTreeMap::new(),
        }
    }

    fn qga(&mut self, request: Value) -> io::Result<Exchange> {
        let args = &request["arguments"];
        match request["execute"].as_str().unwrap() {
            "guest-ping" | "guest-file-close" => guest_reply(json!({})),
            "guest-file-open" => {
                let path = args["path"].as_str().unwrap();
                if path.ends_with("balloon.inf") && path != r"E:\Balloon\w11\amd64\balloon.inf" {
                    return reply(1, "");
                }
                if args["mode"] == "wb" {
                    self.guest_writes.push((path.into(), Vec::new()));
                }
                guest_reply(json!(1))
            }
            "guest-file-write" => {
                let data = decode_qga_output(args["buf-b64"].as_str().unwrap())?;
                self.guest_writes.last_mut().unwrap().1.extend_from_slice(&data);
                guest_reply(json!({"count":data.len()}))
            }
            "guest-file-read" => guest_reply(json!({"buf-b64":"b2ZmbGluZSBydW5uZXI=","count":RUNNER.len(),"eof":true})),
            "guest-exec-status" => guest_reply(std::mem::take(&mut self.pending)),
            "guest-exec" => {
                let argv: Vec<_> = args["arg"]
                    .as_array()
                    .unwrap()
                    .iter()
                    .map(|arg| arg.as_str().unwrap())
                    .collect();
                let program = args["path"].as_str().unwrap().rsplit('\\').next().unwrap();
                let mut exit = 0;
                let mut stderr = "";
                let output = match (program, argv.as_slice()) {
                    ("powershell.exe", ["-NoProfile", "-NonInteractive", "-Command", script])
                        if script.strip_suffix(" -Force").unwrap_or(script)
                            == r"$ErrorActionPreference = 'Stop'; [void][IO.Directory]::CreateDirectory('C:\Program Files\VirtioBalloon'); Copy-Item -LiteralPath 'E:\Balloon\w11\amd64\blnsvr.exe' -Destination 'C:\Program Files\VirtioBalloon\blnsvr.exe'" =>
                    {
                        assert!(self.balloon_installed);
                        assert!(!self.balloon_registered);
                        if self.balloon_copy_fails
                            || (self.balloon_destination_read_only && !script.ends_with(" -Force"))
                        {
                            exit = 1;
                            stderr = "Access denied";
                            "Copy output".into()
                        } else {
                            self.balloon_copied = true;
                            String::new()
                        }
                    }
                    ("msiexec.exe", _) => {
                        assert_eq!(self.boots, 1, "Firefox is installed before the final cold boot");
                        self.firefox_steps
                            .push(argv.iter().map(|arg| (*arg).to_owned()).collect());
                        exit = self.msiexec_exit;
                        String::new()
                    }
                    ("powershell.exe", ["-NoProfile", "-NonInteractive", "-Command", script])
                        if script.contains("rounds-firefox.msi") =>
                    {
                        self.firefox_steps.push(vec![(*script).to_owned()]);
                        String::new()
                    }
                    ("powershell.exe", ["-NoProfile", "-NonInteractive", "-Command", script]) => {
                        assert!(script.contains("Get-CimInstance Win32_OperatingSystem"));
                        if script.ends_with("$boot") {
                            self.boots.to_string()
                        } else {
                            let expected = script
                                .split_once("if ($boot -ne ")
                                .unwrap()
                                .1
                                .split_once(')')
                                .unwrap()
                                .0;
                            if expected == "$boot" || expected.parse::<usize>().unwrap() == self.boots {
                                assert!(script.contains("shutdown.exe /s /t 0"));
                                self.shutdown_requested = true;
                            } else {
                                exit = 42;
                            }
                            String::new()
                        }
                    }
                    ("sc.exe", ["sdshow", "wuauserv"]) => DACL.into(),
                    ("sc.exe", ["sdset" | "stop" | "create", ..]) | ("schtasks.exe", ["/change", ..]) => {
                        self.final_writes += usize::from(self.boots >= 2 + usize::from(self.balloon));
                        String::new()
                    }
                    ("pnputil.exe", ["/add-driver", r"E:\Balloon\w11\amd64\balloon.inf", "/install"]) => {
                        self.balloon_installed = true;
                        exit = self.balloon_install_exit;
                        String::new()
                    }
                    ("blnsvr.exe", ["-u"]) => {
                        assert!(self.balloon_installed && self.balloon_registered && !self.balloon_copied);
                        self.balloon_registered = false;
                        String::new()
                    }
                    ("blnsvr.exe", ["-i"]) => {
                        assert!(self.balloon_copied);
                        self.balloon_registered = true;
                        String::new()
                    }
                    ("sc.exe", ["config", "BalloonService", "start=", "auto"]) => {
                        assert!(self.balloon_registered);
                        String::new()
                    }
                    ("sc.exe", ["query", "RoundsRunner"]) => {
                        exit = 1060;
                        String::new()
                    }
                    ("sc.exe", ["query", "BalloonService"]) => {
                        exit = if self.balloon_registered { 0 } else { 1060 };
                        String::new()
                    }
                    ("sc.exe", ["query", "wuauserv" | "UsoSvc" | "WaaSMedicSvc"]) => "STATE : 1 STOPPED".into(),
                    ("reg.exe", ["add", key, "/v", name, "/t", "REG_DWORD", "/d", data, "/f"]) => {
                        self.final_writes += usize::from(self.boots >= 2 + usize::from(self.balloon));
                        if self.boots >= 2 + usize::from(self.balloon) && key.ends_with("UsoSvc") {
                            self.drift_repaired = true;
                        }
                        self.registry.insert(format!("{key}|{name}"), data.parse().unwrap());
                        if self.guest_failure {
                            exit = 5;
                        }
                        String::new()
                    }
                    ("reg.exe", ["query", key, "/v", name]) => {
                        let value = if self.drift
                            && !self.drift_repaired
                            && self.boots >= 2 + usize::from(self.balloon)
                            && key.ends_with("UsoSvc")
                        {
                            3
                        } else {
                            self.registry[&format!("{key}|{name}")]
                        };
                        format!("{name} REG_DWORD 0x{value:x}")
                    }
                    ("schtasks.exe", ["/query", "/fo", "CSV", "/nh"]) => [
                        r"\Microsoft\Windows\UpdateOrchestrator\Update",
                        r"\Microsoft\Windows\WindowsUpdate\Update",
                        r"\Microsoft\Windows\InstallService\ScanForUpdates",
                        r"\Microsoft\Windows\InstallService\ScanForUpdatesAsUser",
                        r"\Microsoft\Windows\InstallService\SmartRetry",
                    ]
                    .map(|task| format!("\"{task}\",\"N/A\",\"Disabled\"\n"))
                    .concat(),
                    ("schtasks.exe", ["/query", "/tn", _, "/xml"]) => {
                        "<Task><Settings><Enabled>false</Enabled></Settings></Task>".into()
                    }
                    (
                        "robocopy.exe",
                        [
                            r"C:\Windows\Temp",
                            r"C:\ProgramData\rounds\bin",
                            "rounds-runner.exe",
                            ..,
                        ],
                    ) => {
                        exit = 1;
                        String::new()
                    }
                    ("wevtutil.exe" | "defrag.exe", _) => String::new(),
                    _ => panic!("unexpected Windows step {program} {argv:?}"),
                };
                // Recorded QGA guest-exec output is base64.
                let out = base64(output.as_bytes());
                assert!(self.pending.is_null());
                self.pending =
                    json!({"exited":true,"exitcode":exit,"out-data":out,"err-data":base64(stderr.as_bytes())});
                guest_reply(json!({"pid":17}))
            }
            other => panic!("unexpected QGA request {other}"),
        }
    }
}

fn base64(bytes: &[u8]) -> String {
    let alphabet = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut encoded = String::new();
    for chunk in bytes.chunks(3) {
        let [a, b, c] = [chunk[0], *chunk.get(1).unwrap_or(&0), *chunk.get(2).unwrap_or(&0)];
        encoded.push(alphabet[(a >> 2) as usize] as char);
        encoded.push(alphabet[((a << 4 | b >> 4) & 63) as usize] as char);
        encoded.push(if chunk.len() > 1 {
            alphabet[((b << 2 | c >> 6) & 63) as usize] as char
        } else {
            '='
        });
        encoded.push(if chunk.len() > 2 {
            alphabet[(c & 63) as usize] as char
        } else {
            '='
        });
    }
    encoded
}

impl Commands for Fake {
    fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
        if argv.first() == Some(&"virsh") {
            self.virsh_calls.push(argv.iter().map(|arg| (*arg).into()).collect());
        }
        match argv {
            ["virsh", "qemu-agent-command", "vgpu-round-c00", "--timeout", _, request] => {
                assert!(self.running);
                let request: Value = serde_json::from_str(request)?;
                if request["execute"] == "guest-exec-status" && std::mem::take(&mut self.shutdown_requested) {
                    self.running = false;
                }
                self.qga(request)
            }
            ["virsh", "list", "--all", "--name"] => {
                reply(0, host::SLOTS.map(|slot| format!("vgpu-round-{slot}\n")).concat())
            }
            ["virsh", "domstate", domain] => reply(
                0,
                if Some(*domain) == self.running_slot || (*domain == "vgpu-round-c00" && self.running) {
                    "running\n"
                } else {
                    "shut off\n"
                },
            ),
            ["mdevctl", "list", "-d"] => reply(0, format!("{MDEV} parent nvidia-945\n")),
            [
                "nvidia-smi",
                "--query-gpu=driver_version",
                "--format=csv,noheader,nounits",
            ] => reply(0, "580\n"),
            ["virsh", "dumpxml", "--inactive", _] => reply(0, self.xml.clone()),
            ["virsh", "dumpxml", "vgpu-round-c00"] => {
                if self.reboot_after_readback {
                    // The guest resets without stopping QEMU or losing its runner.
                    self.boots += 1;
                    self.drift = true;
                    assert!(
                        host::verify_update_policy(self)
                            .unwrap_err()
                            .to_string()
                            .contains("UsoSvc Start")
                    );
                }
                self.gate_calls += 1;
                reply(0, self.live_xml.clone())
            }
            ["virsh", "domuuid", _] => reply(0, format!("{}\n", self.uuid)),
            ["virsh", "define", file] => {
                self.xml = fs::read_to_string(file)?;
                if let Some(rewrite) = self.redefine_xml {
                    self.xml = rewrite(self.xml.clone());
                }
                self.definitions += 1;
                reply(0, "")
            }
            ["virsh", "start", "vgpu-round-c00"] => {
                self.boots += 1;
                if self.balloon {
                    assert!(self.xml.contains("media/support.iso"));
                    if self.boots > 1 {
                        assert!(self.balloon_installed && self.balloon_registered);
                    }
                } else {
                    assert!(!self.xml.contains("device='cdrom'"));
                }
                self.running = true;
                reply(0, "")
            }
            ["virsh", "shutdown" | "destroy", "vgpu-round-c00"] => {
                self.running = false;
                reply(0, "")
            }
            ["systemctl", "is-active", "--quiet", _] => reply(0, ""),
            ["systemctl", "is-active", _] => reply(3, ""),
            ["systemctl", "stop" | "reset-failed", _] => reply(0, ""),
            ["qemu-img", "info", "-U", "--output=json", file] => {
                if let Some((exit, stdout)) = self.image_info.get(Path::new(file)) {
                    reply(*exit, stdout)
                } else {
                    reply(0, image_info(Path::new(file), None))
                }
            }
            ["qemu-img", "create", .., file] | ["qemu-img", "convert", .., file] => {
                fs::write(file, b"qcow fixture")?;
                reply(0, "")
            }
            ["nice", .., file] => {
                assert!(
                    !self.fail_if_converted,
                    "publication attempted after failed guest or gate"
                );
                assert!(!self.running);
                assert_eq!(self.gate_calls, 1, "conversion bypassed the runner gate");
                self.converts += 1;
                fs::write(file, b"standalone qcow fixture")?;
                reply(0, "")
            }
            ["chown", "-R", _, dest] if self.fail_cleanup => {
                let root = Path::new(dest).parent().unwrap().parent().unwrap();
                // A regular file in place of the directory makes cleanup fail
                // with ENOTDIR, including when tests run as root.
                let slot = root.join("slots/c00");
                fs::rename(&slot, slot.with_extension("retained"))?;
                fs::write(slot, b"not a directory")?;
                reply(0, "")
            }
            ["cp", "-a", "--reflink=auto", "--sparse=always", "--", source, target] => {
                let source = Path::new(source);
                let target = Path::new(target);
                if source.is_dir() {
                    fs::create_dir(target)?;
                    fs::copy(source.join("state"), target.join("state"))?;
                } else {
                    fs::copy(source, target)?;
                }
                reply(0, "")
            }
            ["chown", ..] => reply(0, ""),
            _ => panic!("unexpected host command {argv:?}"),
        }
    }
}

fn fixture(root: &Path) {
    for slot in host::SLOTS {
        let directory = root.join("slots").join(slot);
        fs::create_dir_all(&directory).unwrap();
        fs::write(directory.join("slot.json"), "{}").unwrap();
    }
    fs::write(root.join("ledger.lock"), "").unwrap();
    fs::write(
        root.join("ledger.jsonl"),
        concat!(
            "{\"id\":\"custody/rounds\",\"kind\":\"custody\",\"op\":\"created\",\"seq\":1}\n",
            "{\"id\":\"base/b0003\",\"kind\":\"base\",\"op\":\"published\",\"seq\":2}\n",
            "{\"id\":\"slot/c04\",\"kind\":\"slot\",\"op\":\"created\",\"seq\":3}\n"
        ),
    )
    .unwrap();
    let config = json!({"slots":{"c01":{"mdev":MDEV},"c04":{"mdev":MDEV}},
        "swtpm_root":"/fake/swtpm","agent_timeout_s":10,"shutdown_timeout_s":10,
        "base_reserve_gib":0,"overlay_reserve_gib":0,"budget_gib":50,
        "vcpus":4,"admission":{"cpu_period":100000,"cpu_quota":2000000}});
    fs::write(root.join("config.json"), config.to_string()).unwrap();
    let base = root.join("bases/b0003");
    fs::create_dir_all(base.join("tpm-state")).unwrap();
    for file in ["disk.qcow2", "work.qcow2", "nvram.fd", "tpm-state/state"] {
        fs::write(base.join(file), "fixture").unwrap();
    }
    fs::write(
        base.join("base.json"),
        json!({"id":"b0003","components":{"balloon_driver":VERSION}}).to_string(),
    )
    .unwrap();
}

struct ReplayHost<'a> {
    root: &'a Path,
    commands: &'a mut Fake,
}

fn wire_input(args: &[&str], contents: &[u8]) -> io::Result<std::io::Cursor<Vec<u8>>> {
    let mut wire = serde_json::to_vec(args)?;
    wire.push(b'\n');
    wire.extend_from_slice(contents);
    Ok(std::io::Cursor::new(wire))
}

impl Host for ReplayHost<'_> {
    fn put_runner(&mut self, path: &str, contents: &[u8]) -> io::Result<HostReply> {
        let digest = rounds_core::sha256(contents)?;
        let mut wire = wire_input(&["put", path, &contents.len().to_string(), &digest], contents)?;
        let args = operands(&["--stdin-argv".into()], &mut wire)?;
        let result = transfer_put(self.root, &args[1], &args[2], &args[3], &mut wire);
        Ok(serde_json::from_value(response(result).1)?)
    }

    fn build(&mut self, args: &[&str]) -> io::Result<HostReply> {
        let args = operands(&["--stdin-argv".into()], &mut wire_input(args, &[])?)?;
        let args: Vec<_> = args.iter().map(String::as_str).collect();
        let result = dispatch(self.root, &args, self.commands, &|| false);
        Ok(serde_json::from_value(response(result).1)?)
    }
}

fn run_adapter(root: &Path, fake: &mut Fake, publish: bool) -> rounds_core::base::build::Completion {
    run_recipe(root, fake, publish, BASE_FIXTURE)
}

fn run_recipe(root: &Path, fake: &mut Fake, publish: bool, source: &str) -> rounds_core::base::build::Completion {
    let iso = root.join("support.iso");
    fs::write(&iso, b"fake support").unwrap();
    let toml = source
        .replace("/mnt/support/virtio-win-0.1.302.iso", iso.to_str().unwrap())
        .replace(
            "303f7ae40dad495d6ae474fdc571df58958a4dbc5c37a522d80f9a203867949d",
            &rounds_core::sha256_file(&iso).unwrap(),
        );
    let recipe = Recipe::parse("replay", &toml).unwrap();
    let args = ["base", "build", "--recipe", "replay", "--publish"].map(OsString::from);
    #[cfg(target_os = "linux")]
    assert!(matches!(
        crate::run::managed::parse(&args).unwrap(),
        crate::run::managed::Action::Build {
            name: "replay",
            publish: true,
            no_wait: false
        }
    ));
    BuildRequest {
        name: "replay",
        recipe: &recipe,
        runner: RUNNER,
        publish,
    }
    .execute(&mut ReplayHost { root, commands: fake }, "2026-12-04T15:00:00Z")
    .unwrap()
}

fn fake_runner(mut socket: UnixStream, mismatch: bool, balloon_version: &str) -> io::Result<()> {
    socket.set_read_timeout(Some(Duration::from_secs(30)))?;
    socket.set_write_timeout(Some(Duration::from_secs(30)))?;
    assert!(runner_hello(
        &mut socket,
        &Hello {
            protocol: 1,
            runner_tool_id: TOOL.into(),
            runner_sha256: if mismatch {
                "7".repeat(64)
            } else {
                rounds_core::sha256(RUNNER)?
            },
            windows_build: "26300.8".into(),
            boot_id: "0".repeat(32),
            session_ids: SessionIds { console: Some(1) },
            work_volume: WorkVolume::W,
        }
    )?);
    while let Some(Frame::Request(frame)) = Frame::read(&mut socket)? {
        let id = frame["id"].as_u64().unwrap();
        let args = &frame["args"];
        let result = if frame["op"] == "base_browser_pin" {
            assert_eq!(args["browser"], "firefox");
            json!({"file":{"path":args["path"],"sha256":"f".repeat(64),"bytes":1}})
        } else if frame["op"] == "registry_get" {
            let values: Vec<_> = args["values"]
                .as_array()
                .unwrap()
                .iter()
                .map(|name| {
                    let (kind, value) = match name.as_str().unwrap() {
                        "CurrentBuild" => ("REG_SZ", json!("26300")),
                        "UBR" => ("REG_DWORD", json!(8)),
                        "AutoAdminLogon" => ("REG_SZ", json!("1")),
                        "DefaultUserName" => ("REG_SZ", json!("micky")),
                        "HiberbootEnabled" => ("REG_DWORD", json!(0)),
                        "Start" => ("REG_DWORD", json!(2)),
                        "ImagePath" => ("REG_EXPAND_SZ", json!(r"C:\ProgramData\rounds\bin\rounds-runner.exe")),
                        "Driver" => ("REG_SZ", json!("{fixture}\\0001")),
                        "DriverVersion" => ("REG_SZ", json!(balloon_version)),
                        "fDenyTSConnections" => return json!({"name":name,"type":null,"value":null}),
                        other => panic!("unexpected registry pin {other}"),
                    };
                    json!({"name":name,"type":kind,"value":value})
                })
                .collect();
            json!({"values":values})
        } else {
            assert_eq!(frame["op"], "exec");
            let stdout: &[u8] = match args["path"].as_str().unwrap() {
                r"C:\Windows\System32\bcdedit.exe" => b"testsigning Yes\r\n",
                r"C:\Windows\System32\pnputil.exe" => b"Instance ID: PCI\\VEN_1AF4&DEV_1045\\Fake\r\n",
                other => panic!("unexpected runner exec {other}"),
            };
            for (stream, bytes, sequence) in [(1, stdout, 0), (1, &[][..], 1), (2, &[][..], 0)] {
                Frame::Data {
                    request_id: id,
                    stream,
                    sequence,
                    bytes: bytes.into(),
                }
                .write(&mut socket)?;
            }
            json!({"exit_code":0,"stdout_bytes":stdout.len(),"stdout_sha256":rounds_core::sha256(stdout)?,
                "stderr_bytes":0,"stderr_sha256":rounds_core::sha256(&b""[..])?})
        };
        runner_response(id, result).write(&mut socket)?;
    }
    Ok(())
}

fn with_runner(root: &Path, mismatch: bool) -> (Fake, std::thread::JoinHandle<io::Result<()>>) {
    with_runner_balloon_version(root, mismatch, VERSION)
}

fn with_runner_balloon_version(
    root: &Path,
    mismatch: bool,
    balloon_version: &'static str,
) -> (Fake, std::thread::JoinHandle<io::Result<()>>) {
    // Keep the socket in the fixture without passing its full path to AF_UNIX.
    let directory = fs::File::open(root).unwrap();
    let path = PathBuf::from(format!("/proc/self/fd/{}/s", directory.as_raw_fd()));
    let listener = UnixListener::bind(&path).unwrap();
    listener.set_nonblocking(true).unwrap();
    let thread = std::thread::spawn(move || {
        let _directory = directory;
        let deadline = std::time::Instant::now() + Duration::from_secs(15);
        loop {
            match listener.accept() {
                Ok((stream, _)) => return fake_runner(stream, mismatch, balloon_version),
                Err(error) if error.kind() == io::ErrorKind::WouldBlock && std::time::Instant::now() < deadline => {
                    std::thread::sleep(Duration::from_millis(10))
                }
                Err(error) => return Err(error),
            }
        }
    });
    let mut fake = Fake::new("c00");
    fake.live_xml = format!(
        "<domain><devices><channel type='unix'><source mode='bind' path='{}'/><target type='virtio' name='org.osvgpu.runner.0'/></channel></devices></domain>",
        path.display()
    );
    (fake, thread)
}

#[test]
fn base_adapter_replays_host_qga_runner_and_publication() {
    let root = Temp::new();
    fixture(&root.0);
    let (mut fake, thread) = with_runner(&root.0, false);
    let result = run_adapter(&root.0, &mut fake, true);
    assert_eq!(result.status, rounds_core::result::Status::Pass, "{:?}", result.infra);
    thread.join().unwrap().unwrap();
    assert_eq!(fake.boots, 2);
    assert_eq!(fake.final_writes, 0);
    assert_eq!(fake.converts, 2);
    let state = lifecycle::read_state(&root.0).unwrap();
    assert_eq!(state["build/b0004"]["op"], "removed");
    assert_eq!(state["base/b0004"]["op"], "published");
    let record: Value = serde_json::from_slice(&fs::read(root.0.join("bases/b0004/base.json")).unwrap()).unwrap();
    assert_eq!(record["recipe"], "replay");
    assert_eq!(record["recipe_sha256"], result.block["recipe_sha256"]);
    assert_eq!(record["components"]["windows_build"], "10.0.26300.8");
    assert_eq!(record["components"], result.block["components"]);
    assert!(root.0.join("evidence/build/b0004/runner-gate.json").is_file());
    assert!(!root.0.join("slots/c00/media").exists());
}

#[test]
fn balloon_media_build_converts_and_can_be_published_separately() {
    let root = Temp::new();
    fixture(&root.0);
    fs::write(root.0.join("bases/b0003/base.json"), r#"{"id":"b0003"}"#).unwrap();
    let (mut fake, thread) = with_runner(&root.0, false);
    fake.balloon = true;
    let result = run_adapter(&root.0, &mut fake, false);
    thread.join().unwrap().unwrap();
    assert_eq!(result.status, rounds_core::result::Status::Pass, "{:?}", result.infra);
    assert_eq!(fake.boots, 3);
    assert_eq!(fake.final_writes, 0);
    assert_eq!(lifecycle::read_state(&root.0).unwrap()["base/b0004"]["op"], "created");
    assert!(!root.0.join("slots/c00/media").exists());
    let (exit, _) = dispatch(&root.0, &["base", "publish", "b0004"], &mut fake, &|| false).unwrap();
    assert_eq!(exit, 0);
    assert_eq!(lifecycle::read_state(&root.0).unwrap()["base/b0004"]["op"], "published");
}

// PT-18 R1 row 20 stopped at pnputil exit 259. FU-537 sends that
// same exit through the recipe build to the runner gate.
#[test]
fn balloon_media_259_reaches_gate_and_publishes_only_on_match() {
    for version in [VERSION, "100.103.104.1"] {
        let root = Temp::new();
        fixture(&root.0);
        fs::write(root.0.join("bases/b0003/base.json"), r#"{"id":"b0003"}"#).unwrap();
        let (mut fake, thread) = with_runner_balloon_version(&root.0, false, version);
        fake.balloon = true;
        fake.balloon_install_exit = 259;
        // The parent already has the service and a read-only executable.
        fake.balloon_registered = true;
        fake.balloon_destination_read_only = true;

        let result = run_adapter(&root.0, &mut fake, true);
        let state = lifecycle::read_state(&root.0).unwrap();
        assert_eq!(fake.gate_calls, 1, "{:?}", result.infra);
        thread.join().unwrap().unwrap();
        if version == VERSION {
            assert_eq!(result.status, rounds_core::result::Status::Pass, "{:?}", result.infra);
            assert_eq!(state["base/b0004"]["op"], "published");
            assert!(root.0.join("bases/b0004/base.json").is_file());
        } else {
            assert_eq!(result.status, rounds_core::result::Status::Fail);
            assert_eq!(
                result.block["gate"]["mismatches"][0]["pin"],
                "virtio_win.balloon_driver_version"
            );
            assert_eq!(fake.converts, 0);
            assert!(!state.contains_key("base/b0004"));
            assert!(!root.0.join("bases/b0004").exists());
        }
    }
}

#[test]
fn balloon_media_unexpected_pnputil_exit_stops_before_gate() {
    let root = Temp::new();
    fixture(&root.0);
    fs::write(root.0.join("bases/b0003/base.json"), r#"{"id":"b0003"}"#).unwrap();
    let mut fake = Fake::new("c00");
    fake.balloon = true;
    fake.balloon_install_exit = 5;

    let result = run_adapter(&root.0, &mut fake, true);
    assert_eq!(result.status, rounds_core::result::Status::Infra);
    let infra = result.infra.unwrap();
    assert_eq!(infra.detail["step"], "guest-configuration");
    assert_eq!(infra.detail["detail"], "pnputil.exe exited 5");
    assert_eq!(fake.gate_calls, 0);
    assert_eq!(fake.converts, 0);
    assert!(!lifecycle::read_state(&root.0).unwrap().contains_key("base/b0004"));
    assert!(!root.0.join("bases/b0004").exists());
}

#[test]
fn balloon_media_copy_failure_reports_output_and_stops_before_registration() {
    let root = Temp::new();
    fixture(&root.0);
    fs::write(root.0.join("bases/b0003/base.json"), r#"{"id":"b0003"}"#).unwrap();
    let mut fake = Fake::new("c00");
    fake.balloon = true;
    fake.balloon_registered = true;
    fake.balloon_copy_fails = true;

    let result = run_adapter(&root.0, &mut fake, true);
    assert_eq!(result.status, rounds_core::result::Status::Infra);
    let infra = result.infra.unwrap();
    assert_eq!(infra.detail["step"], "guest-configuration");
    assert_eq!(
        infra.detail["detail"],
        "balloon copy exited 1\nstdout: Copy output\nstderr: Access denied"
    );
    assert!(!fake.balloon_registered);
    assert_eq!(fake.gate_calls, 0);
    assert_eq!(fake.converts, 0);
}

fn image_info(path: &Path, backing: Option<&Path>) -> String {
    let mut info = json!({"filename": path, "format": "qcow2", "virtual-size": 4096});
    if let Some(backing) = backing {
        info["backing-filename"] = json!(backing);
        info["backing-filename-format"] = json!("qcow2");
        info["full-backing-filename"] = json!(path.parent().unwrap().join(backing));
    }
    info.to_string()
}

fn retention_fixture(root: &Path, keep: usize) -> Fake {
    fixture(root);
    let config_file = root.join("config.json");
    let mut config: Value = serde_json::from_slice(&fs::read(&config_file).unwrap()).unwrap();
    config["keep_bases"] = json!(keep);
    fs::write(config_file, config.to_string()).unwrap();

    let mut journal = lifecycle::Journal::open(root).unwrap();
    journal
        .append(
            "base",
            "base/b0003",
            "published",
            json!({"path":root.join("bases/b0003")}),
        )
        .unwrap();
    drop(journal);

    let (mut fake, thread) = with_runner(root, false);
    let result = run_adapter(root, &mut fake, false);
    thread.join().unwrap().unwrap();
    assert_eq!(result.status, rounds_core::result::Status::Pass, "{:?}", result.infra);
    fake
}

fn publish_for_retention(root: &Path, fake: &mut Fake) -> (u8, Value) {
    response(dispatch(root, &["base", "publish", "b0004"], fake, &|| false))
}

#[test]
fn retention_keeps_current_with_zero_count() {
    let root = Temp::new();
    let root = root.0.as_path();
    let mut fake = retention_fixture(root, 0);
    let (exit, result) = publish_for_retention(root, &mut fake);
    assert_eq!(exit, 0, "{result}");
    let state = lifecycle::read_state(root).unwrap();
    assert_eq!(state["base/b0004"]["op"], "published");
    assert!(root.join("bases/b0004/disk.qcow2").is_file());
    assert_eq!(state["base/b0003"]["op"], "removed");
}

fn pin_retention_parent(root: &Path, parent: &str) {
    let path = root.join("config.json");
    let mut config: Value = serde_json::from_slice(&fs::read(&path).unwrap()).unwrap();
    config["pinned_bases"] = json!([parent]);
    fs::write(path, config.to_string()).unwrap();
}

#[test]
fn retention_keeps_pinned_recipe_parent_outside_newest_two() {
    let root = Temp::new();
    let root = root.0.as_path();
    fixture(root);
    fs::rename(root.join("bases/b0003"), root.join("bases/b0009")).unwrap();
    let record = root.join("bases/b0009/base.json");
    fs::write(&record, fs::read_to_string(&record).unwrap().replace("b0003", "b0009")).unwrap();
    let ledger = root.join("ledger.jsonl");
    fs::write(&ledger, fs::read_to_string(&ledger).unwrap().replace("b0003", "b0009")).unwrap();
    pin_retention_parent(root, "b0009");

    let mut journal = lifecycle::Journal::open(root).unwrap();
    for base in ["b0009", "b0015", "b0016", "b0019"] {
        let path = root.join("bases").join(base);
        if matches!(base, "b0016" | "b0019") {
            fs::create_dir(&path).unwrap();
            fs::write(path.join("disk.qcow2"), "flattened").unwrap();
        }
        let mut fields = json!({"path": path});
        if base == "b0019" {
            fields["parent"] = json!("base/b0009");
        }
        journal
            .append("base", &format!("base/{base}"), "published", fields)
            .unwrap();
    }
    drop(journal);

    let (mut fake, thread) = with_runner(root, false);
    let result = run_recipe(root, &mut fake, true, &BASE_FIXTURE.replace("b0003", "b0009"));
    thread.join().unwrap().unwrap();
    assert_eq!(result.status, rounds_core::result::Status::Pass, "{:?}", result.infra);
    let state = lifecycle::read_state(root).unwrap();
    assert_eq!(state["base/b0020"]["parent"], "base/b0009");
    for base in ["b0009", "b0019", "b0020"] {
        assert_eq!(state[&format!("base/{base}")]["op"], "published", "{base}");
        assert!(root.join("bases").join(base).join("disk.qcow2").is_file(), "{base}");
    }
    for base in ["b0015", "b0016"] {
        assert_eq!(state[&format!("base/{base}")]["op"], "removed", "{base}");
        assert!(!root.join("bases").join(base).exists(), "{base}");
    }
}

#[test]
fn retention_completes_a_started_removal_despite_a_later_pin() {
    let root = Temp::new();
    let root = root.0.as_path();
    let mut fake = retention_fixture(root, 1);
    lifecycle::Journal::open(root)
        .unwrap()
        .append("base", "base/b0003", "removing", json!({}))
        .unwrap();
    pin_retention_parent(root, "b0003");

    let (exit, result) = publish_for_retention(root, &mut fake);
    assert_eq!(exit, 0, "{result}");
    assert_eq!(lifecycle::read_state(root).unwrap()["base/b0003"]["op"], "removed");
    assert!(!root.join("bases/b0003").exists());
}

#[test]
fn retention_follows_external_extensionless_backing_chain() {
    let root = Temp::new();
    let external = Temp::new();
    let root = root.0.as_path();
    let mut fake = retention_fixture(root, 1);
    let overlay = root.join("slots/c01/disk.qcow2");
    let intermediate = external.0.join("intermediate");
    let parent = Path::new("disk");
    fs::write(&overlay, "overlay").unwrap();
    fs::write(&intermediate, "intermediate").unwrap();
    std::os::unix::fs::symlink(root.join("bases/b0003/disk.qcow2"), external.0.join(parent)).unwrap();
    fake.image_info
        .insert(overlay.clone(), (0, image_info(&overlay, Some(&intermediate))));
    fake.image_info
        .insert(intermediate.clone(), (0, image_info(&intermediate, Some(parent))));

    let (exit, result) = publish_for_retention(root, &mut fake);
    assert_eq!(exit, 0, "{result}");
    assert!(root.join("bases/b0003/disk.qcow2").is_file());
}

#[test]
fn retention_protects_work_disk_backing() {
    let root = Temp::new();
    let root = root.0.as_path();
    let mut fake = retention_fixture(root, 1);
    let overlay = root.join("slots/c01/work.qcow2");
    let parent = root.join("bases/b0003/work.qcow2");
    fs::write(&overlay, "work overlay").unwrap();
    fake.image_info
        .insert(overlay.clone(), (0, image_info(&overlay, Some(&parent))));

    let (exit, result) = publish_for_retention(root, &mut fake);
    assert_eq!(exit, 0, "{result}");
    assert!(parent.is_file());
}

#[test]
fn retention_refuses_unusable_image_inspection() {
    let root = Temp::new();
    let root = root.0.as_path();
    let mut fake = retention_fixture(root, 1);
    let overlay = root.join("slots/c01/disk.qcow2");
    let parent = root.join("bases/b0003/disk.qcow2");
    fs::write(&overlay, "overlay").unwrap();
    let valid: Value = serde_json::from_str(&image_info(&overlay, Some(&parent))).unwrap();
    let mut missing_filename = valid.clone();
    missing_filename.as_object_mut().unwrap().remove("backing-filename");
    let mut invalid_full = valid.clone();
    invalid_full["full-backing-filename"] = json!(false);
    let mut mismatched_full = valid.clone();
    mismatched_full["full-backing-filename"] = json!(root.join("bases/b0003/work.qcow2"));
    let mut mismatched_format = valid.clone();
    mismatched_format["backing-filename-format"] = json!("raw");
    let mut invalid_backing = valid;
    invalid_backing["backing-filename"] = Value::Null;
    let missing_parent = image_info(&overlay, Some(Path::new("missing")));
    for (exit, stdout) in [
        (1, String::new()),
        (0, "{".to_owned()),
        (0, "null".to_owned()),
        (0, "[]".to_owned()),
        (0, "{}".to_owned()),
        (0, missing_filename.to_string()),
        (0, invalid_full.to_string()),
        (0, invalid_backing.to_string()),
        (0, missing_parent),
        (0, mismatched_format.to_string()),
        (0, mismatched_full.to_string()),
    ] {
        fake.image_info.insert(overlay.clone(), (exit, stdout.clone()));
        let (exit, result) = publish_for_retention(root, &mut fake);
        assert_eq!(exit, 1, "inspection {stdout:?}: {result}");
        assert!(parent.is_file());
        assert_eq!(lifecycle::read_state(root).unwrap()["base/b0003"]["op"], "published");
    }
}

#[test]
fn retention_records_a_published_base_whose_directory_is_gone() {
    let root = Temp::new();
    let root = root.0.as_path();
    let mut fake = retention_fixture(root, 1);
    fs::remove_dir_all(root.join("bases/b0003")).unwrap();

    let (exit, result) = publish_for_retention(root, &mut fake);
    assert_eq!(exit, 0, "{result}");
    assert_eq!(lifecycle::read_state(root).unwrap()["base/b0003"]["op"], "removed");
    assert!(root.join("bases/b0004/disk.qcow2").is_file());
}

#[test]
fn retention_rechecks_backing_on_resume() {
    let root = Temp::new();
    let root = root.0.as_path();
    let mut fake = retention_fixture(root, 1);
    lifecycle::Journal::open(root)
        .unwrap()
        .append("base", "base/b0003", "removing", json!({}))
        .unwrap();
    let overlay = root.join("slots/c01/disk.qcow2");
    let parent = root.join("bases/b0003/disk.qcow2");
    fs::write(&overlay, "new reference after interrupted retirement").unwrap();
    fake.image_info
        .insert(overlay.clone(), (0, image_info(&overlay, Some(&parent))));

    let (exit, result) = publish_for_retention(root, &mut fake);
    assert_eq!(exit, 0, "{result}");
    assert!(parent.is_file());
    assert_eq!(lifecycle::read_state(root).unwrap()["base/b0003"]["op"], "removing");

    fs::remove_file(overlay).unwrap();
    let (exit, result) = publish_for_retention(root, &mut fake);
    assert_eq!(exit, 0, "{result}");
    assert!(!parent.exists());
    assert_eq!(lifecycle::read_state(root).unwrap()["base/b0003"]["op"], "removed");
}

#[test]
fn test_retention_keeps_two_and_respects_backing() {
    let root = Temp::new();
    let root = root.0.as_path();
    fixture(root);
    let bases = root.join("bases");
    let list_bases = || {
        let mut names: Vec<_> = fs::read_dir(&bases)
            .unwrap()
            .map(|entry| entry.unwrap().file_name().into_string().unwrap())
            .collect();
        names.sort();
        json!(names)
    };
    fs::write(
        root.join("ledger.jsonl"),
        "{\"id\":\"custody/rounds\",\"kind\":\"custody\",\"op\":\"created\",\"seq\":1}\n",
    )
    .unwrap();
    let mut journal = lifecycle::Journal::open(root).unwrap();
    for id in ["b0001", "b0002", "b0003"] {
        let dir = bases.join(id);
        if id != "b0003" {
            fs::create_dir(&dir).unwrap();
            fs::write(dir.join("disk.qcow2"), b"fixture").unwrap();
        }
        journal
            .append("base", &format!("base/{id}"), "published", json!({"path":dir}))
            .unwrap();
    }
    drop(journal);

    let legacy: Vec<Value> = include_str!("../../../tests/fixtures/base/retention-legacy.jsonl")
        .lines()
        .map(|line| serde_json::from_str(line).unwrap())
        .collect();
    let reference = legacy
        .iter()
        .find(|row| {
            row["stdout"]
                .as_str()
                .is_some_and(|s| s.contains("full-backing-filename"))
        })
        .unwrap();
    let root_str = root.to_str().unwrap();
    let overlay = PathBuf::from(reference["argv"][4].as_str().unwrap().replace("<root>", root_str));
    let info: Value = serde_json::from_str(&reference["stdout"].as_str().unwrap().replace("<root>", root_str)).unwrap();
    let parent = Path::new(info["full-backing-filename"].as_str().unwrap());
    fs::write(&overlay, b"unledgered overlay").unwrap();
    let (mut fake, thread) = with_runner(root, false);
    fake.image_info
        .insert(overlay.clone(), (0, image_info(&overlay, Some(parent))));
    let result = run_adapter(root, &mut fake, true);
    thread.join().unwrap().unwrap();
    assert_eq!(result.status, rounds_core::result::Status::Pass, "{:?}", result.infra);
    // The scan protects b0001 even though its overlay is inside a different retirement candidate.
    assert_eq!(list_bases(), json!(["b0001", "b0003", "b0004"]));
    assert!(!overlay.exists());
    assert_eq!(lifecycle::read_state(root).unwrap()["base/b0002"]["op"], "removed");

    // A prior attempt may have removed the directory before recording completion.
    lifecycle::Journal::open(root)
        .unwrap()
        .append("base", "base/b0099", "removing", json!({"path":bases.join("b0099")}))
        .unwrap();

    let (exit, _) = dispatch(root, &["base", "publish", "b0004"], &mut fake, &|| false).unwrap();
    assert_eq!(exit, 0);
    assert_eq!(list_bases(), legacy.last().unwrap()["bases"]);
    let state = lifecycle::read_state(root).unwrap();
    for id in ["base/b0001", "base/b0002", "base/b0099"] {
        assert_eq!(state[id]["op"], "removed");
    }
    let ledger = fs::read_to_string(root.join("ledger.jsonl")).unwrap();
    let transitions: Vec<_> = ledger
        .lines()
        .map(|line| serde_json::from_str::<Value>(line).unwrap())
        .filter(|row| row["id"] == "base/b0001")
        .map(|row| row["op"].clone())
        .collect();
    assert_eq!(transitions, ["published", "removing", "removed"]);
}

const FIREFOX: &str = r"C:\Program Files\Mozilla Firefox\firefox.exe";

fn firefox_recipe(root: &Path, msi: &[u8], digest: &str) -> String {
    let installer = root.join("Firefox Setup.msi");
    fs::write(&installer, msi).unwrap();
    format!(
        "{BASE_FIXTURE}\n[browsers.firefox]\ninstaller = '{}'\ninstaller_sha256 = '{digest}'\npath = '{FIREFOX}'\nsha256 = '{}'\n",
        installer.display(),
        "f".repeat(64)
    )
}

#[test]
fn firefox_installer_is_delivered_installed_and_recorded_before_the_pin_is_measured() {
    let root = Temp::new();
    fixture(&root.0);
    let msi = vec![0x4d; 40000];
    let digest = rounds_core::sha256(msi.as_slice()).unwrap();
    let (mut fake, thread) = with_runner(&root.0, false);
    let result = run_recipe(&root.0, &mut fake, true, &firefox_recipe(&root.0, &msi, &digest));
    assert_eq!(result.status, rounds_core::result::Status::Pass, "{:?}", result.infra);
    thread.join().unwrap().unwrap();
    assert_eq!(
        fake.firefox_steps,
        [
            vec!["/i", r"C:\Windows\Temp\rounds-firefox.msi", "/qn", "/norestart"],
            vec![concat!(
                r"$ErrorActionPreference = 'Stop'; ",
                r"Remove-Item -LiteralPath 'C:\Windows\Temp\rounds-firefox.msi' -Force; ",
                r"[void][IO.Directory]::CreateDirectory('C:\Program Files\Mozilla Firefox\distribution')"
            )],
        ]
    );
    let written = |path: &str| &fake.guest_writes.iter().find(|(name, _)| name == path).unwrap().1;
    assert_eq!(written(r"C:\Windows\Temp\rounds-firefox.msi"), &msi);
    assert_eq!(
        written(r"C:\Program Files\Mozilla Firefox\distribution\policies.json"),
        b"{\"policies\":{\"DisableAppUpdate\":true}}\n"
    );
    let evidence = root.0.join("evidence/build/b0004");
    let recorded: Value = serde_json::from_slice(&fs::read(evidence.join("browser-installers.json")).unwrap()).unwrap();
    assert_eq!(
        recorded,
        json!([{
            "browser":"firefox","installer":root.0.join("Firefox Setup.msi"),"sha256":digest,
            "bytes":40000,"exit_code":0
        }])
    );
    // The MSI itself never enters the QGA evidence log.
    let log = fs::read_to_string(evidence.join("qga.jsonl")).unwrap();
    assert!(log.contains("msiexec.exe") && !log.contains("guest-file-write"));
    let pin = json!({"path":FIREFOX,"sha256":"f".repeat(64)});
    let record: Value = serde_json::from_slice(&fs::read(root.0.join("bases/b0004/base.json")).unwrap()).unwrap();
    assert_eq!(record["components"]["browsers"], json!({"firefox":pin}));
    assert_eq!(state_op(&root.0, "base/b0004"), "published");
}

fn state_op(root: &Path, id: &str) -> Value {
    lifecycle::read_state(root).unwrap()[id]["op"].clone()
}

#[test]
fn firefox_installer_with_a_wrong_digest_is_refused_before_any_host_or_guest_step() {
    let root = Temp::new();
    fixture(&root.0);
    let mut fake = Fake::new("c00");
    let recipe = firefox_recipe(&root.0, b"tampered installer", &"0".repeat(64));
    let result = run_recipe(&root.0, &mut fake, true, &recipe);
    assert_eq!(result.status, rounds_core::result::Status::Infra);
    let infra = result.infra.unwrap();
    assert!(
        infra.detail.to_string().contains("Firefox installer digest differs"),
        "{infra:?}"
    );
    assert!(fake.virsh_calls.is_empty(), "{:?}", fake.virsh_calls);
    assert_eq!(fake.boots, 0);
    assert!(fake.guest_writes.is_empty() && fake.firefox_steps.is_empty());
    let state = lifecycle::read_state(&root.0).unwrap();
    assert!(!state.contains_key("build/b0004") && !state.contains_key("base/b0004"));
    assert!(!root.0.join("evidence/build/b0004").exists());
}

#[test]
fn firefox_installer_failure_stops_before_the_final_boot_and_the_gate() {
    let root = Temp::new();
    fixture(&root.0);
    let msi = b"msi".to_vec();
    let digest = rounds_core::sha256(msi.as_slice()).unwrap();
    let mut fake = Fake::new("c00");
    fake.msiexec_exit = 1603;
    fake.fail_if_converted = true;
    let result = run_recipe(&root.0, &mut fake, true, &firefox_recipe(&root.0, &msi, &digest));
    assert_eq!(fake.boots, 1);
    assert_eq!(fake.firefox_steps.len(), 1);
    assert!(!root.0.join("evidence/build/b0004/browser-installers.json").exists());
    assert_failed(&root.0, &fake, result, "exit 1603");
}

#[test]
fn runner_mismatch_fails_gate_without_creating_a_base() {
    let root = Temp::new();
    fixture(&root.0);
    let (mut fake, thread) = with_runner(&root.0, true);
    fake.fail_if_converted = true;
    let result = run_adapter(&root.0, &mut fake, true);
    thread.join().unwrap().unwrap();
    assert_eq!(result.status, rounds_core::result::Status::Fail, "{:?}", result.infra);
    assert_eq!(result.block["gate"]["mismatches"][0]["pin"], "runner_sha256");
    assert_eq!(fake.gate_calls, 1);
    let state = lifecycle::read_state(&root.0).unwrap();
    assert_eq!(state["build/b0004"]["keep"], true);
    assert!(!state.contains_key("base/b0004"));
    assert!(!root.0.join("bases/b0004").exists());
}

#[test]
fn base_guest_failure_keeps_builder_and_blocks_publication() {
    let root = Temp::new();
    fixture(&root.0);
    let mut fake = Fake::new("c00");
    fake.guest_failure = true;
    fake.fail_if_converted = true;
    let result = run_adapter(&root.0, &mut fake, true);
    assert_failed(&root.0, &fake, result, "reg add");
}

#[test]
fn final_cold_boot_policy_drift_is_read_only_and_blocks_publication() {
    let root = Temp::new();
    fixture(&root.0);
    let mut fake = Fake::new("c00");
    fake.drift = true;
    fake.fail_if_converted = true;
    let result = run_adapter(&root.0, &mut fake, true);
    assert_eq!(fake.boots, 2);
    assert_eq!(fake.final_writes, 0, "final cold boot issued corrective writes");
    assert_failed(
        &root.0,
        &fake,
        result,
        "UsoSvc Start: expected REG_DWORD 4, read back Some(3)",
    );
    let (exit, result) = response(dispatch(&root.0, &["base", "publish", "b0004"], &mut fake, &|| false));
    assert_eq!(exit, 2, "{result}");
}

fn assert_failed(root: &Path, fake: &Fake, result: rounds_core::base::build::Completion, detail: &str) {
    assert_eq!(result.status, rounds_core::result::Status::Infra);
    assert!(
        result.infra.unwrap().detail["detail"]
            .as_str()
            .unwrap()
            .contains(detail)
    );
    assert_eq!(fake.gate_calls, 0);
    assert_eq!(fake.converts, 0);
    assert!(!fake.running);
    let state = lifecycle::read_state(root).unwrap();
    assert_eq!(state["build/b0004"]["op"], "failed");
    assert_eq!(state["build/b0004"]["keep"], true);
    assert!(!state.contains_key("base/b0004"));
    assert!(!root.join("bases/b0004").exists());
    assert!(root.join("evidence/build/b0004/wuauserv-original.sddl").is_file());
    assert!(root.join("slots/c00/disk.qcow2").is_file());
}

#[test]
fn slot_define_c04_replays_recorded_xml_and_preserves_uuid() {
    let root = Temp::new();
    fixture(&root.0);
    let mut fake = Fake::new("c04");
    let before = fake.xml.clone();
    let (exit, result) = dispatch(
        &root.0,
        &["slot", "define", "--slot", "c04", "--job", JOB],
        &mut fake,
        &|| false,
    )
    .unwrap();
    assert_eq!(exit, 0);
    let ledger = lifecycle::read_state(&root.0).unwrap();
    assert_eq!(ledger[&format!("evidence/jobs/{JOB}")]["op"], "created");
    assert_eq!(fake.definitions, 1);
    assert_eq!(result["uuid"], "e404aad2-0efe-42e8-ad0b-60e78f5ed3b8");
    assert_eq!(
        result["xml_sha256_before"],
        "6d51aca0b5a294f4842fb4e65bd5fcd776bf0a6ddc9d4532266abbe09bd3eb88"
    );
    assert_eq!(
        result["xml_sha256_after"],
        "1574c89ba4b2897e968c6c3e78f23cae36e45d7b13795c87da502e70f581db12"
    );
    let partition = "<resource><partition>/machine/vgpuwork</partition></resource>";
    assert_eq!(fake.xml.matches(partition).count(), 1);
    assert_eq!(
        fake.xml.replace(&format!("  {partition}\n"), ""),
        host::runner_domain_xml(&before).unwrap()
    );
    for (side, expected) in [("before", before), ("after", fake.xml.clone())] {
        let path = format!("/mnt/vgpu/evidence/jobs/{JOB}/c04/define/{side}.xml");
        let (exit, evidence) = dispatch(&root.0, &["get", &path], &mut fake, &|| false).unwrap();
        assert_eq!(exit, 0);
        assert_eq!(evidence["contents"], expected);
        assert_eq!(evidence["sha256"], result[format!("xml_sha256_{side}")]);
    }
    let first_definition = fake.xml.clone();
    let (exit, result) = dispatch(
        &root.0,
        &[
            "slot",
            "define",
            "--slot",
            "c04",
            "--job",
            "child-20261204T161500Z-12345679",
        ],
        &mut fake,
        &|| false,
    )
    .unwrap();
    assert_eq!(exit, 0);
    assert_eq!(fake.xml, first_definition);
    assert_eq!(result["xml_sha256_before"], result["xml_sha256_after"]);
    #[cfg(target_os = "linux")]
    assert!(matches!(
        crate::run::managed::parse(&["slot", "define", "c04"].map(OsString::from)).unwrap(),
        crate::run::managed::Action::Define("c04")
    ));
}

#[test]
fn slot_define_c04_replays_libvirt7_inactive_readback() {
    const BEFORE: &str = include_str!("../../../tests/fixtures/host/c04-libvirt7-before.xml");
    const AFTER: &str = include_str!("../../../tests/fixtures/host/c04-libvirt7-after.xml");
    let root = Temp::new();
    slot_fixture(&root.0);
    let mut fake = Fake::new("c04");
    fake.xml = BEFORE.to_owned();
    fake.redefine_xml = Some(|_| AFTER.to_owned());

    for job in [JOB, "child-20261204T161500Z-12345679"] {
        let (exit, result) = response(dispatch(
            &root.0,
            &["slot", "define", "--slot", "c04", "--job", job],
            &mut fake,
            &|| false,
        ));
        assert_eq!(exit, 0, "{result}");
        let result = &result["data"];
        assert_eq!(
            result["xml_sha256_after"],
            rounds_core::sha256(AFTER.as_bytes()).unwrap()
        );
        if job != JOB {
            assert_eq!(result["xml_sha256_before"], result["xml_sha256_after"]);
        }
    }
    assert_eq!(fake.definitions, 2);
}

fn slot_define_config(root: &Path, vcpus: Option<Value>) {
    let path = root.join("config.json");
    let mut config: Value = serde_json::from_slice(&fs::read(&path).unwrap()).unwrap();
    config["admission"]["cpu_quota"] = json!(1600000);
    if let Some(vcpus) = vcpus {
        config["vcpus"] = vcpus;
    } else {
        config.as_object_mut().unwrap().remove("vcpus");
    }
    fs::write(path, config.to_string()).unwrap();
}

#[test]
fn slot_define_rewrites_vcpus_and_records_inactive_readback() {
    let root = Temp::new();
    slot_fixture(&root.0);
    slot_define_config(&root.0, Some(json!(2)));
    let mut fake = Fake::new("c04");
    fake.xml = include_str!("../../../tests/fixtures/host/c04-libvirt7-before.xml").to_owned();
    let before = fake.xml.clone();
    let first = "child-20261204T161500Z-12345679";
    let second = "child-20261204T161500Z-12345680";
    for job in [first, second] {
        let (exit, result) = response(dispatch(
            &root.0,
            &["slot", "define", "--slot", "c04", "--job", job],
            &mut fake,
            &|| false,
        ));
        assert_eq!(exit, 0, "{result}");
        let after = fs::read_to_string(root.0.join(format!("evidence/jobs/{job}/c04/define/after.xml"))).unwrap();
        let recorded_before =
            fs::read_to_string(root.0.join(format!("evidence/jobs/{job}/c04/define/before.xml"))).unwrap();
        assert_eq!(after, fake.xml);
        assert!(after.contains("<vcpu placement='static'>2</vcpu>"));
        assert!(after.contains("<topology sockets='1' dies='1' cores='2' threads='1'/>"));
        if job == first {
            assert_eq!(recorded_before, before);
            assert!(recorded_before.contains("<vcpu placement='static'>4</vcpu>"));
            assert!(recorded_before.contains("cores='4'"));
        } else {
            assert_eq!(recorded_before, after);
        }
    }

    fake.redefine_xml = Some(|xml| xml.replace(">2</vcpu>", ">4</vcpu>"));
    let (exit, result) = response(dispatch(
        &root.0,
        &["slot", "define", "--slot", "c04", "--job", JOB],
        &mut fake,
        &|| false,
    ));
    assert_eq!(exit, 1, "{result}");
    assert_eq!(
        result["error"],
        "inactive slot definition differs from the submitted definition"
    );
}

const HELD_CHILD: &str = "child/rounds/c04";

fn slot_with_child(root: &Path) -> Fake {
    slot_fixture(root);
    slot_define_config(root, Some(json!(2)));
    let mut fake = Fake::new("c04");
    fake.xml = include_str!("../../../tests/fixtures/host/c04-libvirt7-before.xml").to_owned();
    let mut journal = lifecycle::Journal::open(root).unwrap();
    journal
        .append("child", HELD_CHILD, "created", json!({"base":"base/b0003"}))
        .unwrap();
    fs::create_dir(root.join("slots/c04/tpm-state")).unwrap();
    for file in ["disk.qcow2", "work.qcow2", "nvram.fd", "tpm-state/state"] {
        let path = root.join("slots/c04").join(file);
        fs::write(&path, "old child").unwrap();
        fake.image_info.insert(
            path.clone(),
            (0, image_info(&path, Some(&root.join("bases/b0003").join(file)))),
        );
    }
    fake
}

#[test]
fn slot_define_releases_held_child_before_redefining() {
    struct CheckOrder<'a>(&'a Path, Fake);

    impl Commands for CheckOrder<'_> {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            if let ["virsh", "define", _] = argv {
                let ledger = lifecycle::read_state(self.0)?;
                assert_eq!(ledger[HELD_CHILD]["op"], "removed");
                assert_eq!(ledger[&format!("evidence/jobs/{JOB}")]["child_released"], HELD_CHILD);
                for file in ["disk.qcow2", "work.qcow2", "nvram.fd", "tpm-state"] {
                    assert!(!self.0.join("slots/c04").join(file).exists(), "{file}");
                }
            }
            self.1.run(argv)
        }
    }

    let root = Temp::new();
    let fake = slot_with_child(&root.0);
    let mut commands = CheckOrder(&root.0, fake);
    let (exit, result) = guarded_dispatch(
        &root.0,
        &["slot", "define", "--slot", "c04", "--job", JOB],
        &mut commands,
        &|| false,
        None,
    )
    .unwrap();
    assert_eq!(exit, 0, "{result}");
    assert_eq!(result["child_released"], HELD_CHILD);
    assert_eq!(commands.1.definitions, 1);
    assert!(commands.1.xml.contains("<vcpu placement='static'>2</vcpu>"));
    let ledger = lifecycle::read_state(&root.0).unwrap();
    assert_eq!(ledger[&format!("evidence/jobs/{JOB}")]["child_released"], HELD_CHILD);
}

#[test]
fn slot_define_refuses_to_release_running_quarantined_or_foreign_child() {
    for case in ["running", "quarantined", "foreign-change"] {
        let root = Temp::new();
        let mut fake = slot_with_child(&root.0);
        let fingerprint = sample_child(&root.0, &mut fake, &|| false, "c04").unwrap().0;
        match case {
            "running" => fake.running_slot = Some("vgpu-round-c04"),
            "quarantined" => lifecycle::Journal::open(&root.0)
                .unwrap()
                .append("stop-hold", "stop-hold/c04", "held", json!({}))
                .unwrap(),
            _ => fake.xml.push('\n'),
        }
        let (exit, result) = guarded_dispatch(
            &root.0,
            &["slot", "define", "--slot", "c04", "--job", JOB],
            &mut fake,
            &|| false,
            Some(&fingerprint),
        )
        .unwrap();
        let expected = match case {
            "running" => "slot must be shut off and child-free",
            "quarantined" => "slot is quarantined",
            _ => case,
        };
        assert_eq!(exit, 2, "{case}: {result}");
        assert_eq!(result["refused_reason"], expected);
        assert_eq!(fake.definitions, 0);
        assert_eq!(fs::read(root.0.join("slots/c04/disk.qcow2")).unwrap(), b"old child");
        assert!(!root.0.join(format!("evidence/jobs/{JOB}")).exists());
    }
}

#[test]
fn slot_define_next_prepare_resets_without_restoring_a_snapshot() {
    let root = Temp::new();
    let mut fake = slot_with_child(&root.0);
    let mut fingerprint = sample_child(&root.0, &mut fake, &|| false, "c04").unwrap().0;
    let artifact = "a".repeat(64);
    let key = rounds_core::run::snapshot_key(&artifact, "b0003").unwrap();
    let (exit, created) = guarded_dispatch(
        &root.0,
        &["snapshot", "create", "c04", &key],
        &mut fake,
        &|| false,
        Some(&fingerprint),
    )
    .unwrap();
    assert_eq!(exit, 0, "{created}");
    assert_eq!(created["found"], true);
    fingerprint = created["edi_fingerprint"].as_str().unwrap().into();
    let (exit, defined) = guarded_dispatch(
        &root.0,
        &["slot", "define", "--slot", "c04", "--job", JOB],
        &mut fake,
        &|| false,
        Some(&fingerprint),
    )
    .unwrap();
    assert_eq!(exit, 0, "{defined}");
    fingerprint = defined["edi_fingerprint"].as_str().unwrap().into();
    let mut calls = Vec::new();
    let prepared =
        crate::run::deployed::prepare_child_replay("c04", Some(&artifact), Duration::from_secs(30), |args, _| {
            calls.push(args[1].to_owned());
            let (exit, data) = match args {
                ["base", "list"] => (
                    0,
                    json!({"bases":[{"base_id":"b0003","current":true,"recorded":true,
                    "components":{"runner_sha256":"b".repeat(64)}}]}),
                ),
                ["child", "reset", "c04"] => guarded_child_step(
                    &mut fake,
                    Some(&fingerprint),
                    false,
                    |fake| sample_child(&root.0, fake, &|| false, "c04"),
                    // The signed wire reset is covered separately. Exercise the same
                    // fingerprint check and lifecycle mutation in this offline replay.
                    |fake| {
                        let mut journal = lifecycle::Journal::open(&root.0)?;
                        lifecycle::reset(fake, &root.0, &mut journal, "c04")?;
                        Ok((0, json!({})))
                    },
                )?,
                ["child", "status", "c04"] | ["child", "status", "c04", "--binding"] => {
                    guarded_dispatch(&root.0, args, &mut fake, &|| false, Some(&fingerprint))?
                }
                _ => panic!("unexpected prepare call: {args:?}"),
            };
            if let Some(after) = data["edi_fingerprint"].as_str() {
                fingerprint = after.into();
            }
            Ok(HostReply {
                exit,
                data,
                refused_reason: None,
                error: None,
            })
        })
        .unwrap();
    assert_eq!(calls, ["list", "status", "reset", "status"]);
    assert_eq!(prepared.id, HELD_CHILD);
    assert!(prepared.snapshot.is_none());
    assert_eq!(fs::read(root.0.join("slots/c04/disk.qcow2")).unwrap(), b"qcow fixture");
    let (exit, restored) = guarded_dispatch(
        &root.0,
        &["snapshot", "restore", "c04", &key],
        &mut fake,
        &|| false,
        Some(&fingerprint),
    )
    .unwrap();
    assert_eq!(exit, 0, "{restored}");
    assert_eq!(restored["found"], true);
    assert_eq!(fs::read(root.0.join("slots/c04/disk.qcow2")).unwrap(), b"old child");
    let after_restore = restored["edi_fingerprint"].as_str().unwrap();
    let before: Value = serde_json::from_str(&fingerprint).unwrap();
    let after: Value = serde_json::from_str(after_restore).unwrap();
    assert_eq!(before["inactive_xml_sha256"], after["inactive_xml_sha256"]);
    let (exit, status) = guarded_dispatch(
        &root.0,
        &["child", "status", "c04"],
        &mut fake,
        &|| false,
        Some(after_restore),
    )
    .unwrap();
    assert_eq!(exit, 0, "{status}");
}

#[test]
fn slot_define_refuses_a_multi_socket_topology_without_redefining() {
    let root = Temp::new();
    slot_fixture(&root.0);
    slot_define_config(&root.0, Some(json!(2)));
    let mut fake = Fake::new("c04");
    fake.xml = include_str!("../../../tests/fixtures/host/c04-libvirt7-before.xml")
        .replace("sockets='1' dies='1' cores='4'", "sockets='2' dies='1' cores='2'");
    let (exit, result) = response(dispatch(
        &root.0,
        &["slot", "define", "--slot", "c04", "--job", JOB],
        &mut fake,
        &|| false,
    ));
    assert_eq!(exit, 2, "{result}");
    assert_eq!(
        result["refused_reason"],
        "slot CPU topology must be one socket, die and thread with a cores count"
    );
    assert_eq!(fake.definitions, 0);
}

#[test]
fn slot_define_refuses_invalid_or_over_quota_vcpus_without_redefining() {
    let root = Temp::new();
    slot_fixture(&root.0);
    for vcpus in [
        None,
        Some(json!(0)),
        Some(json!(-1)),
        Some(json!(2.5)),
        Some(json!("2")),
        Some(json!(4)),
        Some(json!(u64::MAX)),
    ] {
        slot_define_config(&root.0, vcpus.clone());
        let mut fake = Fake::new("c04");
        let (exit, result) = response(dispatch(
            &root.0,
            &["slot", "define", "--slot", "c04", "--job", JOB],
            &mut fake,
            &|| false,
        ));
        assert_eq!(exit, 2, "{vcpus:?}: {result}");
        assert_eq!(
            result["refused_reason"],
            if vcpus.as_ref().and_then(Value::as_u64).is_some_and(|count| count > 0) {
                "configured vcpus exceed the admission CPU quota for four slots"
            } else {
                "config vcpus must be a positive integer"
            }
        );
        assert!(!fake.virsh_calls.iter().any(|args| args[1] == "define"));
        assert!(!root.0.join(format!("evidence/jobs/{JOB}")).exists());
    }
}

#[test]
fn base_publish_refuses_after_cleanup_failure() {
    let root = Temp::new();
    fixture(&root.0);
    let (mut fake, thread) = with_runner(&root.0, false);
    fake.fail_cleanup = true;
    let result = run_adapter(&root.0, &mut fake, true);
    thread.join().unwrap().unwrap();
    assert_eq!(result.status, rounds_core::result::Status::Infra);
    assert_eq!(result.infra.unwrap().detail["step"], "convert");
    let state = lifecycle::read_state(&root.0).unwrap();
    assert_eq!(state["build/b0004"]["op"], "removing");
    assert_eq!(state["base/b0004"]["op"], "created");
    assert_publish_refused(&root.0, &mut fake);
}

#[test]
fn base_publish_refuses_incomplete_failed_or_discarded_build() {
    let root = Temp::new();
    fixture(&root.0);
    let dest = root.0.join("bases/b0004");
    fs::create_dir(&dest).unwrap();
    fs::write(
        dest.join("base.json"),
        r#"{"id":"b0004","recipe":"replay","gate":{"result":"pass"}}"#,
    )
    .unwrap();
    let mut journal = lifecycle::Journal::open(&root.0).unwrap();
    journal.append("base", "base/b0004", "created", json!({})).unwrap();
    let mut fake = Fake::new("c00");
    assert_publish_refused(&root.0, &mut fake);
    for (op, fields) in [
        ("created", json!({})),
        ("failed", json!({"keep":true})),
        ("removed", json!({"keep":false})),
    ] {
        journal.append("build", "build/b0004", op, fields).unwrap();
        assert_publish_refused(&root.0, &mut fake);
    }
}

fn assert_publish_refused(root: &Path, fake: &mut Fake) {
    let (exit, result) = response(dispatch(root, &["base", "publish", "b0004"], fake, &|| false));
    assert_eq!(exit, 2, "{result}");
    assert_eq!(result["refused_reason"], "b0004 did not complete builder cleanup");
    assert_eq!(lifecycle::read_state(root).unwrap()["base/b0004"]["op"], "created");
}

#[test]
fn test_refuses_running_domain_round_tpm_and_autostart() {
    let root = Temp::new();
    fixture(&root.0);
    let mut fake = Fake::new("c04");
    fake.running_slot = Some("vgpu-round-c04");
    let before = fake.xml.clone();
    let mut journal = lifecycle::Journal::open(&root.0).unwrap();
    let error = host::define_slot(&root.0, &mut fake, &mut journal, "c04", JOB).unwrap_err();

    assert_eq!(error.to_string(), "slot must be shut off and child-free");
    assert_eq!(fake.virsh_calls, [vec!["virsh", "domstate", "vgpu-round-c04"]]);
    assert_eq!(fake.xml, before);
    assert!(!root.0.join(format!("evidence/jobs/{JOB}/c04/define")).exists());
}

#[test]
fn slot_define_records_and_hashes_normalized_readback() {
    let root = Temp::new();
    fixture(&root.0);
    let mut fake = Fake::new("c04");
    fake.redefine_xml = Some(|xml| {
        let partition = "<resource><partition>/machine/vgpuwork</partition></resource>";
        assert!(xml.contains(partition));
        xml.replace(&format!("  {partition}\n"), "")
            .replace("  <os>", &format!("  {partition}\n  <os>"))
            .replace("name='org.osvgpu.runner.0'/>", "name='org.osvgpu.runner.0' />")
    });
    let (exit, result) = dispatch(
        &root.0,
        &["slot", "define", "--slot", "c04", "--job", JOB],
        &mut fake,
        &|| false,
    )
    .unwrap();
    assert_eq!(exit, 0);
    assert!(fake.xml.contains("name='org.osvgpu.runner.0' />"));
    let after = root.0.join(format!("evidence/jobs/{JOB}/c04/define/after.xml"));
    assert_eq!(fs::read_to_string(after).unwrap(), fake.xml);
    assert_eq!(
        result["xml_sha256_after"],
        rounds_core::sha256(fake.xml.as_bytes()).unwrap()
    );
}

#[test]
fn slot_define_refuses_wrong_inactive_readback() {
    let remove_runner: fn(String) -> String = |_| captured("c04");
    let change_uuid: fn(String) -> String = |xml| {
        xml.replace(
            "e404aad2-0efe-42e8-ad0b-60e78f5ed3b8",
            "e404aad2-0efe-42e8-ad0b-60e78f5ed3b9",
        )
    };
    let wrong_port: fn(String) -> String = |xml| xml.replace("port='2'", "port='3'");
    let change_memory: fn(String) -> String = |xml| xml.replace("</memory>", "0</memory>");
    for (rewrite, expected) in [
        (remove_runner, "runner channel at port 2"),
        (change_uuid, "domain name or UUID"),
        (wrong_port, "runner channel at port 2"),
        (change_memory, "differs from the submitted definition"),
    ] {
        let root = Temp::new();
        fixture(&root.0);
        let mut fake = Fake::new("c04");
        fake.redefine_xml = Some(rewrite);
        let (exit, result) = response(dispatch(
            &root.0,
            &["slot", "define", "--slot", "c04", "--job", JOB],
            &mut fake,
            &|| false,
        ));
        assert_eq!(exit, 1, "{result}");
        assert!(result["error"].as_str().unwrap().contains(expected), "{result}");
        let after = root.0.join(format!("evidence/jobs/{JOB}/c04/define/after.xml"));
        assert_eq!(fs::read_to_string(after).unwrap(), fake.xml);
    }
}

#[test]
fn reviewer_publish_partial_gate_after_real_cleanup() {
    let root = Temp::new();
    fixture(&root.0);
    let (mut fake, thread) = with_runner(&root.0, false);
    let result = run_adapter(&root.0, &mut fake, false);
    thread.join().unwrap().unwrap();
    assert_eq!(result.status, rounds_core::result::Status::Pass);
    let path = root.0.join("bases/b0004/base.json");
    let mut record: Value = serde_json::from_slice(&fs::read(&path).unwrap()).unwrap();
    record["gate"] = json!({"result":"pass"});
    fs::write(&path, serde_json::to_vec(&record).unwrap()).unwrap();
    let (exit, result) = response(dispatch(&root.0, &["base", "publish", "b0004"], &mut fake, &|| false));
    assert_eq!(exit, 2, "{result}");
}

#[test]
fn reviewer_publish_missing_build_and_recipe_marker() {
    let root = Temp::new();
    fixture(&root.0);
    let dest = root.0.join("bases/b0004");
    fs::create_dir(&dest).unwrap();
    fs::write(
        dest.join("base.json"),
        r#"{"id":"b0004","tool":"rounds","gate":{"result":"pass"}}"#,
    )
    .unwrap();
    lifecycle::Journal::open(&root.0)
        .unwrap()
        .append("base", "base/b0004", "created", json!({}))
        .unwrap();
    let (exit, result) = response(dispatch(
        &root.0,
        &["base", "publish", "b0004"],
        &mut Fake::new("c00"),
        &|| false,
    ));
    assert_eq!(exit, 2, "{result}");
}

#[test]
fn base_publish_requires_each_part_of_the_completed_proof() {
    let root = Temp::new();
    fixture(&root.0);
    let (mut fake, thread) = with_runner(&root.0, false);
    let completion = run_adapter(&root.0, &mut fake, false);
    thread.join().unwrap().unwrap();
    assert_eq!(completion.status, rounds_core::result::Status::Pass);
    let root = &root.0;
    let ledger = root.join("ledger.jsonl");
    let original_ledger = fs::read_to_string(&ledger).unwrap();
    let record_path = root.join("bases/b0004/base.json");
    let original_record = fs::read(&record_path).unwrap();

    let assert_refused = |fake: &mut Fake, case: &str| {
        let before = fs::read(&ledger).unwrap();
        let (exit, result) = response(dispatch(root, &["base", "publish", "b0004"], fake, &|| false));
        eprintln!("{case}: publish exit={exit}");
        assert_eq!(exit, 2, "{case}: {result}");
        assert_eq!(fs::read(&ledger).unwrap(), before, "{case} changed the ledger");
        assert_eq!(
            lifecycle::read_state(root).unwrap()["base/b0004"]["op"],
            "created",
            "{case}"
        );
    };

    let rewrite_build = |edit: &dyn Fn(&mut Value) -> bool| {
        let mut rewritten = String::new();
        for line in original_ledger.lines() {
            let mut row: Value = serde_json::from_str(line).unwrap();
            if row["id"] != "build/b0004" || edit(&mut row) {
                rewritten.push_str(&row.to_string());
                rewritten.push('\n');
            }
        }
        fs::write(&ledger, rewritten).unwrap();
    };

    rewrite_build(&|_| false);
    assert_refused(&mut fake, "missing build ledger entry");
    for field in ["recipe", "recipe_sha256"] {
        rewrite_build(&|row| {
            row.as_object_mut().unwrap().remove(field);
            true
        });
        assert_refused(&mut fake, field);
        fs::write(&ledger, &original_ledger).unwrap();

        let mut record: Value = serde_json::from_slice(&original_record).unwrap();
        record.as_object_mut().unwrap().remove(field);
        fs::write(&record_path, serde_json::to_vec(&record).unwrap()).unwrap();
        assert_refused(&mut fake, field);
        fs::write(&record_path, &original_record).unwrap();
    }

    for step in [
        "preconditions",
        "balloon-decision",
        "build-files",
        "first-boot",
        "update-policy",
        "runner-bootstrap",
        "balloon",
        "fast-startup",
        "tidy",
        "restart",
        "final-update-verification",
        "runner-gate",
        "clean-shutdown",
        "base-copy",
        "cleanup",
    ] {
        rewrite_build(&|row| {
            if row["op"] == "removed" {
                let checks = row["proof"]["steps"].as_array_mut().unwrap();
                let count = checks.len();
                checks.retain(|check| check["step"] != step);
                assert_eq!(checks.len(), count - 1);
            }
            true
        });
        assert_refused(&mut fake, step);
    }
    fs::write(&ledger, &original_ledger).unwrap();

    for name in [
        "recipe.json",
        "qga.jsonl",
        "wuauserv-original.sddl",
        "final-update.jsonl",
        "runner-gate.json",
    ] {
        let path = root.join("evidence/build/b0004").join(name);
        rewrite_build(&|row| {
            if row["op"] == "removed" {
                assert!(row["proof"]["sha256"].as_object_mut().unwrap().remove(name).is_some());
            }
            true
        });
        assert_refused(&mut fake, name);
        fs::write(&ledger, &original_ledger).unwrap();

        let bytes = fs::read(&path).unwrap();
        fs::remove_file(&path).unwrap();
        assert_refused(&mut fake, name);
        fs::write(&path, bytes).unwrap();
    }

    fs::remove_file(root.join("s")).unwrap();
    let (mut second, thread) = with_runner(root, false);
    assert_eq!(
        run_adapter(root, &mut second, false).status,
        rounds_core::result::Status::Pass
    );
    thread.join().unwrap().unwrap();
    let original_ledger = fs::read_to_string(&ledger).unwrap();
    let foreign = lifecycle::read_state(root).unwrap()["build/b0005"]["proof"]["steps"]
        .as_array()
        .unwrap()
        .iter()
        .find(|row| row["step"] == "final-update-verification")
        .unwrap()
        .clone();
    assert_eq!(foreign["build_id"], "b0005");

    let transcript = root.join("evidence/build/b0004/final-update.jsonl");
    let final_readback = fs::read_to_string(&transcript).unwrap();
    // The successful readback would have the same guest replies on boot 1
    // of the fake that drifts on boot 2. Carry boot 1's identity and rehash it.
    let mut stale_readback = String::new();
    for line in final_readback.lines() {
        let mut row: Value = serde_json::from_str(line).unwrap();
        assert_eq!(row["boot"], 2);
        row["boot"] = json!(1);
        stale_readback.push_str(&row.to_string());
        stale_readback.push('\n');
    }
    let disk = root.join("bases/b0004/disk.qcow2");
    let saved_disk = root.join("saved-disk.qcow2");
    for case in [
        "earlier boot transcript with matching digest",
        "foreign build step",
        "missing primary disk",
        "empty builder paths",
        "changed primary disk",
        "missing builder path",
        "foreign evidence entry",
    ] {
        let mut rewritten = String::new();
        for line in original_ledger.lines() {
            let mut row: Value = serde_json::from_str(line).unwrap();
            if row["id"] == "build/b0004" && row["op"] == "removed" {
                match case {
                    "earlier boot transcript with matching digest" => {
                        fs::write(&transcript, &stale_readback).unwrap();
                        row["proof"]["sha256"]["final-update.jsonl"]["digest"] =
                            json!(rounds_core::sha256(stale_readback.as_bytes()).unwrap());
                    }
                    "foreign build step" => {
                        let check = row["proof"]["steps"]
                            .as_array_mut()
                            .unwrap()
                            .iter_mut()
                            .find(|row| row["step"] == "final-update-verification")
                            .unwrap();
                        *check = foreign.clone();
                    }
                    "missing primary disk" => fs::rename(&disk, &saved_disk).unwrap(),
                    "empty builder paths" => row["paths"] = json!([]),
                    "changed primary disk" => {
                        fs::rename(&disk, &saved_disk).unwrap();
                        fs::write(&disk, b"changed qcow2").unwrap();
                    }
                    "missing builder path" => (),
                    "foreign evidence entry" => {
                        row["proof"]["sha256"]["runner-gate.json"]["build_id"] = json!("b0005");
                    }
                    _ => unreachable!(),
                }
            }
            if case == "missing builder path"
                && row["id"] == "build/b0004"
                && let Some(paths) = row["paths"].as_array_mut()
            {
                paths.pop().unwrap();
            }
            rewritten.push_str(&row.to_string());
            rewritten.push('\n');
        }
        fs::write(&ledger, rewritten).unwrap();
        assert_refused(&mut fake, case);
        match case {
            "missing primary disk" | "changed primary disk" => fs::rename(&saved_disk, &disk).unwrap(),
            "earlier boot transcript with matching digest" => fs::write(&transcript, &final_readback).unwrap(),
            _ => (),
        }
    }
    fs::write(&ledger, &original_ledger).unwrap();

    let (exit, result) = response(dispatch(root, &["base", "publish", "b0004"], &mut fake, &|| false));
    eprintln!("complete build: publish exit={exit}");
    assert_eq!(exit, 0, "{result}");
    assert_eq!(lifecycle::read_state(root).unwrap()["base/b0004"]["op"], "published");
}

#[test]
fn base_publish_refuses_evidence_with_changed_bytes() {
    let root = Temp::new();
    fixture(&root.0);
    let (mut fake, thread) = with_runner(&root.0, false);
    let completion = run_adapter(&root.0, &mut fake, false);
    thread.join().unwrap().unwrap();
    assert_eq!(completion.status, rounds_core::result::Status::Pass);
    let path = root.0.join("evidence/build/b0004/runner-gate.json");
    let mut bytes = fs::read(&path).unwrap();
    // JSON whitespace preserves the observations while changing their digest.
    bytes.push(b'\n');
    fs::write(&path, bytes).unwrap();
    let (exit, result) = response(dispatch(&root.0, &["base", "publish", "b0004"], &mut fake, &|| false));
    assert_eq!(exit, 2, "{result}");
    assert_eq!(lifecycle::read_state(&root.0).unwrap()["base/b0004"]["op"], "created");
}

#[test]
fn reviewer_reboot_after_readback() {
    let root = Temp::new();
    fixture(&root.0);
    let (mut fake, thread) = with_runner(&root.0, false);
    fake.reboot_after_readback = true;
    let build = run_adapter(&root.0, &mut fake, false);
    thread.join().unwrap().unwrap();
    let ledger = root.0.join("ledger.jsonl");
    let before = fs::read(&ledger).unwrap();
    let (exit, result) = response(dispatch(&root.0, &["base", "publish", "b0004"], &mut fake, &|| false));
    assert_eq!(exit, 2, "{result}");
    assert_eq!(fs::read(ledger).unwrap(), before);
    assert_eq!(build.status, rounds_core::result::Status::Infra);
    assert!(
        build.infra.unwrap().detail["detail"]
            .as_str()
            .unwrap()
            .contains("Windows rebooted")
    );
    assert_eq!(
        (fake.boots, fake.gate_calls, fake.converts, fake.final_writes),
        (3, 1, 0, 0)
    );
    assert!(!root.0.join("bases/b0004").exists());
}

#[test]
fn reviewer_missing_or_changed_base_payload() {
    let root = Temp::new();
    fixture(&root.0);
    let (mut fake, thread) = with_runner(&root.0, false);
    assert_eq!(
        run_adapter(&root.0, &mut fake, false).status,
        rounds_core::result::Status::Pass
    );
    thread.join().unwrap().unwrap();
    let ledger = root.0.join("ledger.jsonl");
    let before = fs::read(&ledger).unwrap();
    let mut refuses = |case: &str| {
        let (exit, result) = response(dispatch(&root.0, &["base", "publish", "b0004"], &mut fake, &|| false));
        assert_eq!(exit, 2, "{case}: {result}");
        assert_eq!(fs::read(&ledger).unwrap(), before, "{case}");
    };
    let base = root.0.join("bases/b0004");
    let removed = root.0.join("removed-payload");
    for name in ["work.qcow2", "nvram.fd", "tpm-state"] {
        let path = base.join(name);
        fs::rename(&path, &removed).unwrap();
        refuses(name);
        fs::rename(&removed, &path).unwrap();
    }
    for name in ["work.qcow2", "nvram.fd", "tpm-state/state"] {
        let path = base.join(name);
        fs::rename(&path, &removed).unwrap();
        fs::write(&path, b"changed payload").unwrap();
        refuses(name);
        fs::rename(&removed, &path).unwrap();
    }
    let (exit, result) = response(dispatch(&root.0, &["base", "publish", "b0004"], &mut fake, &|| false));
    assert_eq!(exit, 0, "{result}");
}

fn slot_fixture(root: &Path) {
    fixture(root);
    let mut journal = lifecycle::Journal::open(root).unwrap();
    journal
        .append("domain", "domain/vgpu-round-c04", "created", json!({"external":true}))
        .unwrap();
}

#[test]
fn test_slot_display_redefines_only_that_slot() {
    let root = Temp::new();
    slot_fixture(&root.0);
    let mut fake = Fake::new("c04");
    let legacy: Value =
        serde_json::from_str(include_str!("../../../tests/fixtures/host/slot-display-legacy.json")).unwrap();
    let partition = legacy["ramfb"]["resource"].as_str().unwrap();
    fake.xml = fake.xml.replace("  <os>", &format!("  {partition}\n  <os>"));
    let power = legacy["ramfb"]["power"].as_str().unwrap();
    let hyperv = legacy["ramfb"]["hyperv"].as_str().unwrap();
    fake.xml = fake.xml.replace("  <os>", &format!("  {power}\n  <os>"));
    fake.xml = fake.xml.replace("</features>", &format!("{hyperv}\n  </features>"));
    let initial = fake.xml.clone();
    let before = lifecycle::read_state(&root.0).unwrap();

    for display in ["vga", "ramfb"] {
        let start = fake.virsh_calls.len();
        let (exit, result) = response(dispatch(
            &root.0,
            &["slot", "display", "c04", display],
            &mut fake,
            &|| false,
        ));
        assert_eq!(exit, 0, "{result}");
        assert_eq!(
            fake.virsh_calls[start..],
            [
                vec!["virsh", "domstate", "vgpu-round-c04"],
                vec!["virsh", "domuuid", "vgpu-round-c04"],
                vec!["virsh", "dumpxml", "--inactive", "vgpu-round-c04"],
                vec![
                    "virsh",
                    "define",
                    root.0.join("slots/c04/domain.xml.tmp").to_str().unwrap(),
                ],
                vec!["virsh", "dumpxml", "--inactive", "vgpu-round-c04"],
            ]
        );
        for field in ["video", "hostdev", "resource", "power", "hyperv"] {
            assert!(
                fake.xml.contains(legacy[display][field].as_str().unwrap()),
                "{field}: {}",
                fake.xml
            );
        }
        assert!(!root.0.join("slots/c04/domain.xml.tmp").exists());
    }
    assert_eq!(fake.definitions, 2);
    assert_eq!(fake.xml, initial);
    let mut after = lifecycle::read_state(&root.0).unwrap();
    let staging = after.remove("slot-display/c04").unwrap();
    assert_eq!(staging["op"], "removed");
    assert_eq!(staging["define_xml"], Value::Null);
    assert_eq!(after, before);
}

#[test]
fn test_slot_display_refusals() {
    let root = Temp::new();
    slot_fixture(&root.0);
    let mut fake = Fake::new("c04");
    fake.running_slot = Some("vgpu-round-c04");
    for (slot, display, expected) in [
        ("c09", "ramfb", 2),
        ("c04", "qxl", 64),
        ("c01", "ramfb", 2),
        ("c04", "ramfb", 2),
    ] {
        let (exit, result) = response(dispatch(
            &root.0,
            &["slot", "display", slot, display],
            &mut fake,
            &|| false,
        ));
        assert_eq!(exit, expected, "{result}");
    }
    fs::remove_file(root.0.join("slots/c01/slot.json")).unwrap();
    let (exit, result) = response(dispatch(
        &root.0,
        &["slot", "display", "c01", "vga"],
        &mut fake,
        &|| false,
    ));
    assert_eq!(exit, 2, "{result}");
    assert_eq!(fake.definitions, 0);
    assert_eq!(fake.virsh_calls, [vec!["virsh", "domstate", "vgpu-round-c04"]]);
}

#[test]
fn slot_display_requires_custody() {
    let root = Temp::new();
    slot_fixture(&root.0);
    lifecycle::Journal::open(&root.0)
        .unwrap()
        .append("custody", "custody/rounds", "removed", json!({}))
        .unwrap();
    let mut fake = Fake::new("c04");
    let (exit, result) = response(dispatch(
        &root.0,
        &["slot", "display", "c04", "vga"],
        &mut fake,
        &|| false,
    ));
    assert_eq!(exit, 2, "{result}");
    assert_eq!(result["refused_reason"], "custody not taken (10.2)");
    assert!(fake.virsh_calls.is_empty());
}

#[test]
fn slot_display_refuses_missing_configuration_and_changed_xml() {
    let root = Temp::new();
    slot_fixture(&root.0);
    let config = root.0.join("config.json");
    let saved = fs::read(&config).unwrap();
    fs::write(&config, "{}").unwrap();
    let display = ["slot", "display", "c04", "vga"];
    let mut fake = Fake::new("c04");
    let (exit, result) = response(dispatch(&root.0, &display, &mut fake, &|| false));
    assert_eq!(exit, 2, "{result}");
    assert_eq!(result["refused_reason"], "slot is not configured");
    assert!(fake.virsh_calls.is_empty());
    fs::write(config, saved).unwrap();

    fake.xml = fake.xml.replace("vgpu-round-c04", "vgpu-round-c03");
    let (exit, result) = response(dispatch(&root.0, &display, &mut fake, &|| false));
    assert_eq!(exit, 1, "{result}");
    assert_eq!(fake.definitions, 0);

    let mut fake = Fake::new("c04");
    fake.redefine_xml = Some(|xml| xml.replace("vgpu-round-c04", "vgpu-round-c03"));
    let (exit, result) = response(dispatch(&root.0, &display, &mut fake, &|| false));
    assert_eq!(exit, 1, "{result}");
    assert_eq!(
        result["error"],
        "inactive slot display differs from the submitted definition"
    );
    assert_eq!(fake.definitions, 1);
}

#[test]
fn slot_display_interrupted_xml_is_collectible_without_removing_evidence() {
    let root = Temp::new();
    slot_fixture(&root.0);
    let mut fake = Fake::new("c04");
    let define = ["slot", "define", "--slot", "c04", "--job", JOB];
    dispatch(&root.0, &define, &mut fake, &|| false).unwrap();
    let evidence = root.0.join(format!("evidence/jobs/{JOB}/c04/define/before.xml"));
    let before = fs::read(&evidence).unwrap();
    fake.redefine_xml = Some(|_| panic!("interrupt after receiving display definition"));
    let display = ["slot", "display", "c04", "vga"];
    let interrupted = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        dispatch(&root.0, &display, &mut fake, &|| false)
    }));
    assert!(interrupted.is_err());
    let staged = root.0.join("slots/c04/domain.xml.tmp");
    assert!(staged.is_file());
    let unowned = root.0.join("slots/c03/domain.xml.tmp");
    fs::write(&unowned, "unowned").unwrap();

    let (_, plan) = dispatch(&root.0, &["gc"], &mut fake, &|| false).unwrap();
    dispatch(&root.0, &["gc", "--apply"], &mut fake, &|| false).unwrap();
    assert!(!staged.exists(), "host gc leaves display XML behind");
    assert!(plan["actions"].to_string().contains(staged.to_str().unwrap()));
    assert_eq!(fs::read(unowned).unwrap(), b"unowned");
    assert_eq!(fs::read(evidence).unwrap(), before);
    fake.redefine_xml = None;
    dispatch(&root.0, &display, &mut fake, &|| false).unwrap();
}

#[test]
fn slot_display_cancellation_after_preflight_leaves_ledger_unchanged() {
    struct CancelAfterRead<'a> {
        fake: Fake,
        cancelled: &'a std::cell::Cell<bool>,
    }

    impl Commands for CancelAfterRead<'_> {
        fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
            let result = self.fake.run(argv);
            if argv == ["virsh", "dumpxml", "--inactive", "vgpu-round-c04"] {
                self.cancelled.set(true);
            }
            result
        }
    }

    let root = Temp::new();
    slot_fixture(&root.0);
    let ledger = root.0.join("ledger.jsonl");
    let before = fs::read(&ledger).unwrap();
    let staged = root.0.join("slots/c04/domain.xml.tmp");
    let cancelled = std::cell::Cell::new(false);
    let mut commands = CancelAfterRead {
        fake: Fake::new("c04"),
        cancelled: &cancelled,
    };
    let (exit, result) = response(dispatch(
        &root.0,
        &["slot", "display", "c04", "vga"],
        &mut commands,
        &|| {
            if cancelled.get() {
                assert!(!staged.exists(), "display XML was staged after EOF");
            }
            cancelled.get()
        },
    ));
    assert!(cancelled.get());
    assert_eq!(exit, 1, "{result}");
    assert_eq!(result["error"], "host command cancelled: stdin EOF");
    assert_eq!(fs::read(ledger).unwrap(), before);
    assert!(!staged.exists());
    assert_eq!(commands.fake.definitions, 0);
}

#[test]
fn slot_display_cancellation_before_define_records_failed_intent() {
    let root = Temp::new();
    slot_fixture(&root.0);
    let mut fake = Fake::new("c04");
    let checks = std::cell::Cell::new(0);
    let cancelled = || {
        checks.set(checks.get() + 1);
        // Two locks, three read-only commands and the pre-write check precede virsh define.
        checks.get() >= 7
    };
    let (exit, result) = response(dispatch(
        &root.0,
        &["slot", "display", "c04", "vga"],
        &mut fake,
        &cancelled,
    ));
    assert_eq!(exit, 1, "{result}");
    assert_eq!(result["error"], "host command cancelled: stdin EOF");
    assert_eq!(fake.definitions, 0);
    assert!(!root.0.join("slots/c04/domain.xml.tmp").exists());
    let state = lifecycle::read_state(&root.0).unwrap();
    assert_eq!(state["slot-display/c04"]["op"], "failed");
    assert_eq!(state["slot-display/c04"]["define_xml"], Value::Null);
}

#[test]
fn test_interrupted_define_xml_is_ledgered_and_collectible() {
    let root = Temp::new();
    slot_fixture(&root.0);
    let mut fake = Fake::new("c04");
    fake.redefine_xml = Some(|_| panic!("interrupt after receiving definition"));
    let define = ["slot", "define", "--slot", "c04", "--job", JOB];
    let interrupted = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        dispatch(&root.0, &define, &mut fake, &|| false)
    }));
    assert!(interrupted.is_err());
    let id = format!("evidence/jobs/{JOB}");
    let evidence = root.0.join(&id).join("c04/define");
    let staged = root.0.join("slots/c04/domain.xml.tmp");
    let state = lifecycle::read_state(&root.0).unwrap();
    assert_eq!(state[&id]["op"], "intent");
    assert_eq!(state[&id]["define_xml"], json!(staged));
    assert!(staged.is_file());
    assert!(evidence.join("before.xml").is_file());
    assert!(!evidence.join("after.xml").exists());

    let (exit, result) = response(dispatch(
        &root.0,
        &["slot", "display", "c04", "vga"],
        &mut fake,
        &|| false,
    ));
    assert_eq!(exit, 2, "{result}");
    assert_eq!(result["refused_reason"], "slot has a pending definition; run host gc");

    let (_, plan) = dispatch(&root.0, &["gc"], &mut fake, &|| false).unwrap();
    assert!(plan["actions"][0].as_str().unwrap().contains(&id));
    for path in [&staged, &evidence] {
        assert!(!plan["orphans"].to_string().contains(path.to_str().unwrap()));
        assert!(path.exists());
    }
    let untouched = root.0.join("slots/c03/domain.xml.tmp");
    fs::write(&untouched, "unledgered").unwrap();
    dispatch(&root.0, &["gc", "--apply"], &mut fake, &|| false).unwrap();
    assert!(!staged.exists());
    assert!(untouched.is_file());
    assert!(evidence.join("before.xml").is_file());
    let state = lifecycle::read_state(&root.0).unwrap();
    assert_eq!(state[&id]["op"], "failed");
    assert_eq!(state[&id]["keep"], true);
    assert_eq!(state[&id]["define_xml"], Value::Null);
    let (_, plan) = dispatch(&root.0, &["gc"], &mut fake, &|| false).unwrap();
    assert_eq!(plan["actions"], json!([]));
}

#[test]
fn host_gc_retires_deployed_runner_inputs_and_keeps_pending_references() {
    let root = Temp::new();
    fixture(&root.0);
    let mut fake = Fake::new("c00");
    fake.running = true;
    let mut journal = lifecycle::Journal::open(&root.0).unwrap();
    let mut runners = Vec::new();
    for (digit, has_path) in [('a', true), ('b', false), ('c', true)] {
        let tool = digit.to_string().repeat(40);
        let id = format!("input/runner/{tool}");
        let relative = format!("inputs/runner/{tool}/rounds-runner.exe");
        let file = root.0.join(&relative);
        fs::create_dir_all(file.parent().unwrap()).unwrap();
        fs::write(&file, "fixture runner").unwrap();
        let event = if has_path {
            json!({"paths": [format!("/mnt/vgpu/{relative}")]})
        } else {
            json!({})
        };
        journal.append("input", &id, "created", event).unwrap();
        runners.push((id, file));
    }
    journal
        .append("build", "build/b0004", "created", json!({"runner_input": runners[2].0}))
        .unwrap();
    drop(journal);

    let (_, plan) = dispatch(&root.0, &["gc"], &mut fake, &|| false).unwrap();
    assert_eq!(plan["dry_run"], true);
    assert_eq!(plan["removals"].as_array().unwrap().len(), 2);
    for (removal, (id, file)) in plan["removals"].as_array().unwrap().iter().zip(&runners) {
        assert_eq!(removal["id"], *id);
        assert!(file.is_file());
    }

    let (_, applied) = dispatch(&root.0, &["gc", "--apply"], &mut fake, &|| false).unwrap();
    assert_eq!(applied["removed"], json!([runners[0].0, runners[1].0]));
    assert!(!runners[0].1.parent().unwrap().exists());
    assert!(!runners[1].1.parent().unwrap().exists());
    assert_eq!(fs::read_to_string(&runners[2].1).unwrap(), "fixture runner");
}

#[test]
fn builder_preflight_names_edi_host_gc() {
    let state = host::ledger(r#"{"id":"build/b0004","kind":"build","op":"failed","keep":true}"#).unwrap();
    let error = lifecycle::builder_preflight(&state).unwrap_err();
    assert_eq!(error.kind(), io::ErrorKind::PermissionDenied);
    assert!(error.to_string().contains("run rounds host gc --apply on Edi"));
}

#[test]
fn interrupted_builder_definition_keeps_ledgered_xml_until_gc() {
    let root = Temp::new();
    fixture(&root.0);
    let mut fake = Fake::new("c00");
    fake.redefine_xml = Some(|_| panic!("interrupt after receiving builder definition"));
    let interrupted = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| run_adapter(&root.0, &mut fake, false)));
    assert!(interrupted.is_err());

    let build = "build/b0004";
    let staged = root.0.join("slots/c00/domain.xml.tmp");
    let state = lifecycle::read_state(&root.0).unwrap();
    assert_eq!(state[build]["op"], "intent");
    assert!(state[build]["paths"].as_array().unwrap().contains(&json!(staged)));
    assert!(staged.is_file());
    let (_, plan) = dispatch(&root.0, &["gc"], &mut fake, &|| false).unwrap();
    assert!(!plan["orphans"].to_string().contains(staged.to_str().unwrap()));
    assert!(staged.is_file());
    dispatch(&root.0, &["gc", "--apply"], &mut fake, &|| false).unwrap();
    assert!(!staged.exists());
    let state = lifecycle::read_state(&root.0).unwrap();
    assert_eq!(state[build]["op"], "failed");
    assert_eq!(state[build]["keep"], false);
}

#[test]
fn slot_define_cancellation_records_failed_job_evidence() {
    let root = Temp::new();
    slot_fixture(&root.0);
    let mut fake = Fake::new("c04");
    // EOF becomes visible after virsh define and before inactive readback.
    let checks = std::cell::Cell::new(0);
    let mut cancellation = Cancellable {
        commands: &mut fake,
        cancelled: &|| {
            checks.set(checks.get() + 1);
            checks.get() == 6
        },
        start_lock: None,
    };
    let mut journal = lifecycle::Journal::open(&root.0).unwrap();
    let error = host::define_slot(&root.0, &mut cancellation, &mut journal, "c04", JOB).unwrap_err();
    assert_eq!(error.kind(), io::ErrorKind::Interrupted);
    let id = format!("evidence/jobs/{JOB}");
    assert_eq!(journal.state[&id]["op"], "failed");
    assert_eq!(journal.state[&id]["keep"], true);
    assert!(root.0.join(id).join("c04/define/before.xml").is_file());
    assert!(!root.0.join("slots/c04/domain.xml.tmp").exists());
    assert_eq!(fake.definitions, 1);
}

#[test]
fn slot_define_preserves_approved_top_level_partition() {
    let root = Temp::new();
    slot_fixture(&root.0);
    let mut fake = Fake::new("c04");
    let partition = "<resource><partition>/machine/vgpuwork</partition></resource>";
    fake.xml = fake.xml.replace("  <os>", &format!("  {partition}\n  <os>"));
    dispatch(
        &root.0,
        &["slot", "define", "--slot", "c04", "--job", JOB],
        &mut fake,
        &|| false,
    )
    .unwrap();
    assert!(fake.xml.contains(partition));

    // Keep the correct identity and runner channel while returning a wrong
    // partition in inactive readback.
    let job = "child-20261204T161500Z-12345679";
    fake.redefine_xml = Some(|xml| xml.replace("/machine/vgpuwork", "/vgpuwork"));
    let (exit, reply) = response(dispatch(
        &root.0,
        &["slot", "define", "--slot", "c04", "--job", job],
        &mut fake,
        &|| false,
    ));
    assert_eq!(exit, 1, "{reply}");
    assert_eq!(
        reply["error"],
        "inactive slot definition differs from the submitted definition"
    );
}

#[test]
fn slot_define_refuses_conflicting_partition_before_writing() {
    let root = Temp::new();
    slot_fixture(&root.0);
    let mut fake = Fake::new("c04");
    fake.xml = fake.xml.replace(
        "  <os>",
        "  <resource><partition>/machine/foreign</partition></resource>\n  <os>",
    );
    let before = fake.xml.clone();
    let (exit, reply) = response(dispatch(
        &root.0,
        &["slot", "define", "--slot", "c04", "--job", JOB],
        &mut fake,
        &|| false,
    ));
    assert_eq!(exit, 2, "{reply}");
    assert_eq!(
        reply["refused_reason"],
        "slot resource must specify only partition /machine/vgpuwork"
    );
    assert_eq!(fake.definitions, 0);
    assert_eq!(fake.xml, before);
    assert!(!root.0.join(format!("evidence/jobs/{JOB}")).exists());
}
