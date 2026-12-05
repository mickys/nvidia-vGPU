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
    balloon_installed: bool,
    balloon_registered: bool,
    gate_calls: usize,
    converts: usize,
    definitions: usize,
    redefine_xml: Option<fn(String) -> String>,
    fail_cleanup: bool,
    fail_if_converted: bool,
    pending: Value,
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
            balloon_installed: false,
            balloon_registered: false,
            gate_calls: 0,
            converts: 0,
            definitions: 0,
            redefine_xml: None,
            fail_cleanup: false,
            fail_if_converted: false,
            pending: Value::Null,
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
                guest_reply(json!(1))
            }
            "guest-file-write" => {
                guest_reply(json!({"count":decode_qga_output(args["buf-b64"].as_str().unwrap())?.len()}))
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
                let output = match (program, argv.as_slice()) {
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
                        exit = 3010;
                        String::new()
                    }
                    ("blnsvr.exe", ["-i"]) => {
                        self.balloon_registered = true;
                        String::new()
                    }
                    ("sc.exe", ["config", "BalloonService", "start=", "auto"]) => {
                        assert!(self.balloon_registered);
                        String::new()
                    }
                    ("sc.exe", ["query", "RoundsRunner" | "BalloonService"]) => {
                        exit = 1060;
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
                    ("robocopy.exe", _) => {
                        exit = 1;
                        String::new()
                    }
                    ("wevtutil.exe" | "defrag.exe", _) => String::new(),
                    _ => panic!("unexpected Windows step {program} {argv:?}"),
                };
                // Recorded QGA guest-exec output is base64.
                let out = base64(output.as_bytes());
                assert!(self.pending.is_null());
                self.pending = json!({"exited":true,"exitcode":exit,"out-data":out});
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
            ["mdevctl", "list", "-d"] => reply(0, format!("{MDEV} parent type\n")),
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
                    self.xml = rewrite(std::mem::take(&mut self.xml));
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
        "base_reserve_gib":0,"overlay_reserve_gib":0,"budget_gib":50});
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
    let iso = root.join("support.iso");
    fs::write(&iso, b"fake support").unwrap();
    let toml = BASE_FIXTURE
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

fn fake_runner(mut socket: UnixStream, mismatch: bool) -> io::Result<()> {
    socket.set_read_timeout(Some(Duration::from_secs(3)))?;
    socket.set_write_timeout(Some(Duration::from_secs(3)))?;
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
        let result = if frame["op"] == "registry_get" {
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
                        "DriverVersion" => ("REG_SZ", json!(VERSION)),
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
                Ok((stream, _)) => return fake_runner(stream, mismatch),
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
    ] {
        fake.image_info.insert(overlay.clone(), (exit, stdout.clone()));
        let (exit, result) = publish_for_retention(root, &mut fake);
        assert_eq!(exit, 1, "inspection {stdout:?}: {result}");
        assert!(parent.is_file());
        assert_eq!(lifecycle::read_state(root).unwrap()["base/b0003"]["op"], "published");
    }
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
        "98fb8a5ad326cb6a5e66eeeeff3f8623d19a15349beb0b0e2dc6634f62d88579"
    );
    assert_eq!(fake.xml, host::runner_domain_xml(&before).unwrap());
    for (side, expected) in [("before", before), ("after", fake.xml.clone())] {
        let path = format!("/mnt/vgpu/evidence/jobs/{JOB}/c04/define/{side}.xml");
        let (exit, evidence) = dispatch(&root.0, &["get", &path], &mut fake, &|| false).unwrap();
        assert_eq!(exit, 0);
        assert_eq!(evidence["contents"], expected);
        assert_eq!(evidence["sha256"], result[format!("xml_sha256_{side}")]);
    }
    #[cfg(target_os = "linux")]
    assert!(matches!(
        crate::run::managed::parse(&["slot", "define", "c04"].map(OsString::from)).unwrap(),
        crate::run::managed::Action::Define("c04")
    ));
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
    fake.redefine_xml = Some(|xml| xml.replace("<source mode='bind'/>", "<source mode='bind' />"));
    let submitted = host::runner_domain_xml(&fake.xml).unwrap();
    let (exit, result) = dispatch(
        &root.0,
        &["slot", "define", "--slot", "c04", "--job", JOB],
        &mut fake,
        &|| false,
    )
    .unwrap();
    assert_eq!(exit, 0);
    assert_ne!(fake.xml, submitted);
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
