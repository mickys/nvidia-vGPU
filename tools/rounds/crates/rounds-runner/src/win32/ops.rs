use super::*;
use rounds_core::runner_session::ErrorCode;
use rounds_runner::{
    Session, arguments,
    portable::{self, ScratchFile, scratch_result},
};
use serde::Deserialize;
use std::os::windows::fs::{MetadataExt, OpenOptionsExt};

fn denied() -> Failure {
    Failure::new(
        ErrorCode::AccessDenied,
        "path outside permitted roots or through a reparse point",
    )
}

fn bad(message: &str) -> Failure {
    Failure::new(ErrorCode::BadRequest, message)
}

fn beneath(path: &Path, root: &Path) -> bool {
    let path = path.to_string_lossy().to_uppercase();
    let root = root.to_string_lossy().to_uppercase();
    path.strip_prefix(&root).is_some_and(|tail| tail.starts_with('\\'))
}

fn check_reparse(path: &Path) -> Result<(), Failure> {
    for component in path.ancestors().filter(|ancestor| ancestor.has_root()) {
        match fs::symlink_metadata(component) {
            Ok(meta) if meta.file_attributes() & 0x400 != 0 => return Err(denied()),
            Err(error) if error.kind() != io::ErrorKind::NotFound => return Err(error.into()),
            _ => {}
        }
    }
    Ok(())
}

pub(super) fn tool_failed(output: &Execution) -> Failure {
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

fn read_ringlog(path: &Path, output: &Execution) -> Result<Vec<u8>, Failure> {
    let mut bytes = Vec::new();
    File::open(path)
        .map_err(|_| tool_failed(output))?
        .take(rounds_core::ringlog::MAX_BYTES as u64 + 1)
        .read_to_end(&mut bytes)?;
    Ok(bytes)
}

fn collect_ringlog(
    package: &Path,
    scratch_dir: &Path,
    id: u64,
    run: impl FnOnce(String, Vec<String>) -> Result<Execution, Failure>,
) -> Result<Reply, Failure> {
    let program = package.join("osvgpu-ringlog.exe");
    check_reparse(&program)?;
    match fs::metadata(&program) {
        Err(error) if error.kind() == io::ErrorKind::NotFound => {
            return Err(Failure::new(ErrorCode::NoProvider, "ringlog provider absent"));
        }
        Err(error) => return Err(error.into()),
        Ok(meta) if !meta.is_file() => {
            return Err(Failure::new(ErrorCode::ToolFailed, "ringlog provider is not a file"));
        }
        Ok(_) => {}
    }
    let path = scratch_dir.join(format!("ringlog-{id}.bin"));
    let _scratch = ScratchFile::new(path.clone());
    match fs::remove_file(&path) {
        Ok(()) => {}
        Err(error) if error.kind() == io::ErrorKind::NotFound => {}
        Err(error) => return Err(error.into()),
    }
    let output = run(
        program.to_string_lossy().into_owned(),
        vec!["--out".into(), path.to_string_lossy().into_owned()],
    )?;
    let events = rounds_runner::portable::ringlog_events(output.exit_code, &output.stdout)
        .ok_or_else(|| tool_failed(&output))?;
    let bytes = read_ringlog(&path, &output)?;
    if !rounds_core::ringlog::decode(&bytes).is_ok_and(|(count, _)| count == events) {
        return Err(tool_failed(&output));
    }
    Ok(Reply {
        result: json!({"events":events}),
        payload: Some(Box::new(io::Cursor::new(bytes))),
    })
}

pub(super) fn text(bytes: &[u8]) -> String {
    if bytes.starts_with(&[0xff, 0xfe]) || bytes.get(1) == Some(&0) {
        let bytes = bytes.strip_prefix(&[0xff, 0xfe]).unwrap_or(bytes);
        String::from_utf16_lossy(
            &bytes
                .as_chunks::<2>()
                .0
                .iter()
                .map(|p| u16::from_le_bytes([p[0], p[1]]))
                .collect::<Vec<_>>(),
        )
    } else {
        String::from_utf8_lossy(bytes).into_owned()
    }
}

fn field<'a>(output: &'a str, name: &str) -> Option<&'a str> {
    output
        .lines()
        .filter_map(|line| line.split_once(':'))
        .find_map(|(key, value)| key.trim().eq_ignore_ascii_case(name).then_some(value.trim()))
}

fn digest(bytes: &[u8]) -> String {
    use sha2::{Digest, Sha256};
    format!("{:x}", Sha256::digest(bytes))
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Empty {}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Get {
    guest_path: String,
    max_bytes: u64,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Hash {
    guest_paths: Vec<String>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Registry {
    key: String,
    values: Vec<String>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Device {
    instance_id: String,
    action: String,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct DriverFiles {
    instance_id: String,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Install {
    package_guest_dir: String,
    driver_ver: String,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Ringlog {
    package_guest_dir: String,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Cleanup {
    keep_job_id: Option<String>,
}

#[derive(Deserialize)]
#[serde(tag = "action", rename_all = "kebab-case", deny_unknown_fields)]
enum PaintCleanup {
    PaintInventory { job_id: String, test: String },
    PaintRemove { job_id: String, test: String },
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Desktop {
    umd_name: String,
}

#[derive(Deserialize)]
#[serde(tag = "action", rename_all = "lowercase", deny_unknown_fields)]
enum Verifier {
    Query {},
    Reset {},
    Set { flags: String, drivers: Vec<String> },
}

#[derive(Deserialize)]
#[serde(tag = "action", rename_all = "lowercase", deny_unknown_fields)]
enum Trace {
    Start {
        name: String,
        providers: Vec<Provider>,
    },
    Stop {
        name: String,
    },
    Render {
        guest_dir: String,
        etl_sha256: String,
        ci_evtx_sha256: String,
        tdh_reader: Option<(String, String)>,
    },
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Provider {
    guid: String,
    level: u32,
    keywords: Value,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct QualificationCatalog {
    action: String,
    member_path: String,
    member_sha256: String,
    catalog_path: String,
    catalog_sha256: String,
}

fn write_receipt(path: &Path, data: &[u8]) -> Result<(), Failure> {
    let pending = path.with_extension(format!(
        "{}.pending",
        path.extension().unwrap_or_default().to_string_lossy()
    ));
    let mut file = fs::OpenOptions::new().create_new(true).write(true).open(&pending)?;
    let cleanup = ScratchFile::new(pending.clone());
    file.write_all(data)?;
    file.sync_all()?;
    drop(file);
    if path.exists() {
        return Err(bad("strict Firefox evidence already exists"));
    }
    fs::rename(&pending, path)?;
    drop(cleanup);
    Ok(())
}

impl Windows {
    pub(super) fn allowed_path(&self, input: &str, write: bool) -> Result<PathBuf, Failure> {
        let path = normalize(input)?;
        let allowed = if write {
            ["media", "tests"]
                .iter()
                .any(|name| beneath(&path, &self.root.join(name)))
        } else {
            beneath(&path, &self.root)
                || [
                    r"C:\ProgramData\rounds",
                    r"C:\Windows\Minidump",
                    r"C:\Windows\System32\DriverStore\FileRepository",
                    r"C:\Windows\System32\drivers",
                    r"C:\Windows\LiveKernelReports",
                ]
                .iter()
                .any(|root| beneath(&path, Path::new(root)))
                || [
                    r"C:\Windows\MEMORY.DMP",
                    r"C:\Windows\INF\setupapi.dev.log",
                    r"C:\Windows\INF\setupapi.app.log",
                ]
                .iter()
                .any(|exact| path.to_string_lossy().eq_ignore_ascii_case(exact))
        };
        if !allowed {
            return Err(denied());
        }
        check_reparse(&path)?;
        Ok(path)
    }

    pub(super) fn in_box(
        &self,
        program: &str,
        args: Vec<String>,
        started: Instant,
        timeout: Duration,
    ) -> Result<Execution, Failure> {
        self.run_system(format!(r"C:\Windows\System32\{program}"), args, started, timeout)
    }

    fn run_system(
        &self,
        path: String,
        args: Vec<String>,
        started: Instant,
        timeout: Duration,
    ) -> Result<Execution, Failure> {
        process::execute(
            Exec {
                path,
                args,
                env: Default::default(),
                cwd: self.scratch.to_string_lossy().into_owned(),
                session: Session::System,
                stdin: None,
                paint: None,
            },
            None,
            started,
            timeout,
            None,
        )
    }

    pub(super) fn successful(
        &self,
        program: &str,
        args: Vec<String>,
        started: Instant,
        timeout: Duration,
    ) -> Result<Execution, Failure> {
        let output = self.in_box(program, args, started, timeout)?;
        if output.exit_code != 0 || output.stdout_truncated || output.stderr_truncated {
            return Err(tool_failed(&output));
        }
        Ok(output)
    }

    pub(super) fn dispatch(
        &mut self,
        id: u64,
        op: &str,
        args: Value,
        started: Instant,
        timeout: Duration,
    ) -> Result<Reply, Failure> {
        if started.elapsed() >= timeout {
            return Err(Failure::new(ErrorCode::Timeout, "operation deadline expired"));
        }
        match op {
            "get" => {
                let args: Get = arguments(args)?;
                let file = File::open(self.allowed_path(&args.guest_path, false)?)?;
                let bytes = file.metadata()?.len();
                if bytes > args.max_bytes {
                    return Err(Failure::new(ErrorCode::TooLarge, "file exceeds max_bytes"));
                }
                Ok(Reply {
                    result: json!({}),
                    payload: Some(Box::new(file.take(bytes))),
                })
            }
            "hash" => {
                let args: Hash = arguments(args)?;
                let mut files = Vec::new();
                for path in args.guest_paths {
                    let result = (|| {
                        let normalized = normalize(&path)?;
                        let browser = normalized
                            .file_name()
                            .and_then(|name| name.to_str())
                            .is_some_and(|name| {
                                name.eq_ignore_ascii_case("firefox.exe") || name.eq_ignore_ascii_case("msedge.exe")
                            });
                        let approved = if browser
                            && [r"C:\Program Files", r"C:\Program Files (x86)"]
                                .iter()
                                .any(|root| beneath(&normalized, Path::new(root)))
                        {
                            check_reparse(&normalized)?;
                            normalized
                        } else {
                            self.allowed_path(&path, false)?
                        };
                        use sha2::{Digest, Sha256};
                        let mut file = File::open(approved)?;
                        let observed = if browser {
                            browser_observe::canonical(&file)?.to_string_lossy().into_owned()
                        } else {
                            path.clone()
                        };
                        let bytes = file.metadata()?.len();
                        let mut digest = Sha256::new();
                        let mut buffer = [0; 65536];
                        loop {
                            if started.elapsed() >= timeout {
                                return Err(Failure::new(ErrorCode::Timeout, "hash deadline expired"));
                            }
                            let count = file.read(&mut buffer)?;
                            if count == 0 {
                                break;
                            }
                            digest.update(&buffer[..count]);
                        }
                        Ok((observed, bytes, format!("{:x}", digest.finalize())))
                    })();
                    files.push(match result {
                        Ok((observed, bytes, sha256)) => json!({"path":observed,"bytes":bytes,"sha256":sha256}),
                        Err(error) if matches!(error.code, ErrorCode::NotFound | ErrorCode::AccessDenied) => {
                            json!({"path":path,"error":error.code})
                        }
                        Err(error) => return Err(error),
                    });
                }
                Ok(json!({"files":files}).into())
            }
            "registry_get" => {
                let args: Registry = arguments(args)?;
                Ok(registry::values(&args.key, args.values)?.into())
            }
            "device" => {
                let args: Device = arguments(args)?;
                let action = match args.action.as_str() {
                    "disable" => "/disable-device",
                    "enable" => "/enable-device",
                    "restart" => "/restart-device",
                    _ => return Err(bad("unsupported device action")),
                };
                validate_instance(&args.instance_id)?;
                self.successful(
                    "pnputil.exe",
                    vec![action.into(), args.instance_id.clone()],
                    started,
                    timeout,
                )?;
                let device = self.device_info(args.instance_id, started, timeout)?;
                let data = text(&device.stdout);
                let problem_code = if let Some(raw) = field(&data, "Problem Code") {
                    let token = raw.split_whitespace().next().unwrap_or("");
                    token
                        .strip_prefix("0x")
                        .map_or_else(|| token.parse(), |raw| u32::from_str_radix(raw, 16))
                        .map_err(|_| tool_failed(&device))?
                } else if field(&data, "Status") == Some("Disabled") {
                    22
                } else {
                    0
                };
                Ok(json!({"problem_code":problem_code}).into())
            }
            "driver_files"
                if args["action"] == "qualification-drive-map"
                    && args.as_object().is_some_and(|args| args.len() == 1) =>
            {
                Ok(json!({"boot_id":self.boot_id,"drives":firefox_receipts::drive_mapping()?}).into())
            }
            "driver_files" if args["action"] == "qualification-catalog" => {
                self.qualification_catalog(arguments(args)?).map(Reply::from)
            }
            "driver_files" => {
                let args: DriverFiles = arguments(args)?;
                self.driver_files(args.instance_id, started, timeout).map(Reply::from)
            }
            "install" => {
                let args: Install = arguments(args)?;
                let package = self.allowed_path(&args.package_guest_dir, true)?;
                let installer = package.join("osvgpu-install-wddm.exe");
                let inf = package.join("osvgpu-wddm.inf");
                check_reparse(&installer)?;
                check_reparse(&inf)?;
                let output = self.run_system(
                    installer.to_string_lossy().into_owned(),
                    vec![inf.to_string_lossy().into_owned()],
                    started,
                    timeout,
                )?;
                let published = if matches!(output.exit_code, 0 | 3) {
                    let drivers = self.successful("pnputil.exe", vec!["/enum-drivers".into()], started, timeout)?;
                    let matching: Vec<_> = pnp_blocks(&text(&drivers.stdout))
                        .into_iter()
                        .filter_map(|block| {
                            let version = field(&block, "Driver Version")?.split_whitespace().last()?;
                            (version == args.driver_ver
                                && field(&block, "Original Name")?.eq_ignore_ascii_case("osvgpu-wddm.inf"))
                            .then(|| field(&block, "Published Name").map(str::to_owned))
                            .flatten()
                        })
                        .collect();
                    if matching.len() == 1 {
                        matching.into_iter().next()
                    } else {
                        None
                    }
                } else {
                    None
                };
                Ok(json!({"installer_exit":output.exit_code,"reboot_required":output.exit_code == 3,"published_name":published}).into())
            }
            "eventlog" if args.get("action").is_some() => self.ci_eventlog(arguments(args)?, started, timeout),
            "eventlog" => portable::export_eventlog(args, &self.scratch, |program, args| {
                self.successful(program, args, started, timeout).map(|_| ())
            }),
            "dumps" => {
                let _: Empty = arguments(args)?;
                dumps().map(Reply::from)
            }
            "adapters" => {
                let _: Empty = arguments(args)?;
                luid::query(self, started, timeout).map(Reply::from)
            }
            "screenshot" => capture::screenshot(self, id, arguments(args)?, started, timeout),
            "desktop" if args == json!({"paint_displays":true}) => {
                let output = process::execute(
                    Exec {
                        path: std::env::current_exe()?.to_string_lossy().into_owned(),
                        args: vec!["--paint-displays".into()],
                        env: Default::default(),
                        cwd: self.scratch.to_string_lossy().into_owned(),
                        session: Session::Interactive,
                        stdin: None,
                        paint: None,
                    },
                    None,
                    started,
                    timeout,
                    None,
                )?;
                if output.exit_code != 0 || output.stdout_truncated {
                    return Err(tool_failed(&output));
                }
                let displays: Value = serde_json::from_slice(&output.stdout).map_err(io::Error::other)?;
                Ok(displays.into())
            }
            "desktop" => {
                let args: Desktop = arguments(args)?;
                desktop::inspect(&args.umd_name, &mut self.logs).map(Reply::from)
            }
            "verifier" => self.verifier(arguments(args)?, started, timeout).map(Reply::from),
            "trace" => self.trace(arguments(args)?, started, timeout),
            "ringlog" => {
                let args: Ringlog = arguments(args)?;
                let package = self.allowed_path(&args.package_guest_dir, false)?;
                collect_ringlog(&package, &self.scratch, id, |program, args| {
                    self.run_system(program, args, started, timeout)
                })
            }
            "cleanup" => {
                if args.get("action").is_some() {
                    let action: PaintCleanup = arguments(args)?;
                    let (job_id, test, remove) = match action {
                        PaintCleanup::PaintInventory { job_id, test } => (job_id, test, false),
                        PaintCleanup::PaintRemove { job_id, test } => (job_id, test, true),
                    };
                    return self.paint_cleanup(&job_id, &test, remove).map(Reply::from);
                }
                if args.get("keep_job_id").is_none() {
                    return Err(bad("missing keep_job_id"));
                }
                let args: Cleanup = arguments(args)?;
                self.cleanup(args.keep_job_id.as_deref()).map(Reply::from)
            }
            _ => Err(bad("unsupported operation")),
        }
    }

    fn device_info(&self, instance: String, started: Instant, timeout: Duration) -> Result<Execution, Failure> {
        validate_instance(&instance)?;
        self.successful(
            "pnputil.exe",
            vec!["/enum-devices".into(), "/instanceid".into(), instance],
            started,
            timeout,
        )
    }

    fn driver_files(&self, instance: String, started: Instant, timeout: Duration) -> Result<Value, Failure> {
        let device = self.device_info(instance, started, timeout)?;
        let raw = text(&device.stdout);
        let bound = field(&raw, "Driver Name").ok_or_else(|| tool_failed(&device))?;
        let packages = self.successful(
            "pnputil.exe",
            vec!["/enum-drivers".into(), "/files".into()],
            started,
            timeout,
        )?;
        let block = pnp_blocks(&text(&packages.stdout))
            .into_iter()
            .find(|block| field(block, "Published Name") == Some(bound))
            .ok_or_else(|| Failure::new(ErrorCode::NotFound, "bound package absent from pnputil inventory"))?;
        let mut files = block
            .lines()
            .filter_map(|line| {
                let item = line.trim().strip_prefix("Driver Files:").unwrap_or(line).trim();
                item.to_ascii_lowercase()
                    .starts_with(r"c:\windows\system32\driverstore\filerepository\")
                    .then_some(item)
            })
            .collect::<Vec<_>>();
        files.sort_unstable();
        let inf = files
            .iter()
            .find(|path| path.to_ascii_lowercase().ends_with(".inf"))
            .ok_or_else(|| tool_failed(&packages))?;
        let inf = text(&fs::read(self.allowed_path(inf, false)?)?);
        let service = inf
            .lines()
            .filter_map(|line| line.split_once('='))
            .find_map(|(name, value)| {
                name.trim()
                    .eq_ignore_ascii_case("ServiceBinary")
                    .then_some(value.split(';').next().unwrap_or("").trim())
            })
            .ok_or_else(|| tool_failed(&packages))?;
        let name = service.rsplit('\\').next().unwrap_or("");
        let sys_path = if service.starts_with("%12%\\") {
            format!(r"C:\Windows\System32\drivers\{name}")
        } else {
            files
                .iter()
                .find(|file| {
                    file.rsplit('\\')
                        .next()
                        .is_some_and(|file| file.eq_ignore_ascii_case(name))
                })
                .ok_or_else(|| tool_failed(&packages))?
                .to_string()
        };
        let paths = rounds_core::binding::package::reported_paths(&inf, |relative| {
            let path = files
                .iter()
                .find(|path| rounds_core::binding::matches_package_path(path, relative))
                .ok_or_else(|| {
                    std::io::Error::new(std::io::ErrorKind::NotFound, "ICD manifest absent from inventory")
                })?;
            let allowed = self
                .allowed_path(path, false)
                .map_err(|_| std::io::Error::other("ICD path refused"))?;
            fs::read_to_string(allowed)
        })?;
        let umd_paths: Vec<_> = files
            .into_iter()
            .filter(|path| {
                paths
                    .iter()
                    .any(|relative| rounds_core::binding::matches_package_path(path, relative))
            })
            .collect();
        Ok(json!({"sys_path":sys_path,"umd_paths":umd_paths}))
    }

    fn verifier(&self, request: Verifier, started: Instant, timeout: Duration) -> Result<Value, Failure> {
        let (query, args) = match request {
            Verifier::Query {} => (true, vec!["/querysettings".into()]),
            Verifier::Reset {} => (false, vec!["/reset".into()]),
            Verifier::Set { flags, drivers } => {
                if drivers.is_empty()
                    || drivers.iter().any(|name| !name.ends_with(".sys") || !simple_name(name))
                    || flags
                        .strip_prefix("0x")
                        .and_then(|n| u32::from_str_radix(n, 16).ok())
                        .is_none()
                {
                    return Err(bad("invalid verifier flags or drivers"));
                }
                let mut args = vec!["/flags".into(), flags, "/driver".into()];
                args.extend(drivers);
                (false, args)
            }
        };
        let output = self.successful("verifier.exe", args, started, timeout)?;
        let raw_sha256 = digest(&output.stdout);
        if !query {
            return Ok(json!({"reboot_required":true,"raw_sha256":raw_sha256}));
        }
        rounds_runner::portable::verifier_query(&text(&output.stdout), raw_sha256).map_err(|_| tool_failed(&output))
    }

    fn ci_eventlog(
        &self,
        request: portable::CiEventlog,
        started: Instant,
        timeout: Duration,
    ) -> Result<Reply, Failure> {
        use portable::CiEventlog;
        use rounds_core::collectors::ci_bookmark::{Bookmark, CHANNEL};
        use std::time::SystemTime;

        let read = |limit| {
            let output = self.successful(
                "wevtutil.exe",
                vec![
                    "qe".into(),
                    CHANNEL.into(),
                    "/rd:true".into(),
                    "/c:1".into(),
                    "/f:xml".into(),
                ],
                started,
                limit,
            )?;
            let bookmark = Bookmark::from_xml(self.boot_id.clone(), &text(&output.stdout))
                .ok_or_else(|| Failure::new(ErrorCode::ToolFailed, "missing or invalid CI bookmark"))?;
            Ok::<_, Failure>((bookmark, SystemTime::now()))
        };
        let bookmark = match request {
            CiEventlog::Bookmark {
                before: None,
                capture_end_utc: None,
            } => read(timeout)?.0,
            CiEventlog::Bookmark {
                before: Some(before),
                capture_end_utc: Some(end),
            } if before.valid() && before.boot_id == self.boot_id => {
                portable::ending_ci_bookmark(&before, &end, || started.elapsed(), timeout, read, std::thread::sleep)?
            }
            CiEventlog::Export { before, after } if before.boot_id == self.boot_id => {
                return portable::export_ci(&before, &after, &self.scratch, |args| {
                    self.successful("wevtutil.exe", args, started, timeout).map(|_| ())
                });
            }
            _ => return Err(bad("invalid CI bookmark arguments or boot")),
        };
        Ok(json!(bookmark).into())
    }

    fn qualification_catalog(&self, args: QualificationCatalog) -> Result<Value, Failure> {
        use std::os::windows::fs::OpenOptionsExt as _;

        if args.action != "qualification-catalog" {
            return Err(bad("invalid qualification catalog action"));
        }
        let member = self.allowed_path(&args.member_path, false)?;
        let catalog = self.allowed_path(&args.catalog_path, true)?;
        if !["osvgpu-wddm-umd.dll", "osvgpu-shader-compiler.dll"]
            .iter()
            .any(|name| member.file_name().is_some_and(|base| base.eq_ignore_ascii_case(name)))
            || catalog.extension().is_none_or(|ext| !ext.eq_ignore_ascii_case("cat"))
        {
            return Err(bad("invalid strict Firefox catalog member or catalog path"));
        }
        // Keep both checked files open without sharing write or delete access.
        let open = |path: &Path| fs::OpenOptions::new().read(true).share_mode(1).open(path);
        let mut file = open(&member)?;
        let catalog_file = open(&catalog)?;
        if rounds_core::sha256(&mut file)? != args.member_sha256
            || rounds_core::sha256(&catalog_file)? != args.catalog_sha256
        {
            return Err(Failure::new(
                ErrorCode::DigestMismatch,
                "catalog or installed member digest mismatch",
            ));
        }
        use std::io::{Seek, SeekFrom};
        file.seek(SeekFrom::Start(0))?;
        let nt_path = firefox_receipts::nt_path(&file)?;
        let signer_sha256 = firefox_receipts::verify_catalog(&catalog, &member, &file)?;
        Ok(
            json!({"boot_id":self.boot_id,"member_path":args.member_path,"member_sha256":args.member_sha256,
            "catalog_sha256":args.catalog_sha256,"nt_path":nt_path,"trusted_member":signer_sha256.is_some(),"signer_sha256":signer_sha256}),
        )
    }

    fn render_firefox_trace(
        &self,
        directory: &str,
        etl_sha256: &str,
        ci_evtx_sha256: &str,
        tdh_reader: Option<(String, String)>,
        started: Instant,
        timeout: Duration,
    ) -> Result<Reply, Failure> {
        use rounds_core::collectors::{browser_etw::rendered_lines, ci_bookmark::filetime_utc, raw_etl};
        let path = |name| self.allowed_path(&format!("{}\\{name}", directory.trim_end_matches('\\')), true);
        let etl = path("kernel.etl")?;
        let evtx = path("ci.evtx")?;
        // Hold both raw inputs against changes while rendering or extracting TDH.
        use std::os::windows::fs::OpenOptionsExt as _;
        let open = |path: &Path| fs::OpenOptions::new().read(true).share_mode(1).open(path);
        let mut kernel = Vec::new();
        let etl_file = open(&etl)?;
        (&etl_file).take(128 * 1024 * 1024 + 1).read_to_end(&mut kernel)?;
        let evtx_file = open(&evtx)?;
        if digest(&kernel) != etl_sha256 || rounds_core::sha256(&evtx_file)? != ci_evtx_sha256 {
            return Err(Failure::new(
                ErrorCode::DigestMismatch,
                "raw strict Firefox export changed before render",
            ));
        }
        let trace = raw_etl::read(&kernel).map_err(|reason| Failure::new(ErrorCode::ToolFailed, reason))?;
        if !trace.gaps.is_empty() {
            return Err(Failure::new(ErrorCode::ToolFailed, trace.gaps.join(", ")));
        }
        let render = |input: &Path, output| {
            let execution = self.successful(
                "wevtutil.exe",
                vec![
                    "qe".into(),
                    input.to_string_lossy().into_owned(),
                    "/lf:true".into(),
                    "/rd:false".into(),
                    "/f:xml".into(),
                    "/e:Events".into(),
                ],
                started,
                timeout,
            )?;
            let (bytes, count) = rendered_lines(&text(&execution.stdout))
                .ok_or_else(|| Failure::new(ErrorCode::ToolFailed, "invalid rendered event XML"))?;
            write_receipt(&path(output)?, &bytes)?;
            Ok::<_, Failure>((digest(&bytes), count))
        };
        let (kernel_sha256, kernel_records) = render(&etl, "kernel.xml.txt")?;
        let (ci_sha256, ci_records) = render(&evtx, "ci.xml.txt")?;
        let provider = [
            0xd6, 0x2c, 0xfb, 0x22, 0x7b, 0x0e, 0x2b, 0x42, 0xa0, 0xc7, 0x2f, 0xad, 0x1f, 0xd0, 0xe7, 0x16,
        ];
        let provider_records = trace
            .events
            .iter()
            .filter(|event| event.provider == provider && matches!(event.id, 1 | 2 | 5 | 6))
            .count();
        let mut metadata = json!({"boot_id":self.boot_id,"boot":filetime_utc(trace.boot_filetime),
            "computer":std::env::var("COMPUTERNAME").map_err(|e| Failure::new(ErrorCode::ToolFailed,e.to_string()))?,
            "etl_sha256":etl_sha256,"ci_evtx_sha256":ci_evtx_sha256,"kernel_sha256":kernel_sha256,"ci_sha256":ci_sha256,
            "events_lost":trace.events_lost,"buffers_lost":trace.buffers_lost,"buffers_written":trace.buffers_written,
            "size_limited":kernel.len() >= 127 * 1024 * 1024,"provider_records":provider_records,
            "kernel_records":kernel_records,"ci_records":ci_records});
        if let Some((reader, sha256)) = tdh_reader {
            let exe = self.allowed_path(&reader, true)?;
            if exe != path("browser-etl-loss.exe")? {
                return Err(bad("TDH reader must be staged in this job directory"));
            }
            let exe_file = open(&exe)?;
            if rounds_core::sha256(&exe_file)? != sha256 {
                return Err(Failure::new(ErrorCode::DigestMismatch, "TDH reader digest mismatch"));
            }
            let output = self.run_system(
                exe.to_string_lossy().into_owned(),
                vec!["--payload-records".into(), etl.to_string_lossy().into_owned()],
                started,
                timeout,
            )?;
            if output.exit_code != 0 || output.stdout_truncated || output.stderr_truncated {
                return Err(tool_failed(&output));
            }
            write_receipt(&path("native-payload.jsonl")?, &output.stdout)?;
            metadata["native_payload_sha256"] = json!(digest(&output.stdout));
        }
        Ok(metadata.into())
    }

    fn trace(&mut self, trace: Trace, started: Instant, timeout: Duration) -> Result<Reply, Failure> {
        match trace {
            Trace::Start { name, providers }
                if simple_name(&name) && !providers.is_empty() && !self.trace_names.contains(&name) =>
            {
                let path = self.scratch.join(format!("{name}.etl"));
                let mut args = vec![
                    "start".into(),
                    name.clone(),
                    "-ets".into(),
                    "-o".into(),
                    path.to_string_lossy().into_owned(),
                ];
                let browser = name.starts_with("OSVGPU-browser-");
                if browser && providers.len() == 1 {
                    args.extend([
                        "-ct".into(),
                        "perf".into(),
                        "-bs".into(),
                        "64".into(),
                        "-nb".into(),
                        "32".into(),
                        "128".into(),
                        "-f".into(),
                        "bin".into(),
                        "-max".into(),
                        "128".into(),
                    ]);
                }
                for Provider { guid, level, keywords } in providers {
                    let keywords = if let Some(mask) = keywords.as_u64() {
                        format!("0x{mask:x}")
                    } else if let Some(mask) = keywords
                        .as_str()
                        .and_then(|s| s.strip_prefix("0x"))
                        .and_then(|s| u64::from_str_radix(s, 16).ok())
                    {
                        format!("0x{mask:x}")
                    } else {
                        return Err(bad("invalid provider keyword mask"));
                    };
                    if guid.len() != 38
                        || !guid.starts_with('{')
                        || !guid.ends_with('}')
                        || !guid[1..37].bytes().all(|b| b.is_ascii_hexdigit() || b == b'-')
                        || level > 255
                    {
                        return Err(bad("invalid trace provider"));
                    }
                    args.extend(["-p".into(), guid, keywords, level.to_string()]);
                }
                self.successful("logman.exe", args, started, timeout)?;
                self.trace_names.push(name);
                Ok(if browser {
                    json!({"capture_utc":rounds_core::collectors::ci_bookmark::guest_utc(std::time::SystemTime::now())})
                        .into()
                } else {
                    json!({}).into()
                })
            }
            Trace::Stop { name } if self.trace_names.contains(&name) => {
                let capture_utc = rounds_core::collectors::ci_bookmark::guest_utc(std::time::SystemTime::now());
                self.successful(
                    "logman.exe",
                    vec!["stop".into(), name.clone(), "-ets".into()],
                    started,
                    timeout,
                )?;
                self.trace_names.retain(|entry| entry != &name);
                let metadata = if name.starts_with("OSVGPU-browser-") {
                    json!({"format":"etl","capture_utc":capture_utc})
                } else {
                    json!({"format":"etl"})
                };
                scratch_result(self.scratch.join(format!("{name}.etl")), metadata)
            }
            Trace::Render {
                guest_dir,
                etl_sha256,
                ci_evtx_sha256,
                tdh_reader,
            } => self.render_firefox_trace(&guest_dir, &etl_sha256, &ci_evtx_sha256, tdh_reader, started, timeout),
            _ => Err(bad("invalid trace name, state, or providers")),
        }
    }

    pub(super) fn paint_image(&self, args: &Exec, expected_sha256: &str) -> Result<File, Failure> {
        let path = self.allowed_path(&args.path, false)?;
        let out = args
            .env
            .get("ROUNDS_OUT_DIR")
            .ok_or_else(|| bad("paint output directory is missing"))?;
        let out = self.allowed_path(out, true)?;
        let tests = self.root.join("tests");
        let probe_output = normalize(&args.args[2])?;
        let test_dir = out.parent().ok_or_else(denied)?;
        let job_dir = test_dir.parent().ok_or_else(denied)?;
        let job_id = job_dir.file_name().and_then(|id| id.to_str()).ok_or_else(denied)?;
        if rounds_core::result::job_id_kind(job_id) != Some("run")
            || test_dir
                .file_name()
                .and_then(|name| name.to_str())
                .is_none_or(|name| !simple_name(name))
            || job_dir.parent() != Some(tests.as_path())
            || !beneath(&path, &self.root.join("media").join(job_id))
            || out.file_name().is_none_or(|name| name != "out")
            || out.join("result.frames") != probe_output
        {
            return Err(denied());
        }
        // Keep the verified image open through execution, sharing reads only.
        let image = fs::OpenOptions::new()
            .read(true)
            .share_mode(1)
            .custom_flags(0x0020_0000)
            .open(path)?;
        let metadata = image.metadata()?;
        if !metadata.is_file()
            || metadata.file_attributes() & 0x400 != 0
            || !rounds_core::sha256(&image)?.eq_ignore_ascii_case(expected_sha256)
        {
            return Err(denied());
        }
        fs::create_dir_all(test_dir)?;
        check_reparse(test_dir)?;
        fs::create_dir(&out)?;
        Ok(image)
    }

    fn paint_cleanup(&self, job_id: &str, test: &str, remove: bool) -> Result<Value, Failure> {
        if rounds_core::result::job_id_kind(job_id) != Some("run") || !simple_name(test) {
            return Err(bad("invalid paint job or test"));
        }
        let out = self.root.join("tests").join(job_id).join(test).join("out");
        check_reparse(&out)?;
        let entries = match fs::read_dir(&out) {
            Ok(entries) => entries,
            Err(error) if error.kind() == io::ErrorKind::NotFound => {
                return Ok(json!({"present":false,"files":[]}));
            }
            Err(error) => return Err(error.into()),
        };
        let mut files = Vec::new();
        for entry in entries {
            let entry = entry?;
            if entry.file_name() != "result.frames" {
                return Err(denied());
            }
            let file = fs::OpenOptions::new()
                .read(true)
                .share_mode(1)
                .custom_flags(0x0020_0000)
                .open(entry.path())?;
            let meta = file.metadata()?;
            if !meta.is_file() || meta.file_attributes() & 0x400 != 0 {
                return Err(denied());
            }
            files.push(json!({
                "name":"result.frames", "bytes":meta.len(), "sha256":rounds_core::sha256(file)?
            }));
        }
        if remove {
            if !files.is_empty() {
                fs::remove_file(out.join("result.frames"))?;
            }
            // Never recurse. If anything was added, removal fails and the
            // host's intact intent can distinguish partial removal.
            fs::remove_dir(&out)?;
        }
        Ok(json!({"present":!remove,"files":if remove { Vec::new() } else { files }}))
    }

    fn cleanup(&self, keep: Option<&str>) -> Result<Value, Failure> {
        let mut removed = Vec::new();
        let mut bytes = 0u64;
        for category in ["media", "tests"] {
            let root = self.root.join(category);
            check_reparse(&root)?;
            let entries = match fs::read_dir(root) {
                Ok(entries) => entries,
                Err(error) if error.kind() == io::ErrorKind::NotFound => continue,
                Err(error) => return Err(error.into()),
            };
            for entry in entries {
                let entry = entry?;
                let name = entry.file_name().to_string_lossy().into_owned();
                if keep.is_some_and(|id| id.eq_ignore_ascii_case(&name)) {
                    continue;
                }
                let meta = fs::symlink_metadata(entry.path())?;
                if meta.is_dir() {
                    bytes += dir_bytes(&entry.path(), &meta)?;
                    fs::remove_dir_all(entry.path())?;
                    removed.push(name);
                }
            }
        }
        removed.sort();
        removed.dedup();
        Ok(json!({"removed":removed,"removed_bytes":bytes}))
    }
}

fn dir_bytes(path: &Path, meta: &fs::Metadata) -> io::Result<u64> {
    if meta.file_attributes() & 0x400 != 0 {
        return Ok(0);
    }
    if !meta.is_dir() {
        return Ok(meta.len());
    }
    let mut sum = 0;
    for entry in fs::read_dir(path)? {
        let entry = entry?;
        sum += dir_bytes(&entry.path(), &fs::symlink_metadata(entry.path())?)?;
    }
    Ok(sum)
}

fn simple_name(name: &str) -> bool {
    !name.is_empty()
        && !name.starts_with(['.', '-'])
        && !name.ends_with('.')
        && name.bytes().all(|b| b.is_ascii_alphanumeric() || b"_.-".contains(&b))
}

fn validate_instance(id: &str) -> Result<(), Failure> {
    if id.is_empty() || id.starts_with(['-', '/']) || id.contains(['\0', '\r', '\n']) {
        return Err(bad("invalid instance ID"));
    }
    Ok(())
}

fn pnp_blocks(raw: &str) -> Vec<String> {
    raw.replace("\r\n", "\n").split("\n\n").map(str::to_owned).collect()
}

fn dumps() -> Result<Value, Failure> {
    let mut paths = Vec::new();
    let full = PathBuf::from(r"C:\Windows\MEMORY.DMP");
    if full.is_file() {
        paths.push((full, "full"));
    }
    match fs::read_dir(r"C:\Windows\Minidump") {
        Ok(entries) => {
            for entry in entries {
                let entry = entry?;
                let path = entry.path();
                if entry.file_type()?.is_file() && path.extension().is_some_and(|ext| ext.eq_ignore_ascii_case("dmp")) {
                    paths.push((path, "mini"));
                }
            }
        }
        Err(error) if error.kind() == io::ErrorKind::NotFound => {}
        Err(error) => return Err(error.into()),
    }
    paths.sort_unstable();
    let mut result = Vec::new();
    for (path, kind) in paths {
        let meta = fs::metadata(&path)?;
        let mtime = super::file_mtime(meta.last_write_time())?;
        result.push(json!({"guest_path":path,"kind":kind,"bytes":meta.len(),"mtime_utc":mtime}));
    }
    Ok(json!({"dumps":result}))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn output(stdout: &[u8]) -> Execution {
        Execution {
            exit_code: 0,
            watchdog_expired: false,
            stdout: stdout.into(),
            stderr: Vec::new(),
            stdout_truncated: false,
            stderr_truncated: false,
        }
    }

    struct RinglogDir(PathBuf);

    impl RinglogDir {
        fn new(case: &str) -> Self {
            let path = std::env::temp_dir().join(format!("ringlog-{case}-{}", std::process::id()));
            fs::create_dir(&path).unwrap();
            Self(path)
        }
    }

    impl Drop for RinglogDir {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    #[test]
    fn ringlog_provider_lookup_errors() {
        let dir = RinglogDir::new("lookup");
        let run = |_, _| panic!("unusable provider launched");
        let absent = collect_ringlog(&dir.0, &dir.0, 1, run).err().unwrap();
        assert_eq!(absent.code, ErrorCode::NoProvider);

        fs::create_dir(dir.0.join("osvgpu-ringlog.exe")).unwrap();
        let directory = collect_ringlog(&dir.0, &dir.0, 1, run).err().unwrap();
        assert_eq!(directory.code, ErrorCode::ToolFailed);

        let invalid = dir.0.join("bad\0path");
        // A NUL path fails in check_reparse. To reach the later metadata
        // error arm, the lookup must succeed there and fail for a reason other
        // than NotFound on the second lookup (for example, a filesystem race).
        let error = collect_ringlog(&invalid, &dir.0, 1, run).err().unwrap();
        assert_eq!(
            error.code,
            Failure::from(fs::symlink_metadata(invalid.join("osvgpu-ringlog.exe")).unwrap_err()).code
        );
        assert_ne!(error.code, ErrorCode::NoProvider);
    }

    #[test]
    fn ringlog_output_and_scratch() {
        let dir = RinglogDir::new("output");
        let provider = dir.0.join("osvgpu-ringlog.exe");
        fs::write(&provider, []).unwrap();
        let scratch = dir.0.join("ringlog-17.bin");
        let other = dir.0.join("ringlog-16.bin");
        fs::write(&other, b"other request").unwrap();
        let mut raw = b"OSVGRING".to_vec();
        for field in [1u32, 32, 32, 0, 0, 0] {
            raw.extend(field.to_le_bytes());
        }
        for (case, stdout) in [
            ("missing", b"EVENTS 0\r\n".as_slice()),
            ("count", b"EVENTS 1\r\n"),
            ("ok", b"EVENTS 0\r\n"),
        ] {
            fs::write(&scratch, &raw).unwrap();
            let reply = collect_ringlog(&dir.0, &dir.0, 17, |program, args| {
                assert_eq!(Path::new(&program), provider);
                assert_eq!(args[0], "--out");
                assert_eq!(Path::new(&args[1]), scratch);
                assert!(!scratch.exists(), "stale output for {case}");
                if case != "missing" {
                    fs::write(&scratch, &raw).unwrap();
                }
                Ok(output(stdout))
            });
            if case == "ok" {
                let reply = reply.unwrap();
                assert_eq!(reply.result, json!({"events":0}));
                let mut bytes = Vec::new();
                reply.payload.unwrap().read_to_end(&mut bytes).unwrap();
                assert_eq!(bytes, raw);
            } else {
                assert_eq!(reply.err().unwrap().code, ErrorCode::ToolFailed, "{case}");
            }
            assert!(!scratch.exists());
        }
        assert_eq!(fs::read(other).unwrap(), b"other request");
    }

    #[test]
    fn ringlog_read_is_bounded() {
        let dir = RinglogDir::new("bounded");
        let path = dir.0.join("ringlog.bin");
        let limit = rounds_core::ringlog::MAX_BYTES;
        fs::write(&path, vec![0; limit * 2]).unwrap();
        assert_eq!(read_ringlog(&path, &output(b"EVENTS 0\r\n")).unwrap().len(), limit + 1);
    }
}
