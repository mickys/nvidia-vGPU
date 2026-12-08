#![allow(unsafe_code)]
pub(super) mod dwm;

use rounds_core::runner_session::{Hello, PROTOCOL, SessionIds, WorkVolume};
use rounds_runner::{Exec, Execution, Failure, Output, Platform, Reply, Upload, serve};
use serde_json::{Value, json};
use std::ffi::c_void;
use std::fs::{self, File};
use std::io::{self, Read, Write};
use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle, RawHandle};
use std::path::{Path, PathBuf};
use std::ptr::{null, null_mut};
use std::sync::Arc;
use std::sync::atomic::{AtomicU32, Ordering};
use std::time::{Duration, Instant};

mod boot_time;
pub(super) use boot_time::write as write_boot_time;
pub(super) fn write_dwm_logon() -> io::Result<()> {
    desktop::dwm_logon()
}
mod browser_observe;
mod firefox_receipts;
mod flip;
pub(super) mod offline_wddm;
mod ops;
mod trust;
mod process {
    use super::*;
    use rounds_core::runner_session::ErrorCode;
    use rounds_runner::Session;
    use std::collections::BTreeMap;

    use crate::console_ready::{Observation, launch_when_ready};

    mod managed;
    pub(super) use managed::ManagedWorker;

    pub(super) mod interactive {
        //! A console-token worker creates the real child in its own session. Windows
        //! cannot inherit handles across Terminal Services session boundaries.
        use super::*;
        use rounds_core::runner_client::Stream;
        use rounds_core::runner_session::response;
        use rounds_core::runner_wire::Frame;
        use rounds_runner::{OutputFrames, portable::MAX_OUTPUT};
        use serde::{Deserialize, Serialize};

        const PIPE_PREFIX: &str = r"\\.\pipe\RoundsRunner-";

        #[derive(Serialize, Deserialize)]
        struct WorkerRequest {
            exec: Exec,
            input_bytes: Option<usize>,
            timeout_ms: u64,
        }

        #[derive(Serialize, Deserialize)]
        struct WorkerOutput {
            pid: Option<u32>,
            exit_code: u32,
            watchdog_expired: bool,
            stdout_truncated: bool,
            stderr_truncated: bool,
        }

        #[derive(Serialize, Deserialize)]
        struct WorkerError {
            code: ErrorCode,
            message: String,
        }

        #[link(name = "advapi32")]
        unsafe extern "system" {
            fn ConvertStringSecurityDescriptorToSecurityDescriptorW(
                text: *const u16,
                revision: u32,
                security: *mut *mut c_void,
                size: *mut u32,
            ) -> i32;
            fn SystemFunction036(bytes: *mut u8, size: u32) -> u8;
        }

        #[link(name = "kernel32")]
        unsafe extern "system" {
            fn PeekNamedPipe(
                pipe: RawHandle,
                buffer: *mut c_void,
                size: u32,
                read: *mut u32,
                available: *mut u32,
                remaining: *mut u32,
            ) -> i32;
            fn LocalFree(pointer: *mut c_void) -> *mut c_void;
            fn CreateNamedPipeW(
                name: *const u16,
                access: u32,
                mode: u32,
                instances: u32,
                output: u32,
                input: u32,
                timeout: u32,
                security: *const Security,
            ) -> RawHandle;
            fn ConnectNamedPipe(pipe: RawHandle, overlapped: *mut c_void) -> i32;
            fn DisconnectNamedPipe(pipe: RawHandle) -> i32;
            fn SetNamedPipeHandleState(
                pipe: RawHandle,
                mode: *const u32,
                collection: *const u32,
                timeout: *const u32,
            ) -> i32;
            fn GetNamedPipeClientProcessId(pipe: RawHandle, pid: *mut u32) -> i32;
            fn GetNamedPipeServerProcessId(pipe: RawHandle, pid: *mut u32) -> i32;
        }

        pub(super) fn new_pipe() -> io::Result<(Vec<u16>, OwnedHandle)> {
            let mut nonce = [0; 16];
            // SAFETY: RtlGenRandom receives a live buffer of exactly the supplied size.
            if unsafe { SystemFunction036(nonce.as_mut_ptr(), nonce.len() as u32) } == 0 {
                return Err(io::Error::other("cannot generate interactive pipe name"));
            }
            let name = wide(&format!("{PIPE_PREFIX}{:032x}", u128::from_le_bytes(nonce)));
            // No remote access. The service verifies the connecting process ID before
            // sending data. The descriptor grants the peer read/write data without
            // FILE_CREATE_PIPE_INSTANCE, which shares FILE_APPEND_DATA's bit.
            let descriptor = wide("D:P(A;;GA;;;SY)(A;;0x0012019b;;;AU)");
            let mut raw = null_mut();
            // SAFETY: the descriptor text is terminated and raw is writable out storage.
            checked(unsafe {
                ConvertStringSecurityDescriptorToSecurityDescriptorW(descriptor.as_ptr(), 1, &mut raw, null_mut())
            })?;
            let attrs = Security {
                length: std::mem::size_of::<Security>() as u32,
                descriptor: raw,
                inherit: 0,
            };
            // SAFETY: name and security descriptor are live; PIPE_NOWAIT bounds connect.
            let pipe = handle(unsafe { CreateNamedPipeW(name.as_ptr(), 0x80003, 9, 1, 65536, 65536, 0, &attrs) });
            // SAFETY: raw belongs to LocalAlloc and CreateNamedPipeW no longer needs it.
            unsafe { LocalFree(raw) };
            Ok((name, pipe?))
        }

        pub(super) fn spawn(token: &OwnedHandle, pipe_name: &[u16], mode: &str) -> io::Result<(ConsoleWorker, u32)> {
            let executable = std::env::current_exe()?.to_string_lossy().into_owned();
            let pipe = String::from_utf16_lossy(&pipe_name[..pipe_name.len() - 1]);
            let command = format!(
                "{} {} {} {}",
                quote(&executable),
                mode,
                quote(&pipe),
                std::process::id()
            );
            let mut command = wide(&command);
            let mut desktop = wide("winsta0\\default");
            // SAFETY: STARTUPINFOW consists of nullable pointers and integers.
            let mut startup: Startup = unsafe { std::mem::zeroed() };
            startup.size = std::mem::size_of::<Startup>() as u32;
            startup.desktop = desktop.as_mut_ptr();
            let mut env = null_mut();
            // SAFETY: token is a live console user token and env is writable storage.
            checked(unsafe { CreateEnvironmentBlock(&mut env, token.as_raw_handle(), 0) })
                .map_err(|error| win32_call("CreateEnvironmentBlock", error))?;
            let mut info = std::mem::MaybeUninit::uninit();
            // SAFETY: strings are terminated, the environment belongs to Windows and
            // info is writable. Handle inheritance is disabled across the boundary.
            let info = unsafe {
                let result = CreateProcessAsUserW(
                    token.as_raw_handle(),
                    wide(&executable).as_ptr(),
                    command.as_mut_ptr(),
                    null(),
                    null(),
                    0,
                    rounds_runner::portable::WORKER_PROCESS_FLAGS,
                    env,
                    wide(r"C:\Windows\System32").as_ptr(),
                    &startup,
                    info.as_mut_ptr(),
                );
                let result = checked(result);
                DestroyEnvironmentBlock(env);
                result.map_err(|error| win32_call("CreateProcessAsUserW", error))?;
                info.assume_init()
            };
            let worker = ConsoleWorker(handle(info.process)?);
            let _thread = handle(info.thread)?;
            Ok((worker, info.pid))
        }

        // The worker is in the console session, where it owns the kill-on-close
        // job for the real child. Terminating it closes that job on every exit path.
        pub(super) struct ConsoleWorker(pub(super) OwnedHandle);

        impl Drop for ConsoleWorker {
            fn drop(&mut self) {
                // SAFETY: this is our owned worker process handle.
                unsafe { TerminateProcess(self.0.as_raw_handle(), 1) };
            }
        }

        fn give_up(started: Instant, timeout: Duration) -> bool {
            stopped() || started.elapsed() >= timeout
        }

        fn expired() -> Failure {
            Failure::new(
                ErrorCode::Timeout,
                "interactive process deadline expired or service stopped",
            )
        }

        pub(super) fn connect(
            pipe: &OwnedHandle,
            process: &OwnedHandle,
            pid: u32,
            started: Instant,
            timeout: Duration,
        ) -> Result<(), Failure> {
            connect_nowait(pipe, process, pid, started, timeout)?;
            // SAFETY: mode points to PIPE_WAIT (0), other settings are omitted.
            checked(unsafe { SetNamedPipeHandleState(pipe.as_raw_handle(), &0, null(), null()) })?;
            Ok(())
        }

        fn connect_nowait(
            pipe: &OwnedHandle,
            process: &OwnedHandle,
            pid: u32,
            started: Instant,
            timeout: Duration,
        ) -> Result<(), Failure> {
            let pipe = pipe.as_raw_handle();
            loop {
                if give_up(started, timeout) {
                    return Err(expired());
                }
                // SAFETY: pipe is the valid local server in PIPE_NOWAIT mode.
                let connected = checked(unsafe { ConnectNamedPipe(pipe, null_mut()) });
                match connected {
                    Err(ref error) if error.raw_os_error() == Some(232) => {
                        // SAFETY: this server handle may disconnect a departed peer.
                        unsafe { DisconnectNamedPipe(pipe) };
                    }
                    Err(ref error) if error.raw_os_error() == Some(536) => {}
                    result => {
                        if result.as_ref().is_err_and(|error| error.raw_os_error() != Some(535)) {
                            result?;
                        }
                        let mut peer = 0;
                        // SAFETY: the named pipe is connected and peer is writable.
                        let peer_result = checked(unsafe { GetNamedPipeClientProcessId(pipe, &mut peer) });
                        // In PIPE_NOWAIT, ConnectNamedPipe can report success before
                        // a client connects. Disconnect only an identified foreign peer.
                        if peer_result.is_ok() {
                            if peer == pid {
                                return Ok(());
                            }
                            // SAFETY: disconnect the identified foreign peer before sending anything.
                            unsafe { DisconnectNamedPipe(pipe) };
                        }
                    }
                }
                let delay = crate::console_ready::pipe_poll_delay(timeout.saturating_sub(started.elapsed()));
                // SAFETY: process is an owned worker handle. Floor fractional milliseconds.
                if unsafe { WaitForSingleObject(process.as_raw_handle(), delay.as_millis() as u32) } == 0 {
                    return Err(Failure::new(
                        ErrorCode::Io,
                        "interactive worker exited before connecting",
                    ));
                }
            }
        }

        pub(in crate::win32) fn send_json(stream: &mut impl Write, value: &impl Serialize) -> io::Result<()> {
            let bytes = serde_json::to_vec(value)?;
            let length = u32::try_from(bytes.len()).map_err(io::Error::other)?;
            stream.write_all(&length.to_le_bytes())?;
            stream.write_all(&bytes)
        }

        pub(in crate::win32) fn recv_json<T: serde::de::DeserializeOwned>(stream: &mut impl Read) -> io::Result<T> {
            let mut length = [0; 4];
            stream.read_exact(&mut length)?;
            let length = u32::from_le_bytes(length) as usize;
            if length > rounds_core::runner_wire::MAX_FRAME_LEN {
                return Err(io::Error::other("oversize interactive message"));
            }
            let mut bytes = vec![0; length];
            stream.read_exact(&mut bytes)?;
            Ok(serde_json::from_slice(&bytes)?)
        }

        fn exchange(
            mut pipe: File,
            request: WorkerRequest,
            input: Option<Vec<u8>>,
            sink: Option<&dyn Output>,
        ) -> Result<Execution, Failure> {
            send_json(&mut pipe, &request)?;
            if let Some(input) = input {
                pipe.write_all(&input)?;
            }
            let mut streams: [Stream; 2] = Default::default();
            let mut buffers: [Vec<u8>; 2] = Default::default();
            let output: Result<WorkerOutput, WorkerError> = loop {
                match Frame::read(&mut pipe)? {
                    Some(Frame::Data {
                        request_id: 1,
                        stream: stream @ (1 | 2),
                        sequence,
                        bytes,
                    }) => {
                        let index = (stream - 1) as usize;
                        streams[index].accept(sequence, &bytes)?;
                        if streams[index].bytes() > MAX_OUTPUT as u64 {
                            return Err(Failure::new(ErrorCode::Io, "interactive output length exceeds cap"));
                        }
                        if let Some(sink) = sink {
                            sink.chunk(stream, &bytes)?;
                        } else {
                            buffers[index].extend(bytes);
                        }
                    }
                    Some(Frame::Response(value)) if value["id"] == 1 => {
                        break serde_json::from_value(value["result"]["reply"].clone()).map_err(io::Error::other)?;
                    }
                    _ => {
                        return Err(Failure::new(
                            ErrorCode::Io,
                            "unexpected or missing interactive worker reply",
                        ));
                    }
                }
            };
            let output = output.map_err(|error| Failure::new(error.code, error.message))?;
            if !streams.iter().all(Stream::ended) {
                return Err(Failure::new(ErrorCode::Io, "interactive output stream incomplete"));
            }
            let [stdout, stderr] = buffers;
            Ok(Execution {
                pid: output.pid,
                exit_code: output.exit_code,
                watchdog_expired: output.watchdog_expired,
                stdout,
                stderr,
                stdout_truncated: output.stdout_truncated,
                stderr_truncated: output.stderr_truncated,
            })
        }

        pub(super) fn execute(
            token: &OwnedHandle,
            mut args: Exec,
            input: Option<Vec<u8>>,
            started: Instant,
            timeout: Duration,
            sink: Option<&dyn Output>,
        ) -> Result<Execution, Failure> {
            if give_up(started, timeout) {
                return Err(expired());
            }
            let (name, pipe) = new_pipe()?;
            let (worker, pid) = spawn(token, &name, "--interactive-worker")?;
            connect(&pipe, &worker.0, pid, started, timeout)?;
            args.session = Session::System;
            let request = WorkerRequest {
                exec: args,
                input_bytes: input.as_ref().map(Vec::len),
                timeout_ms: timeout.saturating_sub(started.elapsed()).as_millis() as u64,
            };
            std::thread::scope(|scope| {
                let (done, result) = std::sync::mpsc::sync_channel(1);
                scope.spawn(move || {
                    let _ = done.send(exchange(File::from(pipe), request, input, sink));
                });
                let result = loop {
                    if give_up(started, timeout) {
                        break Err(expired());
                    }
                    match result.recv_timeout(Duration::from_millis(20)) {
                        Ok(reply) => break reply,
                        Err(std::sync::mpsc::RecvTimeoutError::Disconnected) => {
                            break Err(Failure::new(ErrorCode::Io, "interactive pipe worker exited"));
                        }
                        Err(std::sync::mpsc::RecvTimeoutError::Timeout) => {}
                    }
                };
                drop(worker);
                result
            })
        }

        pub(super) fn probe(token: &OwnedHandle, started: Instant, timeout: Duration) -> Result<String, String> {
            // Bound each probe as well as the overall request, so a failed helper can be retried.
            let limit = timeout.min(started.elapsed() + Duration::from_secs(2));
            let check_budget = || {
                if give_up(started, limit) {
                    Err("input desktop probe deadline expired or service stopped".to_owned())
                } else {
                    Ok(())
                }
            };
            check_budget()?;
            let (name, pipe) = new_pipe().map_err(|error| format!("input desktop probe pipe: {error}"))?;
            check_budget()?;
            let (worker, pid) = spawn(token, &name, "--input-desktop-probe").map_err(|error| error.to_string())?;
            connect_nowait(&pipe, &worker.0, pid, started, limit)
                .map_err(|error| format!("input desktop probe connect: {}", error.message))?;
            check_budget()?;
            // Keep the server in PIPE_NOWAIT for this small exchange. Closing the pipe
            // and terminating the worker on timeout leaves no pending server I/O or thread.
            let mut pipe = File::from(pipe);
            send_json(&mut pipe, &()).map_err(|error| format!("input desktop probe pipe: {error}"))?;
            let reply = recv_json::<Result<String, String>>(&mut DeadlineReader { pipe, started, limit })
                .map_err(|error| format!("input desktop probe pipe: {error}"))?;
            check_budget()?;
            reply
        }

        pub(in crate::win32) fn exercise_dwm(
            token: &OwnedHandle,
            started: Instant,
            limit: Duration,
            duration_ms: u64,
            session: u32,
            boot_id: &str,
        ) -> Result<rounds_core::collectors::dwm_soak::managed::ShellObservation, Failure> {
            let (name, pipe) = new_pipe()?;
            let (worker, pid) = spawn(token, &name, "--dwm-shell-worker")?;
            connect(&pipe, &worker.0, pid, started, limit).map_err(|error| {
                if error.code == ErrorCode::Io {
                    rounds_runner::dwm::shell::with_worker_exit(error, worker_exit_code(&worker.0, started, limit))
                } else {
                    error
                }
            })?;
            std::thread::scope(|scope| {
                let (done, result) = std::sync::mpsc::sync_channel(1);
                let process = &worker.0;
                scope.spawn(move || {
                    let _ = done.send(exchange_dwm(
                        File::from(pipe),
                        process,
                        started,
                        limit,
                        duration_ms,
                        session,
                        boot_id,
                    ));
                });
                let reply = rounds_runner::portable::wait_managed(
                    &result,
                    || {
                        if stopped() {
                            Duration::ZERO
                        } else {
                            limit.saturating_sub(started.elapsed())
                        }
                    },
                    || Ok(()),
                );
                // Closing the peer on timeout unblocks the synchronous exchange before join.
                if reply.is_err() {
                    // SAFETY: this is the owned console worker process.
                    unsafe { TerminateProcess(worker.0.as_raw_handle(), 1) };
                }
                match reply {
                    Err(error) if error.code == ErrorCode::Timeout => Err(expired()),
                    result => result?,
                }
            })
        }

        fn worker_exit_code(process: &OwnedHandle, started: Instant, limit: Duration) -> Option<u32> {
            let wait = limit.saturating_sub(started.elapsed()).min(Duration::from_millis(100));
            let handle = process.as_raw_handle();
            let mut code = 0;
            // SAFETY: the worker handle is live and code is writable. Query only after exit.
            unsafe {
                (WaitForSingleObject(handle, wait.as_millis() as u32) == 0
                    && GetExitCodeProcess(handle, &mut code) != 0)
                    .then_some(code)
            }
        }

        fn exchange_dwm(
            pipe: File,
            process: &OwnedHandle,
            started: Instant,
            limit: Duration,
            duration_ms: u64,
            session: u32,
            boot_id: &str,
        ) -> Result<rounds_core::collectors::dwm_soak::managed::ShellObservation, Failure> {
            use rounds_core::collectors::dwm_soak::managed::ShellObservation;
            use rounds_runner::dwm::shell::{WorkerMessage, record_step, shell_receipt, with_worker_exit};

            let pipe_failure = |call, error| {
                with_worker_exit(
                    win32_call(call, error).into(),
                    worker_exit_code(process, started, limit),
                )
            };
            let mut reader = pipe.take(MAX_OUTPUT as u64);
            send_json(reader.get_mut(), &duration_ms)
                .map_err(|error| pipe_failure("write --dwm-shell-worker duration", error))?;
            let mut steps = Vec::new();
            loop {
                match recv_json(&mut reader).map_err(|error| {
                    if reader.limit() == 0 {
                        Failure::new(ErrorCode::Io, "DWM shell worker output exceeds cap")
                    } else {
                        pipe_failure("read --dwm-shell-worker pipe", error)
                    }
                })? {
                    WorkerMessage::Step(step) => {
                        steps.push(record_step(step, boot_id, desktop::dwm_processes)?);
                        if give_up(started, limit) {
                            return Err(expired());
                        }
                        send_json(reader.get_mut(), &())
                            .map_err(|error| pipe_failure("write --dwm-shell-worker acknowledgement", error))?;
                    }
                    WorkerMessage::Finished { elapsed_ms, session_id } => {
                        if give_up(started, limit) {
                            return Err(expired());
                        }
                        return shell_receipt(
                            ShellObservation { session_id, steps },
                            elapsed_ms,
                            duration_ms,
                            session,
                            super::console(),
                        );
                    }
                    WorkerMessage::Failed(message) => {
                        return Err(with_worker_exit(
                            Failure::new(ErrorCode::ToolFailed, format!("--dwm-shell-worker: {message}")),
                            worker_exit_code(process, started, limit),
                        ));
                    }
                }
            }
        }

        struct DeadlineReader {
            pipe: File,
            started: Instant,
            limit: Duration,
        }

        impl Read for DeadlineReader {
            fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
                while !give_up(self.started, self.limit) {
                    match self.pipe.read(data) {
                        // PIPE_NOWAIT reports ERROR_NO_DATA while the pipe is empty.
                        Err(error) if error.raw_os_error() == Some(232) => {}
                        result => return result,
                    }
                    std::thread::sleep(crate::console_ready::pipe_poll_delay(
                        self.limit.saturating_sub(self.started.elapsed()),
                    ));
                }
                Err(io::Error::new(
                    io::ErrorKind::TimedOut,
                    "interactive pipe deadline expired or service stopped",
                ))
            }
        }

        #[link(name = "user32")]
        unsafe extern "system" {
            fn OpenInputDesktop(flags: u32, inherit: i32, access: u32) -> RawHandle;
            fn GetUserObjectInformationW(
                object: RawHandle,
                index: i32,
                buffer: *mut c_void,
                size: u32,
                needed: *mut u32,
            ) -> i32;
            fn CloseDesktop(desktop: RawHandle) -> i32;
        }

        fn input_desktop() -> io::Result<String> {
            const DESKTOP_READOBJECTS: u32 = 1;
            const UOI_NAME: i32 = 2;
            // SAFETY: this process runs on the console window station. No handles are inherited.
            let desktop = unsafe { OpenInputDesktop(0, 0, DESKTOP_READOBJECTS) };
            if desktop.is_null() {
                return Err(win32_call("OpenInputDesktop", io::Error::last_os_error()));
            }
            let mut name = [0u16; 256];
            let mut needed = 0;
            // SAFETY: desktop is live, name is writable for the supplied byte count, and needed is writable.
            let result = checked(unsafe {
                GetUserObjectInformationW(
                    desktop,
                    UOI_NAME,
                    name.as_mut_ptr().cast(),
                    std::mem::size_of_val(&name) as u32,
                    &mut needed,
                )
            });
            // SAFETY: this handle was opened above and is not the thread's assigned desktop.
            let closed = checked(unsafe { CloseDesktop(desktop) });
            result.map_err(|error| win32_call("GetUserObjectInformationW(UOI_NAME)", error))?;
            closed.map_err(|error| win32_call("CloseDesktop", error))?;
            Ok(String::from_utf16_lossy(&name).trim_end_matches('\0').into())
        }

        fn own_console_tree() -> io::Result<OwnedHandle> {
            let job = job()?;
            // SAFETY: the job is live and was created in the current process's
            // session. Descendants inherit membership even before nested job assignment.
            checked(unsafe { AssignProcessToJobObject(job.as_raw_handle(), GetCurrentProcess()) })?;
            Ok(job)
        }

        pub(super) fn check_service_pipe(pipe: &File) {
            // SAFETY: the connected pipe remains open, and no data or counts are requested.
            let result = checked(unsafe {
                PeekNamedPipe(pipe.as_raw_handle(), null_mut(), 0, null_mut(), null_mut(), null_mut())
            });
            if rounds_runner::portable::service_pipe_closed(&result) {
                std::process::exit(1);
            }
        }

        // A failed frame write can happen on a capture thread while the child is
        // still running. Exit immediately so Windows closes the worker's jobs.
        struct WorkerPipe<'a>(&'a File);

        impl Write for WorkerPipe<'_> {
            fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
                match self.0.write(bytes) {
                    Ok(n) if n != 0 || bytes.is_empty() => Ok(n),
                    _ => std::process::exit(1),
                }
            }

            fn flush(&mut self) -> io::Result<()> {
                self.0.flush().or_else(|_| std::process::exit(1))
            }
        }

        #[cfg(test)]
        #[test]
        fn worker_exits_and_kills_child_on_service_disconnect() {
            use std::os::windows::io::AsHandle;
            use std::process::Command;

            const MODE: &str = "ROUNDS_TEST_DISCONNECT_MODE";
            const TEST: &str = "win32::process::interactive::worker_exits_and_kills_child_on_service_disconnect";
            if let Ok(mode) = std::env::var(MODE) {
                if mode == "worker" {
                    let name = std::env::var("ROUNDS_TEST_PIPE").unwrap();
                    let pid = std::env::var("ROUNDS_TEST_PARENT").unwrap();
                    worker(&name, &pid).unwrap();
                } else {
                    fs::write("ready", b"").unwrap();
                    std::thread::sleep(Duration::from_secs(5));
                    fs::write("survived", b"").unwrap();
                }
                return;
            }

            let exe = std::env::current_exe().unwrap();
            let (name, pipe) = new_pipe().unwrap();
            let name = String::from_utf16(&name[..name.len() - 1]).unwrap();
            let dir = std::env::temp_dir().join(name.strip_prefix(PIPE_PREFIX).unwrap());
            fs::create_dir(&dir).unwrap();
            let mut child = Command::new(&exe)
                .args(["--exact", TEST])
                .env(MODE, "worker")
                .env("ROUNDS_TEST_PIPE", &name)
                .env("ROUNDS_TEST_PARENT", std::process::id().to_string())
                .spawn()
                .unwrap();
            let result = (|| -> Result<(), String> {
                let handle = child.as_handle().try_clone_to_owned().unwrap();
                let ready_deadline = Instant::now() + Duration::from_secs(10);
                connect(&pipe, &handle, child.id(), Instant::now(), Duration::from_secs(10))
                    .map_err(|error| error.message)?;
                let mut pipe = File::from(pipe);
                send_json(
                    &mut pipe,
                    &WorkerRequest {
                        exec: Exec {
                            path: exe.to_str().unwrap().into(),
                            args: vec!["--exact".into(), TEST.into()],
                            env: BTreeMap::from([(MODE.into(), "child".into())]),
                            cwd: dir.to_str().unwrap().into(),
                            session: Session::Interactive,
                            stdin: None,
                            paint: None,
                        },
                        input_bytes: None,
                        timeout_ms: 20_000,
                    },
                )
                .map_err(|error| error.to_string())?;
                while !dir.join("ready").exists() {
                    if Instant::now() >= ready_deadline || child.try_wait().unwrap().is_some() {
                        return Err("worker child failed to reach its ready marker".into());
                    }
                    std::thread::sleep(Duration::from_millis(10));
                }
                let closed = Instant::now();
                drop(pipe);
                // SAFETY: handle owns a reference to the worker process.
                if unsafe { WaitForSingleObject(handle.as_raw_handle(), 2_000) } != 0 {
                    return Err("worker alive 2 s after service pipe closed".into());
                }
                if child.wait().unwrap().code() != Some(1) {
                    return Err("worker did not exit through the service disconnect path".into());
                }
                std::thread::sleep((closed + Duration::from_secs(6)).saturating_duration_since(Instant::now()));
                if dir.join("survived").exists() {
                    return Err("worker child survived service pipe closure".into());
                }
                Ok(())
            })();
            if child.try_wait().unwrap().is_none() {
                child.kill().unwrap();
                child.wait().unwrap();
            }
            fs::remove_dir_all(&dir).unwrap();
            result.unwrap();
        }

        pub(crate) fn worker(name: &str, parent: &str) -> io::Result<()> {
            worker_kind(name, parent, "--interactive-worker")
        }

        pub(crate) fn managed_worker(name: &str, parent: &str) -> io::Result<()> {
            worker_kind(name, parent, "--managed-worker")
        }

        pub(crate) fn desktop_probe(name: &str, parent: &str) -> io::Result<()> {
            worker_kind(name, parent, "--input-desktop-probe")
        }

        pub(crate) fn dwm_shell_worker(name: &str, parent: &str) -> io::Result<()> {
            worker_kind(name, parent, "--dwm-shell-worker")
        }

        fn run_dwm_worker(pipe: &mut File) -> io::Result<()> {
            use rounds_runner::dwm::shell::WorkerMessage;

            let result = (|| {
                let panic_pipe = pipe
                    .try_clone()
                    .map_err(|error| win32_call("clone worker pipe", error))?;
                std::panic::set_hook(Box::new(move |info| {
                    let _ = send_json(&mut &panic_pipe, &WorkerMessage::failed("panic", info));
                }));
                let job = own_console_tree().map_err(|error| win32_call("own_console_tree", error))?;
                // Keep the job open until the reply has been written. Closing it also
                // terminates this process, which is itself a member.
                Ok::<_, io::Error>((job, crate::win32::dwm::shell_worker(pipe)))
            })();
            let (_job, reply) = match result {
                Ok((job, reply)) => (Some(job), reply),
                Err(error) => (None, Err(error)),
            };
            match reply {
                Ok(message) => send_json(pipe, &message),
                Err(error) => {
                    send_json(pipe, &WorkerMessage::Failed(error.to_string()))?;
                    Err(error)
                }
            }
        }

        fn worker_kind(name: &str, parent: &str, mode: &str) -> io::Result<()> {
            let expected = parent.parse::<u32>().map_err(io::Error::other)?;
            let nonce = name
                .strip_prefix(PIPE_PREFIX)
                .ok_or_else(|| io::Error::other("invalid pipe prefix"))?;
            if nonce.len() != 32 || !nonce.bytes().all(|c| c.is_ascii_hexdigit()) {
                return Err(io::Error::other("invalid pipe name"));
            }
            // SAFETY: name is NUL terminated. Explicit read/write data rights match the DACL.
            let pipe = handle(unsafe {
                CreateFileW(
                    wide(name).as_ptr(),
                    0x00120083,
                    0,
                    null_mut(),
                    3,
                    0x00100000,
                    null_mut(),
                )
            })?;
            let mut server = 0;
            // SAFETY: the named pipe is live and server is a writable process ID.
            checked(unsafe { GetNamedPipeServerProcessId(pipe.as_raw_handle(), &mut server) })
                .map_err(|error| win32_call("GetNamedPipeServerProcessId", error))?;
            if server != expected {
                return Err(io::Error::other("interactive pipe server PID mismatch"));
            }
            let mut pipe = File::from(pipe);
            if mode == "--input-desktop-probe" {
                recv_json::<()>(&mut pipe)?;
                let result = input_desktop().map_err(|error| error.to_string());
                return send_json(&mut pipe, &result);
            }
            if mode == "--dwm-shell-worker" {
                return run_dwm_worker(&mut pipe);
            }
            let _session_job = own_console_tree()?;
            if mode == "--managed-worker" {
                return super::managed::run(&mut pipe);
            }
            let WorkerRequest {
                mut exec,
                input_bytes,
                timeout_ms,
            } = recv_json(&mut pipe)?;
            exec.session = Session::System;
            let input = match input_bytes {
                Some(size) if size <= MAX_OUTPUT => {
                    let mut bytes = vec![0; size];
                    pipe.read_exact(&mut bytes)?;
                    Some(bytes)
                }
                None => None,
                _ => return Err(io::Error::other("interactive stdin too large")),
            };
            let frames = OutputFrames::new(1, WorkerPipe(&pipe));
            let reply = super::execute_local(
                exec,
                input,
                Instant::now(),
                Duration::from_millis(timeout_ms),
                Some(&frames),
                rounds_runner::portable::HIDDEN_PROCESS_FLAGS,
                || check_service_pipe(&pipe),
            )
            .map(|output| WorkerOutput {
                pid: output.pid,
                exit_code: output.exit_code,
                watchdog_expired: output.watchdog_expired,
                stdout_truncated: output.stdout_truncated,
                stderr_truncated: output.stderr_truncated,
            })
            .map_err(|error| WorkerError {
                code: error.code,
                message: error.message,
            });
            response(1, json!({"reply":reply})).write(frames.into_writer()?)
        }
    }
    pub(crate) use interactive::{desktop_probe, dwm_shell_worker, managed_worker, worker};

    #[repr(C)]
    struct Security {
        length: u32,
        descriptor: *mut c_void,
        inherit: i32,
    }

    #[repr(C)]
    struct Startup {
        size: u32,
        reserved: *mut u16,
        desktop: *mut u16,
        title: *mut u16,
        dimensions: [u32; 7],
        flags: u32,
        show: u16,
        reserved_size: u16,
        reserved_data: *mut u8,
        stdin: RawHandle,
        stdout: RawHandle,
        stderr: RawHandle,
    }

    #[repr(C)]
    struct ProcessInfo {
        process: RawHandle,
        thread: RawHandle,
        pid: u32,
        tid: u32,
    }

    #[repr(C)]
    struct JobLimits {
        process_time: i64,
        job_time: i64,
        flags: u32,
        minimum: usize,
        maximum: usize,
        active: u32,
        affinity: usize,
        priority: u32,
        scheduling: u32,
        counters: [u64; 6],
        memory: [usize; 4],
    }

    #[repr(C)]
    struct PrivilegeLuid {
        low: u32,
        high: i32,
    }

    #[repr(C)]
    struct Privileges {
        count: u32,
        luid: PrivilegeLuid,
        attributes: u32,
    }

    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn CreatePipe(read: *mut RawHandle, write: *mut RawHandle, attrs: *const Security, size: u32) -> i32;
        fn SetHandleInformation(handle: RawHandle, mask: u32, flags: u32) -> i32;
        fn CreateJobObjectW(attrs: *const Security, name: *const u16) -> RawHandle;
        fn SetInformationJobObject(job: RawHandle, kind: i32, data: *const c_void, size: u32) -> i32;
        fn AssignProcessToJobObject(job: RawHandle, process: RawHandle) -> i32;
        fn TerminateProcess(process: RawHandle, code: u32) -> i32;
        fn ResumeThread(thread: RawHandle) -> u32;
        fn WaitForSingleObject(handle: RawHandle, millis: u32) -> u32;
        fn GetExitCodeProcess(process: RawHandle, exit: *mut u32) -> i32;
        fn CreateProcessW(
            path: *const u16,
            cmdline: *mut u16,
            process_attrs: *const Security,
            thread_attrs: *const Security,
            inherit: i32,
            flags: u32,
            env: *const u16,
            cwd: *const u16,
            startup: *const Startup,
            info: *mut ProcessInfo,
        ) -> i32;
        fn WTSGetActiveConsoleSessionId() -> u32;
        fn GetCurrentProcess() -> RawHandle;
        fn GetLastError() -> u32;
        fn CompareStringOrdinal(
            left: *const u16,
            left_len: i32,
            right: *const u16,
            right_len: i32,
            ignore_case: i32,
        ) -> i32;
    }

    #[link(name = "advapi32")]
    unsafe extern "system" {
        fn CreateProcessAsUserW(
            token: RawHandle,
            path: *const u16,
            cmdline: *mut u16,
            process_attrs: *const Security,
            thread_attrs: *const Security,
            inherit: i32,
            flags: u32,
            env: *const u16,
            cwd: *const u16,
            startup: *const Startup,
            info: *mut ProcessInfo,
        ) -> i32;
        fn OpenProcessToken(process: RawHandle, access: u32, token: *mut RawHandle) -> i32;
        fn LookupPrivilegeValueW(system: *const u16, name: *const u16, luid: *mut PrivilegeLuid) -> i32;
        fn AdjustTokenPrivileges(
            token: RawHandle,
            disable: i32,
            privileges: *const Privileges,
            size: u32,
            previous: *mut Privileges,
            length: *mut u32,
        ) -> i32;
    }

    #[link(name = "wtsapi32")]
    unsafe extern "system" {
        fn WTSQueryUserToken(id: u32, token: *mut RawHandle) -> i32;
    }

    #[link(name = "userenv")]
    unsafe extern "system" {
        fn CreateEnvironmentBlock(env: *mut *mut u16, token: RawHandle, inherit: i32) -> i32;
        fn DestroyEnvironmentBlock(env: *mut u16) -> i32;
    }

    pub(super) fn console() -> Option<u32> {
        // SAFETY: this API takes no parameters and returns the session ID or sentinel.
        let id = unsafe { WTSGetActiveConsoleSessionId() };
        (id != u32::MAX).then_some(id)
    }

    pub(super) fn enable_shutdown_privilege() -> io::Result<()> {
        let mut raw = null_mut();
        // SAFETY: current-process pseudo handle is valid, and raw is a writable out parameter.
        checked(unsafe { OpenProcessToken(GetCurrentProcess(), 0x28, &mut raw) })?;
        let token = handle(raw)?;
        let mut privileges = Privileges {
            count: 1,
            luid: PrivilegeLuid { low: 0, high: 0 },
            attributes: 2,
        };
        // SAFETY: the name is terminated and the full LUID field is writable.
        checked(unsafe { LookupPrivilegeValueW(null(), wide("SeShutdownPrivilege").as_ptr(), &mut privileges.luid) })?;
        // SAFETY: token and privileges are live; optional previous state pointers are null.
        checked(unsafe { AdjustTokenPrivileges(token.as_raw_handle(), 0, &privileges, 0, null_mut(), null_mut()) })?;
        // SAFETY: Windows documents GetLastError here even after a successful adjustment.
        let error = unsafe { GetLastError() };
        if error != 0 {
            return Err(io::Error::from_raw_os_error(error as i32));
        }
        Ok(())
    }

    pub(super) fn with_ready_console<T>(
        started: Instant,
        timeout: Duration,
        launch: impl FnOnce(u32, OwnedHandle) -> Result<T, Failure>,
    ) -> Result<T, Failure> {
        launch_when_ready(
            || {
                if stopped() {
                    Duration::ZERO
                } else {
                    timeout.saturating_sub(started.elapsed())
                }
            },
            || {
                let Some(id) = console() else {
                    return Observation::NoConsole;
                };
                match desktop::user(id) {
                    Ok(Some(_)) => {}
                    Ok(None) => return Observation::NoUser,
                    Err(error) => {
                        return Observation::Error(win32_call("WTSQuerySessionInformationW", error).to_string());
                    }
                }
                let mut raw = null_mut();
                // SAFETY: raw points to writable token handle storage.
                if let Err(error) = checked(unsafe { WTSQueryUserToken(id, &mut raw) }) {
                    return Observation::Error(win32_call("WTSQueryUserToken", error).to_string());
                }
                let token = match handle(raw) {
                    Ok(token) => token,
                    Err(error) => return Observation::Error(win32_call("WTSQueryUserToken", error).to_string()),
                };
                match interactive::probe(&token, started, timeout) {
                    Ok(name) if console() == Some(id) => Observation::Desktop((id, token), name),
                    Ok(_) => Observation::Error("active console session changed during desktop probe".into()),
                    Err(error) => Observation::Error(error),
                }
            },
            std::thread::sleep,
            |(id, token)| launch(id, token),
        )
    }

    const INHERIT: Security = Security {
        length: std::mem::size_of::<Security>() as u32,
        descriptor: null_mut(),
        inherit: 1,
    };

    fn pipe(child_reads: bool) -> io::Result<(OwnedHandle, OwnedHandle)> {
        let mut read = null_mut();
        let mut write = null_mut();
        // SAFETY: both out pointers and the security attributes live throughout the call.
        checked(unsafe { CreatePipe(&mut read, &mut write, &INHERIT, 0) })?;
        let (read, write) = (handle(read)?, handle(write)?);
        let (parent, child) = if child_reads { (write, read) } else { (read, write) };
        // SAFETY: parent is an owned live pipe endpoint.
        checked(unsafe { SetHandleInformation(parent.as_raw_handle(), 1, 0) })?;
        Ok((parent, child))
    }

    fn job() -> io::Result<OwnedHandle> {
        // SAFETY: null arguments request a uniquely owned unnamed non-inheritable job.
        let job = handle(unsafe { CreateJobObjectW(null(), null()) })?;
        // SAFETY: JOB_OBJECT_EXTENDED_LIMIT_INFORMATION consists entirely of integers.
        let mut limits: JobLimits = unsafe { std::mem::zeroed() };
        limits.flags = 0x2000;
        // SAFETY: limits has the layout and size for JobObjectExtendedLimitInformation (9).
        checked(unsafe {
            SetInformationJobObject(
                job.as_raw_handle(),
                9,
                (&limits as *const JobLimits).cast(),
                std::mem::size_of::<JobLimits>() as u32,
            )
        })?;
        Ok(job)
    }

    fn quote(value: &str) -> String {
        if !value.is_empty() && !value.contains([' ', '\t', '"']) {
            return value.into();
        }
        let mut quoted = String::from("\"");
        let mut slashes = 0;
        for ch in value.chars() {
            if ch == '\\' {
                slashes += 1;
            } else {
                quoted.extend(std::iter::repeat_n(
                    '\\',
                    if ch == '"' { 2 * slashes + 1 } else { slashes },
                ));
                quoted.push(ch);
                slashes = 0;
            }
        }
        quoted.extend(std::iter::repeat_n('\\', 2 * slashes));
        quoted.push('"');
        quoted
    }

    fn compare_environment_names(left: &[u16], right: &[u16]) -> std::cmp::Ordering {
        // SAFETY: both names are NUL-terminated UTF-16 buffers. Win32 returns
        // 1, 2 or 3 for less, equal or greater with these valid arguments.
        unsafe { CompareStringOrdinal(left.as_ptr(), -1, right.as_ptr(), -1, 1) }.cmp(&2)
    }

    fn environment(overrides: BTreeMap<String, String>) -> Result<Vec<u16>, Failure> {
        use std::os::windows::ffi::OsStrExt;

        let mut entries: Vec<(Vec<u16>, Vec<u16>)> = std::env::vars_os()
            .map(|(name, value)| {
                let name = name.encode_wide().chain([0]).collect();
                let value = value.encode_wide().chain([0]).collect();
                (name, value)
            })
            .collect();
        entries.sort_by(|(left, _), (right, _)| compare_environment_names(left, right));
        for (name, value) in overrides {
            if name.is_empty() || name.contains(['=', '\0']) || value.contains('\0') {
                return Err(Failure::new(ErrorCode::BadRequest, "invalid environment entry"));
            }
            let name = wide(&name);
            let value = wide(&value);
            match entries.binary_search_by(|(key, _)| compare_environment_names(key, &name)) {
                Ok(index) => entries[index] = (name, value),
                Err(index) => entries.insert(index, (name, value)),
            }
        }
        let mut result = Vec::new();
        for (mut name, value) in entries {
            *name.last_mut().expect("NUL-terminated name") = u16::from(b'=');
            result.extend(name);
            result.extend(value);
        }
        if result.is_empty() {
            result.push(0);
        }
        result.push(0);
        Ok(result)
    }

    fn join<T>(worker: std::thread::ScopedJoinHandle<'_, io::Result<T>>) -> io::Result<T> {
        worker
            .join()
            .map_err(|_| io::Error::other("process pipe worker failed"))?
    }

    pub(super) fn execute_interactive(
        started: Instant,
        timeout: Duration,
        prepare: impl FnOnce(u32) -> Result<Exec, Failure>,
    ) -> Result<(u32, Execution), Failure> {
        with_ready_console(started, timeout, |id, token| {
            let args = prepare(id)?;
            let output = interactive::execute(&token, args, None, started, timeout, None)?;
            Ok((id, output))
        })
    }

    pub(super) fn execute(
        args: Exec,
        input: Option<Vec<u8>>,
        started: Instant,
        timeout: Duration,
        sink: Option<&dyn Output>,
    ) -> Result<Execution, Failure> {
        if started.elapsed() >= timeout {
            return Err(Failure::new(ErrorCode::Timeout, "execution deadline expired"));
        }
        if args.args.iter().any(|arg| arg.contains('\0')) {
            return Err(Failure::new(ErrorCode::BadRequest, "argument contains NUL"));
        }
        if args.session == Session::Interactive {
            return with_ready_console(started, timeout, |_, token| {
                interactive::execute(&token, args, input, started, timeout, sink)
            });
        }
        execute_local(
            args,
            input,
            started,
            timeout,
            sink,
            rounds_runner::portable::PROCESS_FLAGS,
            || {},
        )
    }

    struct LocalChild {
        process: OwnedHandle,
        pid: u32,
        job: OwnedHandle,
        stdout: OwnedHandle,
        stderr: OwnedHandle,
        stdin: Option<OwnedHandle>,
    }

    #[repr(C)]
    struct ExtendedStartup {
        startup: Startup,
        attributes: *mut c_void,
    }

    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn InitializeProcThreadAttributeList(list: *mut c_void, count: u32, flags: u32, size: *mut usize) -> i32;
        fn UpdateProcThreadAttribute(
            list: *mut c_void,
            flags: u32,
            attribute: usize,
            value: *const c_void,
            size: usize,
            previous: *mut c_void,
            returned: *mut usize,
        ) -> i32;
        fn DeleteProcThreadAttributeList(list: *mut c_void);
    }

    struct Attributes(Vec<usize>);

    impl Attributes {
        fn handles(handles: &[RawHandle]) -> io::Result<Self> {
            let mut size = 0;
            // SAFETY: null requests the required allocation size.
            unsafe { InitializeProcThreadAttributeList(null_mut(), 1, 0, &mut size) };
            let mut storage = vec![0; size.div_ceil(std::mem::size_of::<usize>())];
            // SAFETY: storage is aligned and at least size bytes long.
            checked(unsafe { InitializeProcThreadAttributeList(storage.as_mut_ptr().cast(), 1, 0, &mut size) })?;
            let mut attributes = Self(storage);
            // SAFETY: the initialized list and handle array stay live through CreateProcessW.
            checked(unsafe {
                UpdateProcThreadAttribute(
                    attributes.0.as_mut_ptr().cast(),
                    0,
                    0x20002,
                    handles.as_ptr().cast(),
                    std::mem::size_of_val(handles),
                    null_mut(),
                    null_mut(),
                )
            })?;
            Ok(attributes)
        }
    }

    impl Drop for Attributes {
        fn drop(&mut self) {
            // SAFETY: this allocation holds an initialized Windows attribute list.
            unsafe { DeleteProcThreadAttributeList(self.0.as_mut_ptr().cast()) };
        }
    }

    fn spawn_local(
        args: Exec,
        has_input: bool,
        flags: u32,
        extra_handles: &[RawHandle],
    ) -> Result<LocalChild, Failure> {
        let env = environment(args.env)?;
        let executable = wide(&args.path);
        let cwd = wide(&args.cwd);
        let mut command = wide(
            &std::iter::once(&args.path)
                .chain(&args.args)
                .map(|arg| quote(arg))
                .collect::<Vec<_>>()
                .join(" "),
        );
        let (stdout, child_stdout) = pipe(false)?;
        let (stderr, child_stderr) = pipe(false)?;
        let (stdin, child_stdin) = if has_input {
            let (parent, child) = pipe(true)?;
            (Some(parent), child)
        } else {
            // SAFETY: filename and inheritable SECURITY_ATTRIBUTES are valid.
            let raw = unsafe {
                CreateFileW(
                    wide("NUL").as_ptr(),
                    0x80000000,
                    3,
                    (&INHERIT as *const Security).cast_mut().cast(),
                    3,
                    0,
                    null_mut(),
                )
            };
            (None, handle(raw)?)
        };
        let mut startup = Startup {
            size: std::mem::size_of::<Startup>() as u32,
            reserved: null_mut(),
            desktop: null_mut(),
            title: null_mut(),
            dimensions: [0; 7],
            flags: 0x100,
            show: 0,
            reserved_size: 0,
            reserved_data: null_mut(),
            stdin: child_stdin.as_raw_handle(),
            stdout: child_stdout.as_raw_handle(),
            stderr: child_stderr.as_raw_handle(),
        };
        let mut handles = vec![startup.stdin, startup.stdout, startup.stderr];
        handles.extend_from_slice(extra_handles);
        let mut attributes = Attributes::handles(&handles)?;
        startup.size = std::mem::size_of::<ExtendedStartup>() as u32;
        let startup = ExtendedStartup {
            startup,
            attributes: attributes.0.as_mut_ptr().cast(),
        };
        let job = job()?;
        let mut info = std::mem::MaybeUninit::uninit();
        // SAFETY: all strings and the environment are terminated, the pipe handles
        // are inheritable, and info is writable process information storage.
        let info = unsafe {
            let result = CreateProcessW(
                executable.as_ptr(),
                command.as_mut_ptr(),
                null(),
                null(),
                1,
                flags | 0x0008_0000,
                env.as_ptr(),
                cwd.as_ptr(),
                &startup.startup,
                info.as_mut_ptr(),
            );
            checked(result)?;
            info.assume_init()
        };
        let process = handle(info.process)?;
        let thread = handle(info.thread)?;
        // SAFETY: both handles are live, and the child has not executed user code yet.
        if let Err(error) = checked(unsafe { AssignProcessToJobObject(job.as_raw_handle(), process.as_raw_handle()) }) {
            // SAFETY: on assignment failure the suspended process still belongs to us.
            unsafe { TerminateProcess(process.as_raw_handle(), 1) };
            return Err(error.into());
        }
        drop((child_stdin, child_stdout, child_stderr));
        // SAFETY: thread is the live suspended primary thread of the assigned process.
        if unsafe { ResumeThread(thread.as_raw_handle()) } == u32::MAX {
            return Err(io::Error::last_os_error().into());
        }
        Ok(LocalChild {
            process,
            pid: info.pid,
            job,
            stdout,
            stderr,
            stdin,
        })
    }

    fn execute_local(
        args: Exec,
        input: Option<Vec<u8>>,
        started: Instant,
        timeout: Duration,
        sink: Option<&dyn Output>,
        flags: u32,
        poll: impl Fn(),
    ) -> Result<Execution, Failure> {
        let watchdog = args
            .paint
            .as_ref()
            .map(|paint| started + Duration::from_millis(paint.watchdog_ms));
        let LocalChild {
            process,
            pid,
            job,
            stdout,
            stderr,
            stdin,
            ..
        } = spawn_local(args, input.is_some(), flags, &[])?;
        std::thread::scope(|scope| {
            let stdout = scope.spawn(|| rounds_runner::portable::capture(File::from(stdout), 1, sink));
            let stderr = scope.spawn(|| rounds_runner::portable::capture(File::from(stderr), 2, sink));
            let stdin = stdin.zip(input).map(|(handle, bytes)| {
                scope.spawn(move || {
                    let result = File::from(handle).write_all(&bytes);
                    match result {
                        Err(error)
                            if error.kind() == io::ErrorKind::BrokenPipe || error.raw_os_error() == Some(232) =>
                        {
                            Ok(())
                        }
                        result => result,
                    }
                })
            });
            let mut watchdog_expired = false;
            let exit = loop {
                poll();
                if stopped() || started.elapsed() >= timeout || sink.is_some_and(Output::failed) {
                    break Err(Failure::new(
                        ErrorCode::Timeout,
                        "execution deadline expired or service stopped",
                    ));
                }
                // SAFETY: process is an owned live process handle.
                match unsafe { WaitForSingleObject(process.as_raw_handle(), 25) } {
                    0 => {
                        let mut code = 0;
                        // SAFETY: code is writable, process is live even after exit.
                        break checked(unsafe { GetExitCodeProcess(process.as_raw_handle(), &mut code) })
                            .map(|()| code)
                            .map_err(Failure::from);
                    }
                    258 if !watchdog_expired && watchdog.is_some_and(|deadline| Instant::now() >= deadline) => {
                        // SAFETY: this is the owned probe process assigned to our job.
                        // A terminal exit is reported only after the next successful wait.
                        checked(unsafe { TerminateProcess(process.as_raw_handle(), 124) })?;
                        watchdog_expired = true;
                    }
                    258 => {}
                    _ => break Err(io::Error::last_os_error().into()),
                }
            };
            drop(job);
            let exit_code = exit?;
            if let Some(stdin) = stdin {
                join(stdin)?;
            }
            let (stdout, stdout_truncated) = join(stdout)?;
            let (stderr, stderr_truncated) = join(stderr)?;
            Ok(Execution {
                pid: Some(pid),
                exit_code,
                watchdog_expired,
                stdout,
                stderr,
                stdout_truncated,
                stderr_truncated,
            })
        })
    }
}
mod registry {
    use super::*;
    use rounds_core::runner_session::ErrorCode;

    const HKLM: RawHandle = 0x80000002u32 as i32 as isize as RawHandle;

    #[link(name = "advapi32")]
    unsafe extern "system" {
        fn RegOpenKeyExW(root: RawHandle, name: *const u16, options: u32, access: u32, key: *mut RawHandle) -> i32;
        fn RegCreateKeyExW(
            root: RawHandle,
            name: *const u16,
            reserved: u32,
            class: *mut u16,
            options: u32,
            access: u32,
            security: *const c_void,
            key: *mut RawHandle,
            disposition: *mut u32,
        ) -> i32;
        fn RegDeleteValueW(key: RawHandle, name: *const u16) -> i32;
        fn RegCloseKey(key: RawHandle) -> i32;
        fn RegQueryValueExW(
            key: RawHandle,
            name: *const u16,
            reserved: *mut u32,
            kind: *mut u32,
            data: *mut u8,
            size: *mut u32,
        ) -> i32;
        fn RegSetValueExW(
            key: RawHandle,
            name: *const u16,
            reserved: u32,
            kind: u32,
            data: *const u8,
            size: u32,
        ) -> i32;
        fn SystemFunction036(bytes: *mut u8, size: u32) -> u8;
    }

    struct Key(RawHandle);
    impl Drop for Key {
        fn drop(&mut self) {
            // SAFETY: this is an owned registry key from an open/create call.
            unsafe { RegCloseKey(self.0) };
        }
    }

    fn status(result: i32) -> io::Result<()> {
        if result == 0 {
            Ok(())
        } else {
            Err(io::Error::from_raw_os_error(result))
        }
    }

    pub(super) fn check_key(path: &str) -> io::Result<()> {
        open(path).map(drop)
    }

    fn open(path: &str) -> io::Result<Key> {
        let mut key = null_mut();
        // SAFETY: NUL-terminated key name and writable handle output.
        status(unsafe { RegOpenKeyExW(HKLM, wide(path).as_ptr(), 0, 0x20119, &mut key) })?;
        Ok(Key(key))
    }

    fn read(key: &Key, name: &str) -> io::Result<Option<(u32, Vec<u8>)>> {
        let name = wide(name);
        let mut size = 0;
        let mut kind = 0;
        // SAFETY: null data requests the width; other pointers are live.
        let result = unsafe { RegQueryValueExW(key.0, name.as_ptr(), null_mut(), &mut kind, null_mut(), &mut size) };
        if result == 2 {
            return Ok(None);
        }
        status(result)?;
        if size as usize > rounds_core::runner_wire::MAX_FRAME_LEN {
            return Err(io::Error::other("registry value exceeds frame limit"));
        }
        let mut data = vec![0; size as usize];
        // SAFETY: data has the specified capacity and Windows may update size and kind.
        status(unsafe {
            RegQueryValueExW(
                key.0,
                name.as_ptr(),
                null_mut(),
                &mut kind,
                data.as_mut_ptr(),
                &mut size,
            )
        })?;
        data.truncate(size as usize);
        Ok(Some((kind, data)))
    }

    pub(super) fn write_value(path: &str, name: &str, value: Option<&str>) -> io::Result<()> {
        let mut key = null_mut();
        // SAFETY: key name is terminated and the output handle is writable.
        status(unsafe { RegOpenKeyExW(HKLM, wide(path).as_ptr(), 0, 0x0102, &mut key) })?;
        let key = Key(key);
        let name = wide(name);
        if let Some(value) = value {
            let value = wide(value);
            // SAFETY: both UTF-16 strings remain live through the synchronous call.
            status(unsafe {
                RegSetValueExW(
                    key.0,
                    name.as_ptr(),
                    0,
                    1,
                    value.as_ptr().cast(),
                    (value.len() * 2) as u32,
                )
            })
        } else {
            // SAFETY: the name is terminated and the owned key is open for writes.
            let result = unsafe { RegDeleteValueW(key.0, name.as_ptr()) };
            if result == 2 { Ok(()) } else { status(result) }
        }
    }

    pub(super) fn value(path: &str, name: &str) -> io::Result<Value> {
        read(&open(path)?, name)?
            .map(|(kind, bytes)| rounds_runner::portable::registry_value(kind, bytes).map(|(_, value)| value))
            .transpose()
            .map(|value| value.unwrap_or(Value::Null))
    }

    pub(super) fn qword(path: &str, name: &str) -> io::Result<Option<u64>> {
        read(&open(path)?, name)?
            .map(|(kind, bytes)| rounds_runner::portable::registry_qword(kind, bytes))
            .transpose()
    }

    pub(super) fn values(key: &str, values: Vec<String>) -> Result<Value, Failure> {
        let path = key
            .strip_prefix("HKLM\\")
            .filter(|path| !path.contains('\0'))
            .ok_or_else(|| Failure::new(ErrorCode::BadRequest, "expected HKLM registry key"))?;
        let key = open(path)?;
        let mut result = Vec::new();
        for name in values {
            if name.contains('\0') {
                return Err(Failure::new(ErrorCode::BadRequest, "invalid value name"));
            }
            result.push(match read(&key, &name)? {
                Some((kind, bytes)) => {
                    let (kind, value) = rounds_runner::portable::registry_value(kind, bytes)?;
                    json!({"name":name,"type":kind,"value":value})
                }
                None => json!({"name":name,"type":null,"value":null}),
            });
        }
        Ok(json!({"values":result}))
    }

    pub(super) fn boot_id() -> io::Result<String> {
        let mut persistent = null_mut();
        // SAFETY: key name is terminated and persistent is writable handle storage.
        status(unsafe {
            RegCreateKeyExW(
                HKLM,
                wide("SOFTWARE\\rounds").as_ptr(),
                0,
                null_mut(),
                0,
                0x2011f,
                null(),
                &mut persistent,
                null_mut(),
            )
        })?;
        let parent = Key(persistent);
        let mut volatile = null_mut();
        // SAFETY: parent is live and volatile is writable handle storage.
        status(unsafe {
            RegCreateKeyExW(
                parent.0,
                wide("Volatile").as_ptr(),
                0,
                null_mut(),
                1,
                0x2011f,
                null(),
                &mut volatile,
                null_mut(),
            )
        })?;
        let key = Key(volatile);
        rounds_runner::portable::boot_id(&mut KeyBootId(key))
    }

    struct KeyBootId(Key);

    impl rounds_runner::portable::BootIdStore for KeyBootId {
        fn load(&self) -> io::Result<Option<(u32, Vec<u8>)>> {
            read(&self.0, "BootId")
        }

        fn generate(&self) -> io::Result<[u8; 16]> {
            let mut bytes = [0; 16];
            // SAFETY: Windows fills exactly the supplied byte count in the writable array.
            if unsafe { SystemFunction036(bytes.as_mut_ptr(), bytes.len() as u32) } == 0 {
                return Err(io::Error::other("boot ID generation failed"));
            }
            Ok(bytes)
        }

        fn save(&mut self, id: &str) -> io::Result<()> {
            let value = wide(id);
            // SAFETY: the live key and value include the stated bytes and final NUL.
            status(unsafe {
                RegSetValueExW(
                    self.0.0,
                    wide("BootId").as_ptr(),
                    0,
                    1,
                    value.as_ptr().cast(),
                    (value.len() * 2) as u32,
                )
            })
        }
    }

    pub(super) fn windows_build() -> io::Result<String> {
        let key = open(r"SOFTWARE\Microsoft\Windows NT\CurrentVersion")?;
        let (1, build) = read(&key, "CurrentBuild")?.ok_or_else(|| io::Error::other("CurrentBuild absent"))? else {
            return Err(io::Error::other("invalid CurrentBuild"));
        };
        let (4, ubr) = read(&key, "UBR")?.ok_or_else(|| io::Error::other("UBR absent"))? else {
            return Err(io::Error::other("invalid UBR type"));
        };
        let ubr = u32::from_le_bytes(ubr.try_into().map_err(|_| io::Error::other("invalid UBR length"))?);
        Ok(format!("{}.{ubr}", rounds_runner::portable::as_text(&build)))
    }
}
#[repr(C)]
struct DisplayDevice {
    size: u32,
    name: [u16; 32],
    description: [u16; 128],
    flags: u32,
    id: [u16; 128],
    key: [u16; 128],
}
#[link(name = "user32")]
unsafe extern "system" {
    fn EnumDisplayDevicesW(device: *const u16, index: u32, result: *mut DisplayDevice, flags: u32) -> i32;
}

pub(crate) fn paint_displays() -> io::Result<()> {
    displays(false)
}

fn display_name(name: &[u16]) -> String {
    String::from_utf16_lossy(name.split(|unit| *unit == 0).next().unwrap_or_default())
}

fn attached_displays() -> Vec<(String, bool)> {
    let mut attached = Vec::new();
    for index in 0.. {
        let mut device = DisplayDevice {
            size: std::mem::size_of::<DisplayDevice>() as u32,
            name: [0; 32],
            description: [0; 128],
            flags: 0,
            id: [0; 128],
            key: [0; 128],
        };
        // SAFETY: null selects display adapters and device is writable DISPLAY_DEVICEW storage.
        if unsafe { EnumDisplayDevicesW(null(), index, &mut device, 0) } == 0 {
            break;
        }
        if device.flags & 1 == 0 || device.flags & 8 != 0 {
            continue;
        }
        let name = display_name(&device.name);
        attached.push((name, device.flags & 4 != 0));
    }
    attached
}

pub(crate) fn displays(geometry: bool) -> io::Result<()> {
    if geometry {
        capture::per_monitor_dpi()?;
    }
    let mut displays = Vec::new();
    let mut primary = None;
    for (name, is_primary) in attached_displays() {
        if is_primary {
            primary = Some(name.clone());
        }
        displays.push(if geometry {
            let bounds = capture::monitor_bounds(std::ffi::OsStr::new(&name))?
                .ok_or_else(|| io::Error::other("display bounds unavailable"))?;
            json!({"device": name, "x": bounds.left, "y": bounds.top,
                "width": bounds.right - bounds.left, "height": bounds.bottom - bounds.top})
        } else {
            json!(name)
        });
    }
    serde_json::to_writer(io::stdout().lock(), &json!({"primary":primary,"displays":displays}))?;
    Ok(())
}

pub(crate) use capture::helper as capture_screen;

pub(super) use process::{desktop_probe, dwm_shell_worker, managed_worker, worker};

fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain([0]).collect()
}

fn win32_call(call: &str, error: io::Error) -> io::Error {
    io::Error::new(error.kind(), format!("{call}: {error}"))
}

fn checked(result: i32) -> io::Result<()> {
    if result == 0 {
        Err(io::Error::last_os_error())
    } else {
        Ok(())
    }
}

#[link(name = "kernel32")]
unsafe extern "system" {
    #[link_name = "WaitForSingleObject"]
    fn wait_win32(handle: RawHandle, timeout: u32) -> u32;
}

unsafe fn process_wait(handle: RawHandle) -> u32 {
    // SAFETY: caller provides a live process handle; zero is a nonblocking check.
    unsafe { wait_win32(handle, 0) }
}

fn handle(raw: RawHandle) -> io::Result<OwnedHandle> {
    if raw.is_null() || raw as isize == -1 {
        return Err(io::Error::last_os_error());
    }
    // SAFETY: callers transfer an owned, valid Win32 HANDLE.
    Ok(unsafe { OwnedHandle::from_raw_handle(raw) })
}

#[repr(C)]
struct ServiceEntry {
    name: *const u16,
    main: Option<extern "system" fn(u32, *const *const u16)>,
}

#[repr(C)]
struct ServiceStatus {
    kind: u32,
    state: u32,
    accepted: u32,
    exit: u32,
    specific: u32,
    checkpoint: u32,
    wait: u32,
}

#[link(name = "advapi32")]
unsafe extern "system" {
    fn StartServiceCtrlDispatcherW(entries: *const ServiceEntry) -> i32;
    fn RegisterServiceCtrlHandlerExW(
        name: *const u16,
        callback: extern "system" fn(u32, u32, *mut c_void, *mut c_void) -> u32,
        context: *mut c_void,
    ) -> RawHandle;
    fn SetServiceStatus(handle: RawHandle, status: *const ServiceStatus) -> i32;
    fn InitiateShutdownW(machine: *const u16, message: *const u16, grace: u32, flags: u32, reason: u32) -> u32;
}

#[repr(C)]
struct SystemTime {
    year: u16,
    month: u16,
    weekday: u16,
    day: u16,
    hour: u16,
    minute: u16,
    second: u16,
    millis: u16,
}

#[link(name = "kernel32")]
unsafe extern "system" {
    fn CreateFileW(
        name: *const u16,
        access: u32,
        share: u32,
        security: *mut c_void,
        creation: u32,
        flags: u32,
        template: RawHandle,
    ) -> RawHandle;
    fn GetSystemTime(time: *mut SystemTime);
    fn GetFullPathNameW(path: *const u16, capacity: u32, output: *mut u16, part: *mut *mut u16) -> u32;
    fn MoveFileExW(from: *const u16, to: *const u16, flags: u32) -> i32;
    fn CreateEventW(attrs: *const c_void, manual_reset: i32, initial: i32, name: *const u16) -> RawHandle;
    fn ReadFile(handle: RawHandle, buffer: *mut u8, size: u32, bytes: *mut u32, overlapped: *mut Overlapped) -> i32;
    fn WriteFile(handle: RawHandle, buffer: *const u8, size: u32, bytes: *mut u32, overlapped: *mut Overlapped) -> i32;
    fn DeviceIoControl(
        handle: RawHandle,
        code: u32,
        input: *const c_void,
        input_size: u32,
        output: *mut u8,
        output_size: u32,
        bytes: *mut u32,
        overlapped: *mut Overlapped,
    ) -> i32;
    fn CancelIoEx(handle: RawHandle, overlapped: *mut Overlapped) -> i32;
    fn GetOverlappedResult(handle: RawHandle, overlapped: *mut Overlapped, bytes: *mut u32, wait: i32) -> i32;
    fn WaitForSingleObject(handle: RawHandle, millis: u32) -> u32;

}

static STOP: AtomicU32 = AtomicU32::new(0);

pub fn service() -> io::Result<()> {
    let name = wide("RoundsRunner");
    let entries = [
        ServiceEntry {
            name: name.as_ptr(),
            main: Some(service_main),
        },
        ServiceEntry {
            name: null(),
            main: None,
        },
    ];
    // SAFETY: entries is a live, null-terminated service table with the SCM ABI.
    checked(unsafe { StartServiceCtrlDispatcherW(entries.as_ptr()) })
}

extern "system" fn control(code: u32, _: u32, _: *mut c_void, _: *mut c_void) -> u32 {
    if matches!(code, 1 | 5) {
        STOP.store(code, Ordering::Release);
    }
    0
}

fn status(handle: RawHandle, state: u32, exit: u32) {
    let status = ServiceStatus {
        kind: 0x10,
        state,
        accepted: if state == 4 { 5 } else { 0 },
        exit,
        specific: 0,
        checkpoint: 0,
        wait: 0,
    };
    // SAFETY: handle is from the SCM and status is initialized and live.
    unsafe { SetServiceStatus(handle, &status) };
}

extern "system" fn service_main(_: u32, _: *const *const u16) {
    // SAFETY: name is terminated and the callback has the SCM ABI.
    let service = unsafe { RegisterServiceCtrlHandlerExW(wide("RoundsRunner").as_ptr(), control, null_mut()) };
    if service.is_null() {
        return;
    }
    status(service, 4, 0);
    let result = run();
    status(service, 1, if result.is_ok() { 0 } else { 31 });
}

#[repr(C)]
struct Overlapped {
    internal: usize,
    internal_high: usize,
    offset: [u32; 2],
    event: RawHandle,
}

struct Port {
    handle: Arc<OwnedHandle>,
    closing: bool,
}

/// A pending read detects EOF even while the service is waiting on the
/// console worker. During a response the host may neither pipeline a new
/// request nor send more data, so a completed nonempty read also ends the session.
struct HostProbe<'a> {
    port: RawHandle,
    pending: Option<&'a mut Overlapped>,
    lost: &'a mut bool,
}

impl HostProbe<'_> {
    fn check(&mut self) -> io::Result<()> {
        if let Some(io) = self.pending.as_deref_mut() {
            let mut bytes = 0;
            // SAFETY: I/O storage, event and port are still live. The call does not wait.
            let result = checked(unsafe { GetOverlappedResult(self.port, io, &mut bytes, 0) });
            if result.as_ref().is_err_and(|error| error.raw_os_error() == Some(996)) {
                return Ok(());
            }
            self.pending = None;
        }
        *self.lost = true;
        Err(io::Error::new(
            io::ErrorKind::BrokenPipe,
            "host port closed or sent data during managed exec",
        ))
    }
}

impl Drop for HostProbe<'_> {
    fn drop(&mut self) {
        if let Some(io) = self.pending.as_deref_mut() {
            let mut bytes = 0;
            // SAFETY: cancel and reap this read before its stack buffer, event,
            // or OVERLAPPED storage can be dropped.
            unsafe {
                CancelIoEx(self.port, io);
                GetOverlappedResult(self.port, io, &mut bytes, 1);
            }
        }
    }
}

fn probe_host<T>(
    port: &OwnedHandle,
    lost: &mut bool,
    operation: impl FnOnce(&mut HostProbe<'_>) -> Result<T, Failure>,
) -> Result<T, Failure> {
    // SAFETY: null optional parameters request an unnamed, owned manual-reset event.
    let event = handle(unsafe { CreateEventW(null(), 1, 0, null()) })?;
    let mut io = Overlapped {
        internal: 0,
        internal_high: 0,
        offset: [0; 2],
        event: event.as_raw_handle(),
    };
    let mut byte = 0;
    let port = port.as_raw_handle();
    // SAFETY: the stack buffer and OVERLAPPED remain live until the probe
    // completes or its Drop cancels and reaps this exact read.
    let result = checked(unsafe { ReadFile(port, &mut byte, 1, null_mut(), &mut io) });
    let pending = result.as_ref().is_err_and(|error| error.raw_os_error() == Some(997));
    let mut probe = HostProbe {
        port,
        pending: pending.then_some(&mut io),
        lost,
    };
    probe.check()?;
    let result = operation(&mut probe);
    // Catch completion coincident with the worker's terminal response.
    probe.check()?;
    result
}

impl Port {
    fn host_connected(&self) -> io::Result<bool> {
        // vioserial/sys/public.h: IOCTL_GET_INFORMATION and VIRTIO_PORT_INFO.
        // Include room for org.osvgpu.runner.0 in the trailing Name field.
        const IOCTL_GET_INFORMATION: u32 = 0x222002;
        const HOST_CONNECTED_OFFSET: usize = 5;
        let mut info = [0; 256];
        let bytes = self.transfer(info.len(), Some(Duration::from_millis(100)), |port, size, bytes, io| {
            // SAFETY: the output buffer remains live until transfer reaps this IOCTL.
            unsafe {
                DeviceIoControl(
                    port,
                    IOCTL_GET_INFORMATION,
                    null(),
                    0,
                    info.as_mut_ptr(),
                    size,
                    bytes,
                    io,
                )
            }
        })?;
        if bytes <= HOST_CONNECTED_OFFSET {
            return Err(io::Error::other("short virtio-serial port information"));
        }
        Ok(info[HOST_CONNECTED_OFFSET] != 0)
    }

    fn transfer(
        &self,
        len: usize,
        deadline: Option<Duration>,
        call: impl FnOnce(RawHandle, u32, *mut u32, *mut Overlapped) -> i32,
    ) -> io::Result<usize> {
        let read = deadline.is_none();
        if stopped() && !self.closing {
            return if !read {
                Err(io::Error::other("runner service stopped"))
            } else {
                Ok(0)
            };
        }
        let started = Instant::now();
        // SAFETY: null optional parameters request an unnamed, owned manual-reset event.
        let event = handle(unsafe { CreateEventW(null(), 1, 0, null()) })?;
        let mut overlapped = Overlapped {
            internal: 0,
            internal_high: 0,
            offset: [0; 2],
            event: event.as_raw_handle(),
        };
        let mut bytes = 0;
        let port = self.handle.as_raw_handle();
        let initial = checked(call(
            port,
            len.min(u32::MAX as usize) as u32,
            &mut bytes,
            &mut overlapped,
        ));
        match initial {
            Ok(()) => return Ok(bytes as usize),
            Err(error) if read && matches!(error.raw_os_error(), Some(38 | 109 | 232)) => return Ok(0),
            Err(error) if error.raw_os_error() != Some(997) => return Err(error),
            Err(_) => {}
        }
        loop {
            // SAFETY: event belongs to this live operation and is never reset during it.
            let wait = unsafe { WaitForSingleObject(event.as_raw_handle(), 25) };
            if wait == 0 {
                // SAFETY: storage and handle remain live until the completed I/O is reaped.
                let result = checked(unsafe { GetOverlappedResult(port, &mut overlapped, &mut bytes, 0) });
                return match result {
                    Ok(()) => Ok(bytes as usize),
                    Err(error) if read && matches!(error.raw_os_error(), Some(38 | 109 | 232)) => Ok(0),
                    Err(error) => Err(error),
                };
            }
            let mut cancel_and_reap = || {
                // SAFETY: cancel this operation, then wait for completion before any
                // of the event, buffer, or OVERLAPPED storage can be dropped.
                unsafe {
                    CancelIoEx(port, &mut overlapped);
                    GetOverlappedResult(port, &mut overlapped, &mut bytes, 1);
                }
            };
            if wait != 258
                || (stopped() && !self.closing)
                || (self.closing && started.elapsed() >= Duration::from_millis(100))
                || deadline.is_some_and(|limit| started.elapsed() >= limit)
            {
                cancel_and_reap();
                return Err(io::Error::other("runner port operation cancelled"));
            }
            if read {
                // vioserial can leave ReadFile pending when the host closes.
                rounds_runner::portable::check_pending_read(self.host_connected(), cancel_and_reap)?;
            }
        }
    }
}

impl Read for Port {
    fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
        self.transfer(data.len(), None, |handle, size, bytes, overlapped| {
            // SAFETY: data remains writable until transfer reaps the pending read.
            unsafe { ReadFile(handle, data.as_mut_ptr(), size, bytes, overlapped) }
        })
    }
}

impl Write for Port {
    fn write(&mut self, data: &[u8]) -> io::Result<usize> {
        self.transfer(
            data.len(),
            Some(Duration::from_secs(30)),
            |handle, size, bytes, overlapped| {
                // SAFETY: data remains readable until transfer reaps the pending write.
                unsafe { WriteFile(handle, data.as_ptr(), size, bytes, overlapped) }
            },
        )
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

fn stopped() -> bool {
    STOP.load(Ordering::Acquire) != 0
}

fn run() -> io::Result<()> {
    let root = if Path::new("W:\\").is_dir() {
        r"W:\rounds"
    } else {
        r"C:\ProgramData\rounds\work"
    };
    let scratch = Path::new(root).join("scratch");
    let prepare = || -> io::Result<_> {
        match fs::remove_dir_all(&scratch) {
            Ok(()) => {}
            Err(error) if error.kind() == io::ErrorKind::NotFound => {}
            Err(error) => return Err(error),
        }
        fs::create_dir_all(&scratch)?;
        Ok((
            registry::boot_id()?,
            registry::windows_build()?,
            rounds_core::sha256_file(std::env::current_exe()?)?,
        ))
    };
    let (boot_id, windows_build, runner_sha256) = loop {
        if stopped() {
            return Ok(());
        }
        if let Ok(identity) = prepare() {
            break identity;
        }
        std::thread::sleep(Duration::from_secs(1));
    };
    let mut counter = 0u64;
    let port_name = wide(r"\\.\Global\org.osvgpu.runner.0");
    while !stopped() {
        // SAFETY: port_name is NUL terminated and optional parameters are null.
        let port = unsafe { CreateFileW(port_name.as_ptr(), 0xc0000000, 0, null_mut(), 3, 0x40000000, null_mut()) };
        let Ok(port) = handle(port) else {
            std::thread::sleep(Duration::from_secs(1));
            continue;
        };
        let mut port = Port {
            handle: Arc::new(port),
            closing: false,
        };
        while !stopped() && matches!(port.host_connected(), Ok(false)) {
            std::thread::sleep(Duration::from_millis(25));
        }
        if stopped() {
            break;
        }
        counter += 1;
        let scratch = scratch.join(format!("{boot_id}-{counter}"));
        if fs::create_dir(&scratch).is_err() {
            drop(port);
            std::thread::sleep(Duration::from_secs(1));
            continue;
        }
        let mut guest = Windows {
            root: root.into(),
            scratch,
            trace_names: Vec::new(),
            logs: Vec::new(),
            powered_off: false,
            browsers: Default::default(),
            boot_id: boot_id.clone(),
            host_port: Arc::clone(&port.handle),
            host_lost: false,
        };
        let hello = Hello {
            protocol: PROTOCOL,
            runner_tool_id: option_env!("ROUNDS_TOOL_ID").unwrap_or("dev").into(),
            runner_sha256: runner_sha256.clone(),
            windows_build: windows_build.clone(),
            boot_id: boot_id.clone(),
            session_ids: SessionIds {
                console: process::console(),
            },
            work_volume: if root.starts_with('W') {
                WorkVolume::W
            } else {
                WorkVolume::C
            },
        };
        let _ = serve(&mut port, &hello, &mut guest);
        if stopped() {
            port.closing = true;
            let reason = if STOP.load(Ordering::Acquire) == 5 {
                "os-shutdown"
            } else {
                "service-stop"
            };
            let _ = rounds_runner::event(
                "session-closing",
                &guest.utc_now(),
                None,
                json!({"reason":reason,"detail":null}),
            )
            .write(&mut port);
        }
        drop(port);
        if guest.powered_off {
            break;
        }
    }
    Ok(())
}

struct Windows {
    root: PathBuf,
    scratch: PathBuf,
    trace_names: Vec<String>,
    logs: Vec<String>,
    powered_off: bool,
    browsers: std::collections::BTreeMap<u64, process::ManagedWorker>,
    boot_id: String,
    host_port: Arc<OwnedHandle>,
    host_lost: bool,
}

impl Drop for Windows {
    fn drop(&mut self) {
        self.browsers.clear();
        for trace in &self.trace_names {
            let _ = self.in_box(
                "logman.exe",
                vec!["stop".into(), trace.clone(), "-ets".into()],
                Instant::now(),
                Duration::from_secs(1),
            );
        }
        let _ = fs::remove_dir_all(&self.scratch);
    }
}

fn replace_upload(staging: &Path, destination: &Path) -> io::Result<()> {
    let staging = wide(&staging.to_string_lossy());
    let target = wide(&destination.to_string_lossy());
    // SAFETY: both paths are NUL-terminated, live buffers.
    checked(unsafe { MoveFileExW(staging.as_ptr(), target.as_ptr(), 9) })
}

impl Platform for Windows {
    fn open_put(&mut self, path: &str) -> Result<Box<dyn Upload>, Failure> {
        let destination = self.allowed_path(path, true)?;
        Ok(Box::new(rounds_runner::portable::Partial::open(
            destination,
            replace_upload,
        )?))
    }

    fn exec(
        &mut self,
        mut args: Exec,
        stdin: Option<Vec<u8>>,
        received: Instant,
        timeout: Duration,
        output: &dyn Output,
    ) -> Result<Execution, Failure> {
        let _image = match &args.paint {
            Some(paint) => Some(self.paint_image(&args, &paint.expected_sha256).map_err(|mut error| {
                error.detail = json!({"paint":{
                    "task_result":1,"launched":false,"exit_code":null,
                    "watchdog_expired":false,"worker_error":true,"image_sha256":null,
                }});
                error
            })?),
            None => None,
        };
        args.path = normalize(&args.path)?.to_string_lossy().into_owned();
        args.cwd = normalize(&args.cwd)?.to_string_lossy().into_owned();
        process::execute(args, stdin, received, timeout, Some(output))
    }

    fn browser_start(
        &mut self,
        id: u64,
        mut args: rounds_runner::BrowserStart,
        received: Instant,
        timeout: Duration,
    ) -> Result<rounds_runner::BrowserLauncher, Failure> {
        args.path = normalize(&args.path)?.to_string_lossy().into_owned();
        args.cwd = normalize(&args.cwd)?.to_string_lossy().into_owned();
        let profile = self.scratch.join(format!("browser-{id}"));
        let (worker, launcher) = process::ManagedWorker::start(id, args, profile, received, timeout)?;
        self.browsers.insert(id, worker);
        Ok(launcher)
    }

    fn browser_terminal(
        &mut self,
        start_id: u64,
        stop: bool,
        received: Instant,
        timeout: Duration,
    ) -> Result<rounds_runner::ManagedTerminal, Failure> {
        let worker = self.browsers.remove(&start_id).ok_or_else(|| {
            Failure::new(
                rounds_core::runner_session::ErrorCode::NotFound,
                "unknown browser start",
            )
        })?;
        probe_host(&self.host_port, &mut self.host_lost, |probe| {
            worker.terminal(stop, received, timeout, || probe.check())
        })
    }
    fn terminal_session_lost(&self) -> bool {
        self.host_lost
    }

    fn desktop_observe(
        &mut self,
        observation: rounds_runner::DesktopObservation,
        received: Instant,
        timeout: Duration,
    ) -> Result<Value, Failure> {
        use rounds_runner::DesktopObservation::*;
        let start_id = match observation {
            WindowDrag { method, settle_ms } => return self.window_drag(method, settle_ms, received, timeout),
            FlipArm { arm } => return flip::set_arm(arm),
            FlipLogon => return self.flip_logon_sample(),
            FlipDiagnostics {
                instance_id,
                boot_start,
                settle_ms,
            } => return self.flip_diagnostics(&instance_id, boot_start, settle_ms, received, timeout),
            DisplayWorkload {
                session_id,
                instance_id,
                workload,
            } => {
                return self.display_workload(session_id, &instance_id, workload, received, timeout);
            }
            DwmShell { duration_ms } => return self.exercise_dwm(duration_ms, received, timeout),
            DwmEnd {
                instance_id,
                boot_start,
            } => return self.end_dwm(&instance_id, boot_start, received, timeout),
            Processes { start_id }
            | Modules { start_id, .. }
            | Activity { start_id }
            | Window { start_id }
            | Invoke { start_id, .. } => start_id,
        };
        let worker = self.browsers.get_mut(&start_id).ok_or_else(|| {
            Failure::new(
                rounds_core::runner_session::ErrorCode::NotFound,
                "unknown browser start",
            )
        })?;
        let firefox = worker.is_firefox();
        let mut result = worker.observe(observation.clone(), received, timeout)?;
        if matches!(observation, Activity { .. }) {
            use rounds_core::managed_browser::ObservedProcess;
            use rounds_core::runner_session::ErrorCode;
            let firefox_gpu_pid = if firefox {
                let related: Vec<ObservedProcess> =
                    serde_json::from_value(result["processes"]["related"].clone()).map_err(io::Error::other)?;
                let mut gpu = related.iter().filter(|process| process.role == "gpu");
                let Some(process) = gpu.next() else {
                    return Err(Failure::new(
                        ErrorCode::NotFound,
                        "Firefox GPU process unavailable for GPU Engine sampling",
                    ));
                };
                if gpu.next().is_some() {
                    return Err(Failure::new(
                        ErrorCode::Io,
                        "Firefox GPU process is ambiguous for GPU Engine sampling",
                    ));
                }
                Some(process.pid)
            } else {
                None
            };
            let args = [r"\GPU Engine(*)\Utilization Percentage", "-sc", "1", "-si", "1"];
            let output = self.successful("typeperf.exe", args.map(str::to_owned).to_vec(), received, timeout)?;
            result["gpu_engine"] =
                rounds_runner::qualification::engine_sample(&ops::text(&output.stdout), firefox_gpu_pid)?;
            result["engine_utc"] = json!(utc_now());
        }
        result["boot_id"] = json!(self.boot_id);
        use rounds_core::managed_browser::{ActivityObservation, ModuleObservation, ProcessObservation};
        let malformed = |error: serde_json::Error| io::Error::other(error);
        Ok(match observation {
            Processes { .. } => json!(serde_json::from_value::<ProcessObservation>(result).map_err(malformed)?),
            Modules { .. } => json!(serde_json::from_value::<ModuleObservation>(result).map_err(malformed)?),
            Activity { .. } => {
                let info = result["system_info"].take();
                let gpu_processes = result["gpu_processes"].take();
                let observed = serde_json::from_value::<ActivityObservation>(result).map_err(malformed)?;
                let mut activity = json!(observed);
                if !info.is_null() {
                    activity["system_info"] = info;
                    activity["gpu_processes"] = gpu_processes;
                }
                activity
            }
            DwmShell { .. }
            | DwmEnd { .. }
            | WindowDrag { .. }
            | FlipArm { .. }
            | FlipLogon
            | FlipDiagnostics { .. }
            | DisplayWorkload { .. } => unreachable!("standalone workload handled before browser lookup"),
            Window { .. } | Invoke { .. } => result,
        })
    }

    fn session_ended(&mut self) {
        self.browsers.clear();
    }

    fn operation(
        &mut self,
        id: u64,
        op: &str,
        args: Value,
        received: Instant,
        timeout: Duration,
    ) -> Result<Reply, Failure> {
        self.dispatch(id, op, args, received, timeout)
    }

    fn shutdown(&mut self) -> Result<(), Failure> {
        process::enable_shutdown_privilege()?;
        // SAFETY: null machine selects local shutdown and null message supplies no text.
        let error = unsafe { InitiateShutdownW(null(), null(), 0, 0x0b, 0x80000000) };
        if error != 0 {
            return Err(io::Error::from_raw_os_error(error as i32).into());
        }
        self.powered_off = true;
        Ok(())
    }

    fn take_logs(&mut self) -> Vec<String> {
        std::mem::take(&mut self.logs)
    }

    fn utc_now(&self) -> String {
        utc_now()
    }
}

fn utc_now() -> String {
    let mut time = std::mem::MaybeUninit::uninit();
    // SAFETY: GetSystemTime writes a full SYSTEMTIME to this valid out pointer.
    let time = unsafe {
        GetSystemTime(time.as_mut_ptr());
        time.assume_init()
    };
    format!(
        "{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z",
        time.year, time.month, time.day, time.hour, time.minute, time.second, time.millis
    )
}

fn normalize(input: &str) -> Result<PathBuf, Failure> {
    use rounds_core::runner_session::ErrorCode::AccessDenied;
    let denied = || {
        Failure::new(
            AccessDenied,
            "expected absolute drive path without aliases or traversal",
        )
    };
    let bytes = input.as_bytes();
    if bytes.len() < 3
        || !bytes[0].is_ascii_alphabetic()
        || &bytes[1..3] != b":\\"
        || input[2..].contains([':', '/', '\0'])
        || input[3..]
            .split('\\')
            .any(|part| part == ".." || part.ends_with(['.', ' ']))
    {
        return Err(denied());
    }
    let input = wide(input);
    let mut output = vec![0; 32768];
    // SAFETY: input is NUL terminated, output has the supplied capacity.
    let length =
        unsafe { GetFullPathNameW(input.as_ptr(), output.len() as u32, output.as_mut_ptr(), null_mut()) } as usize;
    if length == 0 || length >= output.len() {
        return Err(denied());
    }
    Ok(PathBuf::from(
        String::from_utf16(&output[..length]).map_err(|_| denied())?,
    ))
}

#[link(name = "kernel32")]
unsafe extern "system" {
    fn FileTimeToSystemTime(filetime: *const u32, time: *mut SystemTime) -> i32;
}

fn file_mtime(raw: u64) -> io::Result<String> {
    let filetime = [raw as u32, (raw >> 32) as u32];
    let mut time = std::mem::MaybeUninit::uninit();
    // SAFETY: filetime is two consecutive DWORDs and time is writable SYSTEMTIME storage.
    let time = unsafe {
        checked(FileTimeToSystemTime(filetime.as_ptr(), time.as_mut_ptr()))?;
        time.assume_init()
    };
    Ok(format!(
        "{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z",
        time.year, time.month, time.day, time.hour, time.minute, time.second, time.millis
    ))
}

pub(crate) mod display_workload;

mod capture {
    use super::*;
    use rounds_core::png;
    use rounds_core::runner_session::ErrorCode;
    use rounds_runner::Session;
    use rounds_runner::portable::scratch_result;

    #[repr(C)]
    struct BitmapInfo {
        size: u32,
        width: i32,
        height: i32,
        planes: u16,
        depth: u16,
        compression: u32,
        image_size: u32,
        x_meter: i32,
        y_meter: i32,
        color_used: u32,
        color_important: u32,
        colors: [u32; 1],
    }

    #[repr(C)]
    #[derive(Clone, Copy, Default)]
    pub(super) struct Rect {
        pub(super) left: i32,
        pub(super) top: i32,
        pub(super) right: i32,
        pub(super) bottom: i32,
    }

    #[repr(C)]
    struct MonitorInfo {
        size: u32,
        bounds: Rect,
        work: Rect,
        flags: u32,
        device: [u16; 32],
    }

    struct MonitorSearch {
        name: Vec<u16>,
        bounds: Option<Rect>,
        error: Option<io::Error>,
    }

    unsafe extern "system" fn inspect_monitor(
        monitor: RawHandle,
        _dc: RawHandle,
        _rect: *mut Rect,
        data: isize,
    ) -> i32 {
        // SAFETY: EnumDisplayMonitors invokes this callback synchronously with our search state.
        let search = unsafe { &mut *(data as *mut MonitorSearch) };
        let mut info = MonitorInfo {
            size: std::mem::size_of::<MonitorInfo>() as u32,
            bounds: Rect::default(),
            work: Rect::default(),
            flags: 0,
            device: [0; 32],
        };
        // SAFETY: monitor is live during the callback and info has the layout of MONITORINFOEXW.
        if let Err(error) = checked(unsafe { GetMonitorInfoW(monitor, &mut info) }) {
            search.error = Some(error);
            return 0;
        }
        let length = info
            .device
            .iter()
            .position(|&unit| unit == 0)
            .unwrap_or(info.device.len());
        if info.device[..length] == search.name {
            search.bounds = Some(info.bounds);
        }
        1
    }

    pub(super) fn monitor_work_areas() -> io::Result<Vec<(String, Rect)>> {
        unsafe extern "system" fn collect(monitor: RawHandle, _: RawHandle, _: *mut Rect, data: isize) -> i32 {
            // SAFETY: EnumDisplayMonitors invokes the callback synchronously with this vector.
            let (areas, failure) = unsafe { &mut *(data as *mut (Vec<(String, Rect)>, Option<io::Error>)) };
            let mut info = MonitorInfo {
                size: std::mem::size_of::<MonitorInfo>() as u32,
                bounds: Rect::default(),
                work: Rect::default(),
                flags: 0,
                device: [0; 32],
            };
            // SAFETY: monitor is live in the callback and info has MONITORINFOEXW layout.
            if let Err(error) = checked(unsafe { GetMonitorInfoW(monitor, &mut info) }) {
                *failure = Some(win32_call("GetMonitorInfoW", error));
                return 0;
            }
            areas.push((
                String::from_utf16_lossy(&info.device).trim_end_matches('\0').into(),
                info.work,
            ));
            1
        }
        let mut state = (Vec::<(String, Rect)>::new(), None::<io::Error>);
        // SAFETY: state is writable for the synchronous enumeration.
        let result = checked(unsafe { EnumDisplayMonitors(null_mut(), null(), collect, (&raw mut state) as isize) });
        let (areas, failure) = state;
        if let Some(error) = failure {
            return Err(error);
        }
        result.map_err(|error| win32_call("EnumDisplayMonitors", error))?;
        Ok(areas)
    }

    pub(super) fn window_monitor(window: RawHandle) -> RawHandle {
        // SAFETY: HWND was obtained from the window manager.
        unsafe { MonitorFromWindow(window, 0) }
    }

    pub(super) fn window_display(window: RawHandle) -> io::Result<Value> {
        monitor_display(window_monitor(window))
    }

    pub(super) fn monitor_display(monitor: RawHandle) -> io::Result<Value> {
        if monitor.is_null() {
            return Err(io::Error::other("window has no display"));
        }
        let mut info = MonitorInfo {
            size: std::mem::size_of::<MonitorInfo>() as u32,
            bounds: Rect::default(),
            work: Rect::default(),
            flags: 0,
            device: [0; 32],
        };
        // SAFETY: monitor is live and info is writable MONITORINFOEXW storage.
        checked(unsafe { GetMonitorInfoW(monitor, &mut info) })?;
        let device = String::from_utf16_lossy(&info.device);
        let Rect {
            left,
            top,
            right,
            bottom,
        } = info.bounds;
        Ok(json!({"device":device.trim_end_matches('\0'),"x":left,"y":top,"width":right-left,"height":bottom-top}))
    }

    pub(super) fn monitor_bounds(display: &std::ffi::OsStr) -> io::Result<Option<Rect>> {
        use std::os::windows::ffi::OsStrExt;
        let mut search = MonitorSearch {
            name: display.encode_wide().collect(),
            bounds: None,
            error: None,
        };
        // SAFETY: null DC and clipping rectangle enumerate the entire virtual desktop.
        // The callback's search state is live for this synchronous call.
        let result = checked(unsafe {
            EnumDisplayMonitors(
                null_mut(),
                std::ptr::null(),
                inspect_monitor,
                &mut search as *mut _ as isize,
            )
        });
        if let Some(error) = search.error {
            return Err(error);
        }
        result?;
        Ok(search.bounds)
    }

    #[link(name = "user32")]
    unsafe extern "system" {
        fn SetProcessDpiAwarenessContext(context: RawHandle) -> i32;
        fn EnumDisplayMonitors(
            dc: RawHandle,
            clip: *const Rect,
            callback: unsafe extern "system" fn(RawHandle, RawHandle, *mut Rect, isize) -> i32,
            data: isize,
        ) -> i32;
        fn MonitorFromWindow(window: RawHandle, flags: u32) -> RawHandle;
        fn GetMonitorInfoW(monitor: RawHandle, info: *mut MonitorInfo) -> i32;
        fn GetSystemMetrics(index: i32) -> i32;
        fn GetDC(window: RawHandle) -> RawHandle;
        fn ReleaseDC(window: RawHandle, dc: RawHandle) -> i32;
    }

    #[link(name = "gdi32")]
    unsafe extern "system" {
        fn CreateCompatibleDC(dc: RawHandle) -> RawHandle;
        fn CreateCompatibleBitmap(dc: RawHandle, width: i32, height: i32) -> RawHandle;
        fn SelectObject(dc: RawHandle, object: RawHandle) -> RawHandle;
        fn BitBlt(dst: RawHandle, x: i32, y: i32, w: i32, h: i32, src: RawHandle, sx: i32, sy: i32, op: u32) -> i32;
        fn GetDIBits(
            dc: RawHandle,
            bitmap: RawHandle,
            start: u32,
            lines: u32,
            bits: *mut u8,
            info: *mut BitmapInfo,
            usage: u32,
        ) -> i32;
        fn DeleteObject(object: RawHandle) -> i32;
        fn DeleteDC(dc: RawHandle) -> i32;
    }

    struct DesktopDc(RawHandle);
    struct MemoryDc(RawHandle);
    struct Bitmap(RawHandle);

    impl Drop for DesktopDc {
        fn drop(&mut self) {
            // SAFETY: the screen DC was acquired with GetDC(NULL).
            unsafe { ReleaseDC(null_mut(), self.0) };
        }
    }

    impl Drop for MemoryDc {
        fn drop(&mut self) {
            // SAFETY: CreateCompatibleDC returned this owned memory DC.
            unsafe { DeleteDC(self.0) };
        }
    }

    impl Drop for Bitmap {
        fn drop(&mut self) {
            // SAFETY: the bitmap is no longer selected and was created exclusively for this call.
            unsafe { DeleteObject(self.0) };
        }
    }

    fn gdi_handle(raw: RawHandle, function: &'static str) -> Result<RawHandle, (&'static str, io::Error)> {
        if raw.is_null() || raw as isize == -1 {
            Err((function, io::Error::last_os_error()))
        } else {
            Ok(raw)
        }
    }

    pub(super) fn pixels(x: i32, y: i32, w: i32, h: i32) -> Result<Vec<u8>, (&'static str, io::Error)> {
        // SAFETY: null requests the screen DC. Its lifetime is tracked by DesktopDc.
        let screen = DesktopDc(gdi_handle(unsafe { GetDC(null_mut()) }, "GetDC")?);
        // SAFETY: screen is a live DC, and the memory DC is owned by MemoryDc.
        let memory = MemoryDc(gdi_handle(
            unsafe { CreateCompatibleDC(screen.0) },
            "CreateCompatibleDC",
        )?);
        // SAFETY: screen is live and positive dimensions passed the wire-size bound.
        let bitmap = Bitmap(gdi_handle(
            unsafe { CreateCompatibleBitmap(screen.0, w, h) },
            "CreateCompatibleBitmap",
        )?);
        // SAFETY: bitmap and memory DC are live; old is retained to restore selection.
        let old = gdi_handle(unsafe { SelectObject(memory.0, bitmap.0) }, "SelectObject")?;
        // SAFETY: DCs are live, and bitmap dimensions cover the destination rectangle.
        let copied = checked(unsafe { BitBlt(memory.0, 0, 0, w, h, screen.0, x, y, 0x40cc0020) });
        // SAFETY: old is the bitmap originally selected in this same memory DC.
        let restored = gdi_handle(unsafe { SelectObject(memory.0, old) }, "SelectObject");
        if restored.is_err() {
            drop(memory);
            restored?;
        }
        copied.map_err(|error| ("BitBlt", error))?;
        let mut info = BitmapInfo {
            size: 40,
            width: w,
            height: -h,
            planes: 1,
            depth: 32,
            compression: 0,
            image_size: 0,
            x_meter: 0,
            y_meter: 0,
            color_used: 0,
            color_important: 0,
            colors: [0],
        };
        let mut bytes = vec![0; w as usize * h as usize * 4];
        // SAFETY: bitmap is deselected and the top-down 32bpp buffer has exactly h*w*4 bytes.
        let lines = unsafe { GetDIBits(screen.0, bitmap.0, 0, h as u32, bytes.as_mut_ptr(), &mut info, 0) };
        if lines != h {
            return Err(("GetDIBits", io::Error::last_os_error()));
        }
        Ok(bytes)
    }

    fn fail(function: &str, error: io::Error) -> u8 {
        eprintln!("FAIL {function} {}", error.raw_os_error().unwrap_or(0) as u32);
        4
    }

    pub(super) fn per_monitor_dpi() -> io::Result<()> {
        // SAFETY: -4 is the Win32 pseudo-handle for per-monitor awareness v2.
        match checked(unsafe { SetProcessDpiAwarenessContext(-4isize as RawHandle) }) {
            Err(error) if error.raw_os_error() != Some(5) => Err(error),
            _ => Ok(()),
        }
    }

    pub(crate) fn helper(display: Option<&std::ffi::OsStr>) -> u8 {
        if let Err(error) = per_monitor_dpi() {
            return fail("SetProcessDpiAwarenessContext", error);
        }
        let (x, y, w, h) = match display {
            Some(display) => match monitor_bounds(display) {
                Ok(Some(rect)) => (
                    rect.left,
                    rect.top,
                    rect.right.saturating_sub(rect.left),
                    rect.bottom.saturating_sub(rect.top),
                ),
                Ok(None) => return 5,
                Err(error) => return fail("EnumDisplayMonitors", error),
            },
            None => {
                // SAFETY: indices 0 and 1 return the primary monitor width and height.
                let (w, h) = unsafe { (GetSystemMetrics(0), GetSystemMetrics(1)) };
                (0, 0, w, h)
            }
        };
        if w <= 0 || h <= 0 {
            return fail("display bounds", io::Error::last_os_error());
        }
        if !png::encoded_len(w as u32, h as u32).is_some_and(|bytes| bytes <= png::MAX_BYTES) {
            eprintln!("SIZE {w} {h}");
            return 3;
        }
        match pixels(x, y, w, h) {
            Ok(bytes) => match png::write_bgrx(io::stdout().lock(), w as u32, h as u32, &bytes) {
                Ok(()) => 0,
                Err(error) => fail("WriteFile", error),
            },
            Err((function, error)) => fail(function, error),
        }
    }

    pub(super) fn screenshot(
        guest: &Windows,
        id: u64,
        request: rounds_runner::Screenshot,
        started: Instant,
        timeout: Duration,
    ) -> Result<Reply, Failure> {
        if request.display.as_ref().is_some_and(|display| display.contains('\0')) {
            return Err(Failure::new(ErrorCode::BadRequest, "argument contains NUL"));
        }
        let executable = std::env::current_exe()?.to_string_lossy().into_owned();
        let mut args = vec!["--capture-screen".into()];
        let selected = request.display.is_some();
        args.extend(request.display);
        let mut capture_start_utc = None;
        let (session, output) = process::execute_interactive(started, timeout, |_| {
            capture_start_utc = Some(utc_now());
            Ok(Exec {
                path: executable,
                args,
                env: Default::default(),
                cwd: guest.scratch.to_string_lossy().into_owned(),
                session: Session::Interactive,
                stdin: None,
                paint: None,
            })
        })?;
        let capture_end_utc = utc_now();
        let stderr = String::from_utf8_lossy(&output.stderr[..output.stderr.len().min(4096)]);
        let failure = match output.exit_code {
            0 => {
                if output.stdout_truncated {
                    return Err(Failure::new(
                        ErrorCode::Internal,
                        "screenshot exceeded maximum PNG size",
                    ));
                }
                let (width, height) = png::dimensions(&output.stdout)
                    .map_err(|error| Failure::new(ErrorCode::Internal, error.to_string()))?;
                let path = guest.scratch.join(format!("screenshot-{id}.png"));
                fs::write(&path, output.stdout)?;
                let mut result = json!({"format":"png","width":width,"height":height});
                if selected {
                    result["capture_start_utc"] = json!(capture_start_utc);
                    result["capture_end_utc"] = json!(capture_end_utc);
                    if Some(session) != process::console() {
                        return Err(Failure::new(
                            ErrorCode::NoInteractiveSession,
                            "console changed during capture",
                        ));
                    }
                    result["session_id"] = json!(session);
                    result["boot_id"] = json!(guest.boot_id);
                }
                return scratch_result(path, result);
            }
            5 => Failure::new(ErrorCode::NotFound, "display is absent from the console desktop"),
            code => rounds_runner::portable::screenshot_error(code, &stderr),
        };
        Err(failure)
    }
}

mod desktop {
    use super::*;

    use rounds_core::collectors::dwm_soak::managed::Dwm;

    #[repr(C)]
    #[derive(Default)]
    struct FileTime {
        low: u32,
        high: u32,
    }

    impl FileTime {
        fn ticks(self) -> u64 {
            (u64::from(self.high) << 32) | u64::from(self.low)
        }
    }

    #[repr(C)]
    struct ProcessEntry {
        size: u32,
        usage: u32,
        pid: u32,
        heap: usize,
        module: u32,
        threads: u32,
        parent: u32,
        priority: i32,
        flags: u32,
        executable: [u16; 260],
    }

    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn CreateToolhelp32Snapshot(flags: u32, pid: u32) -> RawHandle;
        fn Process32FirstW(snapshot: RawHandle, entry: *mut ProcessEntry) -> i32;
        fn Process32NextW(snapshot: RawHandle, entry: *mut ProcessEntry) -> i32;
        fn ProcessIdToSessionId(pid: u32, id: *mut u32) -> i32;
        fn OpenProcess(access: u32, inherit: i32, pid: u32) -> RawHandle;
        fn GetProcessTimes(
            process: RawHandle,
            birth: *mut [u32; 2],
            exit: *mut [u32; 2],
            kernel: *mut [u32; 2],
            user: *mut [u32; 2],
        ) -> i32;
        fn GetSystemTimeAsFileTime(time: *mut FileTime);
        fn QueryFullProcessImageNameW(process: RawHandle, flags: u32, name: *mut u16, len: *mut u32) -> i32;
        fn K32EnumProcessModulesEx(
            process: RawHandle,
            modules: *mut RawHandle,
            bytes: u32,
            needed: *mut u32,
            flags: u32,
        ) -> i32;
        fn K32GetModuleInformation(process: RawHandle, module: RawHandle, info: *mut ModuleInfo, size: u32) -> i32;
        fn K32GetModuleFileNameExW(process: RawHandle, module: RawHandle, path: *mut u16, chars: u32) -> u32;
    }

    #[link(name = "wtsapi32")]
    unsafe extern "system" {
        fn WTSQuerySessionInformationW(
            server: RawHandle,
            id: u32,
            kind: u32,
            buffer: *mut *mut u16,
            bytes: *mut u32,
        ) -> i32;
        fn WTSFreeMemory(buffer: *mut u16);
    }

    pub(super) fn user(id: u32) -> io::Result<Option<String>> {
        let mut buffer = null_mut();
        let mut bytes = 0;
        // SAFETY: null server denotes local host and both out pointers are writable.
        checked(unsafe { WTSQuerySessionInformationW(null_mut(), id, 5, &mut buffer, &mut bytes) })?;
        if buffer.is_null() {
            return Ok(None);
        }
        // SAFETY: Windows returned a buffer of the stated size, which we release once.
        let text = unsafe {
            let text = String::from_utf16_lossy(std::slice::from_raw_parts(buffer, bytes as usize / 2));
            WTSFreeMemory(buffer);
            text
        };
        let name = text.trim_end_matches('\0');
        Ok((!name.is_empty()).then(|| name.to_owned()))
    }

    pub(super) fn module_loaded(pid: u32, name: &str) -> io::Result<bool> {
        // SAFETY: pid is a snapshot process ID; successful open yields an owned handle.
        let process = handle(unsafe { OpenProcess(0x410, 0, pid) })?;
        Ok(module_paths(&process)?
            .iter()
            .any(|(_, path)| path.file_name().is_some_and(|file| file.eq_ignore_ascii_case(name))))
    }

    fn module_paths(process: &OwnedHandle) -> io::Result<Vec<(usize, PathBuf)>> {
        let mut modules = vec![null_mut(); 128];
        loop {
            let capacity = std::mem::size_of_val(modules.as_slice()) as u32;
            let mut needed = 0;
            // SAFETY: buffer has the given capacity and needed is writable.
            checked(unsafe {
                K32EnumProcessModulesEx(process.as_raw_handle(), modules.as_mut_ptr(), capacity, &mut needed, 3)
            })?;
            let n = needed as usize / std::mem::size_of::<RawHandle>();
            if needed <= capacity {
                modules.truncate(n);
                break;
            }
            modules.resize(n, null_mut());
        }
        let mut paths = Vec::new();
        let mut path = vec![0; 32768];
        for module in modules {
            // SAFETY: module is from enumeration on this process and path is writable.
            let n = unsafe {
                K32GetModuleFileNameExW(process.as_raw_handle(), module, path.as_mut_ptr(), path.len() as u32)
            } as usize;
            paths.push((module as usize, PathBuf::from(String::from_utf16_lossy(&path[..n]))));
        }
        Ok(paths)
    }

    #[repr(C)]
    struct ModuleInfo {
        base: RawHandle,
        size: u32,
        entry: RawHandle,
    }

    pub(super) fn mapped_modules(
        retained: &OwnedHandle,
        pid: u32,
        birth: u64,
        include: impl Fn(&Path) -> bool,
    ) -> Result<Vec<rounds_core::managed_browser::MappedModule>, Failure> {
        // Request synchronization rights alongside query information and VM read.
        // SAFETY: successful OpenProcess owns the current process associated with pid.
        let process = handle(unsafe { OpenProcess(0x0010_0410, 0, pid) })?;
        if browser_observe::birth(&process)? != birth || browser_observe::birth(retained)? != birth {
            return Err(Failure::new(
                rounds_core::runner_session::ErrorCode::NotFound,
                "mapped process birth mismatch",
            ));
        }
        let mut result = Vec::new();
        use rounds_core::managed_browser::{MappedModule, ModuleSignature};
        use std::{io::Seek, os::windows::fs::OpenOptionsExt};
        for (base, path) in module_paths(&process)? {
            if !include(&path) {
                continue;
            }
            let mut info = ModuleInfo {
                base: null_mut(),
                size: 0,
                entry: null_mut(),
            };
            // SAFETY: the live process and enumerated module identify this mapping; info is writable.
            checked(unsafe {
                K32GetModuleInformation(
                    process.as_raw_handle(),
                    base as RawHandle,
                    &mut info,
                    std::mem::size_of::<ModuleInfo>() as u32,
                )
            })?;
            if info.base as usize != base || info.size == 0 {
                return Err(io::Error::other("mapped module changed during observation").into());
            }
            let file = fs::OpenOptions::new().read(true).share_mode(1).open(path)?;
            let path = browser_observe::canonical(&file)?;
            let sha256 = rounds_core::sha256(&file)?;
            (&file).rewind()?;
            let (valid, signer) = trust::signature(&path, &file)?;
            result.push(MappedModule {
                path: path.to_string_lossy().into_owned(),
                base: base as u64,
                size: info.size,
                sha256,
                signature: ModuleSignature { valid, signer },
            });
        }
        // SAFETY: process is an owned handle that remains valid after exit.
        if unsafe { process_wait(process.as_raw_handle()) } != 258 {
            return Err(Failure::new(
                rounds_core::runner_session::ErrorCode::NotFound,
                "mapped process exited",
            ));
        }
        Ok(result)
    }

    pub(super) fn process_parents() -> io::Result<Vec<(u32, u32)>> {
        let mut processes = Vec::new();
        process_snapshot(|entry| processes.push((entry.pid, entry.parent)))?;
        Ok(processes)
    }

    fn process_snapshot(mut visit: impl FnMut(&ProcessEntry)) -> io::Result<()> {
        // SAFETY: TH32CS_SNAPPROCESS ignores pid and returns a fresh snapshot handle.
        let snapshot = handle(unsafe { CreateToolhelp32Snapshot(2, 0) })?;
        // SAFETY: the C structure contains only integer fields; set dwSize before use.
        let mut entry: ProcessEntry = unsafe { std::mem::zeroed() };
        entry.size = std::mem::size_of::<ProcessEntry>() as u32;
        // SAFETY: snapshot is valid and entry has the required size.
        let mut present = unsafe { Process32FirstW(snapshot.as_raw_handle(), &mut entry) };
        while present != 0 {
            visit(&entry);
            // SAFETY: snapshot and entry are still live, and this advances enumeration.
            present = unsafe { Process32NextW(snapshot.as_raw_handle(), &mut entry) };
        }
        Ok(())
    }

    pub(super) fn processes(mut visit: impl FnMut(&str, u32) -> io::Result<()>) -> io::Result<()> {
        // SAFETY: TH32CS_SNAPPROCESS ignores pid and returns a fresh snapshot handle.
        let snapshot = handle(unsafe { CreateToolhelp32Snapshot(2, 0) })
            .map_err(|error| win32_call("CreateToolhelp32Snapshot", error))?;
        // SAFETY: the C structure contains only integer fields; set dwSize before use.
        let mut entry: ProcessEntry = unsafe { std::mem::zeroed() };
        entry.size = std::mem::size_of::<ProcessEntry>() as u32;
        // SAFETY: snapshot is valid and entry has the required size.
        checked(unsafe { Process32FirstW(snapshot.as_raw_handle(), &mut entry) })
            .map_err(|error| win32_call("Process32FirstW", error))?;
        loop {
            let filename = String::from_utf16_lossy(&entry.executable);
            visit(filename.trim_end_matches('\0'), entry.pid)?;
            // SAFETY: snapshot and entry are still live, and this advances enumeration.
            if unsafe { Process32NextW(snapshot.as_raw_handle(), &mut entry) } == 0 {
                let error = io::Error::last_os_error();
                return if error.raw_os_error() == Some(18) {
                    Ok(())
                } else {
                    Err(win32_call("Process32NextW", error))
                };
            }
        }
    }

    pub(super) fn process_session(pid: u32) -> io::Result<u32> {
        let mut session = 0;
        // SAFETY: session points to writable memory for the PID lookup.
        checked(unsafe { ProcessIdToSessionId(pid, &mut session) })
            .map_err(|error| win32_call("ProcessIdToSessionId", error))?;
        Ok(session)
    }

    pub(super) fn dwm_processes() -> io::Result<Vec<Dwm>> {
        let mut dwm = Vec::new();
        processes(|name, pid| {
            if !name.eq_ignore_ascii_case("dwm.exe") {
                return Ok(());
            }
            let session = process_session(pid)?;
            // SAFETY: pid came from the snapshot; successful open yields an owned handle.
            let process = handle(unsafe { OpenProcess(0x1000, 0, pid) })?;
            let mut path = vec![0; 32768];
            let mut len = path.len() as u32;
            // SAFETY: the process is open and len gives the size of the writable buffer.
            checked(unsafe { QueryFullProcessImageNameW(process.as_raw_handle(), 0, path.as_mut_ptr(), &mut len) })?;
            let [mut birth, mut exit, mut kernel, mut user] = std::array::from_fn(|_| FileTime::default());
            // SAFETY: the process handle and all four distinct out parameters are live.
            checked(unsafe {
                GetProcessTimes(
                    process.as_raw_handle(),
                    (&raw mut birth).cast(),
                    (&raw mut exit).cast(),
                    (&raw mut kernel).cast(),
                    (&raw mut user).cast(),
                )
            })?;
            let birth = rounds_runner::dwm::identity::dwm_birth(
                &String::from_utf16_lossy(&path[..len as usize]),
                birth.ticks(),
                exit.ticks(),
            )?;
            dwm.push(Dwm { pid, birth, session });
            Ok(())
        })?;
        Ok(dwm)
    }

    pub(super) fn now() -> u64 {
        let mut now = FileTime::default();
        // SAFETY: now is valid writable FILETIME storage.
        unsafe { GetSystemTimeAsFileTime(&mut now) };
        now.ticks()
    }

    pub(super) fn dwm_logon() -> io::Result<()> {
        use rounds_core::collectors::dwm_soak::managed::{Logon, Stamp};
        let boot_id = registry::boot_id()?;
        let dwm = dwm_processes()?;
        let sample = Logon {
            at: Stamp { boot_id, utc: now() },
            dwm,
        };
        serde_json::to_writer(io::stdout().lock(), &sample).map_err(io::Error::from)
    }

    pub(super) fn process_name(pid: u32) -> String {
        let mut name = String::new();
        let _ = process_snapshot(|entry| {
            if entry.pid == pid {
                name = String::from_utf16_lossy(&entry.executable)
                    .trim_end_matches('\0')
                    .to_owned();
            }
        });
        name
    }

    pub(super) fn dwm_modules(dwm: &Dwm) -> io::Result<Vec<rounds_core::collectors::dwm_soak::managed::Module>> {
        use std::os::windows::fs::OpenOptionsExt;
        // SAFETY: OpenProcess returns an owned handle for the supplied PID.
        let process = handle(unsafe { OpenProcess(0x0010_0410, 0, dwm.pid) })?;
        use rounds_runner::dwm::identity;
        identity::verify_module_birth(browser_observe::birth(&process)?, dwm.birth)?;
        let mut observed = Vec::new();
        for (_, path) in module_paths(&process)? {
            if identity::is_umd(&path.to_string_lossy())? {
                let file = fs::OpenOptions::new().read(true).share_mode(1).open(path)?;
                let path = browser_observe::canonical(&file)?.to_string_lossy().into_owned();
                observed.push(rounds_core::collectors::dwm_soak::managed::Module {
                    path,
                    sha256: rounds_core::sha256(&file)?,
                });
            }
        }
        // SAFETY: the retained process handle is valid even if the process has exited.
        identity::verify_module_live(unsafe { process_wait(process.as_raw_handle()) })?;
        Ok(observed)
    }

    pub(super) fn inspect(name: &str, logs: &mut Vec<String>) -> Result<Value, Failure> {
        let console = process::console();
        let account = console.map(user).transpose()?.flatten();
        let mut explorer = false;
        let mut dwm = Vec::new();
        processes(|filename, pid| {
            let mut id = 0;
            // SAFETY: id is a writable session-ID output location.
            if unsafe { ProcessIdToSessionId(pid, &mut id) } != 0 {
                explorer |= filename.eq_ignore_ascii_case("explorer.exe") && Some(id) == console;
                if filename.eq_ignore_ascii_case("dwm.exe") {
                    let umd_loaded = module_loaded(pid, name).unwrap_or_else(|error| {
                        logs.push(format!("cannot inspect dwm.exe PID {pid}: {error}"));
                        false
                    });
                    dwm.push(json!({"pid":pid,"session_id":id,"umd_loaded":umd_loaded}));
                }
            }
            Ok(())
        })?;
        let ready = account.is_some() && explorer && !dwm.is_empty();
        Ok(json!({"console_session":console,"user":account,"explorer":explorer,"dwm":dwm,"ready":ready}))
    }
}

mod luid {
    use super::ops::text;
    use super::*;
    use rounds_core::runner_session::ErrorCode;
    use rounds_runner::adapters::{ProblemCodePolicy, inventory, parse_interfaces};
    use std::collections::BTreeSet;

    #[repr(C)]
    #[derive(Clone, Copy, Default)]
    struct Luid {
        low: u32,
        high: i32,
    }
    impl Luid {
        fn wire(self) -> String {
            format!("{:08x}:{:08x}", self.high as u32, self.low)
        }
    }

    #[repr(C)]
    #[derive(Clone, Copy, Default)]
    struct AdapterInfo {
        handle: u32,
        luid: Luid,
        sources: u32,
        regions: i32,
    }

    #[repr(C)]
    struct EnumAdapters {
        count: u32,
        adapters: *mut AdapterInfo,
    }

    #[repr(C)]
    struct OpenAdapter {
        device_name: *const u16,
        handle: u32,
        luid: Luid,
    }

    #[link(name = "gdi32")]
    unsafe extern "system" {
        fn D3DKMTEnumAdapters2(args: *mut EnumAdapters) -> i32;
        fn D3DKMTOpenAdapterFromDeviceName(args: *mut OpenAdapter) -> i32;
        fn D3DKMTCloseAdapter(handle: *const u32) -> i32;
    }

    fn close(handle: u32) {
        // SAFETY: the C request has exactly the one adapter handle returned by D3DKMT.
        unsafe { D3DKMTCloseAdapter(&handle) };
    }

    fn enumerate() -> Result<BTreeSet<String>, i32> {
        const STATUS_BUFFER_TOO_SMALL: i32 = 0xc000_0023_u32 as i32;
        match enumerate_once() {
            Err(STATUS_BUFFER_TOO_SMALL) => enumerate_once(),
            result => result,
        }
    }

    fn enumerate_once() -> Result<BTreeSet<String>, i32> {
        let mut args = EnumAdapters {
            count: 0,
            adapters: null_mut(),
        };
        // SAFETY: the null-array call writes the maximum number of adapters to args.
        let status = unsafe { D3DKMTEnumAdapters2(&mut args) };
        if status != 0 {
            return Err(status);
        }
        if args.count == 0 {
            return Ok(BTreeSet::new());
        }
        let mut adapters = vec![AdapterInfo::default(); args.count as usize];
        args.adapters = adapters.as_mut_ptr();
        // SAFETY: args points to a live array with args.count writable entries.
        let status = unsafe { D3DKMTEnumAdapters2(&mut args) };
        if status != 0 {
            return Err(status);
        }
        adapters.truncate(args.count as usize);
        Ok(adapters
            .into_iter()
            .map(|adapter| {
                close(adapter.handle);
                adapter.luid.wire()
            })
            .collect())
    }

    fn open(path: &str) -> Result<String, i32> {
        let path = wide(path);
        let mut args = OpenAdapter {
            device_name: path.as_ptr(),
            handle: 0,
            luid: Luid::default(),
        };
        // SAFETY: the device name is terminated and args is writable.
        let status = unsafe { D3DKMTOpenAdapterFromDeviceName(&mut args) };
        if status != 0 {
            return Err(status);
        }
        close(args.handle);
        Ok(args.luid.wire())
    }

    pub(super) fn query(
        guest: &mut Windows,
        started: Instant,
        timeout: Duration,
        problem_codes: ProblemCodePolicy,
    ) -> Result<Value, Failure> {
        let args = ["/enum-devices", "/class", "Display", "/drivers", "/deviceids"];
        let devices = guest.successful("pnputil.exe", args.map(str::to_owned).to_vec(), started, timeout)?;
        let args = [
            "/enum-interfaces",
            "/class",
            "{1CA05180-A699-450A-9A0C-DE4FBE3DDD89}",
            "/enabled",
        ];
        let interfaces = match guest.successful("pnputil.exe", args.map(str::to_owned).to_vec(), started, timeout) {
            Ok(output) => {
                let (interfaces, skipped) = parse_interfaces(&text(&output.stdout));
                if skipped != 0 {
                    guest
                        .logs
                        .push(format!("skipped {skipped} incomplete interface records"));
                }
                if interfaces.is_empty() {
                    guest
                        .logs
                        .push("display interface output contained no parseable records".into());
                }
                (!interfaces.is_empty()).then_some(interfaces)
            }
            Err(error) => {
                if error.code == ErrorCode::Timeout {
                    return Err(error);
                }
                guest
                    .logs
                    .push(format!("cannot enumerate display interfaces: {}", error.message));
                None
            }
        };
        let enumerated = enumerate();
        if let Err(status) = enumerated {
            guest
                .logs
                .push(format!("D3DKMTEnumAdapters2 failed with 0x{:08x}", status as u32));
        }
        Ok(inventory(
            &text(&devices.stdout),
            interfaces.as_ref(),
            enumerated,
            open,
            problem_codes,
        ))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use rounds_core::runner_session::ErrorCode;
    use rounds_runner::Session;

    #[test]
    fn win32_process_pipes_job_and_exact_exit() {
        let run = |command: &str, timeout: Duration| {
            let cmd = std::env::var("COMSPEC").unwrap_or_else(|_| r"C:\Windows\System32\cmd.exe".into());
            process::execute(
                Exec {
                    path: cmd,
                    args: vec!["/d".into(), "/c".into(), command.into()],
                    env: Default::default(),
                    cwd: r"C:\Windows".into(),
                    session: Session::System,
                    stdin: None,
                    paint: None,
                },
                None,
                Instant::now(),
                timeout,
                None,
            )
        };
        let output = run("exit -1073741819", Duration::from_secs(5)).unwrap();
        assert_eq!(output.exit_code, 0xc0000005);
        let output = run("echo out", Duration::from_secs(5)).unwrap();
        assert_eq!(output.stdout, b"out\r\n");
    }

    #[test]
    fn win32_environment_overrides_preserve_spelling_and_unicode() {
        let inherited = std::env::vars_os()
            .find_map(|(name, _)| {
                name.to_str()
                    .filter(|n| n.eq_ignore_ascii_case("windir"))
                    .map(str::to_owned)
            })
            .expect("Windows provides windir");
        let key = if inherited == "WINDIR" { "windir" } else { "WINDIR" };
        let output = process::execute(
            Exec {
                path: std::env::var("COMSPEC").unwrap_or_else(|_| r"C:\Windows\System32\cmd.exe".into()),
                args: vec![
                    "/d".into(),
                    "/u".into(),
                    "/c".into(),
                    "set windir& set ROUNDS_TEST_U".into(),
                ],
                env: [
                    (key.into(), r"X:\probe".into()),
                    ("Rounds_Test_U".into(), "żółć-中".into()),
                    ("Rounds_Test_U_ß".into(), "sharp-s".into()),
                    ("Rounds_Test_U_SS".into(), "double-s".into()),
                ]
                .into(),
                cwd: r"C:\Windows".into(),
                session: Session::System,
                stdin: None,
                paint: None,
            },
            None,
            Instant::now(),
            Duration::from_secs(10),
            None,
        )
        .unwrap();
        assert_eq!(output.exit_code, 0);
        let text = rounds_runner::portable::as_text(&output.stdout);
        let mut lines: Vec<_> = text.lines().collect();
        lines.sort_unstable();
        let windir = format!(r"{key}=X:\probe");
        let mut expected = [
            windir.as_str(),
            "Rounds_Test_U=żółć-中",
            "Rounds_Test_U_ß=sharp-s",
            "Rounds_Test_U_SS=double-s",
        ];
        expected.sort_unstable();
        assert_eq!(lines, expected);
    }

    #[test]
    fn win32_path_normalization_denies_escape_syntax() {
        for input in [
            r"C:\rounds\media\..\secret",
            r"\\?\C:\rounds\media\job",
            r"C:\rounds\media\job:fork",
            r"C:/rounds/media/job",
        ] {
            assert_eq!(normalize(input).unwrap_err().code, ErrorCode::AccessDenied);
        }
        assert_eq!(
            normalize(r"C:\rounds\media\job").unwrap(),
            Path::new(r"C:\rounds\media\job")
        );
    }
}
