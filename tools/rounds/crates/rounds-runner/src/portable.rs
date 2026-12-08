//! Platform-independent runner operation logic.

pub mod acquisition;

use crate::{Execution, Failure, Output, Reply, Upload, arguments, bad};
use rounds_core::{
    collectors::ci_bookmark::{Bookmark, WAIT},
    png,
    runner_session::ErrorCode,
};
use serde::Deserialize;
use serde_json::{Value, json};
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant, SystemTime};

/// Retire the pending read before reporting a lost host to the session.
pub fn check_pending_read(host_connected: io::Result<bool>, cancel_and_reap: impl FnOnce()) -> io::Result<()> {
    let error = match host_connected {
        Ok(true) => return Ok(()),
        Ok(false) => io::ErrorKind::BrokenPipe.into(),
        Err(error) => error,
    };
    cancel_and_reap();
    Err(error)
}

const FILE_REPOSITORY: &str = r"c:\windows\system32\driverstore\filerepository\";

fn in_file_repository(path: &str) -> bool {
    path.to_ascii_lowercase().starts_with(FILE_REPOSITORY)
}

/// Read the package location for the published INF queried through DISM.
pub fn driver_store_inf(report: &str, bound: &str) -> Option<String> {
    use crate::adapters::field;

    if !field(report, "Published Name")?.eq_ignore_ascii_case(bound) {
        return None;
    }
    let path = field(report, "Driver Store Path")?;
    let lower = path.to_ascii_lowercase();
    let (directory, inf) = lower.strip_prefix(FILE_REPOSITORY)?.split_once('\\')?;
    if !inf.ends_with(".inf") || inf.contains(['\\', '/', ':']) {
        return None;
    }
    directory.strip_prefix(inf)?.starts_with('_').then(|| path.to_owned())
}

/// Use the bound published name to resolve a bare pnputil inventory.
pub fn driver_package_files(
    inventory: &str,
    bound: &str,
    packages: &Execution,
    find_inf: impl FnOnce(&str) -> Result<String, Failure>,
) -> Result<(String, Vec<String>), Failure> {
    use crate::adapters::field;

    let mut lines = inventory.lines();
    lines
        .find(|line| field(line, "Published Name").is_some_and(|name| name.eq_ignore_ascii_case(bound)))
        .ok_or_else(|| Failure::new(ErrorCode::NotFound, "bound package absent from pnputil inventory"))?;
    let mut in_files = false;
    let mut files = Vec::new();
    let mut bare = Vec::new();
    for line in lines.take_while(|line| field(line, "Published Name").is_none()) {
        let item = line.trim();
        let item = if let Some(value) = item.strip_prefix("Driver Files:") {
            in_files = true;
            value.trim()
        } else {
            item
        };
        if item.is_empty() && !line.trim().starts_with("Driver Files:") {
            in_files = false;
        }
        if in_file_repository(item) {
            files.push(item.to_owned());
        } else if in_files
            && !item.is_empty()
            && !item.ends_with('.')
            && !item.contains(['\\', '/', ':', '\0', '<', '>', '|', '*', '?', '"'])
        {
            bare.push(item);
        }
    }

    let full_inf = files.iter().find(|path| path.to_ascii_lowercase().ends_with(".inf"));
    let inf = match full_inf {
        Some(path) => path.clone(),
        None if !files.is_empty() || !bare.is_empty() => find_inf(bound)?,
        None => return Err(tool_failed(packages)),
    };
    let (directory, _) = inf.rsplit_once('\\').ok_or_else(|| tool_failed(packages))?;
    files.extend(bare.into_iter().map(|name| format!("{directory}\\{name}")));
    files.sort_unstable();
    Ok((inf, files))
}

pub struct ScratchFile {
    file: Option<File>,
    path: PathBuf,
}

impl Drop for ScratchFile {
    fn drop(&mut self) {
        self.file.take();
        let _ = fs::remove_file(&self.path);
    }
}

impl Read for ScratchFile {
    fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
        self.file.as_mut().unwrap().read(data)
    }
}

impl ScratchFile {
    pub fn new(path: PathBuf) -> Self {
        Self { file: None, path }
    }

    pub fn into_reply(mut self, result: Value) -> Result<Reply, Failure> {
        self.file = Some(File::open(&self.path)?);
        Ok(Reply {
            result,
            payload: Some(Box::new(self)),
        })
    }
}

pub fn scratch_result(path: PathBuf, result: Value) -> Result<Reply, Failure> {
    ScratchFile::new(path).into_reply(result)
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Eventlog {
    channel: String,
    since_utc: String,
}

/// Export the requested channel verbatim, using the lower time bound in DESIGN §9.4.
pub fn export_eventlog(
    args: Value,
    scratch_dir: &Path,
    run: impl FnOnce(&str, Vec<String>) -> Result<(), Failure>,
) -> Result<Reply, Failure> {
    let Eventlog { channel, since_utc } = arguments(args)?;
    if channel.is_empty()
        || channel.starts_with(['/', '-'])
        || !since_utc.ends_with('Z')
        || !since_utc.bytes().all(|c| c.is_ascii_digit() || b"-:TZ.".contains(&c))
    {
        return Err(bad("invalid event channel or UTC time"));
    }
    let scratch = ScratchFile::new(scratch_dir.join("events.evtx"));
    run(
        "wevtutil.exe",
        vec![
            "epl".into(),
            channel,
            scratch.path.to_string_lossy().into_owned(),
            format!("/q:*[System[TimeCreated[@SystemTime>='{since_utc}']]]"),
        ],
    )?;
    scratch.into_reply(json!({"format":"evtx"}))
}

pub fn tool_failed(output: &Execution) -> Failure {
    let bytes = if output.stderr.is_empty() {
        &output.stdout
    } else {
        &output.stderr
    };
    let mut failure = Failure::new(
        ErrorCode::ToolFailed,
        String::from_utf8_lossy(&bytes[..bytes.len().min(4096)]),
    );
    failure.detail = json!({"exit_code":output.exit_code});
    failure
}

pub const MAX_OUTPUT: usize = 64 * 1024 * 1024;

const CREATE_SUSPENDED: u32 = 0x4;
const CREATE_UNICODE_ENVIRONMENT: u32 = 0x400;
const CREATE_NO_WINDOW: u32 = 0x0800_0000;
pub const PROCESS_FLAGS: u32 = CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT;
pub const WORKER_PROCESS_FLAGS: u32 = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT;
pub const HIDDEN_PROCESS_FLAGS: u32 = WORKER_PROCESS_FLAGS | CREATE_SUSPENDED;

pub fn service_pipe_closed(result: &io::Result<()>) -> bool {
    result
        .as_ref()
        .is_err_and(|error| matches!(error.raw_os_error(), Some(109 | 233)))
}

pub fn ringlog_events(exit_code: u32, stdout: &[u8]) -> Option<u32> {
    if exit_code != 0 {
        return None;
    }
    let count = str::from_utf8(stdout).ok()?.strip_prefix("EVENTS ")?;
    let count = count.strip_suffix("\r\n").or_else(|| count.strip_suffix('\n'))?;
    if count.is_empty() || !count.bytes().all(|byte| byte.is_ascii_digit()) {
        return None;
    }
    count.parse().ok()
}

pub fn capture(mut file: impl Read, stream: u8, sink: Option<&dyn Output>) -> io::Result<(Vec<u8>, bool)> {
    let mut output = Vec::new();
    let mut buffer = [0; 65536];
    let mut sent = 0;
    let mut truncated = false;
    loop {
        let n = file.read(&mut buffer)?;
        if n == 0 {
            break;
        }
        let keep = n.min(MAX_OUTPUT - sent);
        if let Some(sink) = sink {
            if keep != 0 {
                sink.chunk(stream, &buffer[..keep])?;
            }
        } else {
            output.extend_from_slice(&buffer[..keep]);
        }
        sent += keep;
        truncated |= keep < n;
    }
    if let Some(sink) = sink {
        sink.chunk(stream, &[])?;
    }
    Ok((output, truncated))
}

pub fn as_text(data: &[u8]) -> String {
    let utf16 = data
        .as_chunks::<2>()
        .0
        .iter()
        .map(|part| u16::from_le_bytes([part[0], part[1]]))
        .collect::<Vec<_>>();
    String::from_utf16_lossy(&utf16).trim_end_matches('\0').into()
}

fn hex(data: &[u8]) -> String {
    use std::fmt::Write as _;
    let mut output = String::with_capacity(data.len() * 2);
    for byte in data {
        write!(output, "{byte:02x}").unwrap();
    }
    output
}

pub fn registry_qword(kind: u32, bytes: Vec<u8>) -> io::Result<u64> {
    if kind != 11 {
        return Err(io::Error::other("expected REG_QWORD"));
    }
    let bytes = bytes
        .try_into()
        .map_err(|_| io::Error::other("invalid REG_QWORD size"))?;
    Ok(u64::from_le_bytes(bytes))
}

pub fn registry_value(kind: u32, bytes: Vec<u8>) -> io::Result<(String, Value)> {
    let result = match kind {
        1 => ("REG_SZ".into(), json!(as_text(&bytes))),
        2 => ("REG_EXPAND_SZ".into(), json!(as_text(&bytes))),
        4 => (
            "REG_DWORD".into(),
            json!(u32::from_le_bytes(
                bytes
                    .try_into()
                    .map_err(|_| io::Error::other("invalid REG_DWORD size"))?
            )),
        ),
        7 => {
            let text = as_text(&bytes);
            let values = if text.is_empty() {
                Vec::new()
            } else {
                text.split('\0').collect::<Vec<_>>()
            };
            ("REG_MULTI_SZ".into(), json!(values))
        }
        11 => ("REG_QWORD".into(), json!(registry_qword(kind, bytes)?.to_string())),
        0 => ("REG_NONE".into(), json!(hex(&bytes))),
        3 => ("REG_BINARY".into(), json!(hex(&bytes))),
        n => (format!("REG_{n}"), json!(hex(&bytes))),
    };
    Ok(result)
}

pub trait BootIdStore {
    fn load(&self) -> io::Result<Option<(u32, Vec<u8>)>>;
    fn generate(&self) -> io::Result<[u8; 16]>;
    fn save(&mut self, id: &str) -> io::Result<()>;
}

pub fn boot_id(store: &mut impl BootIdStore) -> io::Result<String> {
    if let Some((1, bytes)) = store.load()? {
        let id = as_text(&bytes);
        if id.len() == 32 && id.bytes().all(|c| c.is_ascii_digit() || (b'a'..=b'f').contains(&c)) {
            return Ok(id);
        }
    }
    let id = hex(&store.generate()?);
    store.save(&id)?;
    Ok(id)
}

pub fn screenshot_error(code: u32, stderr: &str) -> Failure {
    let fields = stderr.split_whitespace().collect::<Vec<_>>();
    let (code, detail) = match (code, fields.as_slice()) {
        (3, ["SIZE", w, h]) => {
            let width = w.parse::<u32>().ok();
            let height = h.parse::<u32>().ok();
            let png_bytes = width.zip(height).and_then(|(w, h)| png::encoded_len(w, h));
            (
                ErrorCode::TooLarge,
                json!({"width":width,"height":height,"png_bytes":png_bytes}),
            )
        }
        (4, ["FAIL", function, error]) => (
            ErrorCode::Io,
            json!({"function":function,"win32_error":error.parse::<u32>().ok()}),
        ),
        (code, _) => (ErrorCode::Internal, json!({"helper_exit":code,"stderr":stderr})),
    };
    Failure {
        code,
        message: "console screenshot helper failed".into(),
        detail,
    }
}

pub struct Partial {
    file: Option<File>,
    staging: PathBuf,
    destination: PathBuf,
    replace: fn(&Path, &Path) -> io::Result<()>,
}

impl Drop for Partial {
    fn drop(&mut self) {
        self.file.take();
        let _ = fs::remove_file(&self.staging);
    }
}

impl Write for Partial {
    fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
        self.file.as_mut().unwrap().write(bytes)
    }

    fn flush(&mut self) -> io::Result<()> {
        self.file.as_mut().unwrap().flush()
    }
}

impl Upload for Partial {
    fn commit(mut self: Box<Self>) -> Result<(), Failure> {
        let file = self.file.take().unwrap();
        file.sync_all()?;
        drop(file);
        (self.replace)(&self.staging, &self.destination)?;
        Ok(())
    }
}

impl Partial {
    pub fn open(destination: PathBuf, replace: fn(&Path, &Path) -> io::Result<()>) -> io::Result<Self> {
        fs::create_dir_all(destination.parent().unwrap())?;
        let mut staging = destination.as_os_str().to_os_string();
        staging.push(".rounds-partial");
        let staging = PathBuf::from(staging);
        // Unlink stale staging rather than truncating a path that could refer
        // to an unrelated file. A single session owns the destination.
        remove_file_if_present(&staging)?;
        let file = OpenOptions::new().write(true).create_new(true).open(&staging)?;
        Ok(Self {
            file: Some(file),
            staging,
            destination,
            replace,
        })
    }
}

fn remove_file_if_present(path: &Path) -> io::Result<()> {
    match fs::remove_file(path) {
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(()),
        result => result,
    }
}

pub fn verifier_query(raw: &str, raw_sha256: String) -> io::Result<Value> {
    let flags = match crate::adapters::field(raw, "Verifier Flags") {
        Some(flags) => flags
            .strip_prefix("0x")
            .and_then(|n| u32::from_str_radix(n.trim(), 16).ok())
            .ok_or_else(|| io::Error::other("invalid Verifier Flags"))?,
        None => 0,
    };
    let drivers: Vec<_> = raw
        .lines()
        .skip_while(|line| !line.trim().eq_ignore_ascii_case("Verified Drivers:"))
        .skip(1)
        .map(str::trim)
        .take_while(|line| !line.is_empty())
        .map(str::to_lowercase)
        .collect();
    Ok(json!({"flags":format!("0x{flags:08x}"),"drivers":drivers,"raw_sha256":raw_sha256}))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn pnp_output() -> Execution {
        Execution {
            pid: None,
            exit_code: 0,
            watchdog_expired: false,
            stdout: Vec::new(),
            stderr: Vec::new(),
            stdout_truncated: false,
            stderr_truncated: false,
        }
    }

    #[test]
    fn driver_files_resolve_recorded_bare_names_for_bound_package() {
        let listing = include_str!("../../../tests/fixtures/guest/pnputil-driver-files-c04.txt");
        let output = pnp_output();
        let folder = r"C:\Windows\System32\DriverStore\FileRepository\osvgpu-wddm.inf_amd64_a001";
        let expected_inf = format!(r"{folder}\osvgpu-wddm.inf");
        let (inf, files) = driver_package_files(listing, "oem5.inf", &output, |bound| {
            assert_eq!(bound, "oem5.inf");
            let reply = format!("Published Name : {bound}\r\nDriver Store Path : {expected_inf}\r\n");
            assert!(driver_store_inf(&reply, "oem4.inf").is_none());
            Ok(driver_store_inf(&reply, bound).unwrap())
        })
        .unwrap();
        assert_eq!(inf, expected_inf);
        assert_eq!(
            files,
            [
                "osvgpu-shader-compiler.dll",
                "osvgpu-vulkan-icd.dll",
                "osvgpu-vulkan-x64.json",
                "osvgpu-wddm-umd.dll",
                "osvgpu-wddm.sys",
            ]
            .map(|name| format!(r"{folder}\{name}"))
        );
    }

    #[test]
    fn driver_files_replay_b0016_capture() {
        let listing = include_str!("../../../tests/fixtures/guest/driver-files-b0016/pnputil-enum-drivers-files.txt");
        let probe = include_str!("../../../tests/fixtures/guest/driver-files-b0016/probe-driverfiles.txt");
        let bound = crate::adapters::field(probe, "Driver Name").unwrap();
        assert_eq!(bound, "oem5.inf");
        let output = Execution {
            stdout: listing.as_bytes().to_vec(),
            ..pnp_output()
        };
        let (inf, files) = driver_package_files(listing, bound, &output, |published| {
            assert_eq!(published, bound);
            Ok(driver_store_inf(probe, published).expect("DISM should resolve the bound package"))
        })
        .unwrap();

        let directory = r"C:\Windows\System32\DriverStore\FileRepository\osvgpu-wddm.inf_amd64_b5fee9233548fbc8";
        assert_eq!(inf, format!(r"{directory}\osvgpu-wddm.inf"));
        assert_eq!(
            files,
            [
                "libgcc_s_seh-1.dll",
                "libvkd3d-shader-1.dll",
                "libwinpthread-1.dll",
                "osvgpu-compiler-notices.txt",
                "osvgpu-shader-compiler.dll",
                "osvgpu-vulkan-icd.dll",
                "osvgpu-vulkan-x64.json",
                "osvgpu-wddm-umd.dll",
                "osvgpu-wddm.sys",
            ]
            .map(|name| format!(r"{directory}\{name}"))
        );
    }

    #[test]
    fn driver_files_keep_full_paths_without_dism() {
        let root = r"C:\Windows\System32\DriverStore\FileRepository\osvgpu-wddm.inf_amd64_a001";
        let inf = format!(r"{root}\osvgpu-wddm.inf");
        let dll = format!(r"{root}\subdir\osvgpu-wddm-umd.dll");
        let listing =
            format!("Published Name: oem5.inf\r\nDriver Files: {inf}\r\n    {dll}\r\nPublished Name: oem4.inf\r\n");
        let (found, files) = driver_package_files(&listing, "oem5.inf", &pnp_output(), |_| {
            panic!("full-path package must not require DISM");
        })
        .unwrap();
        assert_eq!(found, inf);
        assert_eq!(files, [inf, dll]);
    }

    const SINCE: &str = "2026-01-02T03:04:05.0000000Z";
    const PNP_CHANNEL: &str = "Microsoft-Windows-Kernel-PnP/Configuration";

    fn eventlog_scratch(case: &str) -> PathBuf {
        let path = std::env::temp_dir().join(format!("rounds-eventlog-{}-{case}", std::process::id()));
        fs::create_dir(&path).unwrap();
        path
    }

    #[test]
    fn eventlog_exports_requested_channel_since_inclusive_and_streams_receipt() {
        let scratch = eventlog_scratch("ok");
        let file = scratch.join("events.evtx");
        for (channel, payload) in [(PNP_CHANNEL, b"mock configuration data".as_slice()), ("System", b"")] {
            let reply = export_eventlog(
                json!({"channel":channel,"since_utc":SINCE}),
                &scratch,
                |program, args| {
                    assert_eq!(program, "wevtutil.exe");
                    assert_eq!(
                        args,
                        [
                            "epl",
                            channel,
                            file.to_str().unwrap(),
                            "/q:*[System[TimeCreated[@SystemTime>='2026-01-02T03:04:05.0000000Z']]]",
                        ]
                    );
                    fs::write(&file, payload)?;
                    Ok(())
                },
            )
            .unwrap();
            let mut wire = Vec::new();
            let receipt = crate::send_reply(
                &mut wire,
                1,
                reply,
                std::time::Instant::now(),
                std::time::Duration::from_secs(5),
            )
            .unwrap()
            .unwrap();
            use sha2::{Digest, Sha256};
            assert_eq!(
                receipt,
                json!({"format":"evtx","bytes":payload.len(),"sha256":format!("{:x}", Sha256::digest(payload))})
            );
            assert!(!file.exists());
        }
        fs::remove_dir(&scratch).unwrap();
    }

    #[test]
    fn eventlog_query_failure_preserves_diagnostic_and_discards_partial_file() {
        let scratch = eventlog_scratch("query");
        let file = scratch.join("events.evtx");
        let failure = export_eventlog(json!({"channel":PNP_CHANNEL,"since_utc":SINCE}), &scratch, |_, _| {
            fs::write(&file, b"partial export")?;
            let mut error = Failure::new(ErrorCode::ToolFailed, "query denied");
            error.detail = json!({"exit_code":5});
            Err(error)
        })
        .err()
        .expect("an exporter failure cannot produce a receipt");
        assert_eq!(failure.code, ErrorCode::ToolFailed);
        assert_eq!(failure.message, "query denied");
        assert_eq!(failure.detail, json!({"exit_code":5}));
        assert!(!file.exists(), "a partial EVTX must not block a subsequent export");
        fs::remove_dir(&scratch).unwrap();
    }

    #[test]
    fn eventlog_rejects_invalid_request_without_running_exporter() {
        for args in [
            json!({"channel":"/option","since_utc":SINCE}),
            json!({"channel":"System","since_utc":"' or @SystemTime > 'Z"}),
            json!({"channel":"System","since_utc":SINCE,"instance_id":"unexpected"}),
        ] {
            let failure = export_eventlog(args, Path::new("unused"), |_, _| {
                panic!("invalid request reached exporter")
            })
            .err()
            .expect("invalid eventlog request");
            assert_eq!(failure.code, ErrorCode::BadRequest);
        }
    }

    #[test]
    fn eventlog_success_without_export_returns_error() {
        let scratch = eventlog_scratch("missing");
        let failure = export_eventlog(json!({"channel":"System","since_utc":SINCE}), &scratch, |_, _| Ok(()))
            .err()
            .expect("a missing export cannot produce a receipt");
        assert_eq!(failure.code, ErrorCode::NotFound);
        fs::remove_dir(&scratch).unwrap();
    }

    use std::io::Cursor;
    use std::sync::Mutex;

    fn utf16(text: &str) -> Vec<u8> {
        text.encode_utf16().flat_map(u16::to_le_bytes).collect()
    }

    #[test]
    fn service_pipe_disconnect_codes() {
        for code in [109, 233] {
            assert!(service_pipe_closed(&Err(io::Error::from_raw_os_error(code))), "{code}");
        }
        assert!(!service_pipe_closed(&Ok(())));
        assert!(!service_pipe_closed(&Err(io::Error::from_raw_os_error(5))));
    }

    #[test]
    fn worker_flags_match_unicode_environment_block() {
        assert_eq!(WORKER_PROCESS_FLAGS, 0x0800_0400);
    }

    #[test]
    fn hidden_process_creation_flags() {
        assert_eq!(HIDDEN_PROCESS_FLAGS, 0x0800_0404);
    }

    #[test]
    fn registry_type_encodings() {
        for (kind, bytes, name, value) in [
            (0, vec![0, 255], "REG_NONE", json!("00ff")),
            (1, utf16("name\0"), "REG_SZ", json!("name")),
            (2, utf16("%TEMP%\0"), "REG_EXPAND_SZ", json!("%TEMP%")),
            (3, vec![0, 128], "REG_BINARY", json!("0080")),
            (4, vec![1, 2, 3, 4], "REG_DWORD", json!(0x04030201)),
            (7, utf16("a\0b\0\0"), "REG_MULTI_SZ", json!(["a", "b"])),
            (7, utf16("\0\0"), "REG_MULTI_SZ", json!([])),
            (
                11,
                u64::MAX.to_le_bytes().to_vec(),
                "REG_QWORD",
                json!(u64::MAX.to_string()),
            ),
            (19, vec![254], "REG_19", json!("fe")),
        ] {
            assert_eq!(registry_value(kind, bytes).unwrap(), (name.into(), value));
        }
        assert!(registry_value(4, vec![0; 3]).is_err());
        assert!(registry_value(11, vec![0; 7]).is_err());
    }

    #[test]
    fn verifier_settings_output() {
        let raw = "Verifier Flags: 0x123\r\nVerified Drivers:\r\n OSVGPU.sys\r\n NVLDDMKM.SYS\r\n\r\nSummary";
        assert_eq!(
            verifier_query(raw, "digest".into()).unwrap(),
            json!({"flags":"0x00000123","drivers":["osvgpu.sys","nvlddmkm.sys"],"raw_sha256":"digest"})
        );
        assert_eq!(
            verifier_query("No drivers are currently verified", String::new()).unwrap()["flags"],
            "0x00000000"
        );
        assert!(verifier_query("Verifier Flags: invalid", String::new()).is_err());
    }

    #[test]
    fn screenshot_helper_exit_mapping() {
        let too_large = screenshot_error(3, "SIZE 8000 9000\r\n");
        assert_eq!(too_large.code, ErrorCode::TooLarge);
        assert_eq!(
            too_large.detail,
            json!({"width":8000,"height":9000,"png_bytes":png::encoded_len(8000,9000)})
        );
        let io = screenshot_error(4, "FAIL BitBlt 5");
        assert_eq!(io.code, ErrorCode::Io);
        assert_eq!(io.detail, json!({"function":"BitBlt","win32_error":5}));
        let internal = screenshot_error(7, "unexpected");
        assert_eq!(internal.code, ErrorCode::Internal);
        assert_eq!(internal.detail["helper_exit"], 7);
    }

    #[test]
    fn boot_identity_survives_service_restart_and_changes_after_cold_boot() {
        struct Store {
            saved: Option<(u32, Vec<u8>)>,
            random: u8,
        }
        impl BootIdStore for Store {
            fn load(&self) -> io::Result<Option<(u32, Vec<u8>)>> {
                Ok(self.saved.clone())
            }
            fn generate(&self) -> io::Result<[u8; 16]> {
                Ok([self.random; 16])
            }
            fn save(&mut self, id: &str) -> io::Result<()> {
                self.saved = Some((1, utf16(id)));
                Ok(())
            }
        }
        let mut store = Store {
            saved: Some((1, utf16("invalid"))),
            random: 0x1f,
        };
        assert_eq!(boot_id(&mut store).unwrap(), "1f".repeat(16));
        store.random = 0xaa;
        assert_eq!(boot_id(&mut store).unwrap(), "1f".repeat(16));
        store.saved = None;
        assert_eq!(boot_id(&mut store).unwrap(), "aa".repeat(16));
    }

    #[test]
    fn output_cap_drains_both_streams_and_emits_end_frames() {
        #[derive(Default)]
        struct Sink(Mutex<(usize, usize)>);
        impl Output for Sink {
            fn chunk(&self, stream: u8, bytes: &[u8]) -> io::Result<()> {
                let mut seen = self.0.lock().unwrap();
                assert!((1..=2).contains(&stream));
                seen.0 += bytes.len();
                seen.1 += usize::from(bytes.is_empty());
                Ok(())
            }
            fn failed(&self) -> bool {
                false
            }
        }
        for (stream, size, truncated) in [(1, MAX_OUTPUT, false), (2, MAX_OUTPUT + 1, true)] {
            let sink = Sink::default();
            let mut source = io::repeat(0).take(size as u64);
            assert_eq!(
                capture(&mut source, stream, Some(&sink)).unwrap(),
                (Vec::new(), truncated)
            );
            assert_eq!(source.limit(), 0);
            assert_eq!(sink.0.into_inner().unwrap(), (MAX_OUTPUT, 1));
        }
        assert_eq!(capture(Cursor::new(b"abc"), 2, None).unwrap(), (b"abc".to_vec(), false));
    }

    #[test]
    fn stale_partial_can_be_replaced_and_cancelled_without_touching_target() {
        let dir = std::env::temp_dir().join(format!("rounds-partial-{}", std::process::id()));
        fs::create_dir(&dir).unwrap();
        let target = dir.join("target");
        let staging = dir.join("target.rounds-partial");
        fs::write(&target, b"old").unwrap();
        fs::write(&staging, b"stale").unwrap();
        let replace = |from: &Path, to: &Path| fs::rename(from, to);
        let mut partial = Partial::open(target.clone(), replace).unwrap();
        partial.write_all(b"cancelled").unwrap();
        drop(partial);
        assert!(!staging.exists());
        assert_eq!(fs::read(&target).unwrap(), b"old");
        let mut partial = Partial::open(target.clone(), replace).unwrap();
        partial.write_all(b"new").unwrap();
        Box::new(partial).commit().unwrap();
        assert_eq!(fs::read(&target).unwrap(), b"new");
        fs::remove_dir_all(dir).unwrap();
    }
}

#[cfg(test)]
mod ringlog_tests {
    use super::ringlog_events;

    #[test]
    fn ringlog_provider_response() {
        assert_eq!(ringlog_events(0, b"EVENTS 64\r\n"), Some(64));
        assert_eq!(ringlog_events(0, b"EVENTS 0\n"), Some(0));
        assert_eq!(ringlog_events(1, b"EVENTS 64\r\n"), None);
        for malformed in [b"EVENTS 4\nextra\n".as_slice(), b"EVENTS +4\n", b"EVENTS 4294967296\n"] {
            assert_eq!(ringlog_events(0, malformed), None);
        }
    }
}

/// Poll the outer session while the worker is blocked in its own exchange.
pub fn wait_managed<T>(
    receive: &std::sync::mpsc::Receiver<T>,
    mut remaining: impl FnMut() -> Duration,
    mut host_check: impl FnMut() -> io::Result<()>,
) -> Result<T, Failure> {
    use std::sync::mpsc::RecvTimeoutError;
    loop {
        host_check()?;
        let remaining = remaining();
        if remaining.is_zero() {
            return Err(Failure::new(ErrorCode::Timeout, "managed worker request expired"));
        }
        match receive.recv_timeout(remaining.min(Duration::from_millis(20))) {
            Ok(result) => return Ok(result),
            Err(RecvTimeoutError::Disconnected) => {
                return Err(Failure::new(ErrorCode::Io, "managed worker exchange failed"));
            }
            Err(RecvTimeoutError::Timeout) => {}
        }
    }
}

pub fn managed_tree_expired(now: Instant, deadline: Instant, running: impl FnOnce() -> bool) -> bool {
    now >= deadline && running()
}

#[derive(Deserialize)]
#[serde(tag = "action", deny_unknown_fields)]
pub enum CiEventlog {
    #[serde(rename = "ci-bookmark")]
    Bookmark {
        before: Option<Bookmark>,
        capture_end_utc: Option<String>,
    },
    #[serde(rename = "ci-export")]
    Export { before: Bookmark, after: Bookmark },
}

pub fn ending_ci_bookmark(
    before: &Bookmark,
    capture_end_utc: &str,
    elapsed: impl Fn() -> Duration,
    timeout: Duration,
    mut read: impl FnMut(Duration) -> Result<(Bookmark, SystemTime), Failure>,
    mut sleep: impl FnMut(Duration),
) -> Result<Bookmark, Failure> {
    let deadline = timeout.min(WAIT);
    let expired = || Failure::new(ErrorCode::Timeout, "ending CI bookmark deadline expired");
    loop {
        let remaining = deadline.saturating_sub(elapsed());
        if remaining.is_zero() {
            return Err(expired());
        }
        let (candidate, now) = read(deadline)?;
        let remaining = deadline.saturating_sub(elapsed());
        if remaining.is_zero() {
            return Err(expired());
        }
        if candidate.boot_id != before.boot_id {
            return Err(Failure::new(ErrorCode::ToolFailed, "CI bookmark boot changed"));
        }
        if candidate.covers(before, capture_end_utc) && candidate.emitted_by(now) {
            return Ok(candidate);
        }
        sleep(remaining.min(Duration::from_secs(1)));
    }
}

pub fn export_ci(
    before: &Bookmark,
    after: &Bookmark,
    scratch_dir: &Path,
    run: impl FnOnce(Vec<String>) -> Result<(), Failure>,
) -> Result<Reply, Failure> {
    if !before.valid() || !after.covers(before, &before.utc) {
        return Err(bad("invalid CI bookmark range"));
    }
    let scratch = ScratchFile::new(scratch_dir.join("ci.evtx"));
    run(vec![
        "epl".into(),
        rounds_core::collectors::ci_bookmark::CHANNEL.into(),
        scratch.path.to_string_lossy().into_owned(),
        format!(
            "/q:*[System[(EventRecordID >= {} and EventRecordID <= {})]]",
            before.record, after.record
        ),
    ])?;
    scratch.into_reply(json!({"format":"evtx"}))
}

#[cfg(test)]
mod ci_tests {
    use super::*;
    use std::cell::{Cell, RefCell};

    #[test]
    fn stale_first_post_exit_read_and_deadline_exhaustion() {
        let before = Bookmark {
            boot_id: "boot".into(),
            record: 100,
            utc: "2026-11-19T19:44:00Z".into(),
        };
        let end = "2026-11-19T19:44:25Z";
        let after = Bookmark {
            record: 101,
            utc: end.into(),
            ..before.clone()
        };
        let repeated_record = Bookmark {
            utc: end.into(),
            ..before.clone()
        };
        let future = Bookmark {
            record: 102,
            utc: "2999-11-19T19:44:25Z".into(),
            ..before.clone()
        };
        let too_early = Bookmark {
            record: 101,
            utc: "2026-11-19T19:44:24Z".into(),
            ..before.clone()
        };
        let now = SystemTime::UNIX_EPOCH + Duration::from_secs(1_800_000_000);
        let elapsed = Cell::new(Duration::ZERO);
        let reads = RefCell::new(Vec::new());
        let mut candidates = [before.clone(), repeated_record, too_early, future, after.clone()].into_iter();
        let sleep = |delay| elapsed.set(elapsed.get() + delay);
        let result = ending_ci_bookmark(
            &before,
            end,
            || elapsed.get(),
            WAIT,
            |_| {
                reads.borrow_mut().push(elapsed.get().as_secs());
                Ok((candidates.next().unwrap(), now))
            },
            sleep,
        )
        .unwrap();
        assert_eq!(result, after);
        assert_eq!(*reads.borrow(), [0, 1, 2, 3, 4]);

        for limit in [Duration::from_secs(60), Duration::from_millis(2200)] {
            elapsed.set(Duration::ZERO);
            let mut reads = 0;
            let error = ending_ci_bookmark(
                &before,
                end,
                || elapsed.get(),
                limit,
                |budget| {
                    assert_eq!(budget, WAIT.min(limit));
                    reads += 1;
                    Ok((before.clone(), now))
                },
                sleep,
            )
            .unwrap_err();
            assert_eq!(error.code, ErrorCode::Timeout);
            assert_eq!(elapsed.get(), WAIT.min(limit));
            assert_eq!(reads, if limit > WAIT { 30 } else { 3 });
        }

        elapsed.set(Duration::ZERO);
        let wrong_boot = Bookmark {
            boot_id: "other".into(),
            ..after
        };
        let error = ending_ci_bookmark(
            &before,
            end,
            || elapsed.get(),
            WAIT,
            |_| Ok((wrong_boot.clone(), now)),
            sleep,
        )
        .unwrap_err();
        assert_eq!(error.code, ErrorCode::ToolFailed);
    }
}
