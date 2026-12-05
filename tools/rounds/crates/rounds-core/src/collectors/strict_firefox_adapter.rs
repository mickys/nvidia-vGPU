//! Job-owned acquisition for the strict Firefox collector.

use super::{
    browser_etw::digest,
    ci_bookmark::{Bookmark, filetime_utc},
    strict_firefox::*,
};
use crate::{
    artifact::Artifact,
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
    time::Instant,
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

/// Wait for the plan's observed workload completion and return its guest UTC.
type Workload<'a, T> = &'a mut dyn FnMut(&mut Client<T>, u64, Instant) -> Result<String>;

struct Adapter<'a, T> {
    client: &'a mut Client<T>,
    state: &'a State,
    attempt: Attempt<'a>,
    catalog: VerifiedCatalog<'a>,
    catalog_digest: &'a str,
    boot: String,
    session: u32,
    start_id: u64,
    launcher: Option<Process>,
    worker: Option<Process>,
    root: Option<Process>,
    profile: String,
    executable: String,
    capture_start: String,
    capture_end: String,
    kernel: Vec<u8>,
    activity: Value,
    module_digest: String,
    wait_workload: Workload<'a, T>,
    tracing: bool,
    terminal_requested: bool,
}

#[derive(Clone, Deserialize, Eq, PartialEq)]
struct Process {
    pid: u32,
    birth_filetime: u64,
    image: String,
    #[serde(default)]
    parent: u32,
    #[serde(default)]
    role: String,
}

#[derive(Deserialize)]
struct Identity {
    boot_id: String,
    session_id: u32,
    start_id: Option<u64>,
}

#[derive(Deserialize)]
struct Processes {
    #[serde(flatten)]
    identity: Identity,
    launcher: Process,
    root: Process,
    profile: String,
    processes: Vec<Process>,
}

#[derive(Deserialize)]
struct Modules {
    #[serde(flatten)]
    identity: Identity,
    worker: Process,
    observed_utc: String,
    modules: Vec<Value>,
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

fn same_process(a: &Process, b: &Process) -> bool {
    a.pid == b.pid && a.birth_filetime == b.birth_filetime && a.image.eq_ignore_ascii_case(&b.image)
}

pub fn acquire<'a, T: Read + Write>(
    client: &'a mut Client<T>,
    acquisition: Acquisition<'a>,
    deadline: Instant,
    wait_workload: Workload<'a, T>,
) -> Result<Vec<super::firefox_gpu_activity::Activity>> {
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
        capture_start: String::new(),
        capture_end: String::new(),
        kernel: Vec::new(),
        activity: Value::Null,
        module_digest: String::new(),
        wait_workload,
        tracing: false,
        terminal_requested: false,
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
    let result = dispatch(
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
        deadline,
    );
    if runner.launcher.is_some() && !runner.terminal_requested {
        runner.terminal_requested = true;
        let _ = runner.call(
            "exec",
            json!({"action":"stop","start_id":runner.start_id}),
            deadline,
            Transfers::default(),
        );
    }
    if runner.tracing {
        let _ = runner.finalize_trace(deadline);
    }
    let outcome = match &result {
        Ok(activity) => json!({"status":"pass","activity":activity.iter().map(|row| json!({
            "luid":row.luid,"pci":row.pci,"samples":row.samples,"description":row.description
        })).collect::<Vec<_>>()}),
        Err(Failure::Infra(reason)) => json!({"status":"infra","reason":reason}),
        Err(Failure::Invalid(reason)) => json!({"status":"invalid","reason":reason}),
        Err(Failure::Fail(reason)) => json!({"status":"fail","reason":reason}),
    };
    runner.seal("outcome.json", outcome.to_string())?;
    result
}

impl<T: Read + Write> Adapter<'_, T> {
    fn request(
        &mut self,
        op: &str,
        args: Value,
        deadline: Instant,
        transfers: Transfers<'_>,
    ) -> std::result::Result<Value, Refusal> {
        let budget = deadline
            .saturating_duration_since(Instant::now())
            .as_millis()
            .min(1_800_000) as u64;
        if budget == 0 {
            return Err(Refusal {
                code: ErrorCode::Timeout,
                message: "strict Firefox deadline expired".into(),
                detail: Value::Null,
            });
        }
        self.client
            .call_bounded(op, args, budget, deadline, transfers)
            .map_err(|error| Refusal {
                code: if error.kind() == std::io::ErrorKind::InvalidData {
                    ErrorCode::ProtocolMismatch
                } else {
                    ErrorCode::Io
                },
                message: error.to_string(),
                detail: Value::Null,
            })?
    }

    fn call(&mut self, op: &str, args: Value, deadline: Instant, transfers: Transfers<'_>) -> Result<Value> {
        self.request(op, args, deadline, transfers)
            .map_err(|error| match error.code {
                ErrorCode::DigestMismatch | ErrorCode::ProtocolMismatch => invalid(error.message),
                _ => infra(error.message),
            })
    }

    fn observe(&mut self, selector: &str, deadline: Instant) -> Result<Value> {
        let result = self.call(
            "desktop",
            json!({"observe":selector,"start_id":self.start_id}),
            deadline,
            Transfers::default(),
        )?;
        self.check_identity(&decode(result.clone())?)?;
        Ok(result)
    }

    fn check_identity(&self, identity: &Identity) -> Result<()> {
        if identity.boot_id != self.boot
            || identity.session_id != self.session
            || identity.start_id.is_some_and(|id| id != self.start_id)
        {
            return Err(invalid("observation belongs to another boot, session or attempt"));
        }
        Ok(())
    }

    fn seal(&self, name: &str, bytes: impl AsRef<[u8]>) -> Result<()> {
        self.state
            .write(self.attempt.evidence_dir.join(name), bytes.as_ref())
            .map_err(|e| infra(e.to_string()))
    }

    fn guest(&self, name: &str) -> String {
        format!("{}\\{name}", self.attempt.guest_dir.trim_end_matches('\\'))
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
            json!({"action":"start","browser":"firefox","expected_sha256":pin.sha256,
            "lifetime_ms": deadline.saturating_duration_since(Instant::now()).as_millis().min(1_800_000) as u64,
            "path":pin.path,"args":self.attempt.browser_args,"env":{"ROUNDS_OUT_DIR":self.attempt.guest_dir},
            "cwd":self.attempt.guest_dir,"session":"interactive","stdin":null}),
            deadline,
            Transfers::default(),
        )?;
        if reply["session_id"] != self.session {
            return Err(invalid("managed Firefox launcher session mismatch"));
        }
        let launcher: Process = decode(reply)?;
        if launcher.pid == 0 || launcher.birth_filetime == 0 {
            return Err(invalid("invalid launcher birth"));
        }
        // Managed start succeeds only after opening and checking this pinned Firefox.
        let launch = Launch {
            path: pin.path.clone(),
            nt_path: launcher.image.clone(),
            installed_sha256: pin.sha256.clone(),
            mozilla_signature_valid: true,
        };
        self.launcher = Some(launcher);
        self.executable.clone_from(&pin.path);
        Ok(launch)
    }

    fn process_receipt(&mut self, deadline: Instant) -> Result<String> {
        let observed: Processes = decode(self.observe("processes", deadline)?)?;
        self.check_identity(&observed.identity)?;
        let launcher = self.launcher.as_ref().expect("launcher before observations");
        let root = &observed.root;
        let mut related = observed
            .processes
            .iter()
            .filter(|p| p.role == "gpu" && p.parent == root.pid);
        let worker = related
            .next()
            .filter(|_| related.next().is_none())
            .ok_or_else(|| invalid("missing or ambiguous GPU worker"))?;
        if !same_process(launcher, &observed.launcher)
            || root.pid == 0
            || root.pid == launcher.pid
            || root.birth_filetime < launcher.birth_filetime
            || worker.pid == 0
            || worker.pid == root.pid
            || worker.pid == launcher.pid
            || worker.birth_filetime < root.birth_filetime
            || !root.image.eq_ignore_ascii_case(&launcher.image)
            || !worker.image.eq_ignore_ascii_case(&launcher.image)
        {
            return Err(invalid("invalid Firefox launcher, root or GPU birth"));
        }
        let projection = |p: &Process| {
            json!({"pid":p.pid,"create_time":p.birth_filetime.to_string(),
            "image":p.image,"session":self.session,"parent":p.parent})
        };
        let receipt = json!({"source":"Win32_Process snapshot before workload","boot_id":self.boot,
            "start_id":self.start_id,"root":projection(root),"worker":projection(worker)})
        .to_string();
        self.seal("launch-receipt.json", &receipt)?;
        self.worker = Some(worker.clone());
        self.root = Some(root.clone());
        self.profile = observed.profile;
        Ok(receipt)
    }

    fn module_receipt(&mut self, deadline: Instant) -> Result<String> {
        let worker = self.worker.clone().expect("process observation before modules");
        let response = self.call(
            "desktop",
            json!({"observe":"modules","start_id":self.start_id,
            "pid":worker.pid,"birth_filetime":worker.birth_filetime}),
            deadline,
            Transfers::default(),
        )?;
        let observation: Modules = decode(response)?;
        self.check_identity(&observation.identity)?;
        if !same_process(&observation.worker, &worker) {
            return Err(invalid("mapped module observation worker birth mismatch"));
        }
        let modules: Vec<_> = observation
            .modules
            .into_iter()
            .filter(|row| matches!(row["name"].as_str(), Some(UMD | COMPILER)))
            .collect();
        if modules.len() != 2
            || ![UMD, COMPILER]
                .iter()
                .all(|name| modules.iter().any(|row| row["name"] == *name))
        {
            return Err(infra("required mapped module observation is incomplete"));
        }
        let receipt = json!({"source":"GetProcessTimes/QueryFullProcessImageName/EnumProcessModulesEx/GetModuleInformation/GetModuleFileNameEx",
            "boot_id":self.boot,"start_id":self.start_id,"session_id":self.session,"pid":worker.pid,
            "create_time":worker.birth_filetime.to_string(),"image":worker.image,"observed_utc":observation.observed_utc,
            "modules":modules}).to_string();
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
            catalog_member: reply["trusted_member"] == true,
        })
    }

    fn invoke_and_wait_for_exit(&mut self, deadline: Instant) -> Result<()> {
        let before = self.observe("activity", deadline)?;
        let window = self.observe("window", deadline)?;
        let hwnd = window["hwnd"]
            .as_u64()
            .filter(|hwnd| *hwnd != 0)
            .ok_or_else(|| infra("missing Firefox window"))?;
        let invoke = self.call(
            "desktop",
            json!({"observe":"invoke","start_id":self.start_id,"hwnd":hwnd}),
            deadline,
            Transfers::default(),
        )?;
        self.check_identity(&decode(invoke.clone())?)?;
        if invoke["invoked"] != true {
            return Err(infra("Firefox workload invocation unconfirmed"));
        }
        let end = (self.wait_workload)(self.client, self.start_id, deadline)?;
        let after = self.observe("activity", deadline)?;
        let root = self.root.as_ref().expect("independent process observation");
        let worker = self.worker.as_ref().expect("independent worker observation");
        let owner = json!({"ownerPid":root.pid,
            "ownerCreatedUtc":filetime_utc(root.birth_filetime).ok_or_else(|| invalid("invalid Firefox root birth"))?,
            "moduleReceiptStatus":"captured","moduleReceiptSha256":self.module_digest});
        self.activity = json!({
            "desktop_before":field(&before,"desktop")?, "desktop_after":field(&after,"desktop")?,
            "process_before":field(&before,"process")?, "process_after":field(&after,"process")?,
            "engines":field(&after,"engines")?, "capture_run":owner.to_string(),
            "root":root.pid.to_string(),"worker":worker.pid.to_string(),"role":"gpu",
            "start":field(&invoke,"utc")?,"end":end,"profile":self.profile,"executable":self.executable,
        });
        self.seal("activity.json", self.activity.to_string())?;
        self.terminal_requested = true;
        let terminal = self.call(
            "exec",
            json!({"action":"stop","start_id":self.start_id}),
            deadline,
            Transfers::default(),
        )?;
        if terminal["forced"] != false || terminal["exit_code"] != 0 {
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
            json!({"action":"render","guest_dir":self.attempt.guest_dir,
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
        self.seal("capture.json", meta.to_string())?;
        Ok(Exports {
            metadata: meta.to_string(),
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

#[cfg(test)]
#[path = "strict_firefox_adapter_cases.rs"]
mod tests;
