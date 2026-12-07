use super::*;
use rounds_core::managed_browser::DragSample;
use rounds_core::qualification::Point as Position;
use rounds_core::qualification::{CharmapDrag, DragAttempt, DragMethod, DragObservation, MoveLoop};
use rounds_core::runner_session::ErrorCode;
use rounds_runner::Session;

#[repr(C)]
struct Mouse {
    x: i32,
    y: i32,
    data: u32,
    flags: u32,
    time: u32,
    extra: usize,
}

#[repr(C)]
struct Input {
    kind: u32,
    mouse: Mouse,
}

#[repr(C)]
struct ThreadInfo {
    size: u32,
    flags: u32,
    active: RawHandle,
    focus: RawHandle,
    capture: RawHandle,
    menu: RawHandle,
    move_size: RawHandle,
    caret: RawHandle,
    caret_rect: Rect,
}

#[link(name = "user32")]
unsafe extern "system" {
    fn GetGUIThreadInfo(thread: u32, info: *mut ThreadInfo) -> i32;
    fn GetCursorPos(point: *mut Point) -> i32;
    fn GetAsyncKeyState(key: i32) -> i16;
    fn IsHungAppWindow(window: RawHandle) -> i32;
    fn SendInput(count: u32, input: *const Input, size: i32) -> u32;
    fn GetSystemMetrics(index: i32) -> i32;
    fn SystemParametersInfoW(action: u32, param: u32, data: *mut Rect, flags: u32) -> i32;
}

fn cursor() -> io::Result<Position> {
    let mut point = Point { x: 0, y: 0 };
    // SAFETY: point is writable POINT storage.
    checked(unsafe { GetCursorPos(&mut point) })?;
    Ok(Position { x: point.x, y: point.y })
}

fn move_loop(thread: u32) -> Option<MoveLoop> {
    // SAFETY: GUITHREADINFO contains only integers and raw handles, allowing zero initialization.
    let mut info: ThreadInfo = unsafe { std::mem::zeroed() };
    info.size = std::mem::size_of::<ThreadInfo>() as u32;
    // SAFETY: info is writable GUITHREADINFO with its size initialized.
    (unsafe { GetGUIThreadInfo(thread, &mut info) } != 0).then_some(MoveLoop {
        moving: info.flags & 2 != 0,
        capture: !info.capture.is_null(),
    })
}

fn send(flags: u32, x: i32, y: i32) -> u16 {
    let input = Input {
        kind: 0,
        mouse: Mouse {
            x,
            y,
            data: 0,
            flags,
            time: 0,
            extra: 0,
        },
    };
    // SAFETY: input is one SDK INPUT with a mouse payload and lives through the call.
    unsafe { SendInput(1, &input, std::mem::size_of::<Input>() as i32) as u16 }
}

fn move_pointer(method: DragMethod, x: i32, y: i32) -> u16 {
    // SAFETY: pointer calls take only screen coordinates and scalar event values.
    unsafe {
        match method {
            DragMethod::SetCursor => {
                let accepted = SetCursorPos(x, y) != 0;
                mouse_event(1, 0, 0, 0, 0);
                u16::from(accepted)
            }
            DragMethod::SendInput => {
                let absolute = |coordinate, origin, size| {
                    let span = i64::from((GetSystemMetrics(size) - 1).max(1));
                    ((i64::from(coordinate - GetSystemMetrics(origin)) * 65535 + span / 2) / span) as i32
                };
                send(0xc001, absolute(x, 76, 78), absolute(y, 77, 79))
            }
        }
    }
}

fn button(method: DragMethod, flags: u32) {
    match method {
        DragMethod::SetCursor => {
            // SAFETY: this is a scalar mouse button event.
            unsafe { mouse_event(flags, 0, 0, 0, 0) };
        }
        DragMethod::SendInput => {
            send(flags, 0, 0);
        }
    }
}

struct Press(DragMethod);

impl Drop for Press {
    fn drop(&mut self) {
        button(self.0, 4);
    }
}

fn answer(window: RawHandle) -> Option<u32> {
    window_ms(window).map(|ms| ms as u32)
}

fn attempt(gesture: CharmapDrag, deadline: Instant) -> io::Result<DragAttempt> {
    // SAFETY: this runs in a fresh console worker before querying physical window coordinates.
    unsafe { SetProcessDPIAware() };
    let app = Charmap(Command::new(r"C:\Windows\System32\charmap.exe").spawn()?);
    let mut owner: (u32, RawHandle) = (app.0.id(), null_mut());
    let remaining = |cap: Duration| cap.min(deadline.saturating_duration_since(Instant::now()));
    let wait = Instant::now() + remaining(Duration::from_secs(30));
    while Instant::now() < wait && owner.1.is_null() {
        // SAFETY: EnumWindows passes the writable tuple to our synchronous callback.
        unsafe { EnumWindows(owned_window, (&raw mut owner) as isize) };
        if owner.1.is_null() {
            sleep(remaining(Duration::from_millis(250)));
        }
    }
    let window = owner.1;
    if window.is_null() {
        return Ok(DragAttempt::NoWindow);
    }
    // SAFETY: the subprocess handle remains live and the idle wait is bounded.
    unsafe {
        WaitForInputIdle(
            app.0.as_raw_handle(),
            remaining(Duration::from_secs(30)).as_millis() as u32,
        )
    };
    let ready = Instant::now() + remaining(Duration::from_secs(30));
    let mut prompt = 0;
    while prompt < 4 && ready.saturating_duration_since(Instant::now()) > Duration::from_secs(1) {
        prompt = if answer(window).is_some_and(|ms| ms < 100) {
            prompt + 1
        } else {
            0
        };
        sleep(remaining(Duration::from_millis(250)));
    }
    if remaining(Duration::MAX) < gesture.settle + Duration::from_secs(7) {
        return Err(io::Error::new(
            io::ErrorKind::TimedOut,
            "title drag cannot finish within the worker deadline",
        ));
    }
    let mut area = Rect::default();
    // SAFETY: SPI_GETWORKAREA writes a RECT for the primary display.
    checked(unsafe { SystemParametersInfoW(48, 0, &mut area, 0) })?;
    // SAFETY: window is the enumerated charmap HWND; HWND_TOPMOST is the SDK pseudo handle.
    unsafe {
        SetWindowPos(
            window,
            -1_isize as RawHandle,
            area.left + CharmapDrag::RAISE_OFFSET.x,
            area.top + CharmapDrag::RAISE_OFFSET.y,
            0,
            0,
            1,
        );
        SetForegroundWindow(window);
    }
    sleep(gesture.settle);
    let before = bounds(window)?;
    let x = before.left + CharmapDrag::PRESS_OFFSET.x;
    let y = before.top + CharmapDrag::PRESS_OFFSET.y;
    let mut hit = 0;
    let packed = ((y as u32 & 0xffff) << 16) | (x as u32 & 0xffff);
    // SAFETY: hit is writable for the bounded WM_NCHITTEST call; its payload is packed coordinates.
    let (hit, covered, foreground, hung, thread) = unsafe {
        let answered = SendMessageTimeoutW(window, 0x84, 0, packed as isize, 2, 1_000, &mut hit) != 0;
        (
            if answered { hit as i32 } else { -1 },
            GetAncestor(WindowFromPoint(Point { x, y }), 2) != window,
            GetForegroundWindow() == window,
            IsHungAppWindow(window) != 0,
            GetWindowThreadProcessId(window, null_mut()),
        )
    };
    let answer_ms = answer(window);
    let mut accepted = move_pointer(gesture.method, x, y);
    sleep(CharmapDrag::POINTER_SETTLE);
    let press_cursor = cursor()?;
    let pressed = Press(gesture.method);
    button(gesture.method, 2);
    sleep(CharmapDrag::BUTTON_SETTLE);
    // SAFETY: VK_LBUTTON is a scalar virtual-key code.
    let button_down = unsafe { GetAsyncKeyState(1) } < 0;
    let press_loop = move_loop(thread);
    let mut mid_loop = None;
    let mut mid_answer_ms = None;
    let mut cursor_off = 0;
    for (index, offset) in CharmapDrag::path().enumerate() {
        if remaining(Duration::MAX) < Duration::from_secs(2) {
            return Err(io::Error::new(
                io::ErrorKind::TimedOut,
                "title drag expired during movement",
            ));
        }
        let (x, y) = (x + offset.x, y + offset.y);
        accepted += move_pointer(gesture.method, x, y);
        sleep(CharmapDrag::STEP_DELAY);
        let at = cursor()?;
        cursor_off += u16::from(
            at.x.abs_diff(x) > CharmapDrag::CURSOR_TOLERANCE_PX || at.y.abs_diff(y) > CharmapDrag::CURSOR_TOLERANCE_PX,
        );
        if index + 1 == CharmapDrag::MID_SAMPLE {
            mid_loop = move_loop(thread);
            mid_answer_ms = answer(window);
        }
    }
    drop(pressed);
    sleep(CharmapDrag::RELEASE_SETTLE);
    let after = bounds(window)?;
    Ok(DragAttempt::Observed(DragObservation {
        origin: Position {
            x: before.left,
            y: before.top,
        },
        end: Position {
            x: after.left,
            y: after.top,
        },
        hit,
        covered,
        foreground,
        hung,
        answer_ms,
        press_target: Position { x, y },
        press_cursor,
        button_down,
        press_loop,
        mid_loop,
        mid_answer_ms,
        cursor_off,
        accepted,
    }))
}

pub(crate) fn worker(method: &str, settle_ms: &str, budget_ms: &str) -> io::Result<()> {
    let method = match method {
        "setcursor" => DragMethod::SetCursor,
        "sendinput" => DragMethod::SendInput,
        _ => return Err(io::Error::other("invalid drag method")),
    };
    let millis = |value: &str| {
        value
            .parse::<u32>()
            .map(|n| Duration::from_millis(u64::from(n)))
            .map_err(io::Error::other)
    };
    let deadline = Instant::now() + millis(budget_ms)?;
    let attempt = attempt(
        CharmapDrag {
            method,
            settle: millis(settle_ms)?,
        },
        deadline,
    )?;
    serde_json::to_writer(
        io::stdout().lock(),
        &DragSample {
            boot_id: String::new(),
            session_id: desktop::process_session(std::process::id())?,
            attempt,
        },
    )
    .map_err(io::Error::from)
}

impl Windows {
    pub(in crate::win32) fn window_drag(
        &mut self,
        method: DragMethod,
        settle_ms: u32,
        received: Instant,
        timeout: Duration,
    ) -> Result<Value, Failure> {
        let session = process::console().ok_or_else(|| Failure::new(ErrorCode::BadRequest, "no active console"))?;
        let budget = timeout
            .saturating_sub(received.elapsed())
            .saturating_sub(Duration::from_secs(2));
        if settle_ms == 0 || budget <= Duration::from_millis(u64::from(settle_ms) + 7_000) {
            return Err(Failure::new(ErrorCode::Timeout, "insufficient title drag budget"));
        }
        let output = process::execute(
            Exec {
                path: std::env::current_exe()?.to_string_lossy().into_owned(),
                args: vec![
                    "--title-drag-worker".into(),
                    match method {
                        DragMethod::SetCursor => "setcursor",
                        DragMethod::SendInput => "sendinput",
                    }
                    .into(),
                    settle_ms.to_string(),
                    budget.as_millis().to_string(),
                ],
                env: Default::default(),
                cwd: self.scratch.to_string_lossy().into_owned(),
                session: Session::Interactive,
                stdin: None,
                paint: None,
            },
            None,
            received,
            timeout,
            None,
        )?;
        if output.exit_code != 0 || output.stdout_truncated {
            return Err(Failure::new(ErrorCode::Io, "title drag worker failed"));
        }
        let mut sample: DragSample = serde_json::from_slice(&output.stdout).map_err(io::Error::other)?;
        if sample.session_id != session || process::console() != Some(session) {
            return Err(Failure::new(
                ErrorCode::BadRequest,
                "title drag worker used a different console",
            ));
        }
        sample.boot_id.clone_from(&self.boot_id);
        Ok(json!(sample))
    }
}
