use super::*;
use crate::win32::trust::{Guid, SystemLibrary};
use rounds_runner::qualification::{FirefoxWindowAction, firefox_window_action};

#[repr(C)]
#[derive(Default)]
struct Rect {
    left: i32,
    top: i32,
    right: i32,
    bottom: i32,
}
impl Rect {
    fn bounds(&self) -> [i32; 4] {
        [self.left, self.top, self.right, self.bottom]
    }
}

#[link(name = "user32")]
unsafe extern "system" {
    fn EnumWindows(callback: unsafe extern "system" fn(RawHandle, isize) -> i32, context: isize) -> i32;
    fn GetForegroundWindow() -> RawHandle;
    fn IsWindowVisible(window: RawHandle) -> i32;
    fn IsIconic(window: RawHandle) -> i32;
    fn GetWindowRect(window: RawHandle, rect: *mut Rect) -> i32;
    fn GetWindowThreadProcessId(window: RawHandle, pid: *mut u32) -> u32;
    fn GetWindowDpiAwarenessContext(window: RawHandle) -> RawHandle;
    fn GetAwarenessFromDpiAwarenessContext(context: RawHandle) -> i32;
    fn SetThreadDpiAwarenessContext(context: RawHandle) -> RawHandle;
    fn GetClassNameW(window: RawHandle, name: *mut u16, count: i32) -> i32;
    fn GetWindow(window: RawHandle, command: u32) -> RawHandle;
    fn IsZoomed(window: RawHandle) -> i32;
    fn ShowWindowAsync(window: RawHandle, command: i32) -> i32;
    fn SetForegroundWindow(window: RawHandle) -> i32;
    fn SetWindowPos(window: RawHandle, after: RawHandle, x: i32, y: i32, cx: i32, cy: i32, flags: u32) -> i32;
    fn PostMessageW(window: RawHandle, message: u32, wp: usize, lp: isize) -> i32;
}

#[repr(C)]
struct Search {
    pid: u32,
    windows: Vec<RawHandle>,
}

unsafe extern "system" fn collect_window(window: RawHandle, context: isize) -> i32 {
    // SAFETY: EnumWindows runs the callback synchronously with a live Search.
    let search = unsafe { &mut *(context as *mut Search) };
    // SAFETY: HWND was supplied by EnumWindows.
    if owner_pid(window).ok() == Some(search.pid) {
        search.windows.push(window);
    }
    1
}

fn owner_pid(window: RawHandle) -> io::Result<u32> {
    let mut pid = 0;
    // SAFETY: Windows checks HWND validity and pid is a writable output.
    if unsafe { GetWindowThreadProcessId(window, &mut pid) } == 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(pid)
}

fn owned_windows(member: &Member) -> io::Result<Vec<RawHandle>> {
    let mut search = Search {
        pid: member.pid,
        windows: Vec::new(),
    };
    // SAFETY: callback context is valid for this synchronous enumeration.
    checked(unsafe { EnumWindows(collect_window, &mut search as *mut Search as isize) })?;
    Ok(search.windows)
}

fn check_owner(window: RawHandle, member: &Member) -> Result<(), Failure> {
    let pid = owner_pid(window)
        .map_err(|error| rounds_runner::qualification::window_api_error("GetWindowThreadProcessId", error))?;
    // SAFETY: this opens the current PID independently of the retained handle.
    let process = handle(unsafe { OpenProcess(0x1000, 0, pid) })?;
    // SAFETY: member.handle is retained and live as a Win32 object.
    let live = unsafe { super::super::process_wait(member.handle.as_raw_handle()) } == 258;
    rounds_runner::qualification::verify_window_owner(pid, birth(&process)?, member.pid, member.birth, live)
}

pub(super) fn windows(member: &Member) -> io::Result<Vec<RawHandle>> {
    Ok(owned_windows(member)?
        .into_iter()
        .filter(|window| {
            // SAFETY: window was supplied by EnumWindows.
            unsafe { IsWindowVisible(*window) != 0 }
        })
        .collect())
}

pub(super) fn close(member: &Member) -> Result<(), Failure> {
    for window in windows(member)? {
        check_owner(window, member)?;
        // SAFETY: HWND ownership was just checked; WM_CLOSE has no pointer arguments.
        checked(unsafe { PostMessageW(window, 0x10, 0, 0) })?;
    }
    Ok(())
}

fn front(member: &Member) -> Result<RawHandle, Failure> {
    // SAFETY: GetForegroundWindow takes no inputs.
    let window = unsafe { GetForegroundWindow() };
    if window.is_null() {
        return Err(Failure::new(
            ErrorCode::NotFound,
            "GetForegroundWindow returned no window",
        ));
    }
    check_owner(window, member)?;
    Ok(window)
}

struct FirefoxWindow {
    hwnd: RawHandle,
    rect: [i32; 4],
    monitor: RawHandle,
    class: String,
    unowned: bool,
    visible: bool,
    minimized: bool,
    maximized: bool,
    cloaked: bool,
}

impl FirefoxWindow {
    fn inspect(hwnd: RawHandle) -> Result<Self, Failure> {
        let mut class = [0u16; 256];
        let mut rect = Rect::default();
        // SAFETY: HWND came from EnumWindows and the outputs are writable.
        let len = unsafe { GetClassNameW(hwnd, class.as_mut_ptr(), class.len() as i32) };
        checked(len).map_err(|error| rounds_runner::qualification::window_api_error("GetClassNameW", error))?;
        // SAFETY: rect is writable and Windows checks HWND validity.
        checked(unsafe { GetWindowRect(hwnd, &mut rect) })
            .map_err(|error| rounds_runner::qualification::window_api_error("GetWindowRect", error))?;
        // SAFETY: these functions query only window-manager state. GW_OWNER is 4.
        let (unowned, visible, minimized, maximized) = unsafe {
            (
                GetWindow(hwnd, 4).is_null(),
                IsWindowVisible(hwnd) != 0,
                IsIconic(hwnd) != 0,
                IsZoomed(hwnd) != 0,
            )
        };
        Ok(Self {
            hwnd,
            rect: rect.bounds(),
            monitor: capture::window_monitor(hwnd),
            class: String::from_utf16_lossy(&class[..len as usize]),
            unowned,
            visible,
            minimized,
            maximized,
            cloaked: cloaked(hwnd)?,
        })
    }

    fn browser_window(&self) -> bool {
        self.unowned && self.class == "MozillaWindowClass"
    }

    fn action(&self) -> FirefoxWindowAction {
        firefox_window_action(
            self.browser_window(),
            self.visible,
            self.cloaked,
            self.minimized,
            self.rect,
            !self.monitor.is_null(),
        )
    }

    fn pending(&self, reason: &str) -> Failure {
        let show = if !self.visible {
            "hidden"
        } else if self.minimized {
            "minimized"
        } else if self.maximized {
            "maximized"
        } else {
            "normal"
        };
        Failure::new(
            ErrorCode::NotFound,
            format!(
                "Firefox {reason}: hwnd=0x{:x} class={:?} unowned={} rect={:?} show={show} cloaked={} on_monitor={}",
                self.hwnd as usize,
                self.class,
                self.unowned,
                self.rect,
                self.cloaked,
                !self.monitor.is_null()
            ),
        )
    }
}

fn firefox_window(member: &Member, recover: bool) -> Result<FirefoxWindow, Failure> {
    // SAFETY: -4 is the per-monitor-v2 pseudo-handle for this worker thread.
    if unsafe { SetThreadDpiAwarenessContext(-4isize as RawHandle) }.is_null() {
        return Err(io::Error::last_os_error().into());
    }
    // SAFETY: GetForegroundWindow does not take inputs.
    let foreground = unsafe { GetForegroundWindow() };
    let mut candidates = owned_windows(member)?;
    candidates.sort_by_key(|hwnd| *hwnd != foreground);
    let mut pending = None;
    let mut recovery = None;
    for hwnd in candidates {
        let state = match FirefoxWindow::inspect(hwnd) {
            Ok(state) => state,
            Err(error) => {
                if pending.is_none() {
                    pending = Some(error);
                }
                continue;
            }
        };
        let action = state.action();
        if action == FirefoxWindowAction::Use && foreground == hwnd {
            check_owner(hwnd, member)?;
            // SAFETY: GetForegroundWindow does not take inputs.
            if unsafe { GetForegroundWindow() } != hwnd {
                return Err(state.pending("foreground changed during window selection"));
            }
            return Ok(state);
        }
        if pending.is_none() || state.browser_window() {
            pending = Some(state.pending("top-level window is not ready"));
        }
        if action != FirefoxWindowAction::Wait
            && recovery
                .as_ref()
                .is_none_or(|(_, prior)| *prior != FirefoxWindowAction::Use && action == FirefoxWindowAction::Use)
        {
            recovery = Some((state, action));
        }
    }
    if recover && let Some((state, action)) = recovery {
        check_owner(state.hwnd, member)?;
        // SAFETY: only this job's independently verified Firefox top-level window is changed.
        let requested = unsafe {
            match action {
                FirefoxWindowAction::Restore => ShowWindowAsync(state.hwnd, 9) != 0, // SW_RESTORE
                FirefoxWindowAction::MoveToPrimary => {
                    // The primary monitor starts at (0,0). Preserve size and z-order.
                    // SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE
                    SetWindowPos(state.hwnd, null_mut(), 0, 0, 0, 0, 0x4015) != 0
                }
                FirefoxWindowAction::Use => SetForegroundWindow(state.hwnd) != 0,
                FirefoxWindowAction::Wait => unreachable!("only actionable windows are scheduled"),
            }
        };
        return Err(state.pending(&format!("window readiness {action:?} requested={requested}")));
    }
    Err(pending
        .unwrap_or_else(|| Failure::new(ErrorCode::NotFound, "Firefox root owns no inspectable top-level window")))
}

type Out = *mut *mut c_void;
struct Object(*mut c_void);
impl Object {
    fn get(call: impl FnOnce(Out) -> i32) -> io::Result<Self> {
        let mut object = null_mut();
        hr(call(&mut object))?;
        if object.is_null() {
            Err(io::Error::other("UI Automation returned no interface"))
        } else {
            Ok(Self(object))
        }
    }

    fn method(&self, slot: usize) -> *const c_void {
        // SAFETY: Object holds a live COM interface and callers specify slots
        // from the interface's documented vtable.
        unsafe { *(*self.0.cast::<*const *const c_void>()).add(slot) }
    }
}

impl Drop for Object {
    fn drop(&mut self) {
        // SAFETY: slot 2 is IUnknown::Release for all COM interfaces.
        unsafe {
            std::mem::transmute::<*const c_void, unsafe extern "system" fn(*mut c_void) -> u32>(self.method(2))(self.0)
        };
    }
}

fn hr(code: i32) -> io::Result<()> {
    if code < 0 {
        Err(io::Error::other(format!("UI Automation HRESULT 0x{:08x}", code as u32)))
    } else {
        Ok(())
    }
}

struct Apartment {
    _ole: SystemLibrary,
    uninitialize: unsafe extern "system" fn(),
}
impl Drop for Apartment {
    fn drop(&mut self) {
        // SAFETY: balances one successful CoInitializeEx on this thread.
        unsafe { (self.uninitialize)() };
    }
}

fn automation() -> io::Result<(Apartment, Object)> {
    let ole = SystemLibrary::load("ole32.dll")?;
    // SAFETY: all symbols are the documented COM initialization and factory exports.
    let (initialize, uninitialize, create) = unsafe {
        (
            std::mem::transmute::<*mut c_void, unsafe extern "system" fn(*mut c_void, u32) -> i32>(
                ole.symbol(c"CoInitializeEx")?,
            ),
            std::mem::transmute::<*mut c_void, unsafe extern "system" fn()>(ole.symbol(c"CoUninitialize")?),
            std::mem::transmute::<
                *mut c_void,
                unsafe extern "system" fn(*const Guid, *mut c_void, u32, *const Guid, Out) -> i32,
            >(ole.symbol(c"CoCreateInstance")?),
        )
    };
    // SAFETY: initializes this worker thread's COM apartment with no reserved data.
    hr(unsafe { initialize(null_mut(), 0) })?;
    let guard = Apartment {
        _ole: ole,
        uninitialize,
    };
    let clsid = Guid(
        0xff48dba4,
        0x60ef,
        0x4201,
        [0xaa, 0x87, 0x54, 0x10, 0x3e, 0xef, 0x59, 0x4e],
    );
    let iid = Guid(
        0x30cbe57d,
        0xd9d0,
        0x452a,
        [0xab, 0x13, 0x7a, 0xc5, 0xac, 0x48, 0x25, 0xee],
    );
    // SAFETY: GUIDs name CUIAutomation and IUIAutomation; COM writes to out.
    let automation = Object::get(|out| unsafe { create(&clsid, null_mut(), 1, &iid, out) })?;
    Ok((guard, automation))
}

fn element(automation: &Object, window: RawHandle) -> io::Result<Object> {
    // SAFETY: IUIAutomation::ElementFromHandle at slot 6 takes an HWND and returns an element.
    let get = unsafe {
        std::mem::transmute::<*const c_void, unsafe extern "system" fn(*mut c_void, RawHandle, Out) -> i32>(
            automation.method(6),
        )
    };
    // SAFETY: automation and HWND are live; out is writable.
    Object::get(|out| unsafe { get(automation.0, window, out) })
}

fn name(element: &Object) -> io::Result<String> {
    let ole = SystemLibrary::load("oleaut32.dll")?;
    // SAFETY: exported BSTR operations and IUIAutomationElement::get_CurrentName (slot 23) have these ABIs.
    let (length, free, get) = unsafe {
        (
            std::mem::transmute::<*mut c_void, unsafe extern "system" fn(*const u16) -> u32>(
                ole.symbol(c"SysStringLen")?,
            ),
            std::mem::transmute::<*mut c_void, unsafe extern "system" fn(*mut u16)>(ole.symbol(c"SysFreeString")?),
            std::mem::transmute::<*const c_void, unsafe extern "system" fn(*mut c_void, *mut *mut u16) -> i32>(
                element.method(23),
            ),
        )
    };
    let mut value = null_mut();
    // SAFETY: element is retained and value is writable BSTR storage.
    hr(unsafe { get(element.0, &mut value) })?;
    if value.is_null() {
        return Ok(String::new());
    }
    // SAFETY: the BSTR remains valid for its declared length until released below.
    let text = unsafe {
        let text = String::from_utf16_lossy(std::slice::from_raw_parts(value, length(value) as usize));
        free(value);
        text
    };
    Ok(text)
}

fn named(automation: &Object, root: &Object, text: &str) -> io::Result<Object> {
    // SAFETY: the slot signatures match IUIAutomation::CreateTrueCondition and
    // IUIAutomationElement::FindAll.
    let (condition, find) = unsafe {
        (
            std::mem::transmute::<*const c_void, unsafe extern "system" fn(*mut c_void, Out) -> i32>(
                automation.method(21),
            ),
            std::mem::transmute::<*const c_void, unsafe extern "system" fn(*mut c_void, i32, *mut c_void, Out) -> i32>(
                root.method(6),
            ),
        )
    };
    // SAFETY: COM writes an owned interface pointer to each output.
    let condition = Object::get(|out| unsafe { condition(automation.0, out) })?;
    // SAFETY: scope 4 selects descendants and the condition is live for the call.
    let array = Object::get(|out| unsafe { find(root.0, 4, condition.0, out) })?;
    // SAFETY: slots 3 and 4 are the element array length and index operations.
    let (length, get) = unsafe {
        (
            std::mem::transmute::<*const c_void, unsafe extern "system" fn(*mut c_void, *mut i32) -> i32>(
                array.method(3),
            ),
            std::mem::transmute::<*const c_void, unsafe extern "system" fn(*mut c_void, i32, Out) -> i32>(
                array.method(4),
            ),
        )
    };
    let mut count = 0;
    // SAFETY: array is live and count is writable.
    hr(unsafe { length(array.0, &mut count) })?;
    if !(0..=8192).contains(&count) {
        return Err(io::Error::other("UI Automation tree exceeds observation limit"));
    }
    let mut matching = None;
    for index in 0..count {
        // SAFETY: index is in bounds and COM writes the interface pointer.
        let child = Object::get(|out| unsafe { get(array.0, index, out) })?;
        if name(&child)? == text && matching.replace(child).is_some() {
            return Err(io::Error::other("UI Automation element is ambiguous"));
        }
    }
    matching.ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, "UI Automation element missing"))
}

pub(super) fn invoke(member: &Member, hwnd: u64) -> Result<Value, Failure> {
    let window = firefox_window(member, false)?.hwnd;
    if window as u64 != hwnd {
        return Err(Failure::new(
            ErrorCode::NotFound,
            "foreground HWND changed before invocation",
        ));
    }
    let (_apartment, automation) = automation()?;
    let root = element(&automation, window)?;
    let button = named(&automation, &root, "Start measured frames")?;
    // SAFETY: slot 14 is IUIAutomationElement::GetCurrentPatternAs.
    let get = unsafe {
        std::mem::transmute::<*const c_void, unsafe extern "system" fn(*mut c_void, i32, *const Guid, Out) -> i32>(
            button.method(14),
        )
    };
    let iid = Guid(
        0xfb377fbe,
        0x8ea6,
        0x46d5,
        [0x9c, 0x73, 0x64, 0x99, 0x64, 0x2d, 0x30, 0x59],
    );
    // SAFETY: 10000 is UIA_InvokePatternId and the output receives IUIAutomationInvokePattern.
    let pattern = Object::get(|out| unsafe { get(button.0, 10000, &iid, out) })?;
    if firefox_window(member, false)?.hwnd != window {
        return Err(Failure::new(
            ErrorCode::NotFound,
            "foreground HWND changed before invocation",
        ));
    }
    let utc = utc_now();
    // SAFETY: slot 3 of IUIAutomationInvokePattern is Invoke and pattern is retained.
    hr(unsafe {
        std::mem::transmute::<*const c_void, unsafe extern "system" fn(*mut c_void) -> i32>(pattern.method(3))(
            pattern.0,
        )
    })?;
    Ok(json!({"invoked":true,"hwnd":hwnd,"utc":utc}))
}

pub(super) fn window(member: &Member, edge: bool) -> Result<Value, Failure> {
    // SAFETY: -4 is the per-monitor-v2 pseudo-handle for this worker thread.
    if unsafe { SetThreadDpiAwarenessContext(-4isize as RawHandle) }.is_null() {
        return Err(io::Error::last_os_error().into());
    }
    let window = if edge {
        front(member)?
    } else {
        firefox_window(member, true)?.hwnd
    };
    let (_apartment, automation) = automation()?;
    let root = element(&automation, window)?;
    let title = name(&root)?;
    if edge {
        let mut window_rect = Rect::default();
        // SAFETY: HWND was verified above and the output is writable.
        checked(unsafe { GetWindowRect(window, &mut window_rect) })
            .map_err(|error| rounds_runner::qualification::window_api_error("GetWindowRect", error))?;
        let display = capture::window_display(window)?;
        let cloaked = cloaked(window)?;
        let foreground = front(member)?;
        // SAFETY: HWND was verified above and the DPI context is an opaque pseudo-handle.
        let (visible, minimized, dpi_awareness) = unsafe {
            (
                IsWindowVisible(window) != 0,
                IsIconic(window) != 0,
                GetAwarenessFromDpiAwarenessContext(GetWindowDpiAwarenessContext(window)),
            )
        };
        return Ok(json!(rounds_runner::qualification::EdgeWindowReceipt {
            hwnd: window as u64,
            foreground_hwnd: foreground as u64,
            title,
            display,
            window: window_rect.bounds(),
            dpi_awareness,
            visible,
            minimized,
            cloaked,
        }));
    }
    let record = rounds_runner::qualification::page_record(&title);
    let canvas = named(&automation, &root, "vGPU canvas capture surface")?;
    // SAFETY: these slots are CurrentIsOffscreen and CurrentBoundingRectangle.
    let (offscreen, bounds) = unsafe {
        (
            std::mem::transmute::<*const c_void, unsafe extern "system" fn(*mut c_void, *mut i32) -> i32>(
                canvas.method(38),
            ),
            std::mem::transmute::<*const c_void, unsafe extern "system" fn(*mut c_void, *mut Rect) -> i32>(
                canvas.method(43),
            ),
        )
    };
    let mut hidden = 0;
    let mut canvas_rect = Rect::default();
    // SAFETY: the UIA element is retained and both outputs are writable.
    unsafe {
        hr(offscreen(canvas.0, &mut hidden))?;
        hr(bounds(canvas.0, &mut canvas_rect))?;
    }
    if hidden != 0 || canvas_rect.left >= canvas_rect.right || canvas_rect.top >= canvas_rect.bottom {
        return Err(Failure::new(
            ErrorCode::NotFound,
            "browser canvas has no on-screen bounds",
        ));
    }
    let state = firefox_window(member, false)?;
    if state.hwnd != window {
        return Err(state.pending("foreground HWND changed during observation"));
    }
    let screen = capture::monitor_display(state.monitor)?;
    // SAFETY: HWND was verified above and the DPI context is an opaque pseudo-handle.
    let dpi = unsafe { GetAwarenessFromDpiAwarenessContext(GetWindowDpiAwarenessContext(window)) };
    let mut observation = json!({
        "ownerPid": member.pid, "ownerCreatedUtc": rounds_runner::qualification::firefox_owner_created_utc(member.birth)?, "birth_filetime":member.birth,
        "title":title,"window":state.rect,"canvas":canvas_rect.bounds(),"screen":screen,
        "dpi_awareness":dpi,"visible":state.visible,"minimized":state.minimized,"cloaked":state.cloaked,"page":record,
    });
    let handles = rounds_runner::qualification::window_handles(window as u64);
    observation["hwnd"] = handles["hwnd"].clone();
    observation["foregroundHwnd"] = handles["foregroundHwnd"].clone();
    Ok(observation)
}

fn cloaked(window: RawHandle) -> io::Result<bool> {
    let dwm = SystemLibrary::load("dwmapi.dll")?;
    // SAFETY: this symbol implements the documented DwmGetWindowAttribute ABI.
    let get = unsafe {
        std::mem::transmute::<*mut c_void, unsafe extern "system" fn(RawHandle, u32, *mut u32, u32) -> i32>(
            dwm.symbol(c"DwmGetWindowAttribute")?,
        )
    };
    let mut state = 0;
    // SAFETY: attribute 14 is DWMWA_CLOAKED and writes one DWORD.
    hr(unsafe { get(window, 14, &mut state, 4) })?;
    Ok(state != 0)
}

pub(super) fn activity(member: &Member, edge: bool) -> Result<Value, Failure> {
    let display = if edge {
        capture::window_display(front(member)?)?
    } else {
        capture::monitor_display(firefox_window(member, true)?.monitor)?
    };
    Ok(json!({"display":display,"dxgi":topology()?}))
}

pub(super) fn command_args(command: &str) -> Vec<String> {
    // ProcessCommandLineInformation contains the command constructed by Windows.
    // The pinned profile argument is quoted when necessary. Tokenize quotes
    // so a profile prefix or a substring inside another argument cannot match.
    let mut parts = Vec::new();
    let mut part = String::new();
    let mut quoted = false;
    for c in command.chars() {
        match c {
            '"' => quoted = !quoted,
            ' ' | '\t' if !quoted => {
                if !part.is_empty() {
                    parts.push(std::mem::take(&mut part));
                }
            }
            _ => part.push(c),
        }
    }
    if !part.is_empty() {
        parts.push(part);
    }
    parts
}

#[repr(C)]
struct AdapterDesc {
    description: [u16; 128],
    vendor: u32,
    device: u32,
    subsystem: u32,
    revision: u32,
    memory: [usize; 3],
    luid: [u32; 2],
    flags: u32,
}

#[repr(C)]
struct OutputDesc {
    device: [u16; 32],
    rect: Rect,
    attached: i32,
    rotation: u32,
    monitor: RawHandle,
}

fn get_desc<T>(object: &Object, slot: usize) -> io::Result<T> {
    let mut result = std::mem::MaybeUninit::uninit();
    // SAFETY: callers select the interface's GetDesc slot and matching descriptor layout.
    let get = unsafe {
        std::mem::transmute::<*const c_void, unsafe extern "system" fn(*mut c_void, *mut T) -> i32>(object.method(slot))
    };
    // SAFETY: the retained interface initializes the descriptor on success.
    unsafe {
        hr(get(object.0, result.as_mut_ptr()))?;
        Ok(result.assume_init())
    }
}

fn indexed(object: &Object, slot: usize, index: u32) -> io::Result<Option<Object>> {
    // SAFETY: callers use IDXGIFactory1::EnumAdapters1 or IDXGIAdapter1::EnumOutputs.
    let get = unsafe {
        std::mem::transmute::<*const c_void, unsafe extern "system" fn(*mut c_void, u32, Out) -> i32>(
            object.method(slot),
        )
    };
    let mut pointer = null_mut();
    // SAFETY: interface is live and pointer can receive an owned interface.
    let result = unsafe { get(object.0, index, &mut pointer) };
    if result as u32 == 0x887a0002 {
        return Ok(None);
    }
    Object::get(|out| {
        // SAFETY: out points to the local result storage provided by Object::get.
        unsafe { *out = pointer };
        result
    })
    .map(Some)
}

fn topology() -> io::Result<Vec<Value>> {
    let dxgi = SystemLibrary::load("dxgi.dll")?;
    // SAFETY: the resolved System32 export uses this documented factory ABI.
    let create = unsafe {
        std::mem::transmute::<*mut c_void, unsafe extern "system" fn(*const Guid, Out) -> i32>(
            dxgi.symbol(c"CreateDXGIFactory1")?,
        )
    };
    let iid = Guid(
        0x770aae78,
        0xf26f,
        0x4dba,
        [0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87],
    );
    // SAFETY: IID and writable output are valid for the factory call.
    let factory = Object::get(|out| unsafe { create(&iid, out) })?;
    let mut adapters = Vec::new();
    for index in 0..128 {
        let Some(adapter) = indexed(&factory, 12, index)? else {
            return Ok(adapters);
        };
        let desc: AdapterDesc = get_desc(&adapter, 10)?;
        let mut displays = Vec::new();
        for output_index in 0..128 {
            let Some(output) = indexed(&adapter, 7, output_index)? else {
                break;
            };
            let output: OutputDesc = get_desc(&output, 7)?;
            let device = String::from_utf16_lossy(&output.device);
            displays.push(
                json!({"device":device.trim_end_matches('\0'),"desktop":output.rect.bounds(),
                "attached":output.attached != 0,"rotation":output.rotation}),
            );
        }
        let name = String::from_utf16_lossy(&desc.description);
        adapters.push(json!({
            "description":name.trim_end_matches('\0'),"vendor":desc.vendor,"device":desc.device,
            "luid":format!("{:08x}:{:08x}",desc.luid[1],desc.luid[0]),
            "software":desc.flags & 2 != 0,"displays":displays,
        }));
    }
    Err(io::Error::other("DXGI adapter enumeration exceeds observation limit"))
}
