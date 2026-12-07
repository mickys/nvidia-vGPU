use super::*;
pub(crate) mod title_drag;
use std::process::{Child, Command};
use std::thread::sleep;

use capture::Rect;

#[repr(C)]
struct Point {
    x: i32,
    y: i32,
}

#[link(name = "user32")]
unsafe extern "system" {
    fn SetProcessDPIAware() -> i32;
    fn FindWindowW(class: *const u16, title: *const u16) -> RawHandle;
    fn SendMessageTimeoutW(
        window: RawHandle,
        msg: u32,
        w: usize,
        l: isize,
        flags: u32,
        ms: u32,
        result: *mut usize,
    ) -> isize;
    fn keybd_event(key: u8, scan: u8, flags: u32, extra: usize);
    fn mouse_event(flags: u32, x: i32, y: i32, data: u32, extra: usize);
    fn SetCursorPos(x: i32, y: i32) -> i32;
    fn GetForegroundWindow() -> RawHandle;
    fn GetWindowThreadProcessId(window: RawHandle, pid: *mut u32) -> u32;
    fn GetWindowRect(window: RawHandle, rect: *mut Rect) -> i32;
    fn SetForegroundWindow(window: RawHandle) -> i32;
    fn SetWindowPos(window: RawHandle, after: RawHandle, x: i32, y: i32, w: i32, h: i32, flags: u32) -> i32;
    fn WindowFromPoint(point: Point) -> RawHandle;
    fn GetAncestor(window: RawHandle, flags: u32) -> RawHandle;
    fn EnumWindows(callback: unsafe extern "system" fn(RawHandle, isize) -> i32, data: isize) -> i32;
    fn IsWindowVisible(window: RawHandle) -> i32;
    fn WaitForInputIdle(process: RawHandle, ms: u32) -> u32;

}

fn window_ms(window: RawHandle) -> Option<i64> {
    let now = Instant::now();
    let mut result = 0;
    // SAFETY: WM_NULL has no payload and the result pointer is writable for the bounded call.
    if unsafe { SendMessageTimeoutW(window, 0, 0, 0, 2, 1000, &mut result) } == 0 {
        None
    } else {
        Some(now.elapsed().as_millis() as i64)
    }
}

fn taskbar_ms() -> i64 {
    // SAFETY: class is terminated; a null title allows any title.
    let tray = unsafe { FindWindowW(wide("Shell_TrayWnd").as_ptr(), null()) };
    let present = !tray.is_null();
    policy::taskbar_response(present, present.then(|| window_ms(tray)).flatten())
}

fn send_keys(keys: &[u8]) {
    // SAFETY: these are virtual-key events with no caller-owned pointers.
    unsafe {
        for &key in keys {
            keybd_event(key, 0, 0, 0);
        }
        for &key in keys.iter().rev() {
            keybd_event(key, 0, 2, 0);
        }
    }
}

fn foreground() -> String {
    let mut pid = 0;
    // SAFETY: the foreground HWND may disappear, in which case pid remains zero.
    unsafe { GetWindowThreadProcessId(GetForegroundWindow(), &mut pid) };
    desktop::process_name(pid).to_ascii_lowercase()
}

fn wait_for(seconds: u64, mut done: impl FnMut() -> bool) -> bool {
    let since = Instant::now();
    loop {
        if done() {
            return true;
        }
        if since.elapsed() >= Duration::from_secs(seconds) {
            return false;
        }
        sleep(Duration::from_millis(250));
    }
}

fn wait_foreground(matches: fn(&str) -> bool, seconds: u64) -> (bool, String) {
    let mut seen = String::new();
    let ok = wait_for(seconds, || {
        seen = foreground();
        matches(&seen)
    });
    (ok, seen)
}

fn step(pipe: &mut File, name: &str, ok: bool, detail: String) -> io::Result<()> {
    let taskbar_ms = Some(taskbar_ms());
    let step = ShellStep {
        // The service supplies the boot and DWM identities at each step.
        at: Stamp {
            boot_id: String::new(),
            utc: desktop::now(),
        },
        name: name.into(),
        ok,
        detail,
        taskbar_ms,
        dwm: Vec::new(),
    };
    process::interactive::send_json(pipe, &policy::WorkerMessage::Step(step))?;
    process::interactive::recv_json(pipe)
}

fn start(pipe: &mut File) -> io::Result<()> {
    send_keys(&[0x5b]);
    let (ok, seen) = wait_foreground(policy::start_foreground, 15);
    sleep(Duration::from_secs(2));
    send_keys(&[0x1b]);
    step(pipe, "start", ok, seen)?;
    sleep(Duration::from_secs(1));
    Ok(())
}

fn search(pipe: &mut File) -> io::Result<()> {
    send_keys(&[0x5b, b'S']);
    let (ok, seen) = wait_foreground(policy::search_foreground, 15);
    if ok {
        sleep(Duration::from_secs(1));
        for key in b"NOTEPAD" {
            send_keys(&[*key]);
            sleep(Duration::from_millis(120));
        }
        sleep(Duration::from_secs(2));
    }
    send_keys(&[0x1b]);
    send_keys(&[0x1b]);
    step(pipe, "search", ok, seen)?;
    sleep(Duration::from_secs(1));
    Ok(())
}

fn settings(pipe: &mut File) -> io::Result<()> {
    let dll =
        trust::SystemLibrary::load("shell32.dll").map_err(|error| win32_call("LoadLibraryExW(shell32.dll)", error))?;
    // SAFETY: the symbol is ShellExecuteW with its SDK signature; only the fixed settings URI is passed.
    let result = unsafe {
        let open: unsafe extern "system" fn(RawHandle, *const u16, *const u16, *const u16, *const u16, i32) -> isize =
            std::mem::transmute(
                dll.symbol(c"ShellExecuteW")
                    .map_err(|error| win32_call("GetProcAddress(ShellExecuteW)", error))?,
            );
        open(
            null_mut(),
            null(),
            wide("ms-settings:display").as_ptr(),
            null(),
            null(),
            1,
        )
    };
    if result <= 32 {
        return step(
            pipe,
            "settings",
            false,
            format!("ShellExecuteW(ms-settings:display) returned {result}"),
        );
    }
    let (_, seen) = wait_foreground(policy::settings_foreground, 40);
    sleep(Duration::from_secs(4));
    let mut running = false;
    desktop::processes(|name, _| {
        running |= name.eq_ignore_ascii_case("SystemSettings.exe");
        Ok(())
    })?;
    step(pipe, "settings", policy::settings_visible(&seen, running), seen)?;
    if policy::settings_foreground(&foreground()) {
        send_keys(&[0x12, 0x73]);
        wait_for(20, || !policy::settings_foreground(&foreground()));
    }
    sleep(Duration::from_secs(2));
    Ok(())
}

struct Charmap(Child);

impl Drop for Charmap {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

unsafe extern "system" fn owned_window(window: RawHandle, data: isize) -> i32 {
    // SAFETY: EnumWindows calls synchronously with a pointer to this tuple.
    let (owner, found) = unsafe { &mut *(data as *mut (u32, RawHandle)) };
    let mut pid = 0;
    // SAFETY: HWND is from EnumWindows and pid is a writable output.
    unsafe { GetWindowThreadProcessId(window, &mut pid) };
    // SAFETY: checking the enumerated HWND does not dereference caller memory.
    if pid == *owner && unsafe { IsWindowVisible(window) } != 0 {
        *found = window;
        return 0;
    }
    1
}

fn bounds(window: RawHandle) -> io::Result<Rect> {
    let mut rect = Rect::default();
    // SAFETY: rect is writable RECT storage.
    checked(unsafe { GetWindowRect(window, &mut rect) }).map_err(|error| win32_call("GetWindowRect", error))?;
    Ok(rect)
}

fn drag_on_monitor(pipe: &mut File, window: RawHandle, area: Rect, display: &str) -> io::Result<()> {
    // SAFETY: window is the enumerated charmap HWND; HWND_TOPMOST is the documented pseudo handle.
    unsafe {
        SetWindowPos(window, -1_isize as RawHandle, area.left + 20, area.top + 20, 0, 0, 1);
        SetForegroundWindow(window);
    }
    sleep(Duration::from_millis(800));
    let before = bounds(window)?;
    let x = before.left + 120;
    let y = before.top + 12;
    let hit = || {
        // SAFETY: these calls accept a screen point and the resulting HWND.
        unsafe { GetAncestor(WindowFromPoint(Point { x, y }), 2) }
    };
    if !wait_for(15, || hit() == window) {
        return step(pipe, "drag", false, format!("display {display}: title bar covered"));
    }
    // SAFETY: coordinates are on the verified window and the button is released below.
    unsafe {
        SetCursorPos(x, y);
        mouse_event(2, 0, 0, 0, 0);
    }
    for i in 1..=160 {
        let p = f64::from(i) / 160.;
        let angle = p * 4. * std::f64::consts::PI;
        let dx = (90. * p + 60. * angle.sin()).round() as i32;
        let dy = (60. * p + 40. * (1. - angle.cos())).round() as i32;
        // SAFETY: this updates the screen pointer with no caller-owned pointers.
        unsafe {
            SetCursorPos(x + dx, y + dy);
            mouse_event(1, 0, 0, 0, 0);
        }
        sleep(Duration::from_millis(16));
    }
    // SAFETY: release the injected left button.
    unsafe { mouse_event(4, 0, 0, 0, 0) };
    sleep(Duration::from_millis(500));
    let after = bounds(window)?;
    let dx = after.left - before.left;
    let dy = after.top - before.top;
    step(
        pipe,
        "drag",
        policy::drag_moved(dx, dy),
        format!("display {display}: moved {dx},{dy}"),
    )
}

fn drag(pipe: &mut File) -> io::Result<()> {
    let app = match Command::new(r"C:\Windows\System32\charmap.exe").spawn() {
        Ok(child) => Charmap(child),
        Err(error) => {
            return step(pipe, "drag", false, format!("CreateProcessW(charmap.exe): {error}"));
        }
    };
    let mut owner: (u32, RawHandle) = (app.0.id(), null_mut());
    if !wait_for(30, || {
        // SAFETY: EnumWindows passes the live tuple to our synchronous callback.
        unsafe { EnumWindows(owned_window, (&raw mut owner) as isize) };
        !owner.1.is_null()
    }) {
        return step(pipe, "drag", false, "no window".into());
    }
    let window = owner.1;
    let ready = Instant::now();
    // SAFETY: the subprocess handle remains live and the idle wait is bounded.
    unsafe { WaitForInputIdle(app.0.as_raw_handle(), 30_000) };
    let mut prompt = 0;
    while prompt < 4 && ready.elapsed() < Duration::from_secs(30) {
        prompt = if window_ms(window).is_some_and(|ms| (0..100).contains(&ms)) {
            prompt + 1
        } else {
            0
        };
        sleep(Duration::from_millis(250));
    }
    let monitors = capture::monitor_work_areas()?;
    if monitors.is_empty() {
        step(pipe, "drag", false, "no attached display".into())?;
    }
    for (name, area) in monitors {
        drag_on_monitor(pipe, window, area, &name)?;
    }
    Ok(())
}

pub(super) fn exercise(duration: Duration, pipe: &mut File) -> io::Result<Duration> {
    // SAFETY: this runs in a fresh console worker before querying physical window coordinates.
    unsafe { SetProcessDPIAware() };
    step(pipe, "begin", true, String::new())?;
    let start_time = Instant::now();
    let mut cycles = 0;
    loop {
        start(pipe)?;
        search(pipe)?;
        settings(pipe)?;
        drag(pipe)?;
        cycles += 1;
        if start_time.elapsed() >= duration {
            break;
        }
    }
    let elapsed = start_time.elapsed();
    step(pipe, "end", true, format!("cycles={cycles}"))?;
    Ok(elapsed)
}
