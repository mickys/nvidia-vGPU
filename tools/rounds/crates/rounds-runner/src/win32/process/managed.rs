use super::*;
use crate::win32::{browser_observe, trust};
use interactive::{ConsoleWorker, check_service_pipe, connect, new_pipe, recv_json, send_json, spawn};
use rounds_runner::edge_activity::{
    EdgeActivity,
    win32::{self as edge, WorkerEnds},
};
use rounds_runner::{Browser, BrowserFile, BrowserLauncher, BrowserStart, DesktopObservation, ManagedTerminal};
use serde::{Deserialize, Serialize};
use std::os::windows::fs::OpenOptionsExt;

#[derive(Serialize, Deserialize)]
struct Start {
    start_id: u64,
    request: BrowserStart,
    profile: PathBuf,
}

#[derive(Serialize, Deserialize)]
enum Command {
    Observe {
        selector: DesktopObservation,
        timeout_ms: u64,
    },
    Terminal {
        stop: bool,
    },
}

#[derive(Serialize, Deserialize)]
struct WireError {
    code: ErrorCode,
    message: String,
}

impl From<Failure> for WireError {
    fn from(error: Failure) -> Self {
        Self {
            code: error.code,
            message: error.message,
        }
    }
}

impl From<WireError> for Failure {
    fn from(error: WireError) -> Self {
        Self::new(error.code, error.message)
    }
}

#[derive(Serialize, Deserialize)]
struct Terminal {
    evidence: Vec<BrowserFile>,
    code: u32,
    forced: bool,
    stdout: usize,
    stderr: usize,
    stdout_truncated: bool,
    stderr_truncated: bool,
}

pub(in crate::win32) struct ManagedWorker {
    worker: ConsoleWorker,
    pipe: File,
    evidence: PathBuf,
    firefox_token: Option<OwnedHandle>,
    worker_failed: bool,
}

impl Drop for ManagedWorker {
    fn drop(&mut self) {
        let handle = self.worker.0.as_raw_handle();
        // SAFETY: this is the owned worker process. Wait briefly for its
        // session job and open scratch handles to close before cleanup.
        unsafe {
            TerminateProcess(handle, 1);
            WaitForSingleObject(handle, 1000);
        }
    }
}

const OUTPUT_LIMIT: usize = rounds_runner::portable::MAX_OUTPUT;

impl ManagedWorker {
    pub(in crate::win32) fn is_firefox(&self) -> bool {
        self.firefox_token.is_some()
    }

    pub(in crate::win32) fn start(
        start_id: u64,
        request: BrowserStart,
        profile: PathBuf,
        received: Instant,
        timeout: Duration,
    ) -> Result<(Self, BrowserLauncher), Failure> {
        with_ready_console(received, timeout, |session, token| {
            profile_container(&token, &profile)?;
            let (name, pipe) = new_pipe()?;
            if stopped() || received.elapsed() >= timeout {
                return Err(Failure::new(ErrorCode::Timeout, "managed worker request expired"));
            }
            crate::console_ready::check_managed_session(session, console())?;
            let (worker, pid) = spawn(&token, &name, "--managed-worker")?;
            connect(&pipe, &worker.0, pid, received, timeout)?;
            let mut managed = Self {
                worker,
                pipe: File::from(pipe),
                evidence: profile.join("evidence"),
                firefox_token: (request.browser == Browser::Firefox).then_some(token),
                worker_failed: false,
            };
            let launcher = managed.exchange(
                received,
                timeout,
                || Ok(()),
                |pipe| {
                    send_json(
                        pipe,
                        &Start {
                            start_id,
                            request,
                            profile,
                        },
                    )?;
                    recv_json::<Result<BrowserLauncher, WireError>>(pipe)?.map_err(Failure::from)
                },
            )?;
            Ok((managed, launcher))
        })
    }

    fn exchange<T: Send>(
        &mut self,
        received: Instant,
        timeout: Duration,
        host_check: impl FnMut() -> io::Result<()>,
        call: impl FnOnce(&mut File) -> Result<T, Failure> + Send,
    ) -> Result<T, Failure> {
        let pipe = &mut self.pipe;
        let worker = &self.worker.0;
        std::thread::scope(|scope| {
            let (send, receive) = std::sync::mpsc::sync_channel(1);
            scope.spawn(move || {
                let _ = send.send(call(pipe));
            });
            let result = rounds_runner::portable::wait_managed(
                &receive,
                || {
                    if stopped() {
                        Duration::ZERO
                    } else {
                        timeout.saturating_sub(received.elapsed())
                    }
                },
                host_check,
            );
            if result.is_err() {
                self.worker_failed = true;
                // SAFETY: this is the owned console worker. Closing its job
                // and pipe unblocks the exchange thread and kills the tree.
                unsafe { TerminateProcess(worker.as_raw_handle(), 1) };
            }
            result?
        })
    }

    pub(in crate::win32) fn observe(
        &mut self,
        selector: DesktopObservation,
        received: Instant,
        timeout: Duration,
    ) -> Result<Value, Failure> {
        self.exchange(
            received,
            timeout,
            || Ok(()),
            |pipe| {
                send_json(
                    pipe,
                    &Command::Observe {
                        selector,
                        timeout_ms: timeout.saturating_sub(received.elapsed()).as_millis() as u64,
                    },
                )?;
                recv_json::<Result<Value, WireError>>(pipe)?.map_err(Failure::from)
            },
        )
    }

    pub(in crate::win32) fn terminal(
        mut self,
        stop: bool,
        received: Instant,
        timeout: Duration,
        mut host_check: impl FnMut() -> io::Result<()>,
    ) -> Result<ManagedTerminal, Failure> {
        let evidence_dir = self.evidence.to_string_lossy().into_owned();
        if let Some(token) = self.firefox_token.as_ref().filter(|_| stop && self.worker_failed) {
            host_check()?;
            let wait = timeout.saturating_sub(received.elapsed()).as_millis().min(1000) as u32;
            // SAFETY: this is the owned worker that exchange terminated.
            if unsafe { WaitForSingleObject(self.worker.0.as_raw_handle(), wait) } == 0 {
                let profile = self.evidence.with_file_name("profile");
                let evidence = collect_as_browser_user(token, &profile, &self.evidence)?;
                return Ok(ManagedTerminal {
                    output: Execution {
                        pid: None,
                        exit_code: 1,
                        watchdog_expired: true,
                        stdout: Vec::new(),
                        stderr: Vec::new(),
                        stdout_truncated: false,
                        stderr_truncated: false,
                    },
                    forced: true,
                    evidence_dir,
                    evidence,
                });
            }
        }
        self.exchange(received, timeout, host_check, |pipe| {
            send_json(pipe, &Command::Terminal { stop })?;
            let reply = recv_json::<Result<Terminal, WireError>>(pipe)?.map_err(Failure::from)?;
            if reply.stdout > OUTPUT_LIMIT || reply.stderr > OUTPUT_LIMIT {
                return Err(Failure::new(ErrorCode::Io, "managed worker output exceeds limit"));
            }
            let mut stdout = vec![0; reply.stdout];
            let mut stderr = vec![0; reply.stderr];
            pipe.read_exact(&mut stdout)?;
            pipe.read_exact(&mut stderr)?;
            Ok(ManagedTerminal {
                output: Execution {
                    pid: None,
                    exit_code: reply.code,
                    watchdog_expired: false,
                    stdout,
                    stderr,
                    stdout_truncated: reply.stdout_truncated,
                    stderr_truncated: reply.stderr_truncated,
                },
                forced: reply.forced,
                evidence_dir,
                evidence: reply.evidence,
            })
        })
    }
}

struct BrowserJob {
    browser: Browser,
    child: LocalChild,
    launcher: BrowserLauncher,
    image: PathBuf,
    image_lock: File,
    profile: PathBuf,
    deadline: Instant,
    edge: Option<EdgeActivity<WorkerEnds>>,
}

fn prepare(start: Start) -> Result<BrowserJob, Failure> {
    let BrowserStart {
        browser,
        expected_sha256,
        lifetime_ms,
        path,
        mut args,
        mut env,
        cwd,
        ..
    } = start.request;
    let file = fs::OpenOptions::new().read(true).share_mode(1).open(&path)?;
    // Resolve the path from the locked handle so the hash and launch use the same image.
    let image = browser_observe::canonical(&file)?;
    rounds_runner::qualification::verify_pin(
        browser,
        &path,
        &image.to_string_lossy(),
        image.file_name().and_then(|name| name.to_str()).unwrap_or_default(),
        &expected_sha256,
        &rounds_core::sha256(&file)?,
    )?;
    if browser == Browser::Firefox {
        use std::io::Seek;
        (&file).rewind()?;
        let (valid, signer) = trust::signature(&image, &file)?;
        rounds_runner::qualification::verify_mozilla(valid, signer.as_deref())?;
    }
    let profile = start.profile.join("profile");
    let profile_arg = profile.to_string_lossy().into_owned();
    match browser {
        Browser::Firefox => {
            rounds_runner::qualification::fresh_firefox_profile(&profile)?;
            env.insert(
                "MOZ_LOG".into(),
                rounds_runner::browser_evidence::FIREFOX_LOG_MODULES.into(),
            );
            env.insert(
                "MOZ_LOG_FILE".into(),
                rounds_runner::browser_evidence::firefox_log_path(&profile)
                    .to_string_lossy()
                    .into_owned(),
            );
            env.insert("MOZ_CRASHREPORTER".into(), "1".into());
            env.insert("MOZ_CRASHREPORTER_NO_REPORT".into(), "1".into());
            args.splice(
                0..0,
                [
                    "-new-instance".into(),
                    "-no-remote".into(),
                    "-profile".into(),
                    profile_arg,
                ],
            );
        }
        Browser::Edge => {
            rounds_runner::qualification::fresh_profile(&profile)?;
            args.splice(0..0, rounds_runner::browser_evidence::edge_profile_args(&profile_arg));
        }
    }
    let pipes = (browser == Browser::Edge).then(edge::prepare).transpose()?;
    let handles = if let Some((_, child)) = &pipes {
        let (options, handles) = child.launch_parameters();
        args.extend(options);
        Some(handles)
    } else {
        None
    };
    let launch = Instant::now();
    let deadline = launch
        .checked_add(Duration::from_millis(lifetime_ms))
        .ok_or_else(|| Failure::new(ErrorCode::BadRequest, "browser lifetime overflows clock"))?;
    let child = spawn_local(
        Exec {
            path,
            args,
            env,
            cwd,
            session: Session::System,
            stdin: None,
            paint: None,
        },
        false,
        rounds_runner::portable::PROCESS_FLAGS,
        handles.as_ref().map_or(&[], |handles| handles.as_slice()),
    )?;
    let launcher = BrowserLauncher {
        session_id: browser_observe::session(std::process::id())?,
        image: image.to_string_lossy().into_owned(),
        pid: child.pid,
        birth_filetime: browser_observe::birth(&child.process)?,
    };
    Ok(BrowserJob {
        browser,
        child,
        launcher,
        image,
        image_lock: file,
        profile,
        deadline,
        edge: pipes.map(|(worker, _)| worker.bind(start.start_id)),
    })
}

#[link(name = "kernel32")]
unsafe extern "system" {
    fn QueryInformationJobObject(job: RawHandle, kind: i32, data: *mut c_void, size: u32, returned: *mut u32) -> i32;
    fn TerminateJobObject(job: RawHandle, code: u32) -> i32;
    fn PeekNamedPipe(
        pipe: RawHandle,
        buffer: *mut c_void,
        size: u32,
        read: *mut u32,
        available: *mut u32,
        remaining: *mut u32,
    ) -> i32;
}

fn active(job: &OwnedHandle) -> io::Result<bool> {
    // JOBOBJECT_BASIC_ACCOUNTING_INFORMATION: four LARGE_INTEGERs and four DWORDs.
    let mut accounting = [0u64; 6];
    // SAFETY: the aligned writable buffer holds the complete accounting structure.
    checked(unsafe {
        QueryInformationJobObject(job.as_raw_handle(), 1, accounting.as_mut_ptr().cast(), 48, null_mut())
    })?;
    Ok(accounting[5] as u32 != 0)
}

fn ready(pipe: &File) -> io::Result<bool> {
    let mut available = 0;
    // SAFETY: pipe is live, and available is writable.
    checked(unsafe {
        PeekNamedPipe(
            pipe.as_raw_handle(),
            null_mut(),
            0,
            null_mut(),
            &mut available,
            null_mut(),
        )
    })?;
    Ok(available >= 4)
}

struct Spool(std::sync::Mutex<File>);

impl Spool {
    fn open(path: &Path) -> io::Result<Self> {
        fs::OpenOptions::new()
            .read(true)
            .write(true)
            .share_mode(0)
            .create_new(true)
            .open(path)
            .map(|file| Self(std::sync::Mutex::new(file)))
    }

    fn send(&self, mut destination: impl Write) -> io::Result<()> {
        use std::io::Seek;
        let mut file = self.0.lock().unwrap();
        file.rewind()?;
        io::copy(&mut *file, &mut destination)?;
        Ok(())
    }

    fn len(&self) -> io::Result<usize> {
        Ok(self.0.lock().unwrap().metadata()?.len() as usize)
    }
}

impl Output for Spool {
    fn chunk(&self, _: u8, data: &[u8]) -> io::Result<()> {
        self.0.lock().unwrap().write_all(data)
    }

    fn failed(&self) -> bool {
        false
    }
}

pub(super) fn run(pipe: &mut File) -> io::Result<()> {
    let launched = prepare(recv_json(pipe)?);
    let browser = match launched {
        Ok(browser) => browser,
        Err(error) => return send_json(pipe, &Err::<BrowserLauncher, _>(WireError::from(error))),
    };
    let BrowserJob {
        browser,
        child,
        launcher,
        image,
        image_lock: _image_lock,
        profile,
        deadline,
        mut edge,
    } = browser;
    let LocalChild {
        process,
        pid: _,
        job,
        stdout,
        stderr,
        stdin: _,
    } = child;
    let observation = browser_observe::Observer::new(&job, &launcher, &image, &profile);
    let work = profile.parent().expect("profile container");
    let stdout_spool = Spool::open(&work.join("stdout"))?;
    let stderr_spool = Spool::open(&work.join("stderr"))?;
    let finished = std::sync::atomic::AtomicBool::new(false);
    let deadline_forced = std::sync::atomic::AtomicBool::new(false);
    let watchdog_pipe = pipe.try_clone()?;
    std::thread::scope(|scope| {
        let stdout = scope.spawn(|| rounds_runner::portable::capture(File::from(stdout), 1, Some(&stdout_spool)));
        let stderr = scope.spawn(|| rounds_runner::portable::capture(File::from(stderr), 2, Some(&stderr_spool)));
        let child_job = &job;
        let done = &finished;
        let forced_by_deadline = &deadline_forced;
        scope.spawn(move || {
            while !done.load(Ordering::Acquire) {
                check_service_pipe(&watchdog_pipe);
                if rounds_runner::portable::managed_tree_expired(Instant::now(), deadline, || {
                    active(child_job).unwrap_or(true)
                }) {
                    forced_by_deadline.store(true, Ordering::Release);
                    // SAFETY: the job lives in the outer scope and belongs to this worker.
                    unsafe { TerminateJobObject(child_job.as_raw_handle(), 1) };
                    return;
                }
                std::thread::sleep(Duration::from_millis(20));
            }
        });
        let result = (|| {
            send_json(pipe, &Ok::<_, WireError>(&launcher))?;
            let mut wait_until = None;
            let mut forced = false;
            loop {
                let running = active(&job)?;
                if wait_until
                    .is_some_and(|stop| rounds_runner::portable::managed_tree_expired(Instant::now(), stop, || running))
                {
                    // SAFETY: this worker owns the browser job.
                    checked(unsafe { TerminateJobObject(job.as_raw_handle(), 1) })?;
                    forced = true;
                }
                if wait_until.is_some() && !running {
                    break;
                }
                if wait_until.is_none() && ready(pipe)? {
                    match recv_json(pipe)? {
                        Command::Observe { selector, timeout_ms } => {
                            let limit = deadline.min(Instant::now() + Duration::from_millis(timeout_ms));
                            let outcome = observation
                                .observe(selector.clone(), edge.is_some())
                                .and_then(|activity| match (&mut edge, &selector) {
                                    (Some(edge), DesktopObservation::Activity { .. }) => {
                                        edge.desktop_activity(json!(selector), activity, limit)
                                    }
                                    _ => Ok(activity),
                                })
                                .map_err(WireError::from);
                            send_json(pipe, &outcome)?;
                        }
                        Command::Terminal { stop } => {
                            if stop && running {
                                let _ = observation.close();
                            }
                            wait_until = Some(if stop {
                                (Instant::now() + Duration::from_secs(2)).min(deadline)
                            } else {
                                deadline
                            });
                        }
                    }
                }
                std::thread::sleep(Duration::from_millis(20));
            }
            let mut code = 0;
            // SAFETY: process is the retained launcher handle and code is writable.
            checked(unsafe { GetExitCodeProcess(process.as_raw_handle(), &mut code) })?;
            let (_, stdout_truncated) = join(stdout)?;
            let (_, stderr_truncated) = join(stderr)?;
            send_json(
                pipe,
                &Ok::<_, WireError>(Terminal {
                    evidence: rounds_runner::browser_evidence::collect(browser, &profile, &work.join("evidence")),
                    code,
                    forced: forced || deadline_forced.load(Ordering::Acquire),
                    stdout: stdout_spool.len()?,
                    stderr: stderr_spool.len()?,
                    stdout_truncated,
                    stderr_truncated,
                }),
            )?;
            stdout_spool.send(&mut *pipe)?;
            stderr_spool.send(&mut *pipe)
        })();
        finished.store(true, Ordering::Release);
        if result.is_err() {
            // SAFETY: releasing the worker immediately closes both its jobs.
            unsafe { TerminateJobObject(job.as_raw_handle(), 1) };
        }
        result
    })
}

#[link(name = "advapi32")]
unsafe extern "system" {
    fn GetTokenInformation(token: RawHandle, class: u32, buffer: *mut c_void, len: u32, needed: *mut u32) -> i32;
    fn ConvertSidToStringSidW(sid: *const c_void, text: *mut *mut u16) -> i32;
    fn ConvertStringSecurityDescriptorToSecurityDescriptorW(
        text: *const u16,
        revision: u32,
        sd: *mut *mut c_void,
        len: *mut u32,
    ) -> i32;
}

#[link(name = "kernel32")]
unsafe extern "system" {
    fn CreateDirectoryW(path: *const u16, attrs: *const Security) -> i32;
    fn LocalFree(pointer: *mut c_void) -> *mut c_void;
}

// A terminated console worker cannot copy its logs. Use the same user's
// permissions when collecting from the browser-writable profile.
fn collect_as_browser_user(token: &OwnedHandle, profile: &Path, evidence: &Path) -> io::Result<Vec<BrowserFile>> {
    #[link(name = "advapi32")]
    unsafe extern "system" {
        fn ImpersonateLoggedOnUser(token: RawHandle) -> i32;
        fn RevertToSelf() -> i32;
    }
    struct Impersonation;
    impl Drop for Impersonation {
        fn drop(&mut self) {
            // SAFETY: this guard is dropped on the thread that impersonated.
            if unsafe { RevertToSelf() } == 0 {
                std::process::abort();
            }
        }
    }
    // SAFETY: the retained console token is live throughout the call.
    checked(unsafe { ImpersonateLoggedOnUser(token.as_raw_handle()) })?;
    let _guard = Impersonation;
    Ok(rounds_runner::browser_evidence::collect(
        Browser::Firefox,
        profile,
        evidence,
    ))
}

fn profile_container(token: &OwnedHandle, path: &Path) -> io::Result<()> {
    let mut buffer = [0usize; 128];
    let mut needed = 0;
    // SAFETY: token is live and the word-aligned buffer can receive TOKEN_USER and its SID.
    checked(unsafe {
        GetTokenInformation(
            token.as_raw_handle(),
            1,
            buffer.as_mut_ptr().cast(),
            std::mem::size_of_val(&buffer) as u32,
            &mut needed,
        )
    })?;
    let mut sid = null_mut();
    // SAFETY: TOKEN_USER begins with the SID pointer into the live buffer.
    checked(unsafe { ConvertSidToStringSidW(buffer[0] as *const c_void, &mut sid) })?;
    // SAFETY: Windows returned a terminated SID string allocated by LocalAlloc.
    let text = unsafe {
        let length = (0..).find(|&index| *sid.add(index) == 0).unwrap();
        let text = String::from_utf16_lossy(std::slice::from_raw_parts(sid, length));
        LocalFree(sid.cast());
        text
    };
    let acl = wide(&format!("D:P(A;OICI;GA;;;SY)(A;OICI;GA;;;{text})"));
    let mut descriptor = null_mut();
    // SAFETY: ACL input is terminated and descriptor is writable.
    checked(unsafe {
        ConvertStringSecurityDescriptorToSecurityDescriptorW(acl.as_ptr(), 1, &mut descriptor, null_mut())
    })?;
    let attrs = Security {
        length: std::mem::size_of::<Security>() as u32,
        descriptor,
        inherit: 0,
    };
    // SAFETY: path is terminated and attrs and descriptor are live for the call.
    let result = checked(unsafe { CreateDirectoryW(wide(&path.to_string_lossy()).as_ptr(), &attrs) });
    // SAFETY: descriptor is the allocation obtained above.
    unsafe { LocalFree(descriptor) };
    result
}
