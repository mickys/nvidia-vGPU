use super::*;
use crate::collectors::strict_firefox_adapter::tests as firefox_fixture;
use crate::host::xid;
use crate::job::Measurement;
use crate::queue;
use crate::result::Document;
use crate::runner_client::send_stream;
use crate::runner_session::{refusal, response};
use crate::runner_wire::Frame;
use std::io::Cursor;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};

const FIREFOX_TEST: &str = "firefox-qualification";
const FIREFOX_MANIFEST: &str = include_str!("../../../../../../windrivers2/tests/firefox-qualification.test.toml");
const FIREFOX_PAGE: &[u8] = include_bytes!("../../../../../../windrivers2/tests/browser/angle.html");

const TEST: &str = "d3d11-bgra-vertex";
const PROGRAM: &str = "test_d3d11_bgra_vertex.exe";
const PAINT: &str = "osvgpu-desktop-paint.exe";
const PAINT_PROBE: &str = r"W:\tests\osvgpu-desktop-paint.exe";
const PROBE: &str = r"W:\tests\test_d3d11_bgra_vertex.exe";
const EVENT_LOG_PAYLOAD: &[u8] = b"recorded event data";
const GUEST_PACKAGE: &str = r"W:\selected-package";
const SYS: &str = r"C:\Windows\System32\DriverStore\FileRepository\osvgpu-wddm.inf_amd64_a\osvgpu.sys";
const UMD: &str = r"C:\Windows\System32\DriverStore\FileRepository\osvgpu-wddm.inf_amd64_a\osvgpu-wddm-umd.dll";
const DIGEST: &str = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
const FIREFOX_BROWSER_DIGEST: &str = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
const FIREFOX_ARTIFACT_KEY: &str = "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc";

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum QualificationCase {
    DragPass,
    DragFailedMove,
    DragWrongBoot,
    DragWrongSession,
    FlipPass,
    FlipStaleHello,
    FlipStuck,
    FlipWrongArm,
    FlipWrongRunner,
    FlipWrongStamp,
    FlipWrongLogon,
    FlipWrongDiagnostics,
    FlipWrongDevice,
    FlipWrongDriver,
    UpdatesPass,
    UpdatesIdleFail,
    UpdatesWrongBoot,
    UpdatesDisplayPrecondition,
    UpdatesWrongSession,
    ChangesWrongKind,
    ChangesFail,
    DwmPass,
    DwmZero,
    DwmMissing,
    DwmWrongBoot,
    DwmWrongSession,
    DwmToolFailed(usize),
    Pass,
    Negative,
    LaunchNegative,
    MissingWorkload,
    UnboundExec,
    PaintPass,
    PaintFail,
    PaintUnconfirmed,
    PaintPrelaunch,
    PaintSoak,
    PaintExplicit,
    PaintWrongHash,
    PaintWrongDisplay,
    PaintBadWatchdog,
    Missing,
    CollectorError,
    Deadline,
    WrongPlan,
    WrongCollector,
    DuplicateCollector,
    WrongCapture,
    WrongAttempt,
    WrongJob,
    WrongTest,
    WrongManifest,
    WrongChild,
    WrongBoot,
    WrongConsole,
    WrongSize,
    WrongDigest,
    WrongPath,
    DuplicatePath,
    InvalidQuarantined,
}
use QualificationCase as Q;

impl Q {
    fn drag(self) -> bool {
        matches!(
            self,
            Self::DragPass | Self::DragFailedMove | Self::DragWrongBoot | Self::DragWrongSession
        )
    }

    fn flip(self) -> bool {
        matches!(
            self,
            Self::FlipPass
                | Self::FlipStaleHello
                | Self::FlipStuck
                | Self::FlipWrongArm
                | Self::FlipWrongRunner
                | Self::FlipWrongStamp
                | Self::FlipWrongLogon
                | Self::FlipWrongDiagnostics
                | Self::FlipWrongDevice
                | Self::FlipWrongDriver
        )
    }

    fn checked_manifest(self) -> Option<&'static str> {
        if self.drag() {
            Some("window-drag")
        } else if self.flip() {
            Some("flip-logon")
        } else {
            None
        }
    }

    fn is_display(self) -> bool {
        matches!(
            self,
            Self::UpdatesPass
                | Self::UpdatesIdleFail
                | Self::UpdatesWrongBoot
                | Self::UpdatesDisplayPrecondition
                | Self::UpdatesWrongSession
                | Self::ChangesFail
                | Self::ChangesWrongKind
        )
    }

    fn is_dwm(self) -> bool {
        matches!(
            self,
            Self::DwmPass
                | Self::DwmZero
                | Self::DwmMissing
                | Self::DwmWrongBoot
                | Self::DwmWrongSession
                | Self::DwmToolFailed(_)
        )
    }

    fn is_paint(self) -> bool {
        matches!(
            self,
            Self::PaintPass
                | Self::PaintFail
                | Self::PaintUnconfirmed
                | Self::PaintPrelaunch
                | Self::PaintSoak
                | Self::PaintExplicit
                | Self::PaintWrongHash
                | Self::PaintWrongDisplay
                | Self::PaintBadWatchdog
        )
    }
}

#[derive(Clone, Copy, Eq, PartialEq)]
enum Case {
    Staging,
    SupportMismatch,
    MissingSupport,
    Firefox(&'static str),
    Reference(ReferenceCase),
    Qualification(Q),
    Pass,
    StartRouting,
    Batch,
    BoardUnavailable,
    NoPost,
    Fail,
    PrepareFailed,
    Boot,
    InstallFailed,
    MediaInsertReplyLost,
    MediaEjectFailed,
    MediaReuse,
    EventlogQueryFailed,
    EventlogBadDigest,
    ScreenshotFailed,
    DriverProblem,
    DriverMissing,
    Binding,
    InfBinding,
    EmptyInf,
    BindingTimeout,
    Cancel,
    LateCancel,
    XidAtRestart,
    XidOnRestartDrop,
    XidOnFinalDrop,
    XidOnFinalDropWithEventlogTimeout,
    XidOnFinalDropWithTransportTimeout,
    XidAfterFinalStop,
    XidVetoAtFinalStop,
    Timeout,
    Reason14(bool),
}

const STAGED_FILES: &[&str] = &[
    "package/osvgpu-wddm.inf",
    "package/osvgpu-install-wddm.exe",
    "package/osvgpu-wddm.sys",
    "package/osvgpu-wddm-umd.dll",
    "package/osvgpu-vulkan-x64.json",
    "package/osvgpu-vulkan-icd.dll",
];

const SUPPORT: &str = "tests/vertex.spv";

impl Case {
    fn stages_test_files(self) -> bool {
        matches!(self, Self::Staging | Self::SupportMismatch | Self::MissingSupport)
    }
}

fn stage_path(job: &str, path: &str) -> String {
    format!(r"W:\rounds\media\{job}\{}", path.replace('/', r"\"))
}

fn staged_bytes(path: &str) -> &[u8] {
    match path {
        "package/osvgpu-wddm.inf" => include_bytes!("../../../../../../windrivers2/src/kmd/osvgpu-wddm.inf"),
        "package/osvgpu-vulkan-x64.json" => {
            include_bytes!("../../../../../../windrivers2/src/um/osvgpu-vulkan-x64.json")
        }
        _ => path.as_bytes(),
    }
}

struct Replay<'a> {
    reason14_job: Option<&'a str>,
    staging_job: Option<&'a str>,
    input: Cursor<Vec<u8>>,
    calls: &'a Mutex<Vec<String>>,
    binding_elapsed: Option<&'a AtomicUsize>,
    incident: Option<(&'a State, &'a str)>,
    transport_timeout: bool,
    explicit_paint: bool,
    reference: Option<(ReferenceCase, &'a str)>,
    firefox: Option<qualification::Custody>,
    fault_on_drop: Option<Arc<AtomicBool>>,
    connected: &'a AtomicBool,
}

impl Drop for Replay<'_> {
    fn drop(&mut self) {
        assert!(self.connected.swap(false, Ordering::Relaxed));
        if let Some(published) = &self.fault_on_drop {
            published.store(true, Ordering::Release);
        }
    }
}

struct DelayedFeed {
    slots: BTreeMap<String, String>,
    published: Arc<AtomicBool>,
    pending: Option<xid::Row>,
}

impl xid::Feed for DelayedFeed {
    fn begin_boundary(&mut self) -> io::Result<()> {
        if self.published.swap(false, Ordering::AcqRel) {
            self.pending = Some(xid::Row {
                message: include_str!("../../../../tests/fixtures/xid/fault.txt").into(),
                historical: false,
                timestamp_us: None,
            });
        }
        Ok(())
    }

    fn boundary_reached(&self) -> bool {
        self.pending.is_none()
    }

    fn slots(&self) -> &BTreeMap<String, String> {
        &self.slots
    }

    fn next(&mut self) -> io::Result<Option<xid::Row>> {
        std::thread::sleep(Duration::from_millis(5));
        Ok(self.pending.take())
    }
}

impl Read for Replay<'_> {
    fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
        if self.transport_timeout && self.input.position() as usize == self.input.get_ref().len() {
            return Err(io::Error::new(io::ErrorKind::TimedOut, "transport timed out"));
        }
        self.input.read(data)
    }
}

impl Write for Replay<'_> {
    fn write(&mut self, data: &[u8]) -> io::Result<usize> {
        if let Some(Frame::Request(request)) = Frame::read(data)? {
            self.calls.lock().unwrap().push(request["op"].as_str().unwrap().into());
            if let Some(elapsed) = self.binding_elapsed {
                match request["op"].as_str() {
                    Some("driver_files") => {
                        assert_eq!(request["timeout_ms"], 120_000);
                        elapsed.fetch_add(70, Ordering::Relaxed);
                    }
                    Some("hash") => {
                        // The runner returns a matching reply after another 70 s.
                        // Even if a transport accepts that late reply, the run must time out.
                        assert_eq!(request["timeout_ms"], 50_000, "hash received a fresh binding budget");
                        elapsed.fetch_add(70, Ordering::Relaxed);
                    }
                    _ => {}
                }
            }
            if let Some(job) = self.staging_job {
                match request["op"].as_str().unwrap() {
                    "put" => {
                        let id = request["id"].as_u64().unwrap() as usize;
                        let test = format!("tests/{PROGRAM}");
                        let path = STAGED_FILES
                            .iter()
                            .copied()
                            .chain([test.as_str(), SUPPORT])
                            .nth(id - 1)
                            .unwrap();
                        let bytes = staged_bytes(path);
                        assert_eq!(
                            request["args"],
                            json!({
                                "guest_path":stage_path(job, path),"bytes":bytes.len(),"sha256":crate::sha256(bytes)?
                            })
                        );
                    }
                    "ringlog" => assert_eq!(request["args"]["package_guest_dir"], stage_path(job, "package")),
                    "hash" => {
                        let paths = request["args"]["guest_paths"].as_array().unwrap();
                        assert!(paths.contains(&json!(stage_path(job, &format!("tests/{PROGRAM}")))));
                        assert!(paths.contains(&json!(stage_path(job, SUPPORT))));
                    }
                    _ => {}
                }
            }
            if request["op"] == "install" {
                assert_eq!(
                    request["args"],
                    json!({"package_guest_dir":self.staging_job.map_or_else(|| GUEST_PACKAGE.into(), |job| stage_path(job, "package")),"driver_ver":"1.0.0.0"})
                );
                if let Some((state, id)) = self.incident {
                    crate::host::xid::preserve(state, id, "xid-unattributed", None, "test journal")?;
                }
            }
            let args = &request["args"];
            if let Some(job) = self.reason14_job
                && request["op"] == "trace"
            {
                let name = format!("OSVGPU-reason14-{job}");
                match args["action"].as_str() {
                    Some("start") => assert_eq!(
                        *args,
                        json!({
                            "action":"start","name":name,
                            "providers":[
                                {"guid":"{802ec45a-1e99-4b83-9920-87c98277ba9d}","keywords":"0xffffffffffffffff","level":4},
                                {"guid":"{22fb2cd6-0e7b-422b-a0c7-2fad1fd0e716}","keywords":"0x10","level":4},
                            ]
                        })
                    ),
                    Some("stop") => assert_eq!(*args, json!({"action":"stop","name":name})),
                    _ => panic!("unexpected trace action"),
                }
            } else if let Some((case, job)) = self.reference {
                case.check_request(&request, job, self.calls);
            } else if let Some(custody) = &self.firefox {
                let marker = firefox::attempt_marker(custody);
                let directory = format!(r"W:\rounds\media\{}\firefox-{marker}", custody.job);
                let out = format!(r"W:\rounds\tests\{}\{}\out\firefox-{marker}", custody.job, FIREFOX_TEST);
                if request["op"] == "trace" && args["action"] == "render" {
                    assert_eq!(args["guest_dir"], out, "Firefox trace render destination");
                    self.calls.lock().unwrap().push("firefox-render".into());
                }
                if let Some(path) = args["guest_path"].as_str() {
                    for name in ["kernel.etl", "ci.evtx", "kernel.xml.txt", "ci.xml.txt"] {
                        if path.ends_with(name) {
                            assert_eq!(path, format!(r"{out}\{name}"));
                        }
                    }
                }
                if request["op"] == "driver_files" && args["action"] == "qualification-catalog" {
                    assert_eq!(args["catalog_path"], format!(r"{directory}\osvgpu-wddm.cat"));
                    assert_eq!(args["catalog_sha256"], crate::sha256(firefox_fixture::CATALOG_BYTES)?);
                    assert_eq!(args["member_sha256"], DIGEST);
                }
                if request["op"] == "put" && args["guest_path"].as_str().unwrap().ends_with("angle.html") {
                    assert_eq!(args["guest_path"], format!(r"{directory}\angle.html"));
                    assert_eq!(args["sha256"], crate::sha256(FIREFOX_PAGE)?);
                }
                if request["op"] == "exec" && args["action"] == "start" {
                    let lifetime = args["lifetime_ms"].as_u64().unwrap();
                    assert!((1..=120_000).contains(&lifetime));
                    let url = format!(
                        "file:///{}/angle.html?webgl=2&capture=firefox&run={marker}",
                        directory.replace(char::from(92), "/")
                    );
                    assert_eq!(
                        *args,
                        json!({"action":"start","browser":"firefox","path":firefox_fixture::BROWSER_PATH,
                            "expected_sha256":FIREFOX_BROWSER_DIGEST,"lifetime_ms":lifetime,"args":[url],
                            "env":{},"cwd":directory,"session":"interactive","stdin":null})
                    );
                    self.calls.lock().unwrap().push("firefox-start".into());
                }
            } else if let Some(selector @ ("window-drag" | "flip-arm" | "flip-logon" | "flip-diagnostics")) =
                args["observe"].as_str()
            {
                assert_eq!(request["op"], "desktop");
                let call = match selector {
                    "window-drag" => {
                        assert_eq!(
                            *args,
                            json!({"observe":"window-drag","method":"setcursor","settle_ms":800})
                        );
                        selector.into()
                    }
                    "flip-arm" => format!("flip-arm-{}", args["arm"].as_str().unwrap()),
                    "flip-diagnostics" => {
                        assert_eq!(
                            *args,
                            json!({"observe":"flip-diagnostics","instance_id":"PCI","boot_start":10,"settle_ms":20_000})
                        );
                        selector.into()
                    }
                    _ => selector.into(),
                };
                self.calls.lock().unwrap().push(call);
            } else if request["op"] == "exec" && request["args"]["args"] == json!(["--dwm-boot-time"]) {
                assert_eq!(request["args"]["path"], r"C:\Windows\RoundsRunner.exe");
                assert_eq!(request["args"]["session"], "system");
                assert_eq!(request["timeout_ms"], 30_000);
            } else if request["op"] == "exec" && request["args"]["args"] == json!(["--dwm-logon-sample"]) {
                assert_eq!(request["args"]["path"], r"C:\Windows\RoundsRunner.exe");
                assert_eq!(request["args"]["session"], "system");
                self.calls.lock().unwrap().push("dwm-logon".into());
            } else if request["op"] == "desktop" && request["args"]["observe"] == "display-workload" {
                assert_eq!(request["args"]["instance_id"], "PCI");
                assert_eq!(request["args"]["session_id"], 1);
                match request["args"]["workload"]["plan"].as_str() {
                    Some("desktop-updates") => assert!(request["args"]["workload"]["display"].is_null()),
                    Some("display-changes") => {
                        assert_eq!(
                            request["args"]["workload"]["topologies"],
                            // The checked-in manifest limits single-output slots to `internal` (owner, 2026-12-07).
                            json!(["internal"])
                        );
                        assert_eq!(
                            request["args"]["workload"]["resolutions"],
                            json!([[1024, 768], [640, 480], [1280, 800], [800, 600]])
                        );
                    }
                    _ => panic!("unexpected typed display plan"),
                }
                self.calls.lock().unwrap().push("display-workload".into());
            } else if request["op"] == "desktop" && request["args"]["observe"] == "dwm-shell" {
                assert_eq!(request["args"], json!({"observe":"dwm-shell","duration_ms":30_000}));
                self.calls.lock().unwrap().push("dwm-shell".into());
            } else if request["op"] == "desktop" && request["args"]["observe"] == "dwm-end" {
                assert_eq!(
                    request["args"],
                    json!({"observe":"dwm-end","instance_id":"PCI","boot_start":10})
                );
                self.calls.lock().unwrap().push("dwm-end".into());
            } else if request["op"] == "exec" && request["args"]["paint"].is_object() {
                assert_eq!(request["args"]["path"], PAINT_PROBE);
                assert_eq!(request["args"]["session"], "interactive");
                assert_eq!(request["args"]["paint"]["expected_sha256"], DIGEST);
                assert_eq!(request["args"]["args"][0], r"\\.\DISPLAY2");
                let (budget, watchdog) = if self.explicit_paint {
                    ("120", 1000)
                } else {
                    ("5000", 15000)
                };
                assert_eq!(request["args"]["args"][1], budget);
                assert_eq!(request["args"]["paint"]["watchdog_ms"], watchdog);
            } else if request["op"] == "exec" {
                assert_eq!(
                    request["args"]["path"],
                    self.staging_job
                        .map_or_else(|| PROBE.into(), |job| stage_path(job, &format!("tests/{PROGRAM}")))
                );
                if let Some(job) = self.staging_job {
                    assert_eq!(request["args"]["cwd"], stage_path(job, "tests"));
                }
                assert_eq!(request["args"]["session"], "system");
                assert_eq!(request["timeout_ms"], 600_000);
            }
        }
        Ok(data.len())
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

struct Fake<'a> {
    state: &'a State,
    case: Case,
    id: String,
    caller: result::Caller,
    posts: AtomicUsize,
    starts: AtomicUsize,
    connections: AtomicUsize,
    calls: Mutex<Vec<String>>,
    snapshots: Option<&'a Mutex<BTreeSet<String>>>,
    base: &'a str,
    restored: std::sync::atomic::AtomicBool,
    binding_clock: Instant,
    running: AtomicBool,
    connected: AtomicBool,
    media_staged: AtomicBool,
    media_attached: AtomicBool,
    published: Arc<AtomicBool>,
    binding_elapsed: AtomicUsize,
}

fn reply(wire: &mut Vec<u8>, id: u64, result: Value) {
    response(id, result).write(wire).unwrap();
}

impl<'a> Backend for &'a Fake<'a> {
    type Transport = Replay<'a>;

    fn post_result(&self, result: &Document) -> io::Result<()> {
        self.posts.fetch_add(1, Ordering::Relaxed);
        let path = self.state.path(format!("runs/{}/result.json", result.job_id))?;
        assert_eq!(
            fs::read(path).expect("post requires the published result"),
            result.encode()?
        );
        let _scheduler = self
            .state
            .lock("scheduler", Duration::ZERO)
            .expect("post runs outside scheduler");
        let slot: Value = serde_json::from_slice(&fs::read(self.state.path("state/slots/c01.json")?)?)?;
        assert_eq!(slot["state"], "leased");
        assert_eq!(slot["lease_job"], result.job_id);
        assert!(matches!(
            self.state.lock("slot-c01", Duration::ZERO),
            Err(err) if err.kind() == io::ErrorKind::TimedOut
        ));
        if self.case == Case::BoardUnavailable {
            return Err(io::Error::other("fake board unavailable"));
        }
        Ok(())
    }

    fn binding_now(&self) -> Instant {
        self.binding_clock + Duration::from_secs(self.binding_elapsed.load(Ordering::Relaxed) as u64)
    }

    fn slots(&self) -> &[&str] {
        &["c01"]
    }

    fn journal(&self, _: &str) -> io::Result<Option<Box<dyn xid::Feed>>> {
        if !matches!(
            self.case,
            Case::XidOnRestartDrop
                | Case::XidOnFinalDrop
                | Case::XidOnFinalDropWithEventlogTimeout
                | Case::XidOnFinalDropWithTransportTimeout
                | Case::XidAfterFinalStop
        ) {
            return Ok(None);
        }
        let manager = include_str!("../../../../tests/fixtures/xid/first-manager.txt");
        Ok(Some(Box::new(DelayedFeed {
            slots: [("c01".into(), "d09191a1-9f2a-4b1e-aa85-1eb870637d73".into())].into(),
            published: self.published.clone(),
            pending: Some(xid::Row {
                message: manager.into(),
                historical: true,
                timestamp_us: None,
            }),
        })))
    }

    fn gate_passed(&self, _: &Pending) -> io::Result<bool> {
        Ok(true)
    }

    fn artifact(&self, job: &mut Job<'_>, _: &Plan, timeout: Duration) -> io::Result<Package> {
        assert_eq!(timeout, Duration::from_secs(3600));
        self.calls.lock().unwrap().push("artifact".into());
        let directory = job.scratch().join("artifact");
        self.state.write(
            directory.join("package/osvgpu-wddm.inf"),
            if self.case == Case::EmptyInf {
                b"[Manufacturer]\nM=Models\n[Models]\nD=Install,PCI\n[Install]\n".as_slice()
            } else {
                b"[Manufacturer]\nM=Models\n[Models]\nD=Install,PCI\n[Install]\nAddReg=Drivers\n[Drivers]\nHKR,,UserModeDriverName,0,%13%\\osvgpu-wddm-umd.dll\n".as_slice()
            },
        )?;
        let (program, guest_path) = if matches!(self.case, Case::Qualification(case) if case.is_paint()) {
            (PAINT, PAINT_PROBE)
        } else {
            (PROGRAM, PROBE)
        };
        let test = format!("tests/{program}");
        let driver_ver = if self.case == Case::InstallFailed {
            "12/06/2026,1.0.0.0"
        } else {
            "1.0.0.0"
        };
        let mut package = Package {
            artifact: serde_json::from_value(json!({
                "schema":"rounds.artifact/1","tree":job.result_mut().inputs.tree,"key":DIGEST,"key_text":"",
                "commit":null,"profile":{"name":"default"},"toolchain":DIGEST,"recipe":1,"source_date_epoch":0,
                "versions":{"driver_ver":driver_ver},"build_log":null,"built_utc":utc_now(),"duration_ms":0,
                "files":[{"path":"package/osvgpu.sys","sha256":DIGEST,"bytes":1,"role":"sys"},
                         {"path":"package/osvgpu-wddm-umd.dll","sha256":DIGEST,"bytes":1,"role":"umd"},
                         {"path":test,"sha256":DIGEST,"bytes":1,"role":"test"}]
            }))?,
            directory,
            guest_directory: GUEST_PACKAGE.into(),
            test_paths: [(test, guest_path.into())].into(),
        };
        if self.case.stages_test_files() {
            package.guest_directory.clear();
            package.test_paths.clear();
            let test = format!("tests/{PROGRAM}");
            package.artifact.files = STAGED_FILES
                .iter()
                .copied()
                .chain([test.as_str(), "tests/unselected.exe", SUPPORT])
                .filter(|&path| self.case != Case::MissingSupport || path != SUPPORT)
                .map(|path| {
                    let bytes = staged_bytes(path);
                    self.state.write(package.directory.join(path), bytes)?;
                    Ok(crate::artifact::ArtifactFile {
                        path: path.into(),
                        sha256: crate::sha256(bytes)?,
                        bytes: bytes.len() as u64,
                        role: match path {
                            "package/osvgpu-wddm.sys" => "sys",
                            "package/osvgpu-wddm-umd.dll" => "umd",
                            _ if path.starts_with("tests/") => "test",
                            _ => "installer",
                        }
                        .into(),
                        unsigned_sha256: None,
                    })
                })
                .collect::<io::Result<_>>()?;
        }
        if let Case::Reference(case) = self.case {
            package.artifact.files.last_mut().unwrap().sha256 = case.binary_digest();
        }
        if matches!(self.case, Case::Firefox(_)) {
            package.artifact.key = FIREFOX_ARTIFACT_KEY.into();
            let path = "package/osvgpu-wddm.cat";
            let bytes = firefox_fixture::CATALOG_BYTES;
            self.state.write(
                package.directory.join(path),
                if self.case == Case::Firefox("bad-artifact") {
                    b"changed catalog"
                } else {
                    bytes
                },
            )?;
            package.artifact.files.extend([
                crate::artifact::ArtifactFile {
                    path: path.into(),
                    sha256: crate::sha256(bytes)?,
                    bytes: bytes.len() as u64,
                    role: "cat".into(),
                    unsigned_sha256: None,
                },
                crate::artifact::ArtifactFile {
                    path: "package/osvgpu-shader-compiler.dll".into(),
                    sha256: DIGEST.into(),
                    bytes: 42,
                    role: "umd".into(),
                    unsigned_sha256: None,
                },
            ]);
        }
        Ok(package)
    }

    fn stage(
        &self,
        state: &State,
        job_id: &str,
        plan: &Plan,
        package: &mut Package,
        runner: &mut Client<Self::Transport>,
    ) -> io::Result<()> {
        if self.case.stages_test_files() {
            staging::stage(state, job_id, plan, package, runner)?;
        }
        Ok(())
    }

    fn prepare(&self, slot: &str, _: &mut Job<'_>, artifact: Option<&str>, timeout: Duration) -> io::Result<Child> {
        assert_eq!(slot, "c01");
        if self.case == Case::MediaReuse {
            // A needs-reset lease cannot restore even a matching snapshot.
            assert!(artifact.is_none());
            if self.state.path("fake-live-tray")?.exists() {
                fs::remove_file(self.state.path("fake-live-tray")?)?;
            }
        }
        assert_eq!(timeout, Duration::from_secs(if artifact.is_some() { 900 } else { 300 }));
        let key = artifact.map(|artifact| snapshot_key(artifact, self.base)).transpose()?;
        let snapshot = key.filter(|key| self.snapshots.is_some_and(|cache| cache.lock().unwrap().contains(key)));
        let used = snapshot.is_some();
        self.restored.store(used, Ordering::Relaxed);
        let mut calls = self.calls.lock().unwrap();
        calls.push("prepare".into());
        if self.case == Case::PrepareFailed {
            return Err(io::Error::other("snapshot restore failed"));
        }
        if self.snapshots.is_some() {
            calls.push(if used { "restore" } else { "reset" }.into());
        }
        Ok(Child {
            id: "child-1".into(),
            base_id: self.base.into(),
            base_recorded: true,
            snapshot: snapshot.map(|key| result::Snapshot { key, used }),
            instance_id: if matches!(self.case, Case::Firefox(_)) {
                firefox_fixture::DEVICE
            } else {
                "PCI"
            }
            .into(),
            runner_path: r"C:\Windows\RoundsRunner.exe".into(),
            expected_runner_sha256: DIGEST.into(),
            host: BoundHost {
                nvidia_driver_version: "1".into(),
                vgpu_manager_version: "1".into(),
                mdev_type: "nvidia-1".into(),
            },
        })
    }

    fn create_snapshot(&self, _: &str, key: &str, timeout: Duration) -> io::Result<()> {
        assert_eq!(timeout, Duration::from_secs(900));
        self.calls.lock().unwrap().push("snapshot-create".into());
        self.snapshots
            .expect("unexpected snapshot creation")
            .lock()
            .unwrap()
            .insert(key.into());
        Ok(())
    }

    fn stage_media(&self, _: &str, _: &Package, timeout: Duration) -> io::Result<String> {
        assert_eq!(timeout, Duration::from_secs(120));
        assert!(self.running.load(Ordering::Relaxed));
        self.media_staged.store(true, Ordering::Relaxed);
        Ok(DIGEST.into())
    }

    fn start_in_job(&self, slot: &str, _: &mut Job<'_>, step: &str, deadline: Instant) -> io::Result<()> {
        if self.case == Case::StartRouting {
            self.calls.lock().unwrap().push(step.into());
        }
        self.lifecycle(
            slot,
            Lifecycle::Start,
            step_budget(Lifecycle::Start.timeout(), Some(deadline))?,
        )
    }

    fn lifecycle(&self, _: &str, action: Lifecycle<'_>, timeout: Duration) -> io::Result<()> {
        let call = match action {
            Lifecycle::InsertMedia(_) => "InsertMedia".into(),
            _ => format!("{action:?}"),
        };
        self.calls.lock().unwrap().push(call);
        if let Lifecycle::InsertMedia(digest) = action {
            assert_eq!(digest, DIGEST);
            assert_eq!(timeout, Duration::from_secs(120));
            assert!(self.media_staged.load(Ordering::Relaxed));
            assert!(!self.media_attached.swap(true, Ordering::Relaxed));
            if matches!(self.case, Case::MediaInsertReplyLost | Case::MediaEjectFailed) {
                self.state.write("fake-live-tray", b"candidate.iso")?;
            }
            if self.case == Case::MediaInsertReplyLost {
                return Err(io::Error::other("lost insert reply"));
            }
        }
        if action == Lifecycle::EjectMedia {
            assert_eq!(timeout, Duration::from_secs(120));
            assert!(!self.connected.load(Ordering::Relaxed), "runner still holds the slot");
            if self.case == Case::MediaEjectFailed {
                assert!(self.media_attached.load(Ordering::Relaxed));
                return Err(io::Error::other("virsh eject failed"));
            }
            assert!(self.media_attached.swap(false, Ordering::Relaxed));
            if self.case == Case::MediaInsertReplyLost {
                fs::remove_file(self.state.path("fake-live-tray")?)?;
            }
        }
        if action == Lifecycle::Stop {
            assert!(!self.connected.load(Ordering::Relaxed), "runner still holds the slot");
            self.running.store(false, Ordering::Relaxed);
            if self.case == Case::XidAfterFinalStop && self.starts.load(Ordering::Relaxed) == 2 {
                self.published.store(true, Ordering::Release);
            }
        }
        if action == Lifecycle::Start {
            if self.case == Case::MediaReuse {
                assert!(!self.state.path("fake-live-tray")?.exists());
            }
            self.running.store(true, Ordering::Relaxed);
            assert!(!timeout.is_zero() && timeout <= Duration::from_secs(1080));
            let start = self.starts.fetch_add(1, Ordering::Relaxed);
            if start == 0 && self.case == Case::Boot {
                return Err(io::Error::other("boot retries exhausted"));
            }
            if start == 1 && self.case == Case::Cancel {
                self.state.scheduler()?.cancel(&self.caller, &self.id)?;
            }
        }
        Ok(())
    }

    fn verified_browsers(&self, child: &Child, timeout: Duration) -> io::Result<crate::base::Browsers> {
        assert!(child.base_recorded && child.base_id == self.base && !timeout.is_zero());
        Ok(crate::base::Browsers {
            firefox: (self.case != Case::Firefox("no-pin")).then(|| crate::base::BrowserPin {
                path: firefox_fixture::BROWSER_PATH.into(),
                sha256: FIREFOX_BROWSER_DIGEST.into(),
            }),
            edge: None,
        })
    }

    fn acquire_qualification(
        &self,
        _: &mut Client<Self::Transport>,
        request: &qualification::Request<'_>,
    ) -> io::Result<qualification::Capture> {
        use qualification::*;
        if matches!(self.case, Case::Firefox(_)) {
            return Err(io::Error::from(io::ErrorKind::Unsupported));
        }
        let Case::Qualification(case) = self.case else {
            panic!("unexpected qualification")
        };
        self.calls.lock().unwrap().push("acquire".into());
        assert_eq!(request.plan, Qualification::Firefox);
        assert!(request.program.is_none());
        assert_eq!(request.binding.artifact_key, DIGEST);
        assert_eq!(request.custody.job, self.id);
        assert_eq!(request.custody.console_session, 1);
        assert!(request.deadline > Instant::now());
        let bytes = b"\xff\xfeR\0".to_vec();
        let mut input = Input {
            custody: request.custody.clone(),
            inventory: Evidence {
                path: format!("evidence/tests/{TEST}/qualification/raw.xml"),
                bytes: bytes.len() as u64,
                sha256: crate::sha256(bytes.as_slice())?,
                kind: "capture".into(),
            },
            bytes,
            collectors: request.plan.collectors().to_vec(),
        };
        match case {
            Q::WrongCollector => input.collectors.push(CollectorKind::DwmSoak),
            Q::DuplicateCollector => input.collectors.push(CollectorKind::VisibleCanvas),
            Q::WrongAttempt => input.custody.attempt += 1,
            Q::WrongJob => input.custody.job.push('x'),
            Q::WrongTest => input.custody.test.push('x'),
            Q::WrongManifest => input.custody.manifest_sha256.push('x'),
            Q::WrongChild => input.custody.child.push('x'),
            Q::WrongBoot => input.custody.boot.push('x'),
            Q::WrongConsole => input.custody.console_session += 1,
            Q::WrongSize => input.inventory.bytes += 1,
            Q::WrongDigest | Q::InvalidQuarantined => input.bytes[2] ^= 1,
            Q::WrongPath => input.inventory.path.push_str("/../escaped"),
            Q::Missing => input
                .collectors
                .retain(|kind| *kind != CollectorKind::FirefoxGpuActivity),
            _ => {}
        }
        let mut capture = qualification::Capture {
            plan: if case == Q::WrongPlan {
                Qualification::EdgeDesktop
            } else {
                request.plan
            },
            custody: request.custody.clone(),
            workload: if case == Q::MissingWorkload {
                None
            } else if case == Q::Deadline {
                Some(Judgment::new(Outcome::Fail, "confirmed workload deadline"))
            } else {
                Some(Judgment::new(Outcome::Pass, "verified workload"))
            },
            inputs: vec![input],
            exec: (case == Q::UnboundExec).then(|| Execution::Exited {
                exit_code: 0,
                stdout: b"EXIT 0\n".to_vec(),
                stderr: vec![],
            }),
        };
        if case == Q::WrongCapture {
            capture.custody.attempt += 1;
        }
        if case == Q::DuplicatePath {
            let input = &capture.inputs[0];
            capture.inputs.push(Input {
                custody: input.custody.clone(),
                inventory: input.inventory.clone(),
                bytes: input.bytes.clone(),
                collectors: vec![],
            });
        }
        Ok(capture)
    }

    fn judge_qualification(
        &self,
        _: &qualification::Request<'_>,
        kind: qualification::CollectorKind,
        inputs: &[qualification::SealedInput<'_>],
    ) -> io::Result<qualification::Judgment> {
        use qualification::*;
        self.calls.lock().unwrap().push(kind.name().into());
        assert_eq!(inputs.len(), 1);
        assert_eq!(inputs[0].bytes, b"\xff\xfeR\0");
        assert_eq!(inputs[0].inventory.sha256, crate::sha256(inputs[0].bytes)?);
        if kind == CollectorKind::FirefoxLaunchBoundary && self.case == Case::Qualification(Q::LaunchNegative) {
            return Ok(Judgment::new(Outcome::Fail, "launch boundary refused"));
        }
        if kind == CollectorKind::FirefoxGpuActivity {
            if self.case == Case::Qualification(Q::CollectorError) {
                return Err(io::Error::other("collector fixture failed to read"));
            }
            if self.case == Case::Qualification(Q::Negative) {
                return Ok(Judgment::new(Outcome::Fail, "verified negative verdict"));
            }
        }
        Ok(Judgment::new(Outcome::Pass, "verified"))
    }

    fn stop(&self, slot: &str, since: &str, timeout: Duration) -> io::Result<Option<xid::StopFault>> {
        if self.case == Case::XidVetoAtFinalStop && self.starts.load(Ordering::Relaxed) == 2 {
            assert!(self.running.load(Ordering::Relaxed));
            assert!(!self.connected.load(Ordering::Relaxed));
            self.calls.lock().unwrap().push("StopVeto".into());
            let timestamp = crate::state::parse_utc_seconds(since).unwrap().as_micros() as u64;
            return Ok(Some(xid::StopFault {
                fault: xid::Fault {
                    xid: 43,
                    pid: Some(321),
                    mdev: None,
                    slot: Some(slot.into()),
                },
                timestamp_us: timestamp,
                journal: "NVRM: Xid 43, pid=321".into(),
            }));
        }
        self.lifecycle(slot, Lifecycle::Stop, timeout)?;
        Ok(None)
    }

    fn pull_guest_evidence(&self, _: &mut Client<Self::Transport>, _: Duration) -> io::Result<Vec<PulledEvidence>> {
        if self.case == Case::ScreenshotFailed {
            assert!(self.running.load(Ordering::Relaxed));
            self.calls.lock().unwrap().push("screenshot".into());
            return Err(io::Error::other("screenshot refused"));
        }
        Ok(Vec::new())
    }

    fn pull_evidence(&self, _: &str, timeout: Duration) -> io::Result<Vec<PulledEvidence>> {
        assert_eq!(timeout, Duration::from_secs(600));
        assert!(!self.connected.load(Ordering::Relaxed), "runner still holds the slot");
        self.calls.lock().unwrap().push("PullEvidence".into());
        if self.case == Case::Qualification(Q::InvalidQuarantined) {
            xid::preserve(self.state, &self.id, "foreign-change", None, "test journal")?;
        }
        if self.case == Case::LateCancel {
            self.state.scheduler()?.cancel(&self.caller, &self.id)?;
        }
        Ok(vec![PulledEvidence {
            path: "evidence/host/qemu.log".into(),
            data: b"fake host log".to_vec(),
            kind: "log".into(),
        }])
    }

    fn connect(&self, _: &str, tool_id: &str, timeout: Duration) -> io::Result<Client<Self::Transport>> {
        let reconnect = timeout == Duration::from_secs(30);
        if reconnect {
            self.calls.lock().unwrap().push("incident-reconnect".into());
            if !self.running.load(Ordering::Relaxed) {
                return Err(io::Error::other("fake guest is powered off"));
            }
        } else {
            assert_eq!(timeout, Duration::from_secs(120));
        }
        let boot = self.connections.fetch_add(1, Ordering::Relaxed);
        let firefox = match self.case {
            Case::Firefox(_) if boot != 0 => Some(qualification::Custody {
                job: self.id.clone(),
                test: FIREFOX_TEST.into(),
                attempt: 1,
                manifest_sha256: crate::sha256(FIREFOX_MANIFEST.as_bytes())?,
                child: "child-1".into(),
                boot: firefox_fixture::BOOT.into(),
                console_session: 1,
            }),
            _ => None,
        };
        let boot_id = firefox
            .as_ref()
            .map_or_else(|| format!("{boot:032x}"), |custody| custody.boot.clone());
        let mut wire = vec![];
        let hello_boot = if self.case == Case::Qualification(Q::FlipStaleHello) && boot == 2 {
            1
        } else {
            boot
        };
        reply(
            &mut wire,
            0,
            json!({
                "protocol":1,"runner_tool_id":tool_id,
                "runner_sha256":if self.case == Case::Qualification(Q::FlipWrongRunner) && boot == 2 {
                    "0".repeat(64)
                } else { DIGEST.into() },
                "windows_build":match self.case {
                    Case::Reference(case) => format!("26100.{}", case.ubr()),
                    _ => "26100.1".into(),
                },
                "boot_id":if firefox.is_some() { boot_id } else { format!("{hello_boot:032x}") },"session_ids":{"console":1},"work_volume":"W",
            }),
        );
        let staging = self.case.stages_test_files();
        let mut next = 1;
        if staging && boot == 0 {
            let test = format!("tests/{PROGRAM}");
            for path in STAGED_FILES.iter().copied().chain([test.as_str(), SUPPORT]) {
                let bytes = staged_bytes(path);
                reply(
                    &mut wire,
                    next,
                    json!({"bytes":bytes.len(),"sha256":crate::sha256(bytes)?}),
                );
                next += 1;
            }
        }
        if reconnect {
            let mut id = 1;
            refusal(id, ErrorCode::NoProvider, "no ring provider", Value::Null).write(&mut wire)?;
            id += 1;
            if !matches!(self.case, Case::XidOnFinalDrop | Case::XidVetoAtFinalStop) {
                let capture = send_stream(&mut wire, id, 0, b"recorded event data".as_slice())?;
                reply(
                    &mut wire,
                    id,
                    json!({"bytes":capture.bytes(),"sha256":capture.digest()}),
                );
                id += 1;
            }
            reply(
                &mut wire,
                id,
                json!({"dumps":[{
                    "mtime_utc": "2099-01-01T00:00:00Z", "guest_path": r"C:\Windows\MEMORY.DMP", "bytes": 9
                }]}),
            );
            let capture = send_stream(&mut wire, id + 1, 0, b"fake dump".as_slice())?;
            reply(
                &mut wire,
                id + 1,
                json!({"bytes":capture.bytes(),"sha256":capture.digest()}),
            );
        } else if boot == 0 && !self.restored.load(Ordering::Relaxed) {
            assert!(
                self.media_attached.load(Ordering::Relaxed),
                "install hello without media"
            );
            reply(
                &mut wire,
                next,
                if self.case == Case::InstallFailed {
                    json!({"installer_exit":1})
                } else {
                    json!({"installer_exit":3,"reboot_required":true,"published_name":"oem1.inf"})
                },
            );
            if self.case == Case::InstallFailed {
                refusal(2, ErrorCode::NoProvider, "no ring provider", Value::Null).write(&mut wire)?;
                let capture = send_stream(&mut wire, 3, 0, EVENT_LOG_PAYLOAD)?;
                reply(&mut wire, 3, json!({"bytes":capture.bytes(),"sha256":capture.digest()}));
            }
            if self.case == Case::XidAtRestart {
                refusal(2, ErrorCode::NoProvider, "no ring provider", Value::Null).write(&mut wire)?;
                let capture = send_stream(&mut wire, 3, 0, b"recorded event data".as_slice())?;
                reply(&mut wire, 3, json!({"bytes":capture.bytes(),"sha256":capture.digest()}));
                reply(&mut wire, 4, json!({"dumps":[]}));
            }
        } else {
            let mut id = next;
            let qualification = match self.case {
                Case::Qualification(case) => Some(case),
                _ => None,
            };
            let flip_boot = boot >= 2 && qualification.is_some_and(Q::flip);
            let (sys, umd) = if firefox.is_some() {
                (
                    format!(r"{}\osvgpu.sys", firefox_fixture::STORE),
                    firefox_fixture::UMD_PATH,
                )
            } else {
                (SYS.to_owned(), UMD)
            };
            if boot != 2 && !flip_boot {
                let sys = if staging {
                    sys.replace("osvgpu.sys", "osvgpu-wddm.sys")
                } else {
                    sys
                };
                let umd_paths = if staging {
                    STAGED_FILES[3..]
                        .iter()
                        .map(|path| umd.replace("osvgpu-wddm-umd.dll", path.strip_prefix("package/").unwrap()))
                        .collect()
                } else if self.case == Case::InfBinding {
                    vec![]
                } else {
                    vec![umd.to_owned()]
                };
                reply(&mut wire, id, json!({"sys_path":sys,"umd_paths":umd_paths}));
                let sys_digest = if self.case == Case::Binding {
                    "b".repeat(64)
                } else {
                    DIGEST.into()
                };
                let probe_digest = match self.case {
                    Case::Reference(case) => case.binary_digest(),
                    _ => DIGEST.into(),
                };
                let test = format!("tests/{PROGRAM}");
                let hash_file = |path| -> io::Result<Value> {
                    let bytes = staged_bytes(path);
                    Ok(json!({"path":stage_path(&self.id, path),"bytes":bytes.len(),"sha256":crate::sha256(bytes)?}))
                };
                let files = if staging {
                    let mut files = vec![hash_file(STAGED_FILES[2])?];
                    files[0]["path"] = json!(sys);
                    for (member, guest) in STAGED_FILES[3..].iter().zip(umd_paths) {
                        let mut file = hash_file(member)?;
                        file["path"] = json!(guest);
                        files.push(file);
                    }
                    files.push(hash_file(&test)?);
                    let mut support = hash_file(SUPPORT)?;
                    if self.case == Case::SupportMismatch {
                        support["sha256"] = json!("f".repeat(64));
                    }
                    files.push(support);
                    json!(files)
                } else {
                    json!([{"path":sys,"bytes":1,"sha256":sys_digest},{"path":PROBE,"bytes":1,"sha256":probe_digest},{"path":PAINT_PROBE,"bytes":1,"sha256":DIGEST},{"path":umd,"bytes":1,"sha256":DIGEST}])
                };
                reply(&mut wire, id + 1, json!({"files":files}));
                id += 2;
            }
            if !flip_boot
                && !matches!(
                    self.case,
                    Case::Binding | Case::BindingTimeout | Case::InfBinding | Case::EmptyInf
                )
            {
                let precondition = if matches!(self.case, Case::Qualification(_) | Case::Firefox(_))
                    || matches!(self.case, Case::Reference(case) if case.interactive())
                {
                    json!({"ready":true,"console_session":1,"dwm":[{"session_id":1,"umd_loaded":true}]})
                } else {
                    let mut adapters = vec![json!({"instance_id":"other","luid":"00000000:00000006","problem_code":0})];
                    if self.case != Case::DriverMissing {
                        let code = if self.case == Case::DriverProblem { 43 } else { 0 };
                        adapters.push(json!({"instance_id":"pci","luid":"00000000:00000005","problem_code":code}));
                    }
                    json!({"adapters":adapters})
                };
                reply(&mut wire, id, precondition);
                id += 1;
            }
            if let Case::Qualification(case) = self.case
                && case.is_paint()
            {
                if case != Q::PaintBadWatchdog {
                    let sha = if case == Q::PaintWrongHash {
                        "0".repeat(64)
                    } else {
                        DIGEST.into()
                    };
                    reply(
                        &mut wire,
                        id,
                        json!({"files":[{"path":PAINT_PROBE,"bytes":1,"sha256":sha}]}),
                    );
                    id += 1;
                }
                if !matches!(case, Q::PaintWrongHash | Q::PaintBadWatchdog) {
                    let display = r"\\.\DISPLAY2";
                    let primary = if case == Q::PaintExplicit {
                        r"\\.\DISPLAY1"
                    } else {
                        display
                    };
                    reply(&mut wire, id, json!({"primary":primary,"displays":[primary,display]}));
                    id += 1;
                }
                if case == Q::PaintPrelaunch {
                    let absent = json!({"present":false,"files":[]});
                    reply(&mut wire, id, absent.clone());
                    refusal(
                        id + 1,
                        ErrorCode::AccessDenied,
                        "paint image refused",
                        json!({
                            "paint": {"task_result":1,"launched":false,"exit_code":null,
                                "watchdog_expired":false,"worker_error":true,"image_sha256":null}
                        }),
                    )
                    .write(&mut wire)?;
                    reply(&mut wire, id + 2, absent.clone());
                    reply(&mut wire, id + 3, absent);
                    id += 4;
                } else if matches!(
                    case,
                    Q::PaintPass | Q::PaintExplicit | Q::PaintSoak | Q::PaintFail | Q::PaintUnconfirmed
                ) {
                    let attempts = if case == Q::PaintFail { 2 } else { 1 };
                    for attempt in 0..attempts {
                        if attempt > 0 {
                            reply(
                                &mut wire,
                                id,
                                json!({"ready":true,"console_session":1,"dwm":[{"session_id":1,"umd_loaded":true}]}),
                            );
                            reply(
                                &mut wire,
                                id + 1,
                                json!({"files":[{"path":PAINT_PROBE,"bytes":1,"sha256":DIGEST}]}),
                            );
                            let display = r"\\.\DISPLAY2";
                            reply(&mut wire, id + 2, json!({"primary":display,"displays":[display]}));
                            id += 3;
                        }
                        let exit = i64::from(case == Q::PaintFail && attempt == 0);
                        let terminal_exit = (case != Q::PaintUnconfirmed).then_some(exit);
                        let frames = include_str!(
                            "../../../../tests/fixtures/collectors/desktop_paint_recovery/probe_receipts.jsonl"
                        )
                        .lines()
                        .map(|line| serde_json::from_str::<Value>(line).unwrap())
                        .find(|receipt| receipt["expected"]["qualification_exit_code"] == 0)
                        .unwrap();
                        let frames = frames["input"].as_str().unwrap().as_bytes();
                        let file = json!({"name":"result.frames","bytes":frames.len(),"sha256":crate::sha256(frames)?});
                        let inventory = json!({"present":true,"files":[file]});
                        let absent = json!({"present":false,"files":[]});
                        reply(&mut wire, id, absent.clone());
                        let stdout = send_stream(&mut wire, id + 1, 1, b"".as_slice())?;
                        let stderr = send_stream(&mut wire, id + 1, 2, b"".as_slice())?;
                        reply(
                            &mut wire,
                            id + 1,
                            json!({
                                "exit_code":exit, "stdout_truncated":false, "stderr_truncated":false,
                                "stdout_bytes":0, "stderr_bytes":0, "stdout_sha256":stdout.digest(), "stderr_sha256":stderr.digest(),
                                "paint":{"task_result":0,"launched":true,"exit_code":terminal_exit,"watchdog_expired":false,"worker_error":false,"image_sha256":DIGEST}
                            }),
                        );
                        reply(&mut wire, id + 2, inventory.clone());
                        let frames = send_stream(&mut wire, id + 3, 0, frames)?;
                        reply(
                            &mut wire,
                            id + 3,
                            json!({"bytes":frames.bytes(),"sha256":frames.digest()}),
                        );
                        id += 4;
                        if exit == 0 && terminal_exit.is_some() {
                            reply(&mut wire, id, inventory);
                            reply(&mut wire, id + 1, absent.clone());
                            reply(&mut wire, id + 2, absent);
                            id += 3;
                        }
                    }
                }
            }
            if let Some(case) = qualification.filter(|case| case.drag()) {
                let attempts = if matches!(case, Q::DragWrongBoot | Q::DragWrongSession) {
                    1
                } else {
                    20
                };
                for attempt in 0..attempts {
                    let end = if case == Q::DragFailedMove && attempt == 0 {
                        json!({"x":20,"y":20})
                    } else {
                        json!({"x":65,"y":45})
                    };
                    let observed_boot = if case == Q::DragWrongBoot { boot + 1 } else { boot };
                    reply(
                        &mut wire,
                        id,
                        json!({
                            "boot_id":format!("{observed_boot:032x}"),"session_id":if case == Q::DragWrongSession { 2 } else { 1 },
                            "attempt":{"Observed":{"origin":{"x":20,"y":20},"end":end,"hit":2,"covered":false,
                            "foreground":true,"hung":false,"answer_ms":0,"press_target":{"x":140,"y":32},"press_cursor":{"x":140,"y":32},
                            "button_down":true,"press_loop":{"moving":false,"capture":true},"mid_loop":{"moving":false,"capture":false},
                            "mid_answer_ms":0,"cursor_off":0,"accepted":161}}
                        }),
                    );
                    id += 1;
                }
            }
            if let Some(case) = qualification.filter(|case| case.flip()) {
                if boot == 1 {
                    reply(
                        &mut wire,
                        id,
                        json!({"arm":if case == Q::FlipWrongArm {"Off"} else {"On"}}),
                    );
                    id += 1;
                } else if !matches!(case, Q::FlipStaleHello | Q::FlipWrongRunner) {
                    let logon_boot = if case == Q::FlipWrongLogon { boot + 1 } else { boot };
                    reply(
                        &mut wire,
                        id,
                        json!({"boot_id":format!("{logon_boot:032x}"),"user":if case == Q::FlipStuck {None} else {Some("fixture-user")},"processes":[]}),
                    );
                    id += 1;
                    if !matches!(case, Q::FlipWrongLogon | Q::FlipStuck) {
                        let stamp_boot = if case == Q::FlipWrongStamp { boot + 1 } else { boot };
                        let stamp = serde_json::to_vec(&json!({"boot_id":format!("{stamp_boot:032x}"),"utc":10}))?;
                        let out = send_stream(&mut wire, id, 1, stamp.as_slice())?;
                        let err = send_stream(&mut wire, id, 2, b"".as_slice())?;
                        reply(
                            &mut wire,
                            id,
                            json!({"exit_code":0,"stdout_truncated":false,
                            "stdout_bytes":out.bytes(),"stdout_sha256":out.digest(),"stderr_bytes":err.bytes(),"stderr_sha256":err.digest()}),
                        );
                        id += 1;
                        if case != Q::FlipWrongStamp {
                            let recording = include_str!("../../../../tests/fixtures/drag-flip/boots.jsonl");
                            let mut diagnostics: Value =
                                serde_json::from_str(recording.lines().nth(boot - 2).unwrap())?;
                            diagnostics["booted"] = json!(format!("{boot:032x}"));
                            diagnostics["driver"] = json!(if case == Q::FlipWrongDriver { "wrong" } else { "1.0.0.0" });
                            let observed_boot = if case == Q::FlipWrongDiagnostics {
                                boot + 1
                            } else {
                                boot
                            };
                            reply(
                                &mut wire,
                                id,
                                json!({"boot_id":format!("{observed_boot:032x}"),
                            "instance_id":if case == Q::FlipWrongDevice {"foreign"} else {"PCI"},"diagnostics":diagnostics}),
                            );
                            id += 1;
                        }
                        if case == Q::FlipPass && boot == 2 {
                            reply(&mut wire, id, json!({"arm":"Off"}));
                            id += 1;
                        }
                    }
                }
            }
            if let Case::Qualification(case) = self.case
                && case.is_dwm()
            {
                id = dwm_replies(&mut wire, id, boot, case)?;
            } else if let (Case::Firefox(case), Some(custody)) = (self.case, &firefox) {
                id = firefox_fixture::append_managed(&mut wire, id, custody, FIREFOX_PAGE, case);
            } else if let Case::Qualification(case) = self.case
                && case.is_display()
            {
                let observed_boot = if case == Q::UpdatesWrongBoot { boot + 1 } else { boot };
                let session_id = if case == Q::UpdatesWrongSession { 2 } else { 1 };
                let observations = if case == Q::ChangesFail {
                    let desktop = json!({"attached":[{"name":r"\\.\DISPLAY2","is_vgpu":true,"primary":false,"current":{"resolution":[800,600],"hz":60},"offered":[]}],"dwm_pids":[42]});
                    let topologies = crate::desktop_qualification::DEFAULT_TOPOLOGIES.map(|topology| {
                        let result = if topology == crate::desktop_qualification::Topology::Clone {
                            31
                        } else {
                            0
                        };
                        json!({"topology":topology,"result":result,"observed":desktop,"updates":null})
                    });
                    json!({"plan":"display-changes","observations":{"initial":desktop,"before_modes":desktop,"topologies":topologies,"modes":[]}})
                } else {
                    let mut differences = vec![0; 85];
                    if case == Q::UpdatesIdleFail {
                        differences[84] = 3072;
                    }
                    json!({"plan":"desktop-updates","observations":{"differences":differences}})
                };
                if case == Q::UpdatesDisplayPrecondition {
                    refusal(
                        id,
                        ErrorCode::NotFound,
                        "display precondition",
                        json!({"display_precondition":{"attached":[r"\\.\DISPLAY1", r"\\.\DISPLAY2"]}}),
                    )
                    .write(&mut wire)?;
                } else {
                    reply(
                        &mut wire,
                        id,
                        json!({"boot_id":format!("{observed_boot:032x}"),"session_id":session_id,"observations":observations}),
                    );
                }
                id += 1;
            } else if let Case::Reference(case) = self.case {
                id = case.replies(&mut wire, id)?;
            } else if let Case::Reason14(refuse_exec) = self.case {
                reply(&mut wire, id, json!({}));
                id += 1;
                if refuse_exec {
                    refusal(id, ErrorCode::AccessDenied, "console refused", Value::Null).write(&mut wire)?;
                } else {
                    let log = send_stream(
                        &mut wire,
                        id,
                        1,
                        b"PASS: pictures=6 of 6 failures=0\nRESULT bgra pictures PASS\nEXIT 0\n".as_slice(),
                    )?;
                    let error = send_stream(&mut wire, id, 2, b"".as_slice())?;
                    reply(
                        &mut wire,
                        id,
                        json!({"exit_code":0,"stdout_bytes":log.bytes(),"stdout_sha256":log.digest(),
                        "stderr_bytes":error.bytes(),"stderr_sha256":error.digest()}),
                    );
                }
                id += 1;
                let etl = send_stream(&mut wire, id, 0, b"reason14 trace fixture".as_slice())?;
                reply(
                    &mut wire,
                    id,
                    json!({"format":"etl","bytes":etl.bytes(),"sha256":etl.digest()}),
                );
                id += 1;
            } else if self.case == Case::Timeout {
                refusal(id, ErrorCode::Timeout, "probe deadline", Value::Null).write(&mut wire)?;
                id += 1;
            } else if !matches!(
                self.case,
                Case::Binding
                    | Case::BindingTimeout
                    | Case::InfBinding
                    | Case::EmptyInf
                    | Case::Qualification(_)
                    | Case::DriverProblem
                    | Case::DriverMissing
            ) {
                let recording = include_str!("../../../../tests/fixtures/pt24/bgra-legacy.txt");
                let (_, stdout) = recording.split_once("--stdout--\n").unwrap();
                let (stdout, _) = stdout.split_once("--stderr--").unwrap();
                // The old recording predates the harness trailers in the current manifest.
                let stdout = if self.case == Case::Fail {
                    "FAIL: picture mismatch\nEXIT 0\n".into()
                } else {
                    format!("{stdout}RESULT bgra pictures PASS\nEXIT 0\n")
                };
                let log = send_stream(&mut wire, id, 1, stdout.as_bytes())?;
                let error = send_stream(&mut wire, id, 2, b"".as_slice())?;
                reply(
                    &mut wire,
                    id,
                    json!({"exit_code":0,"stdout_bytes":log.bytes(),"stdout_sha256":log.digest(),
                    "stderr_bytes":error.bytes(),"stderr_sha256":error.digest()}),
                );
                id += 1;
            }
            refusal(id, ErrorCode::NoProvider, "no ring provider", Value::Null).write(&mut wire)?;
            if self.case == Case::XidOnFinalDropWithEventlogTimeout {
                refusal(id + 1, ErrorCode::Timeout, "eventlog timed out", Value::Null).write(&mut wire)?;
            } else if self.case == Case::EventlogQueryFailed {
                refusal(id + 1, ErrorCode::ToolFailed, "query denied", json!({"exit_code":5})).write(&mut wire)?;
            } else if self.case != Case::XidOnFinalDropWithTransportTimeout {
                let capture = send_stream(&mut wire, id + 1, 0, EVENT_LOG_PAYLOAD)?;
                let digest = if self.case == Case::EventlogBadDigest {
                    DIGEST.into()
                } else {
                    capture.digest()
                };
                reply(
                    &mut wire,
                    id + 1,
                    json!({"bytes":capture.bytes(),"sha256":digest,"format":"evtx"}),
                );
            }
        }
        assert!(
            !self.connected.swap(true, Ordering::Relaxed),
            "runner already connected"
        );
        Client::connect(
            Replay {
                reason14_job: matches!(self.case, Case::Reason14(_)).then_some(self.id.as_str()),
                staging_job: staging.then_some(&self.id),
                input: Cursor::new(wire),
                calls: &self.calls,
                connected: &self.connected,
                binding_elapsed: (self.case == Case::BindingTimeout).then_some(&self.binding_elapsed),
                incident: (self.case == Case::XidAtRestart).then_some((self.state, &self.id)),
                explicit_paint: self.case == Case::Qualification(Q::PaintExplicit),
                reference: match self.case {
                    Case::Reference(case) => Some((case, &self.id)),
                    _ => None,
                },
                firefox,
                transport_timeout: !reconnect && boot == 1 && self.case == Case::XidOnFinalDropWithTransportTimeout,
                fault_on_drop: (!reconnect
                    && matches!(
                        (self.case, boot),
                        (Case::XidOnRestartDrop, 0)
                            | (
                                Case::XidOnFinalDrop
                                    | Case::XidOnFinalDropWithEventlogTimeout
                                    | Case::XidOnFinalDropWithTransportTimeout,
                                1
                            )
                    ))
                .then(|| self.published.clone()),
            },
            tool_id,
            |_| Ok(()),
        )
    }
}

fn check(case: Case, status: Status, test: TestStatus, events: &[&str], expected: &[&str]) {
    check_run(case, status, test, events, expected, ("b0003", true, None));
}

#[cfg(target_os = "linux")]
fn firefox_plan_from_tree(state: &State, repo: &Path) -> Plan {
    let git = |args: &[&str]| {
        let output = std::process::Command::new("/usr/bin/git")
            .current_dir(repo)
            .args(args)
            .output()
            .unwrap();
        assert!(output.status.success(), "{}", String::from_utf8_lossy(&output.stderr));
        String::from_utf8(output.stdout).unwrap().trim().to_owned()
    };
    fs::create_dir_all(repo.join("windrivers2/tests/browser")).unwrap();
    fs::write(
        repo.join("windrivers2/profiles.toml"),
        include_bytes!("../../../../../../windrivers2/profiles.toml"),
    )
    .unwrap();
    let workload = repo.join(firefox::WORKLOAD);
    fs::write(&workload, FIREFOX_PAGE).unwrap();
    fs::write(
        repo.join("windrivers2/tests/firefox-qualification.test.toml"),
        FIREFOX_MANIFEST,
    )
    .unwrap();
    git(&["init", "-q"]);
    git(&["add", "--", "windrivers2"]);
    let tree = git(&["write-tree"]);
    fs::write(workload, b"wrong checkout page").unwrap();
    let mut plans = plans_from_tree(state, repo, &tree, Selection::Card(520), None, true)
        .unwrap_or_else(|error| panic!("{}", error.reason));
    plans.remove("default").unwrap()
}

fn check_run(
    case: Case,
    status: Status,
    test: TestStatus,
    events: &[&str],
    expected: &[&str],
    (base, cold, snapshots): (&str, bool, Option<&Mutex<BTreeSet<String>>>),
) -> Document {
    with_run_state(|state| check_run_in_state(state, case, status, test, events, expected, (base, cold, snapshots)))
}

fn with_run_state<T>(run: impl FnOnce(&State) -> T) -> T {
    static NEXT: AtomicUsize = AtomicUsize::new(0);
    let root = std::env::temp_dir().join(format!(
        "rounds-run-{}-{}",
        std::process::id(),
        NEXT.fetch_add(1, Ordering::Relaxed)
    ));
    fs::create_dir(&root).unwrap();
    struct Temp(PathBuf);
    impl Drop for Temp {
        fn drop(&mut self) {
            fs::remove_dir_all(&self.0).unwrap();
        }
    }
    let _temp = Temp(root.clone());
    fs::create_dir_all(root.join("src/.git")).unwrap();
    fs::create_dir(root.join("tmp")).unwrap();
    let state = State::open(&root).unwrap();
    state.json("state/custody.json", &json!({})).unwrap();
    run(&state)
}

fn check_run_in_state(
    state: &State,
    case: Case,
    status: Status,
    test: TestStatus,
    events: &[&str],
    expected: &[&str],
    (base, cold, snapshots): (&str, bool, Option<&Mutex<BTreeSet<String>>>),
) -> Document {
    let source = Path::new(env!("CARGO_MANIFEST_DIR")).ancestors().nth(4).unwrap();
    let selected = match case {
        Case::Qualification(case) => case.checked_manifest().unwrap_or(TEST),
        Case::Firefox(_) => FIREFOX_TEST,
        _ => TEST,
    };
    let mut plan = plans(source, Selection::Tests(selected), None, cold)
        .unwrap()
        .remove("default")
        .unwrap();
    if matches!(case, Case::Reason14(_)) {
        plan.manifests
            .get_mut(TEST)
            .unwrap()
            .0
            .steps
            .push(manifests::REASON14_TRACE.into());
    }
    if case.stages_test_files() {
        let (manifest, digest) = plan.manifests.get_mut(TEST).unwrap();
        let text = concat!(
            include_str!("../../../../../../windrivers2/tests/d3d11-bgra-vertex.test.toml"),
            "\nsupport_files = [\"vertex.spv\"]\n"
        );
        let profiles = crate::profile::Profiles::load(&source.join("windrivers2")).unwrap();
        *manifest = TestManifest::parse(&PathBuf::from(format!("{TEST}.test.toml")), text, &profiles).unwrap();
        *digest = crate::sha256(text.as_bytes()).unwrap();
    }
    #[cfg(target_os = "linux")]
    if matches!(case, Case::Firefox(_)) {
        plan = firefox_plan_from_tree(state, &state.tmp().with_file_name("src"));
    }
    if let Case::Qualification(case) = case
        && selected == TEST
    {
        let (manifest, digest) = plan.manifests.get_mut(TEST).unwrap();
        let text = include_str!("../../../../../../windrivers2/tests/d3d11-bgra-vertex.test.toml")
            .lines()
            .filter(|line| {
                !["program", "expected_exit", "legacy_exit_line", "judged", "collectors"]
                    .iter()
                    .any(|key| line.starts_with(key))
            })
            .collect::<Vec<_>>()
            .join("\n")
            .replace("session = \"system\"", "session = \"interactive\"")
            .replace("precondition = \"driver-code0\"", "precondition = \"desktop\"");
        let fields = if case.is_paint() {
            r#"
qualification = "desktop-paint"
program = "osvgpu-desktop-paint.exe"
expected_exit = 0
legacy_exit_line = false
judged = []
collectors = ["desktop_paint_recovery"]
"#
        } else if case.is_dwm() {
            r#"
qualification = "dwm-soak"
judged = []
collectors = ["dwm_soak"]
"#
        } else {
            FIREFOX_FIELDS
        };
        let text = format!("{text}\n{fields}");
        let text = if case.is_dwm() {
            text.replace("cold = false", "cold = true")
                .replace("\nargs = []", "\nargs = [\"--seconds\", \"30\"]")
        } else if case.is_paint() {
            let args = match case {
                Q::PaintExplicit => r#"["--display", '\\.\DISPLAY2', "--budget-ms", "120", "--watchdog-ms", "1000"]"#,
                Q::PaintWrongDisplay => r#"["--display", '\\.\DISPLAY3']"#,
                Q::PaintBadWatchdog => r#"["--watchdog-ms", "121000"]"#,
                _ => "[]",
            };
            let mut lines: Vec<_> = text
                .lines()
                .filter(|line| !line.starts_with("args ="))
                .map(str::to_owned)
                .collect();
            lines.push(format!("args = {args}"));
            lines.join("\n")
        } else {
            text
        };
        let text = if case.is_display() {
            let checked_in = if matches!(case, Q::ChangesFail | Q::ChangesWrongKind) {
                include_str!("../../../../../../windrivers2/tests/display-changes.test.toml")
            } else {
                include_str!("../../../../../../windrivers2/tests/desktop-updates.test.toml")
            };
            checked_in
                .replace("name = \"display-changes\"", &format!("name = \"{TEST}\""))
                .replace("name = \"desktop-updates\"", &format!("name = \"{TEST}\""))
        } else if case == Q::PaintSoak {
            assert!(text.contains("steps = []"));
            text.replace("steps = []", "steps = [\"soak:1\"]")
        } else {
            text
        };
        let profiles = crate::profile::Profiles::load(&source.join("windrivers2")).unwrap();
        *manifest = TestManifest::parse(&PathBuf::from(format!("{TEST}.test.toml")), &text, &profiles).unwrap();
        *digest = crate::sha256(text.as_bytes()).unwrap();
        assert_eq!(
            plan.programs(),
            if case.is_paint() {
                BTreeSet::from([PAINT])
            } else {
                BTreeSet::new()
            }
        );
    }
    if case == Case::Qualification(Q::FlipStuck) {
        let path = source.join("windrivers2/tests/flip-logon.test.toml");
        let text = fs::read_to_string(&path)
            .unwrap()
            .replace(r#""--block", "1""#, r#""--block", "1", "--logon-limit-s", "1""#);
        let profiles = crate::profile::Profiles::load(&source.join("windrivers2")).unwrap();
        plan.manifests.insert(
            selected.into(),
            (
                TestManifest::parse(&path, &text, &profiles).unwrap(),
                crate::sha256(text.as_bytes()).unwrap(),
            ),
        );
    }
    if case == Case::Qualification(Q::PaintFail) {
        let (mut second, digest) = plan.manifests[TEST].clone();
        second.name = "paint-followup".into();
        plan.tests.push(second.name.clone());
        plan.manifests.insert(second.name.clone(), (second, digest));
    }
    let mut fixture = Document::decode(include_bytes!("../../../../tests/fixtures/results/run.json")).unwrap();
    if matches!(case, Case::MediaInsertReplyLost | Case::MediaEjectFailed) {
        fixture.job_id = "run-20261206T150000Z-fa000552".into();
    }

    if let Case::Reference(case) = case {
        fixture.job_id = format!("run-20261206T150000Z-{:08x}", case as u8);
        let (manifest, digest) = plan.manifests.get_mut(TEST).unwrap();
        let text = if case.interactive() {
            case.interactive_manifest()
        } else {
            include_str!("../../../../../../windrivers2/tests/d3d11-bgra-vertex.test.toml")
                .replace("reference = \"none\"", "reference = \"warp\"")
                .replace("\nargs = []", "\nargs = [\"--size\", \"4\"]")
                .replace("compare = []", "compare = ['^PASS: pictures=6 of 6 failures=0$']")
        };
        let profiles = crate::profile::Profiles::load(&source.join("windrivers2")).unwrap();
        *manifest = TestManifest::parse(&PathBuf::from(format!("{TEST}.test.toml")), &text, &profiles).unwrap();
        *digest = crate::sha256(text.as_bytes()).unwrap();
    }
    let fake = Fake {
        state,
        case,
        caller: fixture.caller.clone(),
        id: fixture.job_id.clone(),
        posts: AtomicUsize::new(0),
        starts: AtomicUsize::new(0),
        connections: AtomicUsize::new(0),
        calls: Mutex::new(vec![]),
        base,
        snapshots,
        restored: Default::default(),
        binding_clock: Instant::now(),
        running: AtomicBool::new(false),
        connected: AtomicBool::new(false),
        media_staged: AtomicBool::new(false),
        media_attached: AtomicBool::new(false),
        published: Arc::default(),
        binding_elapsed: AtomicUsize::new(0),
    };
    let backend = &fake;
    let dispatcher = Dispatcher {
        state,
        backend: &backend,
        plan: &plan,
    };
    let mut spec = Pending::from(&fixture);
    if case == Case::NoPost {
        spec.request["no_post"] = json!(true);
    }
    if case == Case::Batch {
        spec.request["batch"] = json!({
            "refs": ["refs/queue/470/1", "refs/queue/471/1"],
            "attribution": [
                {"test": TEST, "ref": "refs/queue/470/1"},
                {"test": TEST, "ref": "refs/queue/471/1"}
            ],
            "bisect_steps": 0
        });
    }
    let attribution = spec.request["batch"].clone();
    let result = queue::run_local_with(
        state,
        &dispatcher,
        spec,
        None,
        || {
            Ok((
                state.scheduler()?,
                Some(Measurement {
                    cpu_percent: 5.0,
                    cpus: 22,
                    total_memory: 117 << 30,
                    available_memory: 90 << 30,
                    free_bytes: 500 << 30,
                }),
            ))
        },
        || panic!("unexpected admission wait"),
    );
    let result = if case == Case::Qualification(Q::PaintUnconfirmed) {
        let error = result.unwrap_err();
        assert_eq!(queue::kept_paint_job(&error), Some(fixture.job_id.as_str()));
        let slot = crate::job::read_json::<Value>(&state.path("state/slots/c01.json").unwrap())
            .unwrap()
            .unwrap();
        assert_eq!(slot["state"], "quarantined");
        assert_eq!(slot["quarantine"]["job_id"], fixture.job_id);
        assert!(
            state
                .path(format!("jobs/{}/job.json", fixture.job_id))
                .unwrap()
                .is_file()
        );
        assert_eq!(fake.posts.load(Ordering::Relaxed), 0);
        return fixture;
    } else {
        result.unwrap()
    };
    assert_eq!(fake.posts.load(Ordering::Relaxed), usize::from(case != Case::NoPost));
    assert_eq!(
        result.status,
        status,
        "{}: {:?} {:?}",
        result.summary,
        result.infra_events,
        fake.calls.lock().unwrap()
    );
    assert_eq!(result.exit_code, status.exit_code());
    let run = result.run_block().unwrap();
    assert_eq!(run.tests[0].status, test);
    assert_eq!(serde_json::to_value(run.batch).unwrap(), attribution);
    if case == Case::BindingTimeout {
        assert!(result.binding.is_none());
        assert!(
            result
                .infra_events
                .iter()
                .any(|event| event.kind == "timeout" && event.step == "binding")
        );
    }
    if case == Case::InfBinding {
        let binding = result.binding_block().unwrap();
        let umd = binding
            .binaries
            .iter()
            .find(|row| row.role == result::BinaryRole::Umd)
            .unwrap();
        assert_eq!(umd.guest_path, None);
        assert!(!umd.r#match);
    }
    if case == Case::EmptyInf {
        assert!(result.binding.is_none());
        assert_eq!(result.summary, "binding: artifact INF registers no package files");
    }
    for kind in events {
        assert!(result.infra_events.iter().any(|event| event.kind == *kind));
    }
    let path = state.path(format!("runs/{}", fixture.job_id)).unwrap();
    let written = Document::decode(&fs::read(path.join("result.json")).unwrap()).unwrap();
    assert_eq!(written.status, status);
    assert!(written.verify_evidence(&path).is_empty());
    if let Case::Qualification(case) = case
        && case.checked_manifest().is_some()
    {
        let read = |file| -> Value {
            serde_json::from_slice(
                &fs::read(path.join(format!("evidence/tests/{selected}/qualification/{file}"))).unwrap(),
            )
            .unwrap()
        };
        match case {
            Q::DragPass | Q::DragFailedMove => {
                let first = read("drag-1.json");
                let observed = &first["Observed"];
                assert_eq!(observed["hit"], 2);
                assert_eq!(observed["covered"], false);
                assert_eq!(observed["press_cursor"], json!({"x":140,"y":32}));
                assert_eq!(observed["button_down"], true);
                assert_eq!(observed["press_loop"], json!({"moving":false,"capture":true}));
                assert_eq!(observed["mid_loop"], json!({"moving":false,"capture":false}));
                assert_eq!(first["Observed"]["accepted"], 161);
                assert_eq!(first["Observed"]["end"]["x"], if case == Q::DragPass { 65 } else { 20 });
                assert_eq!(read("drag-20.json")["Observed"]["end"]["x"], 65);
            }
            Q::FlipStuck => {
                let stuck = read("stuck-boot.json");
                assert!(stuck["user"].is_null());
                assert_eq!(stuck["boot_id"], format!("{:032x}", 2));
                assert!(fake.running.load(Ordering::Relaxed));
            }
            Q::FlipPass | Q::FlipWrongDriver => {
                let first = read("boot-1.json");
                assert_eq!(first["arm"], "On");
                assert_eq!(first["diagnostics"]["Mpo3CallCountTrace"], 376);
                assert_eq!(first["host_xid_lines"], 0);
                assert_eq!(first["stop_before_clean"], true);
                if case == Q::FlipPass {
                    let second = read("boot-2.json");
                    assert_eq!(second["arm"], "Off");
                    assert_eq!(second["diagnostics"]["Mpo3CallCountTrace"], 0);
                    assert_ne!(first["boot"]["booted"], second["boot"]["booted"]);
                }
            }
            _ => assert!(!path.join(format!("evidence/tests/{selected}/qualification")).exists()),
        }
    }

    if !matches!(case, Case::Qualification(Q::FlipStuck) | Case::MissingSupport) {
        assert_eq!(fs::read(path.join("evidence/host/qemu.log")).unwrap(), b"fake host log");
    }
    if case == Case::Qualification(Q::PaintPrelaunch) {
        let judgment: Value =
            serde_json::from_slice(&fs::read(path.join(format!("evidence/tests/{TEST}/paint/judgment.json"))).unwrap())
                .unwrap();
        assert_eq!(judgment["qualification_exit_code"], 1);
        assert_eq!(judgment["cleanup_allowed"], true);
        let collector = &run.collectors[0];
        assert_eq!(collector.status, "infra");
    }
    if case == Case::InstallFailed {
        let event_log = "evidence/guest/eventlog/System.evtx";
        assert!(
            written.evidence.iter().any(|entry| entry.path == event_log),
            "completed result missing {event_log}"
        );
        assert_eq!(fs::read(path.join(event_log)).unwrap(), EVENT_LOG_PAYLOAD);
    }
    let expected_error = match case {
        Case::EventlogQueryFailed => Some("query denied"),
        Case::EventlogBadDigest => Some("runner stream length or digest mismatch"),
        _ => None,
    };
    if let Some(message) = expected_error {
        assert!(written.infra_events.iter().any(|event| {
            event.step == "eventlog" && event.detail["message"].as_str().unwrap_or("").contains(message)
        }));
        let event_log = "evidence/guest/eventlog/System.evtx";
        assert!(written.evidence.iter().all(|entry| entry.path != event_log));
        assert!(!path.join(event_log).exists());
        if case == Case::EventlogBadDigest {
            let runner_log = "evidence/guest/runner.jsonl";
            assert!(written.evidence.iter().any(|entry| entry.path == runner_log));
            assert!(path.join(runner_log).is_file());
        }
    }
    if matches!(case, Case::Qualification(Q::UpdatesDisplayPrecondition)) {
        let report_path = format!("evidence/tests/{TEST}/qualification.json");
        let report: Value = serde_json::from_slice(&fs::read(path.join(report_path)).unwrap()).unwrap();
        assert_eq!(
            report["judgment"]["reason"],
            r#"expected exactly one attached display on the bound adapter; attached displays: ["\\\\.\\DISPLAY1", "\\\\.\\DISPLAY2"]"#
        );
        assert_eq!(
            report["judgment"]["detail"]["display_precondition"]["attached"],
            json!([r"\\.\DISPLAY1", r"\\.\DISPLAY2"])
        );
    }

    let calls = fake.calls.lock().unwrap();
    if let Case::Firefox(case) = case {
        let passes = matches!(case, "pass" | "test-signer");
        assert_eq!(
            calls.iter().filter(|op| *op == "firefox-start").count(),
            usize::from(passes)
        );
        assert!(!calls.iter().any(|op| op == "acquire"));
        let uploads = calls.iter().filter(|op| *op == "put").count();
        let reason = match case {
            "pass" | "test-signer" => {
                assert!(uploads >= 2);
                assert_eq!(calls.iter().filter(|op| *op == "firefox-render").count(), 1);
                "both workload readbacks passed"
            }
            "no-pin" => {
                assert_eq!(uploads, 0);
                "missing verified Firefox base pin"
            }
            "bad-artifact" => {
                assert_eq!(uploads, 0);
                "Firefox artifact member changed: package/osvgpu-wddm.cat"
            }
            case if case.starts_with("catalog-") => {
                assert_eq!(uploads, 1);
                "Firefox catalog signer receipt mismatch"
            }
            _ => panic!("unexpected Firefox test case"),
        };
        let report_path = format!("evidence/tests/{FIREFOX_TEST}/qualification.json");
        let report: Value = serde_json::from_slice(&fs::read(path.join(report_path)).unwrap()).unwrap();
        assert_eq!(
            report["custody"]["manifest_sha256"],
            crate::sha256(FIREFOX_MANIFEST.as_bytes()).unwrap()
        );
        assert_eq!(report["custody"]["child"], "child-1");
        assert_eq!(report["custody"]["boot"], firefox_fixture::BOOT);
        assert_eq!(report["custody"]["console_session"], 1);
        assert_eq!(report["custody"]["attempt"], 1);
        assert_eq!(report["custody"]["job"], fixture.job_id);
        assert_eq!(report["judgment"]["reason"], reason);
        if case.starts_with("catalog-") {
            let failed = match case {
                "catalog-boot" => "boot_id",
                "catalog-path" => "member_path",
                "catalog-member-digest" => "member_sha256",
                "catalog-digest" => "catalog_sha256",
                "catalog-untrusted" | "catalog-bad-signature" => "trusted_member",
                "catalog-signer" => "signer_sha256",
                _ => panic!("unexpected Firefox catalog case: {case}"),
            };
            assert_eq!(
                report["judgment"]["detail"]["catalog_receipt"],
                json!({"failed_checks": [failed], "reply": firefox_fixture::catalog_receipt(case)})
            );
        }
        if passes {
            let sealed = |name| -> Value {
                let relative = format!("evidence/tests/{FIREFOX_TEST}/qualification/1/{name}");
                assert!(written.evidence.iter().any(|entry| entry.path == relative));
                serde_json::from_slice(&fs::read(path.join(relative)).unwrap()).unwrap()
            };
            let attempt = sealed("attempt.json");
            assert_eq!(attempt["artifact_key"], FIREFOX_ARTIFACT_KEY);
            assert_eq!(attempt["instance_id"], firefox_fixture::DEVICE);
            let launch = sealed("launch-receipt.json");
            assert_eq!(launch["root"]["image"], r"\Device\HarddiskVolume3\Browser\firefox.exe");
            assert_eq!(launch["worker"]["image"], launch["root"]["image"]);
            let packages = sealed("package-pin.json");
            for member in ["osvgpu-wddm-umd.dll", "osvgpu-shader-compiler.dll"] {
                assert_eq!(packages["modules"][member]["sha256"], DIGEST);
            }
        }
        for collector in &run.collectors {
            let receipt: Value = serde_json::from_slice(&fs::read(path.join(&collector.outputs[0])).unwrap()).unwrap();
            assert_eq!(receipt["custody"], report["custody"]);
            assert_eq!(receipt["judgment"]["outcome"], "pass");
            assert!(collector.outputs.len() > 1);
        }
    } else {
        assert_eq!(calls.as_slice(), expected);
    }
    drop(calls);
    assert!(!state.path(format!("jobs/{}", fixture.job_id)).unwrap().exists());
    if matches!(
        case,
        Case::XidVetoAtFinalStop
            | Case::XidOnRestartDrop
            | Case::XidOnFinalDrop
            | Case::XidOnFinalDropWithEventlogTimeout
            | Case::XidOnFinalDropWithTransportTimeout
            | Case::XidAfterFinalStop
    ) {
        assert_eq!(result.block["run"]["quarantine"]["reason"], "xid");
        assert!(
            result
                .evidence
                .iter()
                .any(|entry| entry.path == result.block["run"]["quarantine"]["journal"])
        );
        let host_only = result.infra_events.iter().any(|event| {
            event
                .detail
                .as_str()
                .is_some_and(|detail| detail.contains("host evidence only"))
        });
        assert_eq!(host_only, case == Case::XidAfterFinalStop);
    }
    if matches!(
        case,
        Case::XidVetoAtFinalStop
            | Case::XidOnRestartDrop
            | Case::XidOnFinalDrop
            | Case::XidOnFinalDropWithEventlogTimeout
            | Case::XidOnFinalDropWithTransportTimeout
    ) {
        assert_eq!(fs::read(path.join("evidence/guest/dump-0.dmp")).unwrap(), b"fake dump");
    }
    if matches!(
        case,
        Case::XidVetoAtFinalStop
            | Case::XidAtRestart
            | Case::XidOnRestartDrop
            | Case::XidOnFinalDrop
            | Case::XidOnFinalDropWithEventlogTimeout
            | Case::XidOnFinalDropWithTransportTimeout
    ) {
        assert_eq!(
            fs::read(path.join("evidence/guest/eventlog/System.evtx")).unwrap(),
            b"recorded event data"
        );
    }
    let slot: Value = serde_json::from_slice(&fs::read(state.path("state/slots/c01.json").unwrap()).unwrap()).unwrap();
    assert_eq!(
        slot["state"],
        match status {
            Status::Pass | Status::Fail => "free",
            Status::Quarantined => "quarantined",
            _ => "needs-reset",
        }
    );
    written
}

mod reference_replay;
use reference_replay::ReferenceCase;

const FIREFOX_FIELDS: &str = r#"
qualification = "firefox"
judged = []
collectors = ["firefox_gpu_activity", "visible_canvas", "firefox_launch_boundary"]
"#;

#[test]
fn qualification_fake_dispatch() {
    for case in [
        Q::Pass,
        Q::Negative,
        Q::LaunchNegative,
        Q::MissingWorkload,
        Q::UnboundExec,
        Q::Missing,
        Q::CollectorError,
        Q::Deadline,
        Q::WrongPlan,
        Q::WrongCollector,
        Q::DuplicateCollector,
        Q::WrongCapture,
        Q::WrongAttempt,
        Q::WrongJob,
        Q::WrongTest,
        Q::WrongManifest,
        Q::WrongChild,
        Q::WrongBoot,
        Q::WrongConsole,
        Q::WrongSize,
        Q::WrongDigest,
        Q::WrongPath,
        Q::DuplicatePath,
        Q::InvalidQuarantined,
    ] {
        let (status, test) = match case {
            Q::Pass => (Status::Pass, TestStatus::Pass),
            Q::Negative | Q::LaunchNegative | Q::Deadline => (Status::Fail, TestStatus::Fail),
            Q::Missing | Q::CollectorError | Q::MissingWorkload => (Status::Infra, TestStatus::Infra),
            Q::InvalidQuarantined => (Status::Quarantined, TestStatus::Invalid),
            _ => (Status::Invalid, TestStatus::Invalid),
        };
        let mut calls = NORMAL.to_vec();
        calls.splice(12..14, ["desktop", "acquire"]);
        if test != TestStatus::Invalid {
            calls.splice(14..14, ["visible_canvas", "firefox_launch_boundary"]);
            if !matches!(case, Q::Missing | Q::LaunchNegative) {
                calls.insert(16, "firefox_gpu_activity");
            }
        }
        let result = check_run(
            Case::Qualification(case),
            status,
            test,
            &[],
            &calls,
            ("b0003", true, None),
        );
        let run = result.run_block().unwrap();
        assert_eq!(run.tests[0].attempt, 1, "{case:?}");
        if test == TestStatus::Invalid {
            assert!(run.collectors.is_empty(), "{case:?}");
            assert_eq!(run.tests[0].evidence.len(), 1, "{case:?}");
        } else {
            assert_eq!(run.collectors.len(), 3, "{case:?}");
            for collector in &run.collectors {
                assert_eq!(
                    collector.outputs[0],
                    format!("evidence/collectors/{}/{TEST}.json", collector.name)
                );
                if case != Q::Missing || collector.name != "firefox_gpu_activity" {
                    assert_eq!(
                        collector.outputs[1],
                        format!("evidence/tests/{TEST}/qualification/raw.xml")
                    );
                }
            }
        }
    }
}

#[test]
fn repository_dwm_and_paint_select_approved_artifacts() {
    let source = Path::new(env!("CARGO_MANIFEST_DIR")).ancestors().nth(4).unwrap();
    for (name, cold, programs) in [
        ("dwm-soak", true, BTreeSet::new()),
        ("desktop-paint", false, BTreeSet::from([PAINT])),
    ] {
        let plan = plans(source, Selection::Tests(name), None, false)
            .unwrap()
            .remove("default")
            .unwrap();
        assert_eq!(plan.tests(), [name]);
        assert_eq!(plan.cold, cold);
        assert_eq!(plan.programs(), programs);
    }
}

#[test]
fn firefox_ordinary_manifest_dispatch() {
    for (case, status, test, collectors) in [
        ("pass", Status::Pass, TestStatus::Pass, 3),
        ("test-signer", Status::Pass, TestStatus::Pass, 3),
        ("no-pin", Status::Infra, TestStatus::Infra, 0),
        ("catalog-boot", Status::Invalid, TestStatus::Invalid, 0),
        ("catalog-path", Status::Invalid, TestStatus::Invalid, 0),
        ("catalog-member-digest", Status::Invalid, TestStatus::Invalid, 0),
        ("catalog-digest", Status::Invalid, TestStatus::Invalid, 0),
        ("catalog-untrusted", Status::Invalid, TestStatus::Invalid, 0),
        ("catalog-bad-signature", Status::Invalid, TestStatus::Invalid, 0),
        ("catalog-signer", Status::Invalid, TestStatus::Invalid, 0),
        ("bad-artifact", Status::Invalid, TestStatus::Invalid, 0),
    ] {
        let doc = check_run(Case::Firefox(case), status, test, &[], &[], ("b0003", true, None));
        let run = doc.run_block().unwrap();
        assert_eq!(run.tests[0].name, FIREFOX_TEST);
        assert_eq!(run.collectors.len(), collectors);
    }
}

#[test]
fn display_workloads_use_ordinary_manifest_dispatch() {
    let source = Path::new(env!("CARGO_MANIFEST_DIR")).ancestors().nth(4).unwrap();
    let selected = plans(source, Selection::Tests("desktop-updates,display-changes"), None, false).unwrap();
    let selected = &selected["default"];
    assert_eq!(selected.manifests.len(), 2);
    assert!(selected.programs().is_empty());
    for (case, status, test) in [
        (Q::UpdatesPass, Status::Pass, TestStatus::Pass),
        (Q::UpdatesIdleFail, Status::Fail, TestStatus::Fail),
        (Q::UpdatesWrongBoot, Status::Infra, TestStatus::Infra),
        (Q::UpdatesDisplayPrecondition, Status::Infra, TestStatus::Infra),
        (Q::UpdatesWrongSession, Status::Infra, TestStatus::Infra),
        (Q::ChangesFail, Status::Fail, TestStatus::Fail),
        (Q::ChangesWrongKind, Status::Infra, TestStatus::Infra),
    ] {
        let mut calls = NORMAL.to_vec();
        calls[12] = "desktop";
        calls.splice(13..14, ["desktop", "display-workload"]);
        let doc = check_run(
            Case::Qualification(case),
            status,
            test,
            &[],
            &calls,
            ("b0003", true, None),
        );
        assert!(doc.run_block().unwrap().collectors.is_empty());
        assert!(
            doc.evidence
                .iter()
                .any(|entry| entry.path == format!("evidence/tests/{TEST}/qualification.json"))
        );
    }
}

fn dwm_replies(wire: &mut Vec<u8>, mut id: u64, boot: usize, case: Q) -> io::Result<u64> {
    let stamp = |boot, utc| json!({"boot_id":format!("{boot:032x}"),"utc":utc});
    let dwm = json!({"pid":42,"birth":11,"session":1});
    let sample = |wire: &mut Vec<u8>, id, value: Value, exit_code| {
        let bytes = if exit_code == 0 {
            serde_json::to_vec(&value)?
        } else {
            Vec::new()
        };
        let out = send_stream(wire, id, 1, bytes.as_slice())?;
        let err = send_stream(wire, id, 2, b"".as_slice())?;
        reply(
            wire,
            id,
            json!({"exit_code":exit_code,"stdout_truncated":false,
            "stdout_bytes":out.bytes(),"stdout_sha256":out.digest(),
            "stderr_bytes":err.bytes(),"stderr_sha256":err.digest()}),
        );
        Ok::<_, io::Error>(())
    };
    let observed_boot = if case == Q::DwmWrongBoot { boot + 1 } else { boot };
    let boot_failed = case == Q::DwmToolFailed(0);
    sample(wire, id, stamp(observed_boot, 10), if boot_failed { 17 } else { 0 })?;
    id += 1;
    if case == Q::DwmWrongBoot || boot_failed {
        return Ok(id);
    }
    let failure = |id| refusal(id, ErrorCode::ToolFailed, "", json!({"exit_code":17}));
    if case == Q::DwmToolFailed(1) {
        failure(id).write(wire)?;
        return Ok(id + 1);
    }
    sample(wire, id, json!({"at":stamp(boot, 20),"dwm":[dwm]}), 0)?;
    id += 1;
    if case == Q::DwmToolFailed(2) {
        failure(id).write(wire)?;
        return Ok(id + 1);
    }
    let steps = ["begin", "start", "search", "settings", "drag", "end"]
        .into_iter()
        .zip(21..)
        .map(
            |(name, time)| json!({"at":stamp(boot, time),"name":name,"ok":true,"detail":"","taskbar_ms":1,"dwm":[dwm]}),
        )
        .collect::<Vec<_>>();
    let session_id = if case == Q::DwmWrongSession { 2 } else { 1 };
    reply(wire, id, json!({"session_id":session_id,"steps":steps}));
    id += 1;
    if case == Q::DwmWrongSession {
        return Ok(id);
    }
    if case == Q::DwmToolFailed(3) {
        failure(id).write(wire)?;
        return Ok(id + 1);
    }
    let engine = match case {
        Q::DwmZero => Some(0),
        Q::DwmMissing => None,
        _ => Some(20),
    };
    reply(
        wire,
        id,
        json!({
            "at":stamp(boot, 30),"device_instance":"PCI","driver_version":"1.0.0.0","problem_code":0,
            "dwm":[{"dwm":dwm,"modules":[{"path":UMD,"sha256":DIGEST}],
                    "adapters":{"5":{"committed":10,"engine_time":engine},"6":{"committed":11,"engine_time":21}}}],
            "application_faults":[],"system_faults":[],"live_kernel_reports":[]
        }),
    );
    if case == Q::DwmToolFailed(4) {
        failure(id + 1).write(wire)?;
        return Ok(id + 2);
    }
    reply(
        wire,
        id + 1,
        json!({"adapters":[
            {"instance_id":"pci","luid":"00000000:00000005","luid_error":null},
            {"instance_id":"other","luid":"00000000:00000006","luid_error":null}
        ]}),
    );
    Ok(id + 2)
}

#[test]
fn dwm_soak_ordinary_manifest_dispatch() {
    for (case, status, test, collector) in [
        (Q::DwmPass, Status::Pass, TestStatus::Pass, Some("pass")),
        (Q::DwmZero, Status::Fail, TestStatus::Fail, Some("fail")),
        (Q::DwmMissing, Status::Infra, TestStatus::Infra, Some("infra")),
        (Q::DwmWrongBoot, Status::Infra, TestStatus::Infra, Some("infra")),
        (Q::DwmWrongSession, Status::Infra, TestStatus::Infra, Some("infra")),
    ] {
        let mut calls = NORMAL.to_vec();
        calls[12] = "desktop";
        if case == Q::DwmWrongSession {
            calls.splice(14..14, ["exec", "dwm-logon", "desktop", "dwm-shell"]);
        } else if case != Q::DwmWrongBoot {
            calls.splice(
                14..14,
                [
                    "exec",
                    "dwm-logon",
                    "desktop",
                    "dwm-shell",
                    "desktop",
                    "dwm-end",
                    "adapters",
                ],
            );
        }
        let doc = check_run(
            Case::Qualification(case),
            status,
            test,
            &[],
            &calls,
            ("b0003", true, None),
        );
        let run = doc.run_block().unwrap();
        assert_eq!(run.tests[0].attempt, 1);
        assert!(run.cold);
        if let Some(expected) = collector {
            let item = &run.collectors[0];
            assert_eq!(item.name, "dwm_soak");
            assert_eq!(item.status, expected);
            assert_eq!(
                item.outputs,
                [
                    format!("evidence/collectors/dwm_soak/{TEST}.json"),
                    format!("evidence/tests/{TEST}/qualification/dwm-soak.json")
                ]
            );
        } else {
            assert!(run.collectors.is_empty());
        }
    }
}

#[test]
fn dwm_failed_step_publishes_partial_bracket_and_refusal() {
    let calls_by_step = [
        "exec",
        "dwm-logon",
        "desktop",
        "dwm-shell",
        "desktop",
        "dwm-end",
        "adapters",
    ];
    for (index, step) in [
        "boot-time sample",
        "logon sample",
        "DwmShell",
        "DwmEnd",
        "adapter inventory",
    ]
    .into_iter()
    .enumerate()
    {
        with_run_state(|state| {
            let mut calls = NORMAL.to_vec();
            calls[12] = "desktop";
            calls.splice(14..14, calls_by_step[..[0, 2, 4, 6, 7][index]].iter().copied());
            let doc = check_run_in_state(
                state,
                Case::Qualification(Q::DwmToolFailed(index)),
                Status::Infra,
                TestStatus::Infra,
                &[],
                &calls,
                ("b0003", true, None),
            );
            let read = |path: &str| {
                crate::job::read_json::<Value>(&state.path(format!("runs/{}/evidence/{path}", doc.job_id)).unwrap())
                    .unwrap()
                    .unwrap()
            };
            let report = read(&format!("tests/{TEST}/qualification.json"));
            let judgment = &report["judgment"];
            assert_eq!(judgment["outcome"], "infra");
            assert_eq!(
                judgment["reason"],
                format!("{step}: ToolFailed (exit code 17, 0x00000011): no diagnostic output")
            );
            assert_eq!(judgment["detail"]["step"], step);
            assert_eq!(judgment["detail"]["exit_code"], 17);
            let capture = read(&format!("tests/{TEST}/qualification/dwm-soak.json"));
            assert_eq!(&capture["acquisition_error"], judgment);
            for (position, key) in ["boot_start", "logon", "steps", "end"].into_iter().enumerate() {
                assert_eq!(capture["receipt"][key].is_null(), position >= index, "{step}: {key}");
            }
            let collector = read(&format!("collectors/dwm_soak/{TEST}.json"));
            assert_eq!(&collector["judgment"], judgment);
        });
    }
}

#[test]
fn registered_paint_uses_wire_preflight_before_exec() {
    for case in [
        Q::PaintPass,
        Q::PaintExplicit,
        Q::PaintWrongHash,
        Q::PaintWrongDisplay,
        Q::PaintBadWatchdog,
    ] {
        let ops: &[&str] = match case {
            Q::PaintPass | Q::PaintExplicit => &[
                "desktop", "hash", "desktop", "cleanup", "exec", "cleanup", "get", "cleanup", "cleanup", "cleanup",
            ],
            Q::PaintWrongHash => &["desktop", "hash"],
            Q::PaintWrongDisplay => &["desktop", "hash", "desktop"],
            _ => &["desktop"],
        };
        let mut calls = NORMAL.to_vec();
        calls.splice(12..14, ops.iter().copied());
        let (status, test) = if matches!(case, Q::PaintPass | Q::PaintExplicit) {
            (Status::Pass, TestStatus::Pass)
        } else {
            (Status::Infra, TestStatus::Infra)
        };
        check_run(
            Case::Qualification(case),
            status,
            test,
            &[],
            &calls,
            ("b0003", true, None),
        );
    }
}

#[test]
fn registered_paint_fail_is_retained_and_later_tests_run() {
    with_run_state(|state| {
        let mut calls = NORMAL.to_vec();
        calls.splice(
            12..14,
            [
                "desktop", "hash", "desktop", "cleanup", "exec", "cleanup", "get", "desktop", "hash", "desktop",
                "cleanup", "exec", "cleanup", "get", "cleanup", "cleanup", "cleanup",
            ],
        );
        let result = check_run_in_state(
            state,
            Case::Qualification(Q::PaintFail),
            Status::Fail,
            TestStatus::Fail,
            &[],
            &calls,
            ("b0003", true, None),
        );
        let run = result.run_block().unwrap();
        assert!(run.quarantine.is_none());
        assert_eq!(run.tests[1].name, "paint-followup");
        assert_eq!(run.tests[1].status, TestStatus::Pass);
        assert_eq!(
            crate::job::paint_disposition(state, &result.job_id).unwrap(),
            crate::paint::Disposition::Retained
        );
        let slot = crate::job::read_json::<Value>(&state.path("state/slots/c01.json").unwrap())
            .unwrap()
            .unwrap();
        assert_ne!(slot["state"], "quarantined");
    });
}

#[test]
fn registered_paint_unconfirmed_is_kept_with_job_id() {
    check_run(
        Case::Qualification(Q::PaintUnconfirmed),
        Status::Infra,
        TestStatus::Infra,
        &[],
        &[],
        ("b0003", true, None),
    );
}

#[test]
fn registered_paint_prelaunch_refusal_is_infra() {
    let mut calls = NORMAL.to_vec();
    calls.splice(
        12..14,
        ["desktop", "hash", "desktop", "cleanup", "exec", "cleanup", "cleanup"],
    );
    check_run(
        Case::Qualification(Q::PaintPrelaunch),
        Status::Infra,
        TestStatus::Infra,
        &[],
        &calls,
        ("b0003", true, None),
    );
}

#[test]
fn registered_paint_runs_manifest_soak_before_exec() {
    let mut calls = NORMAL.to_vec();
    calls.splice(
        12..14,
        [
            "desktop", "hash", "desktop", "cleanup", "exec", "cleanup", "get", "cleanup", "cleanup", "cleanup",
        ],
    );
    let result = check_run(
        Case::Qualification(Q::PaintSoak),
        Status::Pass,
        TestStatus::Pass,
        &[],
        &calls,
        ("b0003", true, None),
    );
    let steps = &result.timings.steps;
    let soak = steps
        .iter()
        .position(|step| step.name == "soak:1")
        .expect("registered paint skipped its manifest soak step");
    let precondition = steps.iter().position(|step| step.name == "precondition").unwrap();
    assert!(soak < precondition);
    assert!(steps[soak].duration_ms >= 1_000);
}

const NORMAL: &[&str] = &[
    "artifact",
    "prepare",
    "Start",
    "InsertMedia",
    "hello",
    "install",
    "EjectMedia",
    "Stop",
    "Start",
    "hello",
    "driver_files",
    "hash",
    "adapters",
    "exec",
    "ringlog",
    "eventlog",
    "Stop",
    "PullEvidence",
];

#[test]
fn driver_code0_uses_bound_adapter_and_records_identity() {
    with_run_state(|state| {
        let result = check_run_in_state(
            state,
            Case::Pass,
            Status::Pass,
            TestStatus::Pass,
            &[],
            NORMAL,
            ("b0003", true, None),
        );
        assert_driver_precondition_evidence(state, &result, 0);
    });
}

#[test]
fn driver_code0_reports_problem_on_bound_adapter() {
    with_run_state(|state| {
        let calls: Vec<_> = NORMAL.iter().copied().filter(|op| *op != "exec").collect();
        let result = check_run_in_state(
            state,
            Case::DriverProblem,
            Status::Infra,
            TestStatus::Infra,
            &["runner-lost"],
            &calls,
            ("b0003", true, None),
        );
        assert_driver_precondition_evidence(state, &result, 43);
        assert!(result.infra_events.iter().any(|event| {
            event.step == "precondition" && event.detail["message"].as_str().unwrap().contains("problem_code 43")
        }));
    });
}

#[test]
fn driver_code0_rejects_inventory_without_bound_adapter() {
    let calls: Vec<_> = NORMAL.iter().copied().filter(|op| *op != "exec").collect();
    let result = check_run(
        Case::DriverMissing,
        Status::Infra,
        TestStatus::Infra,
        &["runner-lost"],
        &calls,
        ("b0003", true, None),
    );
    assert!(result.infra_events.iter().any(|event| {
        event.step == "precondition"
            && event.detail["message"]
                .as_str()
                .unwrap()
                .contains("adapter PCI not found")
    }));
}

fn assert_driver_precondition_evidence(state: &State, result: &Document, code: u32) {
    let path = format!("evidence/tests/{TEST}/precondition.json");
    assert!(result.evidence.iter().any(|item| item.path == path));
    assert!(result.run_block().unwrap().tests[0].evidence.contains(&path));
    let bytes = fs::read(state.path(format!("runs/{}/{path}", result.job_id)).unwrap()).unwrap();
    let observed: Value = serde_json::from_slice(&bytes).unwrap();
    assert_eq!(
        observed,
        json!({"instance_id":"pci","luid":"00000000:00000005","problem_code":code})
    );
}

#[test]
fn runner_hello_survives_screenshot_failure_and_final_stop() {
    with_run_state(|state| {
        let mut calls = NORMAL.to_vec();
        calls.insert(calls.len() - 2, "screenshot");
        let result = check_run_in_state(
            state,
            Case::ScreenshotFailed,
            Status::Infra,
            TestStatus::Pass,
            &["runner-lost"],
            &calls,
            ("b0003", true, None),
        );
        let relative = "evidence/guest/runner.jsonl";
        assert!(
            result
                .evidence
                .iter()
                .any(|entry| entry.path == relative && entry.kind == "log")
        );
        let path = state.path(format!("runs/{}/{relative}", result.job_id)).unwrap();
        let log: Value = serde_json::from_slice(&fs::read(path).unwrap()).unwrap();
        assert_eq!(log["hello"]["boot_id"], format!("{:032x}", 1));
        assert_eq!(log["hello"]["runner_sha256"], DIGEST);
        assert!(
            result
                .infra_events
                .iter()
                .any(|event| event.step == "guest-evidence" && event.detail["message"] == "screenshot refused")
        );
    });
}

#[test]
fn transfer_rejects_artifact_member_with_wrong_digest() {
    with_run_state(|state| {
        let package = Path::new("artifacts/test/package");
        let member = "osvgpu-wddm.inf";
        state.write(package.join(member), b"tampered").unwrap();
        let error = crate::artifact::transfer_bytes(state, package, member, Some(8), Some(DIGEST)).unwrap_err();
        assert!(error.to_string().contains("artifact digest mismatch"));
    });
}

#[test]
fn stages_published_package_and_selected_test_on_cold_and_restored_paths() {
    let cache = Mutex::new([snapshot_key(DIGEST, "b0003").unwrap()].into());
    let mut cold_calls = NORMAL.to_vec();
    cold_calls.insert(2, "reset");
    let install = cold_calls.iter().position(|op| *op == "install").unwrap();
    cold_calls.splice(install..install, ["put"; STAGED_FILES.len() + 2]);
    check_run(
        Case::Staging,
        Status::Pass,
        TestStatus::Pass,
        &[],
        &cold_calls,
        ("b0003", true, Some(&cache)),
    );
    let mut warm_calls = vec!["artifact", "prepare", "restore", "Start", "hello"];
    warm_calls.extend(["put"; STAGED_FILES.len() + 2]);
    warm_calls.extend([
        "driver_files",
        "hash",
        "adapters",
        "exec",
        "ringlog",
        "eventlog",
        "Stop",
        "PullEvidence",
    ]);
    let warm = check_run(
        Case::Staging,
        Status::Pass,
        TestStatus::Pass,
        &[],
        &warm_calls,
        ("b0003", false, Some(&cache)),
    );
    assert!(warm.run_block().unwrap().snapshot.unwrap().used);
    let binding = warm.binding_block().unwrap();
    let support = binding
        .binaries
        .iter()
        .find(|row| row.role == result::BinaryRole::SupportFile)
        .unwrap();
    assert_eq!(
        support.guest_path.as_deref(),
        Some(stage_path(&warm.job_id, SUPPORT).as_str())
    );
    assert_eq!(support.expected_sha256, crate::sha256(staged_bytes(SUPPORT)).unwrap());
    assert!(support.r#match);
}

#[test]
fn rejects_missing_support_file_before_guest_preparation() {
    let result = check_run(
        Case::MissingSupport,
        Status::Infra,
        TestStatus::NotRun,
        &[],
        &["artifact"],
        ("b0003", false, None),
    );
    assert!(result.summary.contains(SUPPORT), "{}", result.summary);
}

#[test]
fn rejects_support_hash_mismatch_before_exec() {
    let cache = Mutex::new([snapshot_key(DIGEST, "b0003").unwrap()].into());
    let mut calls = vec!["artifact", "prepare", "restore", "Start", "hello"];
    calls.extend(["put"; STAGED_FILES.len() + 2]);
    calls.extend(["driver_files", "hash", "ringlog", "Stop", "PullEvidence"]);
    let result = check_run(
        Case::SupportMismatch,
        Status::Invalid,
        TestStatus::NotRun,
        &[],
        &calls,
        ("b0003", false, Some(&cache)),
    );
    let binding = result.binding_block().unwrap();
    let support = binding
        .binaries
        .iter()
        .find(|row| row.role == result::BinaryRole::SupportFile)
        .unwrap();
    assert_eq!(support.sha256.as_deref(), Some("f".repeat(64).as_str()));
    assert!(!support.r#match);
    assert!(
        binding
            .binaries
            .iter()
            .filter(|row| row.role != result::BinaryRole::SupportFile)
            .all(|row| row.r#match)
    );
}

#[test]
fn cold_run_attaches_at_install_hello_and_ejects_before_restart() {
    check_run(
        Case::Pass,
        Status::Pass,
        TestStatus::Pass,
        &[],
        NORMAL,
        ("b0003", true, None),
    );
}

#[test]
fn media_failures_retry_eject_and_the_next_lease_resets_before_reuse() {
    for (case, expected) in [
        (
            Case::MediaInsertReplyLost,
            &[
                "artifact",
                "prepare",
                "Start",
                "InsertMedia",
                "EjectMedia",
                "Stop",
                "PullEvidence",
            ][..],
        ),
        (
            Case::MediaEjectFailed,
            &[
                "artifact",
                "prepare",
                "Start",
                "InsertMedia",
                "hello",
                "install",
                "EjectMedia",
                "EjectMedia",
                "Stop",
                "PullEvidence",
            ][..],
        ),
    ] {
        with_run_state(|state| {
            check_run_in_state(
                state,
                case,
                Status::Infra,
                TestStatus::NotRun,
                &["host-command-failed"],
                expected,
                ("b0003", true, None),
            );
            assert_eq!(
                state.path("fake-live-tray").unwrap().exists(),
                case == Case::MediaEjectFailed
            );
            let cache = Mutex::new(BTreeSet::from([snapshot_key(DIGEST, "b0003").unwrap()]));
            let mut next = NORMAL.to_vec();
            next.splice(2..2, ["reset"]);
            next.splice(13..13, ["Stop", "snapshot-create", "Start", "hello"]);
            check_run_in_state(
                state,
                Case::MediaReuse,
                Status::Pass,
                TestStatus::Pass,
                &[],
                &next,
                ("b0003", false, Some(&cache)),
            );
        });
    }
}

#[test]
fn snapshot_and_restart_dispatch_through_job_start() {
    let cache = Mutex::new(BTreeSet::new());
    let mut calls = NORMAL.to_vec();
    calls.insert(8, "restart-start");
    calls.splice(13..13, ["Stop", "snapshot-create", "snapshot-start", "Start", "hello"]);
    calls.insert(2, "reset");
    check_run(
        Case::StartRouting,
        Status::Pass,
        TestStatus::Pass,
        &[],
        &calls,
        ("b0003", false, Some(&cache)),
    );
}

#[test]
fn snapshot_reuse_skips_install_and_preserves_verdict() {
    let cache = Mutex::new(BTreeSet::new());
    let mut first_calls = NORMAL.to_vec();
    first_calls.splice(2..2, ["reset"]);
    first_calls.splice(13..13, ["Stop", "snapshot-create", "Start", "hello"]);
    let run = |base, cold, calls: &[&str]| {
        check_run(
            Case::Pass,
            Status::Pass,
            TestStatus::Pass,
            &[],
            calls,
            (base, cold, Some(&cache)),
        )
    };
    let first = run("b0003", false, &first_calls);
    let warm = run(
        "b0003",
        false,
        &[
            "artifact",
            "prepare",
            "restore",
            "Start",
            "hello",
            "driver_files",
            "hash",
            "adapters",
            "exec",
            "ringlog",
            "eventlog",
            "Stop",
            "PullEvidence",
        ],
    );
    let mut cold_calls = NORMAL.to_vec();
    cold_calls.insert(2, "reset");
    let cold = run("b0003", true, &cold_calls);
    let other = run("b0004", false, &first_calls);

    let first_snapshot = first.run_block().unwrap().snapshot.unwrap();
    let warm_snapshot = warm.run_block().unwrap().snapshot.unwrap();
    assert!(!first_snapshot.used && warm_snapshot.used);
    assert_eq!(first_snapshot.key, warm_snapshot.key);
    assert!(cold.run_block().unwrap().snapshot.is_none());
    assert_ne!(other.run_block().unwrap().snapshot.unwrap().key, first_snapshot.key);
    assert!(first.timings.steps.iter().any(|step| step.name == "snapshot-create"));
    assert!(!warm.timings.steps.iter().any(|step| matches!(
        step.name.as_str(),
        "snapshot-create" | "install" | "install-hello" | "restart-stop" | "restart-start"
    )));
    assert_eq!(
        first.block["run"]["tests"][0]["judged_lines"],
        warm.block["run"]["tests"][0]["judged_lines"]
    );
}

#[test]
fn batch_attribution_survives_the_guest_run() {
    check(Case::Batch, Status::Pass, TestStatus::Pass, &[], NORMAL);
}

#[test]
fn pass() {
    check(Case::Pass, Status::Pass, TestStatus::Pass, &[], NORMAL);
}

#[test]
fn reason14_trace_brackets_workload_and_keeps_etl_on_exec_refusal() {
    let calls: Vec<_> = NORMAL
        .iter()
        .flat_map(|op| {
            if *op == "exec" {
                vec!["trace", "exec", "trace"]
            } else {
                vec![*op]
            }
        })
        .collect();
    for refused in [false, true] {
        let status = if refused { Status::Infra } else { Status::Pass };
        let test = if refused { TestStatus::Infra } else { TestStatus::Pass };
        let result = check_run(
            Case::Reason14(refused),
            status,
            test,
            &[],
            &calls,
            ("b0003", true, None),
        );
        let relative = format!("evidence/tests/{TEST}/reason14.etl");
        let trace = result.evidence.iter().find(|row| row.path == relative).unwrap();
        assert_eq!(trace.kind, "trace");
        assert_eq!(
            trace.sha256,
            crate::sha256(b"reason14 trace fixture".as_slice()).unwrap()
        );
        assert!(result.run_block().unwrap().tests[0].evidence.contains(&relative));
    }
}

#[test]
fn fail() {
    check(Case::Fail, Status::Fail, TestStatus::Fail, &[], NORMAL);
}

#[test]
fn unavailable_board_preserves_pass_and_releases_slot() {
    check(Case::BoardUnavailable, Status::Pass, TestStatus::Pass, &[], NORMAL);
}

#[test]
fn no_post_skips_board_and_releases_slot() {
    check(Case::NoPost, Status::Pass, TestStatus::Pass, &[], NORMAL);
}

#[test]
fn failed_prepare_skips_final_stop() {
    check(
        Case::PrepareFailed,
        Status::Infra,
        TestStatus::NotRun,
        &["host-command-failed"],
        &["artifact", "prepare", "PullEvidence"],
    );
}

#[test]
fn boot_failure() {
    check(
        Case::Boot,
        Status::Infra,
        TestStatus::NotRun,
        &["host-command-failed"],
        &["artifact", "prepare", "Start", "Stop", "PullEvidence"],
    );
}

#[test]
fn failed_install_keeps_evidence_without_rebooting_or_running_the_probe() {
    check(
        Case::InstallFailed,
        Status::Infra,
        TestStatus::NotRun,
        &[],
        &[
            "artifact",
            "prepare",
            "Start",
            "InsertMedia",
            "hello",
            "install",
            "ringlog",
            "eventlog",
            "EjectMedia",
            "Stop",
            "PullEvidence",
        ],
    );
}

#[test]
fn eventlog_query_failure_preserves_run_verdict_without_publishing_evidence() {
    check(Case::EventlogQueryFailed, Status::Pass, TestStatus::Pass, &[], NORMAL);
}

#[test]
fn eventlog_digest_mismatch_preserves_run_verdict_without_publishing_evidence() {
    check(Case::EventlogBadDigest, Status::Pass, TestStatus::Pass, &[], NORMAL);
}

#[test]
fn invalid_binding() {
    let calls: Vec<_> = NORMAL
        .iter()
        .copied()
        .filter(|op| !matches!(*op, "exec" | "adapters"))
        .collect();
    check(Case::Binding, Status::Invalid, TestStatus::NotRun, &[], &calls);
}

#[test]
fn binding_requires_the_umd_registered_in_the_artifact_inf() {
    let calls: Vec<_> = NORMAL
        .iter()
        .copied()
        .filter(|op| !matches!(*op, "exec" | "adapters"))
        .collect();
    check(Case::InfBinding, Status::Invalid, TestStatus::NotRun, &[], &calls);
}

#[test]
fn binding_refuses_an_artifact_inf_with_no_registered_files() {
    let calls: Vec<_> = NORMAL
        .iter()
        .copied()
        .filter(|op| !matches!(*op, "exec" | "adapters"))
        .collect();
    check(Case::EmptyInf, Status::Infra, TestStatus::NotRun, &[], &calls);
}

#[test]
fn binding_uses_one_deadline_for_both_calls() {
    let calls: Vec<_> = NORMAL
        .iter()
        .copied()
        .filter(|op| !matches!(*op, "exec" | "adapters"))
        .collect();
    check(
        Case::BindingTimeout,
        Status::Infra,
        TestStatus::NotRun,
        &["timeout"],
        &calls,
    );
}

#[test]
fn cancel() {
    check(
        Case::Cancel,
        Status::Infra,
        TestStatus::NotRun,
        &["cancelled"],
        &[
            "artifact",
            "prepare",
            "Start",
            "InsertMedia",
            "hello",
            "install",
            "EjectMedia",
            "Stop",
            "Start",
            "Stop",
            "PullEvidence",
        ],
    );
}

#[test]
fn xid_at_restart_captures_before_destructive_lifecycle() {
    check(
        Case::XidAtRestart,
        Status::Quarantined,
        TestStatus::NotRun,
        &[],
        &[
            "artifact",
            "prepare",
            "Start",
            "InsertMedia",
            "hello",
            "install",
            "ringlog",
            "eventlog",
            "dumps",
            "PullEvidence",
        ],
    );
}

#[test]
fn xid_on_restart_runner_drop_captures_before_stop() {
    check(
        Case::XidOnRestartDrop,
        Status::Quarantined,
        TestStatus::NotRun,
        &[],
        &[
            "artifact",
            "prepare",
            "Start",
            "InsertMedia",
            "hello",
            "install",
            "incident-reconnect",
            "hello",
            "ringlog",
            "eventlog",
            "dumps",
            "get",
            "PullEvidence",
        ],
    );
}

#[test]
fn host_stop_veto_reconnects_and_captures_before_quarantine() {
    let calls = [
        &NORMAL[..NORMAL.len() - 2],
        &[
            "StopVeto",
            "incident-reconnect",
            "hello",
            "ringlog",
            "dumps",
            "get",
            "PullEvidence",
        ],
    ]
    .concat();
    check(
        Case::XidVetoAtFinalStop,
        Status::Quarantined,
        TestStatus::Pass,
        &[],
        &calls,
    );
}

#[test]
fn xid_on_final_runner_drop_captures_before_stop() {
    let calls = [
        &NORMAL[..NORMAL.len() - 2],
        &["incident-reconnect", "hello", "ringlog", "dumps", "get", "PullEvidence"],
    ]
    .concat();
    check(Case::XidOnFinalDrop, Status::Quarantined, TestStatus::Pass, &[], &calls);
}

#[test]
fn xid_on_final_runner_drop_retries_failed_eventlog() {
    let calls = [
        &NORMAL[..NORMAL.len() - 2],
        &[
            "incident-reconnect",
            "hello",
            "ringlog",
            "eventlog",
            "dumps",
            "get",
            "PullEvidence",
        ],
    ]
    .concat();
    check(
        Case::XidOnFinalDropWithEventlogTimeout,
        Status::Quarantined,
        TestStatus::Pass,
        &["timeout"],
        &calls,
    );
}

#[test]
fn xid_on_final_transport_timeout_reconnects_for_capture() {
    let calls = [
        &NORMAL[..NORMAL.len() - 2],
        &[
            "incident-reconnect",
            "hello",
            "ringlog",
            "eventlog",
            "dumps",
            "get",
            "PullEvidence",
        ],
    ]
    .concat();
    check(
        Case::XidOnFinalDropWithTransportTimeout,
        Status::Quarantined,
        TestStatus::Pass,
        &["timeout"],
        &calls,
    );
}

#[test]
fn xid_after_final_stop_quarantines_with_host_evidence_only() {
    check(
        Case::XidAfterFinalStop,
        Status::Quarantined,
        TestStatus::Pass,
        &[],
        NORMAL,
    );
}

#[test]
fn timeout() {
    check(Case::Timeout, Status::Fail, TestStatus::Fail, &["timeout"], NORMAL);
}

#[test]
fn late_cancel_preserves_test_verdict() {
    check(
        Case::LateCancel,
        Status::Infra,
        TestStatus::Pass,
        &["cancelled"],
        NORMAL,
    );
}

#[test]
fn selected_prerequisites_are_artifact_inputs_without_result_rows() {
    let source = Path::new(env!("CARGO_MANIFEST_DIR")).ancestors().nth(4).unwrap();
    let plan = plans(source, Selection::Tests("wddm-virtual-native-copy"), None, false)
        .unwrap()
        .remove("d3d12-overlap-trace")
        .unwrap();
    assert!(plan.cold);
    assert_eq!(plan.tests, ["wddm-virtual-native-copy"]);
    assert_eq!(plan.programs(), ["test_wddm_virtual_native.exe"].into());
    let reference = &plan.manifests["wddm-virtual-native-context-only"].0;
    let capture = Capture {
        stdout: b"trace GpuVaOverlapVerdictTrace=0x1
VIRTUAL_NATIVE=CONTEXT_ONLY exit=0
RESULT virtual native PASS
EXIT 0
"
        .to_vec(),
        stderr: vec![],
        exit: Some(0),
        stdout_truncated: false,
        stderr_truncated: false,
    };
    assert_eq!(judge_prerequisite(reference, &capture).status, verdict::Status::Pass);
}

#[test]
fn preflight_refuses_unreviewed_risky_tree() {
    check_refusal(true);
}

#[test]
fn pinned_artifact_without_support_file_refuses_during_preflight() {
    with_run_state(|state| {
        let source = Path::new(env!("CARGO_MANIFEST_DIR")).ancestors().nth(4).unwrap();
        let profile = "vulkan-large-framebuffer";
        let plan = plans(
            source,
            Selection::Tests("vulkan-large-framebuffer-installed"),
            None,
            false,
        )
        .unwrap()
        .remove(profile)
        .unwrap();
        let fixture = Document::decode(include_bytes!("../../../../tests/fixtures/results/run.json")).unwrap();
        let mut spec = Pending::from(&fixture);
        spec.inputs.profile = Some(profile.into());
        state
            .json(
                format!("artifacts/{DIGEST}/manifest.json"),
                &json!({
                    "schema":"rounds.artifact/1", "key":DIGEST, "key_text":"", "tree":spec.inputs.tree, "commit":null,
                    "profile":{"name":profile}, "toolchain":spec.inputs.toolchain, "recipe":1, "source_date_epoch":0,
                    "versions":{}, "files":[], "build_log":{}, "built_utc":utc_now(), "duration_ms":0
                }),
            )
            .unwrap();
        let refusal = check_pinned_artifact(state, &spec, &plan, DIGEST).unwrap_err();
        assert_eq!(refusal.code, 2);
        assert!(
            refusal.reason.contains("tests/uniform-range-fragment.spv"),
            "{}",
            refusal.reason
        );
    });
}

#[test]
fn preflight_refuses_wrong_pinned_tree() {
    check_refusal(false);
}

fn check_refusal(risky: bool) {
    const CHILD: &str = "ROUNDS_RUN_REFUSAL_INSTALLED";
    let name = if risky {
        "preflight_refuses_unreviewed_risky_tree"
    } else {
        "preflight_refuses_wrong_pinned_tree"
    };
    let root = std::env::temp_dir().join(format!("rounds-{name}-{}", std::process::id()));
    fs::create_dir_all(root.join("src/.git")).unwrap();
    let mirror = root.join("tmp/mirror/vgpu-drivers.git");
    fs::create_dir_all(&mirror).unwrap();
    let state = State::open(&root).unwrap();
    if std::env::var_os(CHILD).is_none() {
        let installed = state.tmp().join("tool/test");
        fs::create_dir_all(installed.join("config")).unwrap();
        fs::write(
            installed.join("config/risk.toml"),
            include_str!("../../../../risk.toml"),
        )
        .unwrap();
        let executable = installed.join("rounds-test");
        crate::tests::copy_executable(&std::env::current_exe().unwrap(), &executable);
        let output = std::process::Command::new(executable)
            .env(CHILD, "1")
            .args(["--exact", &format!("run::tests::{name}")])
            .output()
            .unwrap();
        fs::remove_dir_all(root).unwrap();
        assert!(output.status.success(), "{}", String::from_utf8_lossy(&output.stdout));
        return;
    }
    use crate::work::{git, git_text};
    git(&mirror, ["init", "-q"]).unwrap();
    let base = git_text(&mirror, ["write-tree"]).unwrap();
    let changed = if risky {
        "windrivers2/src/kmd/osvgpu_wddm_gpuva_host.inc"
    } else {
        "readme"
    };
    let file = mirror.join(changed);
    fs::create_dir_all(file.parent().unwrap()).unwrap();
    fs::write(file, "candidate\n").unwrap();
    git(&mirror, ["add", "--", changed]).unwrap();
    let tree = git_text(&mirror, ["write-tree"]).unwrap();

    let source = Path::new(env!("CARGO_MANIFEST_DIR")).ancestors().nth(4).unwrap();
    let plan = plans(source, Selection::Tests(TEST), None, false)
        .unwrap()
        .remove("default")
        .unwrap();
    let fixture = Document::decode(include_bytes!("../../../../tests/fixtures/results/run.json")).unwrap();
    let fake = Fake {
        state: &state,
        case: Case::Pass,
        caller: fixture.caller.clone(),
        id: fixture.job_id.clone(),
        posts: AtomicUsize::new(0),
        starts: AtomicUsize::new(0),
        connections: AtomicUsize::new(0),
        calls: Mutex::new(vec![]),
        base: "b0003",
        snapshots: None,
        restored: Default::default(),
        binding_clock: Instant::now(),
        running: AtomicBool::new(false),
        connected: AtomicBool::new(false),
        media_staged: AtomicBool::new(false),
        media_attached: AtomicBool::new(false),
        published: Arc::default(),
        binding_elapsed: AtomicUsize::new(0),
    };
    let backend = &fake;
    let dispatcher = Dispatcher {
        state: &state,
        backend: &backend,
        plan: &plan,
    };
    let mut spec = Pending::from(&fixture);
    spec.inputs.base_tree = Some(base.clone());
    spec.inputs.tree = tree;
    state.json("state/custody.json", &json!({})).unwrap();
    if !risky {
        let artifact_key = "b".repeat(64);
        state
            .json(
                format!("artifacts/{artifact_key}/manifest.json"),
                &json!({
                    "schema":"rounds.artifact/1", "key":artifact_key, "key_text":"", "tree":base, "commit":null,
                    "profile":{"name":"default"}, "toolchain":spec.inputs.toolchain, "recipe":1, "source_date_epoch":0,
                    "versions":{}, "files":[], "build_log":{}, "built_utc":utc_now(), "duration_ms":0
                }),
            )
            .unwrap();
        spec.request["artifact_key"] = json!(artifact_key);
    }
    let refusal = dispatcher.preflight(&spec).unwrap_err();
    assert_eq!(refusal.code, 2);
    let expected = if risky {
        "accepted review"
    } else {
        "differs from requested tree"
    };
    assert!(refusal.reason.contains(expected), "{}", refusal.reason);
    assert!(fake.calls.lock().unwrap().is_empty());
    assert!(!state.path("jobs").unwrap().exists());
    assert!(!state.path("state/queue").unwrap().exists());
    fs::remove_dir_all(root).unwrap();
}

#[test]
fn window_drag_checked_manifest_dispatch() {
    for (case, status, test, attempts) in [
        (Q::DragPass, Status::Pass, TestStatus::Pass, 20),
        (Q::DragFailedMove, Status::Fail, TestStatus::Fail, 20),
        (Q::DragWrongBoot, Status::Invalid, TestStatus::Invalid, 1),
        (Q::DragWrongSession, Status::Invalid, TestStatus::Invalid, 1),
    ] {
        let mut calls = NORMAL.to_vec();
        calls[12] = "desktop";
        calls.splice(13..14, ["desktop", "window-drag"].repeat(attempts));
        check_run(
            Case::Qualification(case),
            status,
            test,
            &[],
            &calls,
            ("b0003", true, None),
        );
    }
}

#[test]
fn flip_logon_checked_manifest_dispatch() {
    for (case, status, test) in [
        (Q::FlipPass, Status::Pass, TestStatus::Pass),
        (Q::FlipStaleHello, Status::Invalid, TestStatus::Invalid),
        (Q::FlipStuck, Status::Infra, TestStatus::Fail),
        (Q::FlipWrongArm, Status::Invalid, TestStatus::Invalid),
        (Q::FlipWrongRunner, Status::Invalid, TestStatus::Invalid),
        (Q::FlipWrongStamp, Status::Invalid, TestStatus::Invalid),
        (Q::FlipWrongLogon, Status::Invalid, TestStatus::Invalid),
        (Q::FlipWrongDiagnostics, Status::Invalid, TestStatus::Invalid),
        (Q::FlipWrongDevice, Status::Invalid, TestStatus::Invalid),
        (Q::FlipWrongDriver, Status::Fail, TestStatus::Fail),
    ] {
        let mut calls = NORMAL[..12].to_vec();
        calls.extend(["desktop", "desktop", "flip-arm-On"]);
        if case != Q::FlipWrongArm {
            calls.extend(["Stop", "Start", "hello"]);
            if !matches!(case, Q::FlipStaleHello | Q::FlipWrongRunner) {
                calls.extend(["desktop", "flip-logon"]);
                if !matches!(case, Q::FlipWrongLogon | Q::FlipStuck) {
                    calls.push("exec");
                    if case != Q::FlipWrongStamp {
                        calls.extend(["desktop", "flip-diagnostics"]);
                    }
                }
            }
        }
        if case == Q::FlipPass {
            calls.extend([
                "desktop",
                "flip-arm-Off",
                "Stop",
                "Start",
                "hello",
                "desktop",
                "flip-logon",
                "exec",
                "desktop",
                "flip-diagnostics",
            ]);
        }
        calls.extend_from_slice(if case == Q::FlipStuck {
            &NORMAL[14..16]
        } else {
            &NORMAL[14..]
        });
        check_run(
            Case::Qualification(case),
            status,
            test,
            &[],
            &calls,
            ("b0003", false, None),
        );
    }
}

#[test]
fn desktop_precondition_waits_for_console_umd() {
    let start = Instant::now();
    let mut calls = 0;
    assert!(
        wait_for_desktop(start + Duration::from_secs(10), |_| {
            calls += 1;
            if calls == 2 {
                assert!(start.elapsed() >= Duration::from_secs(2));
            }
            Ok(json!({
                "ready":true,"console_session":1,"dwm":[
                    {"session_id":1,"umd_loaded":calls == 2},
                    {"session_id":2,"umd_loaded":true}
                ]
            }))
        })
        .unwrap()
    );
    assert_eq!(calls, 2);
}

#[test]
fn desktop_precondition_fails_at_deadline() {
    let deadline = Instant::now() + Duration::from_millis(100);
    let mut calls = 0;
    assert!(
        !wait_for_desktop(deadline, |budget| {
            assert!((1..=100).contains(&budget));
            calls += 1;
            Ok(json!({"ready":true,"console_session":1,"dwm":[{"session_id":1,"umd_loaded":false}]}))
        })
        .unwrap()
    );
    assert!(Instant::now() >= deadline);
    assert_eq!(calls, 1);
}
