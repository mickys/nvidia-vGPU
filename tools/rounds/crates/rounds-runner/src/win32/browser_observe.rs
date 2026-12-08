use super::*;
use rounds_core::managed_browser::{BrowserProcesses, ObservedLauncher, ObservedProcess};
use rounds_core::runner_session::ErrorCode;
use rounds_runner::{BrowserLauncher, DesktopObservation};

mod uia;

#[link(name = "kernel32")]
unsafe extern "system" {
    fn GetFinalPathNameByHandleW(file: RawHandle, name: *mut u16, size: u32, flags: u32) -> u32;
    fn GetProcessTimes(
        process: RawHandle,
        create: *mut [u32; 2],
        exit: *mut [u32; 2],
        kernel: *mut [u32; 2],
        user: *mut [u32; 2],
    ) -> i32;
    fn ProcessIdToSessionId(pid: u32, session: *mut u32) -> i32;
    fn OpenProcess(access: u32, inherit: i32, pid: u32) -> RawHandle;
    fn QueryFullProcessImageNameW(process: RawHandle, flags: u32, image: *mut u16, size: *mut u32) -> i32;
    fn IsProcessInJob(process: RawHandle, job: RawHandle, member: *mut i32) -> i32;
}

pub(super) fn canonical(file: &File) -> io::Result<PathBuf> {
    let mut name = vec![0; 32768];
    // SAFETY: the file handle is live and name has the specified capacity.
    let length =
        unsafe { GetFinalPathNameByHandleW(file.as_raw_handle(), name.as_mut_ptr(), name.len() as u32, 0) } as usize;
    if length == 0 || length >= name.len() {
        return Err(io::Error::last_os_error());
    }
    let path = String::from_utf16(&name[..length]).map_err(io::Error::other)?;
    let dos = path
        .strip_prefix(r"\\?\")
        .ok_or_else(|| io::Error::other("expected a canonical DOS path"))?;
    normalize(dos).map_err(|error| io::Error::other(error.message))
}

pub(super) fn birth(process: &OwnedHandle) -> io::Result<u64> {
    let (mut create, mut exit, mut kernel, mut user) = ([0; 2], [0; 2], [0; 2], [0; 2]);
    // SAFETY: handle is live and all four outputs hold FILETIME.
    checked(unsafe { GetProcessTimes(process.as_raw_handle(), &mut create, &mut exit, &mut kernel, &mut user) })?;
    Ok(u64::from(create[0]) | (u64::from(create[1]) << 32))
}

pub(super) fn session(pid: u32) -> io::Result<u32> {
    let mut session = 0;
    // SAFETY: session points to writable output storage.
    checked(unsafe { ProcessIdToSessionId(pid, &mut session) })?;
    Ok(session)
}

#[repr(C)]
struct UnicodeString {
    bytes: u16,
    capacity: u16,
    buffer: *const u16,
}

fn command_line(process: &OwnedHandle) -> io::Result<String> {
    let nt = trust::SystemLibrary::load("ntdll.dll")?;
    // SAFETY: this export has the NtQueryInformationProcess ABI.
    let query = unsafe {
        std::mem::transmute::<*mut c_void, unsafe extern "system" fn(RawHandle, u32, *mut c_void, u32, *mut u32) -> i32>(
            nt.symbol(c"NtQueryInformationProcess")?,
        )
    };
    let mut storage = vec![0usize; 8194];
    let storage_len = std::mem::size_of_val(storage.as_slice());
    let mut returned = 0;
    // SAFETY: handle is live and the aligned buffer holds the returned UNICODE_STRING and text.
    let status = unsafe {
        query(
            process.as_raw_handle(),
            60,
            storage.as_mut_ptr().cast(),
            storage_len as u32,
            &mut returned,
        )
    };
    if status < 0 || (returned as usize) < std::mem::size_of::<UnicodeString>() || returned as usize > storage_len {
        return Err(io::Error::other("cannot read browser command line"));
    }
    // SAFETY: a successful query initialized the header in the aligned storage.
    let header = unsafe { &*storage.as_ptr().cast::<UnicodeString>() };
    let size = usize::from(header.bytes);
    let offset = (header.buffer as usize).wrapping_sub(storage.as_ptr() as usize);
    if !size.is_multiple_of(2)
        || !offset.is_multiple_of(2)
        || offset > returned as usize
        || size > returned as usize - offset
    {
        return Err(io::Error::other("invalid browser command line bounds"));
    }
    // SAFETY: the byte range and alignment were checked against this allocation.
    let units = unsafe { std::slice::from_raw_parts(storage.as_ptr().cast::<u16>().add(offset / 2), size / 2) };
    String::from_utf16(units).map_err(io::Error::other)
}

struct Member {
    handle: OwnedHandle,
    pid: u32,
    parent: u32,
    birth: u64,
    image: PathBuf,
    command: String,
}

impl Member {
    fn observation(&self, role: &str) -> ObservedProcess {
        ObservedProcess {
            pid: self.pid,
            parent: self.parent,
            birth_filetime: self.birth,
            image: self.image.to_string_lossy().into_owned(),
            role: role.into(),
            command: self.command.clone(),
        }
    }
}

pub(super) struct Observer<'a> {
    job: &'a OwnedHandle,
    launcher: &'a BrowserLauncher,
    image: &'a Path,
    profile: &'a Path,
}

impl<'a> Observer<'a> {
    pub(super) fn new(job: &'a OwnedHandle, launcher: &'a BrowserLauncher, image: &'a Path, profile: &'a Path) -> Self {
        Self {
            job,
            launcher,
            image,
            profile,
        }
    }

    fn members(&self) -> Result<Vec<Member>, Failure> {
        let mut members = Vec::new();
        for (pid, parent) in desktop::process_parents()? {
            // Query identity and synchronize on the retained process when verifying its HWND.
            // SAFETY: PID comes from the process snapshot. Successful open returns an owned handle.
            let Ok(handle) = handle(unsafe { OpenProcess(0x0010_1000, 0, pid) }) else {
                continue;
            };
            let mut in_job = 0;
            // SAFETY: both handles are live and in_job is writable.
            if checked(unsafe { IsProcessInJob(handle.as_raw_handle(), self.job.as_raw_handle(), &mut in_job) })
                .is_err()
                || in_job == 0
                || session(pid).ok() != Some(self.launcher.session_id)
            {
                continue;
            }
            let mut image = vec![0; 32768];
            let mut len = image.len() as u32;
            // SAFETY: the process is retained and both image and len are writable.
            if checked(unsafe { QueryFullProcessImageNameW(handle.as_raw_handle(), 0, image.as_mut_ptr(), &mut len) })
                .is_err()
            {
                continue;
            }
            let image = PathBuf::from(String::from_utf16_lossy(&image[..len as usize]));
            if !image
                .to_string_lossy()
                .eq_ignore_ascii_case(&self.image.to_string_lossy())
            {
                continue;
            }
            let (Ok(birth), Ok(command)) = (birth(&handle), command_line(&handle)) else {
                continue;
            };
            if birth < self.launcher.birth_filetime {
                continue;
            }
            members.push(Member {
                handle,
                pid,
                parent,
                birth,
                image,
                command,
            });
        }
        Ok(members)
    }

    fn root<'b>(&self, members: &'b [Member]) -> Result<&'b Member, Failure> {
        let profile = self.profile.to_string_lossy();
        let mut roots = members.iter().filter(|member| {
            let from_launch = (member.pid == self.launcher.pid && member.birth == self.launcher.birth_filetime)
                || (member.parent == self.launcher.pid && member.birth > self.launcher.birth_filetime);
            let argv = uia::command_args(&member.command);
            let has_profile = argv
                .windows(2)
                .any(|pair| pair[0] == "-profile" && pair[1].eq_ignore_ascii_case(&profile))
                || argv.iter().any(|arg| {
                    arg.strip_prefix("--user-data-dir=")
                        .is_some_and(|path| path.eq_ignore_ascii_case(&profile))
                });
            from_launch
                && has_profile
                && !argv
                    .iter()
                    .any(|arg| arg == "-contentproc" || arg.starts_with("--type="))
        });
        let mut root = roots
            .next()
            .ok_or_else(|| Failure::new(ErrorCode::NotFound, "browser profile root unavailable"))?;
        if let Some(other) = roots.next() {
            let mut candidates = [root, other]
                .into_iter()
                .chain(roots)
                .filter(|candidate| uia::windows(candidate).is_ok_and(|windows| !windows.is_empty()));
            root = candidates
                .next()
                .ok_or_else(|| Failure::new(ErrorCode::NotFound, "browser profile window unavailable"))?;
            if candidates.next().is_some() {
                return Err(Failure::new(ErrorCode::Io, "browser profile root is ambiguous"));
            }
        }
        Ok(root)
    }

    pub(super) fn observe(&self, selector: DesktopObservation, edge: bool) -> Result<Value, Failure> {
        use DesktopObservation::*;
        let members = self.members()?;
        let root = self.root(&members)?;
        let mut result = match selector {
            DwmShell { .. }
            | DwmEnd { .. }
            | WindowDrag { .. }
            | FlipArm { .. }
            | FlipLogon
            | FlipDiagnostics { .. }
            | DisplayWorkload { .. } => {
                return Err(Failure::new(
                    ErrorCode::BadRequest,
                    "standalone workload is not a browser observation",
                ));
            }
            Processes { .. } => json!(self.processes(&members, root)),
            Modules {
                pid, birth_filetime, ..
            } => {
                let member = members
                    .iter()
                    .find(|member| member.pid == pid && member.birth == birth_filetime)
                    .ok_or_else(|| Failure::new(ErrorCode::NotFound, "browser process birth mismatch"))?;
                json!({"process":member.observation(self.role(member, root)),"modules":desktop::mapped_modules(&member.handle, pid, birth_filetime, |path| {
                    edge || path.file_name().is_some_and(rounds_runner::qualification::firefox_package_module)
                })?})
            }
            Window { .. } => uia::window(root, edge)?,
            Invoke { hwnd, .. } => uia::invoke(root, hwnd)?,
            Activity { .. } => {
                let mut activity = uia::activity(root, edge)?;
                if edge {
                    let mut gpu = Vec::new();
                    for member in members.iter().filter(|member| self.role(member, root) == "gpu") {
                        let modules = desktop::mapped_modules(&member.handle, member.pid, member.birth, |_| true)?;
                        let args = uia::command_args(&member.command);
                        let use_gl = args.iter().find_map(|arg| arg.strip_prefix("--use-gl="));
                        gpu.push(json!({"process":member.observation("gpu"),
                            "modules":modules.iter().map(|module| &module.path).collect::<Vec<_>>(),
                            "use_gl":use_gl}));
                    }
                    activity["gpu_processes"] = json!(gpu);
                }
                activity["processes"] = json!(self.processes(&members, root));
                activity
            }
        };
        if edge && matches!(selector, Window { .. }) {
            result["owner"] = json!(root.observation("root"));
        }
        result["session_id"] = json!(self.launcher.session_id);
        if result["utc"].is_null() {
            result["utc"] = json!(utc_now());
        }
        Ok(result)
    }

    fn role(&self, member: &Member, root: &Member) -> &'static str {
        if member.pid == root.pid {
            "root"
        } else if member.pid == self.launcher.pid {
            "launcher"
        } else if member.parent == root.pid
            && ((member.command.split_whitespace().any(|arg| arg == "-contentproc")
                && member.command.split_whitespace().last() == Some("gpu"))
                || member.command.split_whitespace().any(|arg| arg == "--type=gpu-process"))
        {
            "gpu"
        } else {
            "related"
        }
    }

    fn processes(&self, members: &[Member], root: &Member) -> BrowserProcesses {
        let launcher = ObservedLauncher {
            identity: self.launcher.clone(),
            parent: std::process::id(),
            role: "launcher".into(),
        };
        BrowserProcesses {
            launcher,
            root: root.observation("root"),
            profile: self.profile.to_string_lossy().into_owned(),
            related: members
                .iter()
                .map(|member| member.observation(self.role(member, root)))
                .collect(),
        }
    }

    pub(super) fn close(&self) -> Result<(), Failure> {
        let members = self.members()?;
        uia::close(self.root(&members)?)
    }
}
