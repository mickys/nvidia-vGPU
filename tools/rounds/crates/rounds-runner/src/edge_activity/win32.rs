//! Windows console worker endpoints for the managed Edge launch.
use super::{EdgeActivity, Failure, query};
use serde_json::Value;
use std::ffi::c_void;
use std::io::{self, PipeReader, PipeWriter, Read};
use std::os::windows::io::{AsRawHandle, RawHandle};
use std::ptr::null_mut;
use std::time::{Duration, Instant};

#[link(name = "kernel32")]
unsafe extern "system" {
    fn SetHandleInformation(handle: RawHandle, mask: u32, flags: u32) -> i32;
    fn PeekNamedPipe(
        pipe: RawHandle,
        buffer: *mut c_void,
        size: u32,
        read: *mut u32,
        available: *mut u32,
        remaining: *mut u32,
    ) -> i32;
}

pub struct BrowserEnds {
    input: PipeReader,
    output: PipeWriter,
}

pub struct WorkerEnds {
    input: PipeWriter,
    output: PipeReader,
}

impl BrowserEnds {
    /// Append only from trusted launch code and inherit these handles using
    /// the explicit child handle list. Drop these ends after process creation.
    pub fn launch_parameters(&self) -> ([String; 2], [RawHandle; 2]) {
        let handles = [self.input.as_raw_handle(), self.output.as_raw_handle()];
        let args = [
            "--remote-debugging-pipe".into(),
            format!(
                "--remote-debugging-io-pipes={},{}",
                handles[0] as usize as u32, handles[1] as usize as u32
            ),
        ];
        (args, handles)
    }
}

pub fn prepare() -> io::Result<(WorkerEnds, BrowserEnds)> {
    let (browser_input, worker_input) = io::pipe()?;
    let (worker_output, browser_output) = io::pipe()?;
    for handle in [browser_input.as_raw_handle(), browser_output.as_raw_handle()] {
        // SAFETY: handles belong to owned live pipe ends; only HANDLE_FLAG_INHERIT is set.
        if unsafe { SetHandleInformation(handle, 1, 1) } == 0 {
            return Err(io::Error::last_os_error());
        }
    }
    Ok((
        WorkerEnds {
            input: worker_input,
            output: worker_output,
        },
        BrowserEnds {
            input: browser_input,
            output: browser_output,
        },
    ))
}

impl WorkerEnds {
    pub fn bind(self, start_id: u64) -> EdgeActivity<Self> {
        EdgeActivity::new(start_id, self)
    }

    fn collect(&mut self, deadline: Instant) -> Result<Value, Failure> {
        if Instant::now() >= deadline {
            return Err(expired().into());
        }
        // There is one short command on the empty input pipe. Keep the write
        // end open while reading, since EOF shuts down the browser's CDP pipe.
        query(
            &self.input,
            DeadlineReader {
                pipe: &mut self.output,
                deadline,
            },
        )
    }
}

impl EdgeActivity<WorkerEnds> {
    pub fn desktop_activity(&mut self, args: Value, activity: Value, deadline: Instant) -> Result<Value, Failure> {
        self.observe(args, activity, deadline, WorkerEnds::collect)
    }
}

struct DeadlineReader<'a> {
    pipe: &'a mut PipeReader,
    deadline: Instant,
}

impl Read for DeadlineReader<'_> {
    fn read(&mut self, buffer: &mut [u8]) -> io::Result<usize> {
        if buffer.is_empty() {
            return Ok(0);
        }
        loop {
            let remaining = self.deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                return Err(expired());
            }
            let mut available = 0;
            // SAFETY: this is the live, exclusively read pipe; only available is an out pointer.
            let ok = unsafe {
                PeekNamedPipe(
                    self.pipe.as_raw_handle(),
                    null_mut(),
                    0,
                    null_mut(),
                    &mut available,
                    null_mut(),
                )
            };
            if ok == 0 {
                return Err(io::Error::last_os_error());
            }
            if available > 0 {
                let read = buffer.len().min(available as usize);
                return self.pipe.read(&mut buffer[..read]);
            }
            std::thread::sleep(remaining.min(Duration::from_millis(10)));
        }
    }
}

fn expired() -> io::Error {
    io::Error::new(io::ErrorKind::TimedOut, "Edge DevTools deadline expired")
}
