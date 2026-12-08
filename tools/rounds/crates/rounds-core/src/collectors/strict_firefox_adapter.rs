//! Job-owned acquisition for the strict Firefox collector.

use super::{
    browser_etw::digest,
    ci_bookmark::{Bookmark, filetime_utc},
    strict_firefox::*,
};
use crate::{
    artifact::Artifact,
    managed_browser::{
        ActivityObservation, BrowserLauncher, DesktopObservation, ModuleObservation, ObservationStamp, ObservedProcess,
        ProcessObservation,
    },
    result::BinaryRole,
    runner_client::{Client, Refusal, Transfers},
    runner_session::ErrorCode,
    state::State,
};
use serde::Deserialize;
use serde_json::{Value, json};
use std::{
    collections::BTreeMap,
    io::{Read, Write},
    path::Path,
    time::{Duration, Instant},
};

const UMD: &str = "osvgpu-wddm-umd.dll";
const COMPILER: &str = "osvgpu-shader-compiler.dll";
const PROVIDER: &str = "{22fb2cd6-0e7b-422b-a0c7-2fad1fd0e716}";
const LIMIT: u64 = 128 * 1024 * 1024;

#[derive(Clone, Copy)]
pub struct VerifiedCatalog<'a> {
    /// Staged copy of the exact verified artifact catalog.
    pub guest_path: &'a str,
    pub artifact_path: &'a str,
    /// SHA-256 of the verified catalog signer's DER certificate.
    pub signer: &'a str,
}

pub struct Attempt<'a> {
    pub evidence_dir: &'a Path,
    pub guest_dir: &'a str,
    pub output_dir: &'a str,
    pub logger: &'a str,
    pub instance_id: &'a str,
    pub browser_args: &'a [String],
    /// Verified, job-staged browser-etl-loss artifact and its digest, when declared.
    pub tdh_reader: Option<(&'a str, &'a str)>,
}

pub struct Acquisition<'a> {
    pub state: &'a State,
    pub attempt: Attempt<'a>,
    pub base: &'a Value,
    pub artifact: &'a Artifact,
    pub binding: &'a crate::result::Binding,
    pub catalog: VerifiedCatalog<'a>,
}

/// Completion and ordered counter samples taken by the qualification plan while the workload runs.
pub struct WorkloadCapture {
    pub end_utc: String,
    pub samples: Vec<ActivityObservation>,
}

type Workload<'a, T> = &'a mut dyn FnMut(&mut Client<T>, u64, Instant) -> Result<WorkloadCapture>;

pub(crate) struct WorkloadContext<'a> {
    pub start_id: u64,
    pub hwnd: u64,
    pub root_pid: u32,
    pub root_birth: u64,
    pub launch_utc: &'a str,
    pub invoke_utc: &'a str,
}

type PlanWorkload<'a, T> =
    &'a mut dyn FnMut(&mut Client<T>, WorkloadContext<'_>, Instant) -> Result<(Option<String>, WorkloadCapture)>;

const ACTIVITY_READINESS: Duration = Duration::from_secs(15);
pub(crate) const ACTIVITY_BUDGET_MS: u64 = 6_000;
pub(crate) const ACTIVITY_REQUEST: Duration = Duration::from_millis(ACTIVITY_BUDGET_MS + 2_000);

fn activity_request_deadline(now: Instant, readiness: Instant, work: Instant) -> Result<Instant> {
    if now >= readiness {
        return Err(infra("firefox desktop activity: 15000 ms readiness window expired"));
    }
    let deadline = now + ACTIVITY_REQUEST;
    if deadline > work {
        return Err(infra(
            "firefox desktop activity: insufficient attempt budget for a 6000 ms request and reply",
        ));
    }
    Ok(deadline)
}

fn activity_request<T: Read + Write>(
    client: &mut Client<T>,
    start_id: u64,
    deadline: Instant,
) -> std::result::Result<Value, Refusal> {
    crate::managed_browser::firefox_call_bounded(
        client,
        "desktop",
        json!(DesktopObservation::Activity { start_id }),
        ACTIVITY_BUDGET_MS,
        deadline,
        Transfers::default(),
    )
}

/// Each admitted retry gets a complete rate-sample interval and reply budget.
pub fn sample_activity<T: Read + Write>(
    client: &mut Client<T>,
    start_id: u64,
    deadline: Instant,
) -> Result<ActivityObservation> {
    let readiness = Instant::now() + ACTIVITY_READINESS;
    let mut last_refusal = None;
    loop {
        let request = activity_request_deadline(Instant::now(), readiness, deadline).map_err(|error| {
            last_refusal
                .as_ref()
                .map_or(error, |reason: &String| infra(reason.clone()))
        })?;
        match activity_request(client, start_id, request) {
            Ok(reply) => return decode(reply),
            Err(error) if error.code == ErrorCode::NotFound => {
                ready_retry(readiness, &error.message)?;
                last_refusal = Some(error.message);
            }
            Err(error) => return Err(refused(error)),
        }
    }
}

/// A checkpoint poll rechecks the page between rate samples. If a full sample
/// no longer fits, leave the time for the visual checkpoint.
pub(crate) fn poll_activity<T: Read + Write>(
    client: &mut Client<T>,
    start_id: u64,
    deadline: Instant,
) -> Result<Option<ActivityObservation>> {
    let now = Instant::now();
    let Ok(request) = activity_request_deadline(now, deadline, deadline) else {
        return Ok(None);
    };
    match activity_request(client, start_id, request) {
        Ok(reply) => decode(reply).map(Some),
        Err(error) if error.code == ErrorCode::NotFound => Ok(None),
        Err(error) => Err(refused(error)),
    }
}

struct Adapter<'a, T> {
    client: &'a mut Client<T>,
    state: &'a State,
    attempt: Attempt<'a>,
    catalog: VerifiedCatalog<'a>,
    catalog_digest: &'a str,
    boot: String,
    session: u32,
    start_id: u64,
    launcher: Option<BrowserLauncher>,
    worker: Option<ObservedProcess>,
    root: Option<ObservedProcess>,
    profile: String,
    executable: String,
    drives: BTreeMap<String, String>,
    capture_start: String,
    capture_end: String,
    kernel: Vec<u8>,
    activity: Value,
    module_digest: String,
    wait_workload: PlanWorkload<'a, T>,
    tracing: bool,
    terminal_requested: bool,
    terminal: Value,
    inventory: Option<&'a mut Inventory>,
}

#[derive(Deserialize)]
struct DriveMapping {
    boot_id: String,
    drives: BTreeMap<String, String>,
}

fn invalid(reason: impl Into<String>) -> Failure {
    Failure::Invalid(reason.into())
}

fn infra(reason: impl Into<String>) -> Failure {
    Failure::Infra(reason.into())
}

fn decode<T: serde::de::DeserializeOwned>(value: Value) -> Result<T> {
    serde_json::from_value(value).map_err(|error| invalid(error.to_string()))
}

fn field<'a>(value: &'a Value, key: &str) -> Result<&'a str> {
    value[key]
        .as_str()
        .filter(|s| !s.is_empty())
        .ok_or_else(|| invalid(format!("missing {key}")))
}

fn same_process(a: &ObservedProcess, b: &ObservedProcess) -> bool {
    a.pid == b.pid && a.birth_filetime == b.birth_filetime && a.image.eq_ignore_ascii_case(&b.image)
}

fn refused(error: Refusal) -> Failure {
    match error.code {
        ErrorCode::DigestMismatch | ErrorCode::ProtocolMismatch => invalid(error.message),
        _ => infra(error.message),
    }
}

fn ready_retry(deadline: Instant, missing: &str) -> Result<()> {
    let remaining = deadline.saturating_duration_since(Instant::now());
    if remaining.is_zero() {
        return Err(infra(missing));
    }
    std::thread::sleep(remaining.min(Duration::from_millis(100)));
    if Instant::now() >= deadline {
        return Err(infra(missing));
    }
    Ok(())
}

const MODULE_READINESS: Duration = Duration::from_secs(15);
const MODULE_REQUEST: Duration = Duration::from_secs(17);
const MODULES_INCOMPLETE: &str = "firefox desktop modules incomplete after 15000 ms readiness window";

fn module_request_deadline(now: Instant, readiness: Instant, work: Instant) -> Result<Instant> {
    if now >= readiness {
        return Err(infra(MODULES_INCOMPLETE));
    }
    // A poll admitted before the readiness cutoff gets 15 s to observe
    // modules plus the 2 s reserved by firefox_call for the reply.
    let deadline = now + MODULE_REQUEST;
    if deadline > work {
        return Err(infra(
            "firefox desktop modules: insufficient attempt budget for a 15000 ms request and reply",
        ));
    }
    Ok(deadline)
}

#[derive(Debug)]
pub(crate) struct Seal {
    pub sha256: String,
    pub bytes: u64,
}

pub(crate) type Inventory = BTreeMap<String, Seal>;

pub fn acquire<'a, T: Read + Write>(
    client: &'a mut Client<T>,
    acquisition: Acquisition<'a>,
    deadline: Instant,
    wait_workload: Workload<'a, T>,
) -> Result<Vec<super::firefox_gpu_activity::Activity>> {
    acquire_inner(
        client,
        acquisition,
        deadline,
        &mut |client, context, deadline| {
            wait_workload(client, context.start_id, deadline).map(|capture| (None, capture))
        },
        None,
        &mut Value::Null,
        |runner, base, binding, deadline| {
            let activity = dispatch(runner, base, binding, deadline)?;
            let report = json!({"status":"pass","activity":activity.iter().map(|row| json!({
                "luid":row.luid,"pci":row.pci,"samples":row.samples,"description":row.description
            })).collect::<Vec<_>>()});
            Ok((activity, report))
        },
    )
}

pub(crate) fn acquire_plan<'a, T: Read + Write>(
    client: &'a mut Client<T>,
    acquisition: Acquisition<'a>,
    deadline: Instant,
    wait_workload: PlanWorkload<'a, T>,
    inventory: &'a mut Inventory,
    terminal: &mut Value,
) -> Result<StrictContext> {
    acquire_inner(
        client,
        acquisition,
        deadline,
        wait_workload,
        Some(inventory),
        terminal,
        |runner, base, binding, deadline| {
            let prepared = prepare(runner, base, binding, deadline)?;
            runner.seal("package-pin.json", &prepared.package_pin)?;
            Ok((prepared.context, json!({"status":"acquired"})))
        },
    )
}

fn acquire_inner<'a, T: Read + Write, J>(
    client: &'a mut Client<T>,
    acquisition: Acquisition<'a>,
    deadline: Instant,
    wait_workload: PlanWorkload<'a, T>,
    inventory: Option<&'a mut Inventory>,
    terminal: &mut Value,
    finish: impl FnOnce(&mut Adapter<'a, T>, &Value, &Binding<'_>, Instant) -> Result<(J, Value)>,
) -> Result<J> {
    let Acquisition {
        state,
        attempt,
        base,
        artifact,
        binding,
        catalog,
    } = acquisition;
    if binding.artifact_key != artifact.key || binding.invalid_for(&artifact.tree) {
        return Err(invalid("strict Firefox artifact binding mismatch"));
    }
    let member = |path: &str| {
        let mut files = artifact.files.iter().filter(|file| file.path == path);
        files
            .next()
            .filter(|file| files.next().is_none() && valid_digest(&file.sha256))
            .ok_or_else(|| invalid(format!("missing or ambiguous artifact member {path}")))
    };
    let compiler = member("package/osvgpu-shader-compiler.dll")?;
    let umd = member("package/osvgpu-wddm-umd.dll")?;
    let catalog_digest = &member(catalog.artifact_path)?.sha256;
    let store = binding
        .driver_store_path
        .as_deref()
        .ok_or_else(|| infra("missing bound DriverStore"))?;
    let mut installed = binding.binaries.iter().filter(|binary| {
        binary.role == BinaryRole::Umd
            && binary.expected_sha256 == umd.sha256
            && binary.guest_path.as_deref().is_some_and(|path| {
                path.rsplit('\\')
                    .next()
                    .is_some_and(|name| name.eq_ignore_ascii_case(UMD))
            })
    });
    let installed = installed
        .next()
        .filter(|_| installed.next().is_none())
        .ok_or_else(|| invalid("missing or ambiguous bound UMD"))?;
    if !valid_digest(catalog.signer)
        || !catalog.artifact_path.starts_with("package/")
        || !catalog.artifact_path.ends_with(".cat")
    {
        return Err(invalid("missing verified artifact catalog"));
    }
    if let Some((_, sha256)) = attempt.tdh_reader
        && !artifact.files.iter().any(|file| {
            file.path.rsplit('/').next() == Some("browser-etl-loss.exe")
                && file.sha256 == sha256
                && valid_digest(sha256)
        })
    {
        return Err(invalid("TDH reader is not a verified artifact member"));
    }
    let catalog_name = catalog.artifact_path.rsplit('/').next().expect("catalog name");
    if !catalog
        .guest_path
        .eq_ignore_ascii_case(&format!("{}\\{catalog_name}", attempt.guest_dir.trim_end_matches('\\')))
    {
        return Err(invalid("catalog is not staged in this attempt"));
    }
    let boot = client.hello.boot_id.clone();
    let session = client
        .hello
        .session_ids
        .console
        .ok_or_else(|| infra("missing console session"))?;
    let mut runner = Adapter {
        client,
        state,
        attempt,
        catalog,
        catalog_digest,
        boot: boot.clone(),
        session,
        start_id: 0,
        launcher: None,
        worker: None,
        root: None,
        profile: String::new(),
        executable: String::new(),
        drives: BTreeMap::new(),
        capture_start: String::new(),
        capture_end: String::new(),
        kernel: Vec::new(),
        activity: Value::Null,
        module_digest: String::new(),
        wait_workload,
        tracing: false,
        terminal_requested: false,
        terminal: Value::Null,
        inventory,
    };
    // O_EXCL custody: an interrupted attempt keeps its directory and cannot be reused.
    let directory = state
        .path(runner.attempt.evidence_dir)
        .map_err(|e| infra(e.to_string()))?;
    std::fs::create_dir_all(
        directory
            .parent()
            .ok_or_else(|| invalid("invalid evidence directory"))?,
    )
    .and_then(|()| std::fs::create_dir(&directory))
    .map_err(|e| infra(e.to_string()))?;
    runner.seal(
        "attempt.json",
        json!({"boot_id":boot,"session_id":session,"logger":runner.attempt.logger,
        "instance_id":runner.attempt.instance_id,"artifact_key":artifact.key})
        .to_string(),
    )?;
    let adapters = runner.call("adapters", json!({}), deadline, Transfers::default())?;
    let mut devices = adapters["adapters"]
        .as_array()
        .ok_or_else(|| infra("missing adapters"))?
        .iter()
        .filter(|device| {
            device["instance_id"]
                .as_str()
                .is_some_and(|id| id.eq_ignore_ascii_case(runner.attempt.instance_id))
        });
    let device = devices
        .next()
        .filter(|_| devices.next().is_none())
        .ok_or_else(|| invalid("ambiguous bound device"))?;
    if device["vendor_id"] != "10DE" || device["problem_code"] != 0 || !device["luid_error"].is_null() {
        return Err(invalid(
            "bound NVIDIA device or DriverStore disagrees with adapter observation",
        ));
    }
    let driver = runner.call(
        "driver_files",
        json!({"instance_id":runner.attempt.instance_id}),
        deadline,
        Transfers::default(),
    )?;
    let store_prefix = format!("{}\\", store.to_ascii_lowercase());
    if !field(&driver, "sys_path")?
        .to_ascii_lowercase()
        .starts_with(&store_prefix)
        || !driver["umd_paths"].as_array().is_some_and(|paths| {
            paths.iter().any(|path| {
                path.as_str()
                    .zip(installed.guest_path.as_deref())
                    .is_some_and(|(path, bound)| path.eq_ignore_ascii_case(bound))
            })
        })
    {
        return Err(invalid("current installed files disagree with bound device"));
    }
    let members = BTreeMap::from([(COMPILER.into(), compiler.sha256.clone())]);
    // Reserve diagnostic time within the manifest budget.
    let diagnostic = runner.inventory.is_some();
    let remaining = deadline.saturating_duration_since(Instant::now());
    let work_deadline = if diagnostic {
        deadline - (remaining / 5).min(Duration::from_secs(15))
    } else {
        deadline
    };
    let result = finish(
        &mut runner,
        base,
        &Binding {
            boot_id: &boot,
            luid: field(device, "luid")?,
            umd_path: installed.guest_path.as_deref().expect("bound UMD path"),
            umd_sha256: &umd.sha256,
            driver_store: store,
            artifact_members: &members,
            catalog_signer: catalog.signer,
        },
        work_deadline,
    );
    let on_infra = diagnostic && matches!(result, Err(Failure::Infra(_)));
    if on_infra && !runner.client.is_closed() {
        let until = deadline.min(Instant::now() + Duration::from_secs(4));
        if let Ok(png) = crate::browser_checkpoint::diagnostic_screenshot(runner.client, until) {
            runner.seal("infra-screen.png", png)?;
        }
    }
    if runner.launcher.is_some() && !runner.terminal_requested && !runner.client.is_closed() {
        runner.terminal_requested = true;
        if let Ok(reply) = runner.call(
            "exec",
            json!({"action":"stop","start_id":runner.start_id}),
            deadline.min(Instant::now() + Duration::from_secs(5)),
            Transfers::default(),
        ) {
            runner.terminal = reply;
        }
    }
    if on_infra {
        let until = deadline.min(Instant::now() + Duration::from_secs(5));
        if runner.terminal.is_object() {
            runner.seal("browser-terminal.json", runner.terminal.to_string())?;
        }
        for (file, bytes) in crate::managed_browser::download_diagnostics(runner.client, &runner.terminal, until) {
            runner.seal(&file.name, bytes)?;
        }
        // The failure diagnostics have already been fetched before trace cleanup.
        if runner.terminal.is_object() {
            runner.terminal["browser_evidence"] = json!([]);
        }
    }
    if runner.tracing && !runner.client.is_closed() {
        let until = deadline.min(Instant::now() + Duration::from_secs(4));
        let _ = runner.finalize_trace(until);
    }
    let outcome = match &result {
        Ok((_, report)) => report.clone(),
        Err(Failure::Infra(reason)) => json!({"status":"infra","reason":reason}),
        Err(Failure::Invalid(reason)) => json!({"status":"invalid","reason":reason}),
        Err(Failure::Fail(reason)) => json!({"status":"fail","reason":reason}),
    };
    *terminal = runner.terminal.take();
    runner.seal("outcome.json", outcome.to_string())?;
    result.map(|(judgment, _)| judgment)
}

impl<T: Read + Write> Adapter<'_, T> {
    fn request(
        &mut self,
        op: &str,
        args: Value,
        deadline: Instant,
        transfers: Transfers<'_>,
    ) -> std::result::Result<Value, Refusal> {
        crate::managed_browser::firefox_call(self.client, op, args, deadline, transfers)
    }

    fn call(&mut self, op: &str, args: Value, deadline: Instant, transfers: Transfers<'_>) -> Result<Value> {
        self.request(op, args, deadline, transfers).map_err(refused)
    }

    fn observe_ready<V: serde::de::DeserializeOwned>(
        &mut self,
        selector: DesktopObservation,
        deadline: Instant,
    ) -> Result<V> {
        loop {
            match self.request("desktop", json!(selector), deadline, Transfers::default()) {
                Ok(reply) => return decode(reply),
                Err(error) if error.code == ErrorCode::NotFound => ready_retry(deadline, &error.message)?,
                Err(error) => return Err(refused(error)),
            }
        }
    }

    fn check_identity(&self, stamp: &ObservationStamp) -> Result<()> {
        if stamp.boot_id != self.boot || stamp.session_id != self.session {
            return Err(invalid("observation belongs to another boot or session"));
        }
        Ok(())
    }

    fn nt_path(&self, dos: &str) -> Result<String> {
        let (drive, tail) = dos
            .split_at_checked(2)
            .ok_or_else(|| invalid("invalid managed DOS path"))?;
        if !matches!(drive.as_bytes(), [letter, b':'] if letter.is_ascii_alphabetic()) {
            return Err(invalid("invalid managed DOS drive"));
        }
        let relative = tail
            .strip_prefix('\\')
            .ok_or_else(|| invalid("invalid managed DOS path"))?;
        if relative.contains([':', '/']) || relative.split('\\').any(|piece| matches!(piece, "" | "." | "..")) {
            return Err(invalid("invalid managed DOS path"));
        }
        let device = self
            .drives
            .get(&drive.to_ascii_uppercase())
            .filter(|device| device.to_ascii_lowercase().starts_with(r"\device\"))
            .ok_or_else(|| invalid("managed DOS path has no same-boot NT mapping"))?;
        Ok(format!("{device}{tail}"))
    }

    fn seal(&mut self, name: &str, bytes: impl AsRef<[u8]>) -> Result<()> {
        let bytes = bytes.as_ref();
        self.state
            .write(self.attempt.evidence_dir.join(name), bytes)
            .map_err(|e| infra(e.to_string()))?;
        if let Some(inventory) = &mut self.inventory {
            inventory.insert(
                name.to_owned(),
                Seal {
                    sha256: digest(bytes),
                    bytes: bytes.len() as u64,
                },
            );
        }
        Ok(())
    }

    fn guest(&self, name: &str) -> String {
        format!("{}\\{name}", self.attempt.output_dir.trim_end_matches('\\'))
    }

    fn stream(&mut self, op: &str, args: Value, deadline: Instant) -> Result<(Value, Vec<u8>)> {
        // The client authenticates the stream against the response before the bytes can be sealed.
        struct Sink(Vec<u8>);
        impl Write for Sink {
            fn write(&mut self, bytes: &[u8]) -> std::io::Result<usize> {
                if self.0.len() + bytes.len() > LIMIT as usize {
                    return Err(std::io::Error::other("strict Firefox stream exceeds cap"));
                }
                self.0.write(bytes)
            }
            fn flush(&mut self) -> std::io::Result<()> {
                Ok(())
            }
        }
        let mut bytes = Sink(Vec::new());
        let reply = self.call(
            op,
            args,
            deadline,
            Transfers {
                payload: Some(&mut bytes),
                ..Transfers::default()
            },
        )?;
        Ok((reply, bytes.0))
    }

    fn put(&mut self, name: &str, bytes: &[u8], deadline: Instant) -> Result<()> {
        self.call(
            "put",
            json!({"guest_path":self.guest(name),"sha256":digest(bytes),"bytes":bytes.len()}),
            deadline,
            Transfers {
                upload: Some(&mut &bytes[..]),
                ..Transfers::default()
            },
        )?;
        Ok(())
    }

    fn hash(&mut self, path: &str, deadline: Instant) -> Result<(String, u64)> {
        let response = self.call("hash", json!({"guest_paths":[path]}), deadline, Transfers::default())?;
        let file = &response["files"][0];
        if response["files"].as_array().map(Vec::len) != Some(1) || file["path"] != path {
            return Err(invalid("hash reply path mismatch"));
        }
        Ok((
            field(file, "sha256")?.into(),
            file["bytes"].as_u64().ok_or_else(|| infra("missing file length"))?,
        ))
    }

    fn get(&mut self, name: &str, expected: &str, deadline: Instant) -> Result<Vec<u8>> {
        let path = self.guest(name);
        let (sha, len) = self.hash(&path, deadline)?;
        if sha != expected {
            return Err(invalid(format!("{name} hash disagrees with render manifest")));
        }
        let (_, bytes) = self.stream("get", json!({"guest_path":path,"max_bytes":len.min(LIMIT)}), deadline)?;
        if len != bytes.len() as u64 || sha != digest(&bytes) {
            return Err(invalid(format!("{name} changed between hash and get")));
        }
        self.seal(name, &bytes)?;
        Ok(bytes)
    }
}

impl<T: Read + Write> Runner for Adapter<'_, T> {
    fn start_kernel_process_trace(&mut self, deadline: Instant) -> Result<()> {
        let value = self.call(
            "trace",
            json!({"action":"start","name":self.attempt.logger,
            "providers":[{"guid":PROVIDER,"keywords":"0x50","level":4}]}),
            deadline,
            Transfers::default(),
        )?;
        self.tracing = true;
        self.capture_start = field(&value, "capture_utc")?.into();
        Ok(())
    }

    fn ci_before(&mut self, deadline: Instant) -> Result<Bookmark> {
        decode(self.call(
            "eventlog",
            json!({"action":"ci-bookmark"}),
            deadline,
            Transfers::default(),
        )?)
    }

    fn launch(&mut self, pin: &BrowserPin, deadline: Instant) -> Result<Launch> {
        self.start_id = self.client.next_request_id();
        let reply = self.call(
            "exec",
            crate::managed_browser::firefox_start_request(
                &pin.path,
                &pin.sha256,
                deadline
                    .saturating_duration_since(Instant::now())
                    .as_millis()
                    .min(1_800_000) as u64,
                self.attempt.browser_args,
                self.attempt.guest_dir,
            ),
            deadline,
            Transfers::default(),
        )?;
        let launcher: BrowserLauncher = decode(reply)?;
        self.launcher = Some(launcher.clone());
        if launcher.session_id != self.session
            || launcher.pid == 0
            || launcher.birth_filetime == 0
            || !launcher.image.eq_ignore_ascii_case(&pin.path)
        {
            return Err(invalid("managed Firefox launcher pin or identity mismatch"));
        }
        let mapping: DriveMapping = decode(self.call(
            "driver_files",
            json!({"action":"qualification-drive-map"}),
            deadline,
            Transfers::default(),
        )?)?;
        if mapping.boot_id != self.boot {
            return Err(invalid("DOS-to-NT mapping belongs to another boot"));
        }
        self.seal(
            "drive-mapping.json",
            json!({"boot_id":mapping.boot_id,"drives":mapping.drives}).to_string(),
        )?;
        self.drives = mapping.drives;
        self.executable.clone_from(&launcher.image);
        // Managed start succeeds only after opening and checking this pinned Firefox.
        Ok(Launch {
            path: launcher.image.clone(),
            nt_path: self.nt_path(&launcher.image)?,
            installed_sha256: pin.sha256.clone(),
            mozilla_signature_valid: true,
        })
    }

    fn process_receipt(&mut self, deadline: Instant) -> Result<String> {
        let deadline = deadline.min(Instant::now() + Duration::from_secs(15));
        let (observed, worker) = loop {
            let observed: ProcessObservation = self.observe_ready(
                DesktopObservation::Processes {
                    start_id: self.start_id,
                },
                deadline,
            )?;
            self.check_identity(&observed.stamp)?;
            let root = &observed.processes.root;
            let launcher = self.launcher.as_ref().expect("launcher before observations");
            let reported = &observed.processes.launcher.identity;
            let valid_root = if root.pid == launcher.pid {
                root.birth_filetime == launcher.birth_filetime
            } else {
                root.parent == launcher.pid && root.birth_filetime > launcher.birth_filetime
            };
            if !valid_root
                || root.pid == 0
                || reported.session_id != self.session
                || reported.pid != launcher.pid
                || reported.birth_filetime != launcher.birth_filetime
                || !reported.image.eq_ignore_ascii_case(&launcher.image)
                || !root.image.eq_ignore_ascii_case(&launcher.image)
                || observed.processes.profile.is_empty()
            {
                return Err(invalid("invalid Firefox launcher or verified root"));
            }
            let mut workers = observed.processes.related.iter().filter(|p| p.role == "gpu");
            let Some(worker) = workers.next().cloned() else {
                ready_retry(deadline, "Firefox GPU worker unavailable")?;
                continue;
            };
            if workers.next().is_some()
                || worker.pid == 0
                || worker.pid == root.pid
                || worker.pid == launcher.pid
                || worker.parent != root.pid
                || worker.birth_filetime < root.birth_filetime
                || !worker.image.eq_ignore_ascii_case(&launcher.image)
            {
                return Err(invalid("invalid Firefox GPU worker identity"));
            }
            break (observed, worker);
        };
        let root = observed.processes.root;
        let projection = |p: &ObservedProcess| -> Result<Value> {
            Ok(json!({"pid":p.pid,"create_time":p.birth_filetime.to_string(),
                "image":self.nt_path(&p.image)?,"session":self.session,"parent":p.parent}))
        };
        let receipt = json!({"source":"Win32_Process snapshot before workload","boot_id":self.boot,
            "start_id":self.start_id,"root":projection(&root)?,"worker":projection(&worker)?})
        .to_string();
        self.seal("launch-receipt.json", &receipt)?;
        self.worker = Some(worker);
        self.root = Some(root);
        self.profile = observed.processes.profile;
        Ok(receipt)
    }

    fn module_receipt(&mut self, deadline: Instant) -> Result<String> {
        let readiness = Instant::now() + MODULE_READINESS;
        let worker = self.worker.clone().expect("process observation before modules");
        let selector = json!(DesktopObservation::Modules {
            start_id: self.start_id,
            pid: worker.pid,
            birth_filetime: worker.birth_filetime,
        });
        let (observed, modules) = loop {
            let request_deadline = module_request_deadline(Instant::now(), readiness, deadline)?;
            let observed: ModuleObservation =
                match self.request("desktop", selector.clone(), request_deadline, Transfers::default()) {
                    Ok(reply) => decode(reply)?,
                    Err(error) if error.code == ErrorCode::NotFound => {
                        ready_retry(readiness, &error.message)?;
                        continue;
                    }
                    Err(error) => return Err(refused(error)),
                };
            self.check_identity(&observed.stamp)?;
            if !same_process(&observed.process, &worker) {
                return Err(invalid("mapped module observation worker birth mismatch"));
            }
            let mut modules = BTreeMap::new();
            for row in &observed.modules {
                let name = row.path.rsplit('\\').next().unwrap_or_default().to_ascii_lowercase();
                if !matches!(name.as_str(), UMD | COMPILER) {
                    continue;
                }
                let projection = json!({"name":name,"path":self.nt_path(&row.path)?,
                    "base":format!("0x{:x}",row.base),"size":row.size,"installed_sha256":row.sha256,
                    "signature_status":if row.signature.valid {"Valid"} else {"Invalid"}});
                if modules.insert(name, projection).is_some() {
                    return Err(invalid("duplicate Firefox mapped package member"));
                }
            }
            if modules.len() == 2 {
                break (observed, modules.into_values().collect::<Vec<_>>());
            }
            ready_retry(readiness, MODULES_INCOMPLETE)?;
        };
        let receipt = json!({"source":"GetProcessTimes/QueryFullProcessImageName/EnumProcessModulesEx/GetModuleInformation/GetModuleFileNameEx",
            "boot_id":self.boot,"start_id":self.start_id,"session_id":self.session,"pid":worker.pid,
            "create_time":worker.birth_filetime.to_string(),"image":self.nt_path(&worker.image)?,
            "observed_utc":observed.stamp.utc,"modules":modules}).to_string();
        self.seal("module-receipt.json", &receipt)?;
        self.module_digest = digest(receipt.as_bytes());
        Ok(receipt)
    }

    fn inspect_installed_member(&mut self, path: &str, deadline: Instant) -> Result<Image> {
        let (sha, _) = self.hash(path, deadline)?;
        let reply = self.call(
            "driver_files",
            json!({"action":"qualification-catalog","member_path":path,
            "member_sha256":sha,"catalog_path":self.catalog.guest_path,"catalog_sha256":self.catalog_digest}),
            deadline,
            Transfers::default(),
        )?;
        if reply["boot_id"] != self.boot
            || reply["member_path"] != path
            || reply["member_sha256"] != sha
            || reply["catalog_sha256"] != self.catalog_digest
        {
            return Err(invalid("installed catalog observation custody mismatch"));
        }
        self.seal(
            &format!("{}.trust.json", path.rsplit('\\').next().expect("member filename")),
            reply.to_string(),
        )?;
        Ok(Image {
            nt_path: field(&reply, "nt_path")?.into(),
            installed_sha256: sha,
            signer: field(&reply, "signer_sha256")?.into(),
            catalog_member: acceptable_catalog_member(&reply),
        })
    }

    fn invoke_and_wait_for_exit(&mut self, deadline: Instant) -> Result<()> {
        // The GPU can load its modules before Firefox owns a foreground window.
        let before = sample_activity(self.client, self.start_id, deadline)?;
        let window: Value = self.observe_ready(
            DesktopObservation::Window {
                start_id: self.start_id,
            },
            deadline,
        )?;
        self.check_identity(&decode(window.clone())?)?;
        let hwnd = window["hwnd"]
            .as_u64()
            .filter(|hwnd| *hwnd != 0)
            .ok_or_else(|| infra("missing Firefox window"))?;
        // The page runs for 30 s, holds its last marker for 10 s, and
        // the post-workload activity request must still fit afterward.
        if deadline.saturating_duration_since(Instant::now()) < Duration::from_secs(40) + ACTIVITY_REQUEST {
            return Err(infra(
                "insufficient Firefox attempt budget for 30 s workload, complete capture and final activity",
            ));
        }
        // Never repeat an invocation after any refusal or uncertain response.
        let invoke = self.call(
            "desktop",
            json!(DesktopObservation::Invoke {
                start_id: self.start_id,
                hwnd
            }),
            deadline,
            Transfers::default(),
        )?;
        self.check_identity(&decode(invoke.clone())?)?;
        if invoke["invoked"] != true {
            return Err(infra("Firefox workload invocation unconfirmed"));
        }
        let root = self.root.as_ref().expect("independent process observation");
        let invocation = field(&invoke, "utc")?;
        let launch_utc = self
            .launcher
            .as_ref()
            .and_then(|launcher| filetime_utc(launcher.birth_filetime))
            .unwrap_or_else(|| self.capture_start.clone());
        let (measured_start, workload) = (self.wait_workload)(
            self.client,
            WorkloadContext {
                start_id: self.start_id,
                hwnd,
                root_pid: root.pid,
                root_birth: root.birth_filetime,
                launch_utc: &launch_utc,
                invoke_utc: invocation,
            },
            deadline,
        )?;
        let after = sample_activity(self.client, self.start_id, deadline)?;
        let worker = self.worker.as_ref().expect("independent worker observation");
        for sample in std::iter::once(&before).chain(&workload.samples).chain([&after]) {
            self.check_identity(&sample.stamp)?;
            if !same_process(root, &sample.processes.root)
                || sample.processes.profile != self.profile
                || !sample
                    .processes
                    .related
                    .iter()
                    .any(|process| same_process(worker, process))
                || before.display != sample.display
                || before.dxgi != sample.dxgi
            {
                return Err(invalid("managed workload process or display identity changed"));
            }
        }
        let owner = json!({"ownerPid":root.pid,
            "ownerCreatedUtc":filetime_utc(root.birth_filetime).ok_or_else(|| invalid("invalid Firefox root birth"))?,
            "moduleReceiptStatus":"captured","moduleReceiptSha256":self.module_digest});
        let start = measured_start.as_deref().unwrap_or(invocation);
        self.activity = json!({
            "desktop_before":legacy_desktop(&before)?, "desktop_after":legacy_desktop(&after)?,
            "process_before":legacy_processes(&before, worker.pid)?, "process_after":legacy_processes(&after, worker.pid)?,
            "engines":legacy_engines(&workload.samples, start, &workload.end_utc)?, "capture_run":owner.to_string(),
            "root":root.pid.to_string(),"worker":worker.pid.to_string(),"role":"gpu",
            "start":start,"end":workload.end_utc,"profile":self.profile,"executable":self.executable,
        });
        let activity = self.activity.to_string();
        self.seal("activity.json", activity)?;
        self.terminal_requested = true;
        let terminal = self.call(
            "exec",
            json!({"action":"stop","start_id":self.start_id}),
            deadline,
            Transfers::default(),
        )?;
        self.terminal = terminal;
        if self.terminal["forced"] != false || self.terminal["exit_code"] != 0 {
            return Err(infra("Firefox did not exit cleanly"));
        }
        Ok(())
    }

    fn finalize_trace(&mut self, deadline: Instant) -> Result<String> {
        self.tracing = false;
        let (reply, kernel) = self.stream("trace", json!({"action":"stop","name":self.attempt.logger}), deadline)?;
        self.seal("kernel.etl", &kernel)?;
        self.capture_end = field(&reply, "capture_utc")?.into();
        self.kernel = kernel;
        Ok(self.capture_end.clone())
    }

    fn ci_after(&mut self, before: &Bookmark, end: &str, deadline: Instant) -> std::result::Result<Bookmark, Refusal> {
        let reply = self.request(
            "eventlog",
            json!({"action":"ci-bookmark","before":before,"capture_end_utc":end}),
            deadline,
            Transfers::default(),
        )?;
        serde_json::from_value(reply).map_err(|error| Refusal {
            code: ErrorCode::ProtocolMismatch,
            message: error.to_string(),
            detail: Value::Null,
        })
    }

    fn export_and_render(&mut self, before: &Bookmark, after: &Bookmark, deadline: Instant) -> Result<Exports> {
        let (_, evtx) = self.stream(
            "eventlog",
            json!({"action":"ci-export","before":before,"after":after}),
            deadline,
        )?;
        self.seal("ci.evtx", &evtx)?;
        let kernel = std::mem::take(&mut self.kernel);
        self.put("kernel.etl", &kernel, deadline)?;
        self.put("ci.evtx", &evtx, deadline)?;
        let mut meta = self.call(
            "trace",
            json!({"action":"render","guest_dir":self.attempt.output_dir,
            "etl_sha256":digest(&kernel),"ci_evtx_sha256":digest(&evtx),"tdh_reader":self.attempt.tdh_reader}),
            deadline,
            Transfers::default(),
        )?;
        if meta["boot_id"] != self.boot
            || meta["etl_sha256"] != digest(&kernel)
            || meta["ci_evtx_sha256"] != digest(&evtx)
        {
            return Err(invalid("render input custody mismatch"));
        }
        let kernel_xml = self.get("kernel.xml.txt", field(&meta, "kernel_sha256")?, deadline)?;
        let ci_xml = self.get("ci.xml.txt", field(&meta, "ci_sha256")?, deadline)?;
        let native_payload = if self.attempt.tdh_reader.is_some() {
            Some(self.get("native-payload.jsonl", field(&meta, "native_payload_sha256")?, deadline)?)
        } else {
            None
        };
        if meta.get("native_payload_sha256").is_some() != native_payload.is_some() {
            return Err(invalid("TDH declaration disagrees with observed export"));
        }
        meta["start"] = json!(self.capture_start);
        meta["end"] = json!(self.capture_end);
        meta["logger"] = json!(self.attempt.logger);
        let metadata = meta.to_string();
        self.seal("capture.json", &metadata)?;
        Ok(Exports {
            metadata,
            kernel_etl: kernel,
            ci_evtx: evtx,
            kernel_xml,
            ci_xml,
            native_payload,
            activity: std::mem::take(&mut self.activity),
        })
    }

    fn retain_launch_journal(&mut self, journal: &str) -> Result<()> {
        self.seal("launch.json", journal)
    }

    fn retain_normalized_trace(&mut self, normalized: &[u8]) -> Result<()> {
        self.seal("normalized.json", normalized)
    }
}

fn legacy_desktop(sample: &ActivityObservation) -> Result<String> {
    use std::fmt::Write as _;
    let display = &sample.display;
    let bounds = [
        display.x,
        display.y,
        display
            .x
            .checked_add(display.width)
            .ok_or_else(|| invalid("invalid managed display width"))?,
        display
            .y
            .checked_add(display.height)
            .ok_or_else(|| invalid("invalid managed display height"))?,
    ];
    if display.width <= 0
        || display.height <= 0
        || !sample.dxgi.iter().any(|adapter| {
            adapter.displays.iter().any(|output| {
                output.attached && output.device.eq_ignore_ascii_case(&display.device) && output.desktop == bounds
            })
        })
    {
        return Err(invalid("managed display is absent from DXGI topology"));
    }
    let mut inventory = String::new();
    for (index, adapter) in sample.dxgi.iter().enumerate() {
        if adapter.description.contains(['\n', '\r']) {
            return Err(invalid("multiline adapter identity"));
        }
        writeln!(
            inventory,
            "adapter[{index}] luid={} pci={:04x}:{:04x} subsys=0 rev=0 flags=0x{:x} description=\"{}\"",
            adapter.luid,
            adapter.vendor,
            adapter.device,
            u8::from(adapter.software) * 2,
            adapter.description,
        )
        .expect("writing to a string");
    }
    let stamp = &sample.stamp;
    let topology = serde_json::to_string(&sample.dxgi).expect("serializable DXGI topology");
    let primary = serde_json::to_string(display).expect("serializable managed display");
    Ok(format!(
        "session={}\nbegin utc={} boot_status=0x00000000 boot=\"{}\"\npath[0]={topology}\n\
         {inventory}factory_current=managed\n{inventory}factory_current=managed\nprimary_path={primary}\n\
         end utc={} boot_status=0x00000000 boot=\"{}\"\nevidence=complete\n",
        stamp.session_id, stamp.utc, stamp.boot_id, stamp.utc, stamp.boot_id
    ))
}

fn legacy_processes(sample: &ActivityObservation, worker: u32) -> Result<String> {
    use std::fmt::Write as _;
    let mut output =
        String::from("ProcessId,ParentProcessId,SessionId,CommandLine,ExecutablePath,CreationUtc,ObservedUtc\n");
    let mut workers = sample.processes.related.iter().filter(|process| process.pid == worker);
    let worker = workers
        .next()
        .filter(|_| workers.next().is_none())
        .ok_or_else(|| invalid("missing or duplicate managed GPU worker"))?;
    let quote = |value: &str| format!("\"{}\"", value.replace('"', "\"\""));
    for process in [&sample.processes.root, worker] {
        let birth = filetime_utc(process.birth_filetime).ok_or_else(|| invalid("invalid managed process birth"))?;
        writeln!(
            output,
            "{},{},{},{},{},{},{}",
            process.pid,
            process.parent,
            sample.stamp.session_id,
            quote(&process.command),
            quote(&process.image),
            birth,
            sample.stamp.utc
        )
        .expect("writing to a string");
    }
    Ok(output)
}

fn legacy_engines(samples: &[ActivityObservation], start: &str, end: &str) -> Result<String> {
    use super::firefox_gpu_activity::utc;
    use std::fmt::Write as _;
    let start = utc(start).map_err(invalid)?;
    let end = utc(end).map_err(invalid)?;
    let mut previous = None;
    let mut output = String::from("TimestampUtc,InstanceName,Status,CookedValue\n");
    for sample in samples {
        let stamp = utc(&sample.engine_utc).map_err(invalid)?;
        if previous.is_some_and(|earlier| earlier >= stamp) || stamp < start || stamp > end {
            return Err(invalid("managed GPU samples are unordered or outside the workload"));
        }
        previous = Some(stamp);
        for counter in &sample.gpu_engine {
            if !counter.value.is_finite() || counter.value < 0.0 || counter.instance.contains(['\r', '\n', ',', '"']) {
                return Err(invalid("invalid managed GPU Engine counter"));
            }
            writeln!(output, "{},{},0,{}", sample.engine_utc, counter.instance, counter.value)
                .expect("writing to a string");
        }
    }
    Ok(output)
}

#[cfg(test)]
#[path = "strict_firefox_adapter_cases.rs"]
pub(crate) mod tests;
