use super::*;
use rounds_core::collectors::ci_bookmark::{filetime_utc, guest_utc};
use rounds_runner::portable::acquisition::{
    EventMatch, UPLOAD_ETL, UPLOAD_GUID, UPLOAD_KEY, UPLOAD_PROVIDER, binary_receipt, d3d_images, package_payload,
    pnp_channel, pnp_events, published_inf,
};
use std::time::SystemTime;

const CAPABILITIES: [&str; 4] = [
    "DriverCapsWddmVersionTrace",
    "DriverCapsVirtualAddressingTrace",
    "DriverCapsGpuMmuTrace",
    "NodeMetadataGpuMmuSupportedTrace",
];
const D3D_TRACE: &str = "OSVGPU-d3d-probe";

#[derive(Deserialize)]
pub(super) enum BinaryAction {
    #[serde(rename = "binary-capture")]
    Capture,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub(super) struct BinaryCapture {
    #[serde(rename = "action")]
    _action: BinaryAction,
    key: String,
    values: Vec<String>,
}

#[derive(Deserialize)]
enum PnpAction {
    #[serde(rename = "wddm-pnp")]
    Capture,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub(super) struct Pnp {
    #[serde(rename = "action")]
    _action: PnpAction,
    instance_id: String,
    since_utc: Option<String>,
    #[serde(default)]
    adapter_registration: bool,
    package: Option<Package>,
}

#[derive(Deserialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
enum PackageKind {
    Wddm,
    Wgl,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Package {
    published_inf: String,
    media_dir: String,
    kind: PackageKind,
    #[serde(default)]
    require_bound_base: bool,
    #[serde(default)]
    require_registered_wgl: bool,
    #[serde(default)]
    include_store_nt_paths: bool,
}

fn tool_failure(message: &str) -> Failure {
    Failure::new(ErrorCode::ToolFailed, message)
}

fn utc_key(value: &str) -> Option<(Duration, u32)> {
    let value = value.strip_suffix('Z')?;
    let (seconds, fraction) = value.split_once('.').unwrap_or((value, ""));
    if fraction.len() > 7 || !fraction.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    let fraction = format!("{fraction:0<7}").parse().ok()?;
    Some((rounds_core::parse_utc_seconds(&format!("{seconds}Z"))?, fraction))
}

fn json_payload(value: &Value) -> Result<Reply, Failure> {
    Ok(Reply {
        result: json!({"format":"json"}),
        payload: Some(Box::new(io::Cursor::new(
            serde_json::to_vec(value).map_err(io::Error::other)?,
        ))),
    })
}

impl Windows {
    pub(super) fn registry_capture(
        &self,
        id: u64,
        args: BinaryCapture,
        started: Instant,
        timeout: Duration,
    ) -> Result<Reply, Failure> {
        if args.values.is_empty() || args.values.len() > 64 || args.key.len() > 512 {
            return Err(bad("invalid binary capture selection"));
        }
        let receipt = binary_receipt(&registry::values(&args.key, args.values)?)?;
        // Reserve room in the response frame for stream digest and protocol metadata.
        if serde_json::to_vec(&receipt).map_err(io::Error::other)?.len() > rounds_core::runner_wire::MAX_FRAME_LEN / 2 {
            return Err(Failure::new(ErrorCode::TooLarge, "binary receipt exceeds frame budget"));
        }
        let path = self.scratch.join(format!("registry-{id}.reg"));
        let cleanup = ScratchFile::new(path.clone());
        self.successful(
            "reg.exe",
            vec!["export".into(), args.key, path.display().to_string(), "/y".into()],
            started,
            timeout,
        )?;
        cleanup.into_reply(json!({"format":"reg","binary":receipt}))
    }

    fn boot_capture(&self, started: Instant, timeout: Duration) -> Result<String, Failure> {
        let result = self.run_system(
            std::env::current_exe()?.display().to_string(),
            vec!["--dwm-boot-time".into()],
            started,
            timeout,
        )?;
        if result.exit_code != 0 || result.stdout_truncated {
            return Err(tool_failed(&result));
        }
        let stamp: Value = serde_json::from_slice(&result.stdout).map_err(io::Error::other)?;
        stamp["utc"]
            .as_u64()
            .and_then(filetime_utc)
            .ok_or_else(|| tool_failure("missing WMI boot timestamp"))
    }

    pub(super) fn wddm_pnp(&self, args: Pnp, started: Instant, timeout: Duration) -> Result<Reply, Failure> {
        validate_instance(&args.instance_id)?;
        let boot = self.boot_capture(started, timeout)?;
        let capture = guest_utc(SystemTime::now());
        let since = args.since_utc.as_deref().unwrap_or(&boot);
        // Keep XPath literals free of quoting and expression characters; wevtutil validates the date.
        if utc_key(since)
            .zip(utc_key(&capture))
            .is_none_or(|(since, end)| since > end)
        {
            return Err(bad("invalid UTC event window"));
        }
        let pnp = self.successful(
            "pnputil.exe",
            vec![
                "/enum-devices".into(),
                "/instanceid".into(),
                args.instance_id.clone(),
                "/drivers".into(),
                "/services".into(),
                "/properties".into(),
            ],
            started,
            timeout,
        )?;
        let raw = text(&pnp.stdout);
        let observed = field(&raw, "Instance ID").or_else(|| field(&raw, "Device Instance ID"));
        if !observed.is_some_and(|id| id.eq_ignore_ascii_case(&args.instance_id)) {
            return Err(tool_failure("PnP inventory did not report the requested instance"));
        }
        let status = field(&raw, "Status");
        let problem_code = match field(&raw, "Problem Code") {
            Some(code) => code.split_whitespace().next().and_then(|code| {
                code.strip_prefix("0x")
                    .map_or_else(|| code.parse(), |raw| u32::from_str_radix(raw, 16))
                    .ok()
            }),
            None if status == Some("Started") => Some(0),
            None if status == Some("Disabled") => Some(22),
            None => None,
        };
        let mut service = serde_json::Map::new();
        for action in ["qc", "query"] {
            let output = self.successful("sc.exe", vec![action.into(), "osvgpu-wddm".into()], started, timeout)?;
            service.insert(action.into(), json!(text(&output.stdout)));
        }
        let mut channels = Vec::new();
        let selection = EventMatch::Instance(&args.instance_id);
        for (channel, provider, event_start, selection, require_enabled) in [
            (
                "Microsoft-Windows-Kernel-PnP/Configuration",
                "",
                since,
                selection,
                false,
            ),
            (
                "System",
                "Provider[@Name='Microsoft-Windows-Kernel-PnP'] and ",
                since,
                selection,
                false,
            ),
            (
                "Microsoft-Windows-Kernel-PnP/Device Management",
                "Provider[@Name='Microsoft-Windows-Kernel-PnP'] and EventID=1011 and ",
                boot.as_str(),
                EventMatch::Removal(&args.instance_id),
                true,
            ),
            (
                "Microsoft-Windows-DxgKrnl-Admin",
                "Provider[@Name='Microsoft-Windows-DxgKrnl'] and (EventID=457 or EventID=549) and ",
                boot.as_str(),
                EventMatch::Candidate,
                true,
            ),
        ] {
            if require_enabled && !args.adapter_registration {
                continue;
            }
            let metadata = pnp_channel(
                channel,
                "Metadata",
                self.successful("wevtutil.exe", vec!["gl".into(), channel.into()], started, timeout),
            )?;
            let metadata = text(&metadata.stdout);
            let enabled = match field(&metadata, "enabled") {
                Some("true") => true,
                Some("false") => false,
                _ => return Err(tool_failure("MetadataError=missing channel enable state")),
            };
            if require_enabled && !enabled {
                return Err(tool_failure(&format!("{channel} EvidenceError=ChannelDisabled")));
            }
            let query = format!(
                "/q:*[System[{provider}TimeCreated[@SystemTime >= '{event_start}' and @SystemTime <= '{capture}']]]"
            );
            let xml = pnp_channel(
                channel,
                "Query",
                self.query_xml(channel, false, Some(query), started, timeout),
            )?;
            let (scanned, records) = pnp_events(&xml, selection)?;
            channels.push(json!({"channel":channel,"enabled":enabled,"since_utc":event_start,
                "scanned":scanned,"records":records,"unattributed":matches!(selection, EventMatch::Candidate)}));
        }
        let bound = field(&raw, "Driver Name");
        let package = args
            .package
            .map(|p| self.pnp_package(&args.instance_id, bound, p, started, timeout))
            .transpose()?;
        json_payload(
            &json!({"instance_id":args.instance_id,"boot_id":self.boot_id,"boot_utc":boot,
            "capture_utc":capture,"since_utc":since,"bound_inf":bound,"problem_code":problem_code,"pnputil":raw,"service":service,
            "channels":channels,"package":package}),
        )
    }

    fn query_xml(
        &self,
        source: &str,
        file: bool,
        query: Option<String>,
        started: Instant,
        timeout: Duration,
    ) -> Result<String, Failure> {
        let mut args = vec![
            "qe".into(),
            source.into(),
            "/rd:false".into(),
            "/f:xml".into(),
            "/e:Events".into(),
        ];
        if file {
            args.push("/lf:true".into());
        }
        args.extend(query);
        Ok(text(&self.successful("wevtutil.exe", args, started, timeout)?.stdout))
    }

    fn pnp_package(
        &self,
        instance: &str,
        bound: Option<&str>,
        args: Package,
        started: Instant,
        timeout: Duration,
    ) -> Result<Value, Failure> {
        let wddm = args.kind == PackageKind::Wddm;
        if !published_inf(&args.published_inf)
            || (wddm && args.require_registered_wgl)
            || (!wddm && (args.require_bound_base || args.include_store_nt_paths))
        {
            return Err(bad("invalid WDDM/WGL package verification options"));
        }
        if args.require_bound_base && !bound.is_some_and(|name| name.eq_ignore_ascii_case(&args.published_inf)) {
            return Err(tool_failure("device is not bound to the requested base package"));
        }
        let stem = if wddm { "osvgpu-wddm" } else { "osvgpu-wgl" };
        let class = if wddm { "Display" } else { "Extension" };
        let inf = format!("{stem}.inf");
        let cat = format!("{stem}.cat");
        let media = self.allowed_path(&args.media_dir, true)?;
        check_reparse(&media.join(&inf))?;
        let media_inf = text(&fs::read(media.join(&inf))?);
        let mut files = package_payload(&media_inf, &cat)?;
        let icd = "osvgpu-gl-icd.dll";
        let firefox = ["osvgpu-wddm-umd.dll", "osvgpu-shader-compiler.dll"];
        if (args.require_registered_wgl && !files.contains(icd))
            || (args.include_store_nt_paths && firefox.iter().any(|name| !files.contains(*name)))
        {
            return Err(tool_failure("requested DLLs are absent from media INF"));
        }
        let output = self.successful(
            "dism.exe",
            vec![
                "/English".into(),
                "/Online".into(),
                "/Get-DriverInfo".into(),
                format!("/Driver:{}", args.published_inf),
                format!("/LogPath:{}", self.scratch.join("pnp-dism.log").display()),
                format!("/ScratchDir:{}", self.scratch.display()),
            ],
            started,
            timeout,
        )?;
        let report = text(&output.stdout);
        if !field(&report, "Class Name").is_some_and(|name| name.eq_ignore_ascii_case(class)) {
            return Err(tool_failure("unexpected package class"));
        }
        let store = portable::driver_store_inf(&report, &args.published_inf)
            .ok_or_else(|| tool_failure("missing verified Driver Store path"))?;
        let store = self.allowed_path(&store, false)?;
        let dir = store
            .parent()
            .ok_or_else(|| tool_failure("missing Driver Store package directory"))?;
        let dirname = dir
            .file_name()
            .unwrap_or_default()
            .to_string_lossy()
            .to_ascii_lowercase();
        let suffix = dirname.strip_prefix(&format!("{inf}_amd64_")).unwrap_or_default();
        if store.file_name().is_none_or(|name| !name.eq_ignore_ascii_case(&inf))
            || suffix.is_empty()
            || !suffix.bytes().all(|byte| byte.is_ascii_hexdigit())
        {
            return Err(tool_failure("unexpected Driver Store package identity"));
        }
        files.extend([inf, cat]);
        let mut receipts = Vec::new();
        for name in files {
            let expected = media.join(&name);
            let actual = dir.join(&name);
            check_reparse(&expected)?;
            check_reparse(&actual)?;
            let (_, expected) = hash_file(&mut File::open(expected)?, started, timeout)?;
            let mut file = fs::OpenOptions::new().read(true).share_mode(1).open(actual)?;
            let (bytes, sha256) = hash_file(&mut file, started, timeout)?;
            if sha256 != expected {
                return Err(Failure::new(
                    ErrorCode::DigestMismatch,
                    format!("package hash mismatch: {name}"),
                ));
            }
            let nt_path = (args.include_store_nt_paths && firefox.contains(&name.as_str()))
                .then(|| firefox_receipts::nt_path(&file))
                .transpose()?;
            receipts.push(json!({"file":name,"sha256":sha256,"bytes":bytes,"nt_path":nt_path}));
        }
        let mut registered = None;
        if args.require_registered_wgl {
            let device_key = format!(r"HKLM\SYSTEM\CurrentControlSet\Enum\{instance}");
            let entry = read_string(&device_key, "Driver")?;
            let lower = entry.to_ascii_lowercase();
            let leaf = lower
                .strip_prefix(r"{4d36e968-e325-11ce-bfc1-08002be10318}\")
                .unwrap_or_default();
            if leaf.len() != 4 || !leaf.bytes().all(|b| b.is_ascii_digit()) {
                return Err(tool_failure("unexpected display class driver key"));
            }
            let class_key = format!(r"HKLM\SYSTEM\CurrentControlSet\Control\Class\{entry}");
            let found = read_string(&class_key, "OpenGLDriverName")?;
            if !found.eq_ignore_ascii_case(&dir.join(icd).to_string_lossy()) {
                return Err(tool_failure("OpenGLDriverName differs from verified Driver Store ICD"));
            }
            registered = Some(json!({"driver_key":entry,"icd_path":found}));
        }
        Ok(
            json!({"published_inf":args.published_inf,"repository_inf":store,"class":class,
            "bound_base_checked":args.require_bound_base,"files":receipts,"registered_wgl":registered}),
        )
    }
}

fn read_string(key: &str, name: &str) -> Result<String, Failure> {
    let values = registry::values(key, vec![name.into()])?;
    let row = &values["values"][0];
    row["value"]
        .as_str()
        .filter(|_| row["type"] == "REG_SZ")
        .map(str::to_owned)
        .ok_or_else(|| tool_failure("missing expected REG_SZ value"))
}

impl Windows {
    fn upload_setting(
        &self,
        key: &str,
        name: &str,
        kind: &str,
        value: &str,
        started: Instant,
        timeout: Duration,
    ) -> Result<(), Failure> {
        self.successful(
            "reg.exe",
            vec![
                "add".into(),
                format!(r"HKLM\{key}"),
                "/v".into(),
                name.into(),
                "/t".into(),
                kind.into(),
                "/d".into(),
                value.into(),
                "/f".into(),
            ],
            started,
            timeout,
        )?;
        Ok(())
    }

    pub(super) fn upload_arm(&self, started: Instant, timeout: Duration) -> Result<Value, Failure> {
        let etl = Path::new(UPLOAD_ETL);
        check_reparse(etl)?;
        if etl.try_exists()? {
            return Err(bad("preserve or relocate the previous upload ETL before arming"));
        }
        let output_dir = etl.parent().ok_or_else(|| bad("missing upload output directory"))?;
        fs::create_dir_all(output_dir)?;
        let session = |name, kind, value| self.upload_setting(UPLOAD_KEY, name, kind, value, started, timeout);
        // Keep a partially configured session disabled if any write fails.
        session("Start", "REG_DWORD", "0")?;
        session("Guid", "REG_SZ", UPLOAD_GUID)?;
        session("FileName", "REG_SZ", UPLOAD_ETL)?;
        for (name, value) in [
            ("BufferSize", "1024"),
            ("MinimumBuffers", "8"),
            ("MaximumBuffers", "64"),
            ("LogFileMode", "1"),
            ("MaxFileSize", "512"),
        ] {
            session(name, "REG_DWORD", value)?;
        }
        let provider_key = format!(r"{UPLOAD_KEY}\{UPLOAD_PROVIDER}");
        for (name, kind, value) in [
            ("Enabled", "REG_DWORD", "1"),
            ("EnableLevel", "REG_DWORD", "5"),
            ("MatchAnyKeyword", "REG_QWORD", "2"),
        ] {
            self.upload_setting(&provider_key, name, kind, value, started, timeout)?;
        }
        self.upload_setting(
            r"SYSTEM\CurrentControlSet\Control\Session Manager\Power",
            "HiberbootEnabled",
            "REG_DWORD",
            "0",
            started,
            timeout,
        )?;
        session("Start", "REG_DWORD", "1")?;
        Ok(json!({"armed":true,"guest_path":UPLOAD_ETL,"boot_id":self.boot_id}))
    }

    pub(super) fn upload_disarm(&self, stop: bool, started: Instant, timeout: Duration) -> Result<Value, Failure> {
        self.upload_setting(UPLOAD_KEY, "Start", "REG_DWORD", "0", started, timeout)?;
        if stop {
            self.successful(
                "logman.exe",
                vec!["stop".into(), "osvgpu-upload".into(), "-ets".into()],
                started,
                timeout,
            )?;
        }
        Ok(json!({"armed":false,"stopped":stop}))
    }

    pub(super) fn upload_export(&self, started: Instant, timeout: Duration) -> Result<Reply, Failure> {
        let etl = Path::new(UPLOAD_ETL);
        check_reparse(etl)?;
        // A stopped ETL permits this read handle; an active writer does not.
        let _hold = fs::OpenOptions::new().read(true).share_mode(1).open(etl)?;
        let csv = self.scratch.join("upload.csv");
        let cleanup = ScratchFile::new(csv.clone());
        self.successful(
            "tracerpt.exe",
            vec![
                UPLOAD_ETL.into(),
                "-o".into(),
                csv.display().to_string(),
                "-of".into(),
                "CSV".into(),
                "-y".into(),
            ],
            started,
            timeout,
        )?;
        cleanup.into_reply(json!({"format":"csv"}))
    }

    pub(super) fn d3d_probe(
        &mut self,
        probe: &str,
        mode: &str,
        started: Instant,
        timeout: Duration,
    ) -> Result<Reply, Failure> {
        let probe = self.allowed_path(probe, true)?;
        if probe
            .file_name()
            .is_none_or(|name| !name.eq_ignore_ascii_case("osvgpu-api-probe.exe"))
            || !matches!(mode, "d3d9" | "d3d11" | "d3d12")
        {
            return Err(bad("invalid Direct3D probe executable or mode"));
        }
        if self.trace_names.iter().any(|name| name == D3D_TRACE) {
            return Err(bad("Direct3D probe trace already active"));
        }
        let etl = self.scratch.join("d3d-probe.etl");
        let cleanup = ScratchFile::new(etl.clone());
        self.successful(
            "logman.exe",
            vec![
                "start".into(),
                D3D_TRACE.into(),
                "-ets".into(),
                "-o".into(),
                etl.display().to_string(),
                "-p".into(),
                "{22FB2CD6-0E7B-422B-A0C7-2FAD1FD0E716}".into(),
                "0x40".into(),
                "5".into(),
                "-bs".into(),
                "256".into(),
                "-nb".into(),
                "32".into(),
                "128".into(),
                "-max".into(),
                "128".into(),
            ],
            started,
            timeout,
        )?;
        self.trace_names.push(D3D_TRACE.into());
        // Reserve time to stop the trace even when the interactive probe times out.
        let output = process::execute(
            Exec {
                path: probe.display().to_string(),
                args: vec![mode.into()],
                cwd: probe
                    .parent()
                    .ok_or_else(|| bad("probe directory missing"))?
                    .display()
                    .to_string(),
                session: Session::Interactive,
                env: Default::default(),
                stdin: None,
                paint: None,
            },
            None,
            started,
            timeout.saturating_sub(Duration::from_secs(5)),
            None,
        );
        let stop = self.successful(
            "logman.exe",
            vec!["stop".into(), D3D_TRACE.into(), "-ets".into()],
            started,
            timeout,
        );
        if stop.is_ok() {
            self.trace_names.retain(|name| name != D3D_TRACE);
        }
        let output = output?;
        stop?;
        if output.stdout_truncated || output.stderr_truncated {
            return Err(tool_failed(&output));
        }
        let pid = output
            .pid
            .ok_or_else(|| tool_failure("interactive probe did not report a PID"))?;
        let raw = fs::read(&etl)?;
        let parsed = rounds_core::collectors::raw_etl::read(&raw).map_err(tool_failure)?;
        if parsed.events_lost != 0
            || parsed.buffers_lost != 0
            || !parsed.gaps.is_empty()
            || raw.len() >= 127 * 1024 * 1024
        {
            return Err(tool_failure("Direct3D image trace incomplete"));
        }
        let xml = self.query_xml(
            &etl.display().to_string(),
            true,
            Some("/q:*[System[(EventID=5 or EventID=6)]]".into()),
            started,
            timeout,
        )?;
        let images = d3d_images(&xml, &[pid])?;
        let caps = registry::values(
            r"HKLM\SYSTEM\CurrentControlSet\Services\osvgpu-wddm\Parameters",
            CAPABILITIES.map(str::to_owned).to_vec(),
        )
        .or_else(|failure| {
            if failure.code == ErrorCode::NotFound {
                Ok(Value::Null)
            } else {
                Err(failure)
            }
        })?;
        let adapters = self.successful(
            "pnputil.exe",
            vec![
                "/enum-devices".into(),
                "/class".into(),
                "Display".into(),
                "/drivers".into(),
            ],
            started,
            timeout,
        )?;
        let receipt = json!({"format":"etl","mode":mode,"pid":pid,"exit_code":output.exit_code,
            "stdout":text(&output.stdout),"stderr":text(&output.stderr),"image_events":images,
            "display_adapters":text(&adapters.stdout),"miniport_capabilities":caps});
        if serde_json::to_vec(&receipt).map_err(io::Error::other)?.len() > rounds_core::runner_wire::MAX_FRAME_LEN / 2 {
            return Err(Failure::new(
                ErrorCode::TooLarge,
                "Direct3D trace receipt exceeds frame budget",
            ));
        }
        cleanup.into_reply(receipt)
    }
}
