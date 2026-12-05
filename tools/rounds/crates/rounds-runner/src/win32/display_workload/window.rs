use super::*;
use plan::{PaintWindow, Square};
use std::cell::{Cell, RefCell};

#[repr(C)]
struct WindowClass {
    style: u32,
    procedure: unsafe extern "system" fn(RawHandle, u32, usize, isize) -> isize,
    class_extra: i32,
    window_extra: i32,
    instance: RawHandle,
    icon: RawHandle,
    cursor: RawHandle,
    background: RawHandle,
    menu: *const u16,
    name: *const u16,
}

#[repr(C)]
struct Paint {
    dc: RawHandle,
    erase: i32,
    rect: capture::Rect,
    restore: i32,
    update: i32,
    reserved: [u8; 32],
}

#[repr(C)]
struct Message {
    window: RawHandle,
    message: u32,
    wparam: usize,
    lparam: isize,
    time: u32,
    position: [i32; 2],
}

#[repr(C)]
struct BitmapHeader {
    size: u32,
    width: i32,
    height: i32,
    planes: u16,
    depth: u16,
    rest: [u32; 6],
}

#[link(name = "kernel32")]
unsafe extern "system" {
    fn GetModuleHandleW(name: *const u16) -> RawHandle;
}
#[link(name = "user32")]
unsafe extern "system" {
    fn RegisterClassW(class: *const WindowClass) -> u16;
    fn CreateWindowExW(
        ex: u32,
        class: *const u16,
        title: *const u16,
        style: u32,
        x: i32,
        y: i32,
        width: i32,
        height: i32,
        parent: RawHandle,
        menu: RawHandle,
        instance: RawHandle,
        param: RawHandle,
    ) -> RawHandle;
    fn DestroyWindow(window: RawHandle) -> i32;
    fn DefWindowProcW(window: RawHandle, message: u32, wparam: usize, lparam: isize) -> isize;
    fn BeginPaint(window: RawHandle, paint: *mut Paint) -> RawHandle;
    fn EndPaint(window: RawHandle, paint: *const Paint) -> i32;
    fn InvalidateRect(window: RawHandle, rect: *const capture::Rect, erase: i32) -> i32;
    fn UpdateWindow(window: RawHandle) -> i32;
    fn PeekMessageW(message: *mut Message, window: RawHandle, first: u32, last: u32, remove: u32) -> i32;
    fn DispatchMessageW(message: *const Message) -> isize;
}
#[link(name = "gdi32")]
unsafe extern "system" {
    fn StretchDIBits(
        dc: RawHandle,
        x: i32,
        y: i32,
        w: i32,
        h: i32,
        sx: i32,
        sy: i32,
        sw: i32,
        sh: i32,
        bits: *const u32,
        bitmap: *const BitmapHeader,
        usage: u32,
        operation: u32,
    ) -> i32;
}

struct Canvas {
    pixels: RefCell<Vec<u32>>,
    header: BitmapHeader,
    failed: Cell<bool>,
}

thread_local! {
    static CANVAS: RefCell<Option<std::rc::Rc<Canvas>>> = const { RefCell::new(None) };
}

unsafe extern "system" fn paint_window(window: RawHandle, message: u32, wparam: usize, lparam: isize) -> isize {
    if message != 0x000f {
        // SAFETY: the arguments are forwarded from the OS window procedure.
        return unsafe { DefWindowProcW(window, message, wparam, lparam) };
    }
    let mut paint = std::mem::MaybeUninit::uninit();
    // SAFETY: the HWND came from the OS and BeginPaint initializes PAINTSTRUCT.
    let dc = unsafe { BeginPaint(window, paint.as_mut_ptr()) };
    CANVAS.with_borrow(|canvas| {
        if let Some(canvas) = canvas {
            let width = canvas.header.width;
            let height = -canvas.header.height;
            // SAFETY: the backing array covers the top-down 32-bit DIB. The paint DC
            // clips drawing to the dirty rectangle, preserving incremental updates.
            let result = unsafe {
                StretchDIBits(
                    dc,
                    0,
                    0,
                    width,
                    height,
                    0,
                    0,
                    width,
                    height,
                    canvas.pixels.borrow().as_ptr(),
                    &canvas.header,
                    0,
                    0xcc0020,
                )
            };
            if result == -1 {
                canvas.failed.set(true);
            }
        }
    });
    // SAFETY: pair with BeginPaint for this window.
    unsafe { EndPaint(window, paint.as_ptr()) };
    0
}

pub(super) struct Window {
    handle: RawHandle,
    canvas: std::rc::Rc<Canvas>,
    x: i32,
    y: i32,
    deadline: Instant,
}

fn pixel([red, green, blue]: [u8; 3]) -> u32 {
    u32::from_le_bytes([blue, green, red, 0])
}

impl Window {
    pub(super) fn open(
        display: &str,
        width: usize,
        height: usize,
        background: [u8; 3],
        deadline: Instant,
    ) -> io::Result<Self> {
        let bounds = capture::monitor_bounds(std::ffi::OsStr::new(display))?
            .ok_or_else(|| io::Error::other(format!("no attached display {display}")))?;
        let name = wide("RoundsDisplayQualification");
        // SAFETY: null requests the current executable's module.
        let instance = unsafe { GetModuleHandleW(null()) };
        let class = WindowClass {
            style: 0,
            procedure: paint_window,
            class_extra: 0,
            window_extra: 0,
            instance,
            icon: null_mut(),
            cursor: null_mut(),
            background: null_mut(),
            menu: null(),
            name: name.as_ptr(),
        };
        // SAFETY: class fields and its NUL-terminated name are valid during registration.
        if unsafe { RegisterClassW(&class) } == 0 {
            let error = io::Error::last_os_error();
            if error.raw_os_error() != Some(1410) {
                return Err(error);
            }
        }
        let canvas = std::rc::Rc::new(Canvas {
            pixels: RefCell::new(vec![pixel(background); width * height]),
            header: BitmapHeader {
                size: 40,
                width: width as i32,
                height: -(height as i32),
                planes: 1,
                depth: 32,
                rest: [0; 6],
            },
            failed: Cell::new(false),
        });
        CANVAS.with_borrow_mut(|current| *current = Some(canvas.clone()));
        let (x, y) = (bounds.left + 40, bounds.top + 40);
        // SAFETY: the class was registered above. Null optional handles and parameters
        // create a top-level window. This thread owns the window and pumps its messages.
        let handle = unsafe {
            CreateWindowExW(
                0x88,
                name.as_ptr(),
                name.as_ptr(),
                0x90000000,
                x,
                y,
                width as i32,
                height as i32,
                null_mut(),
                null_mut(),
                instance,
                null_mut(),
            )
        };
        if handle.is_null() {
            CANVAS.with_borrow_mut(|current| *current = None);
            return Err(io::Error::last_os_error());
        }
        Ok(Self {
            handle,
            canvas,
            x,
            y,
            deadline,
        })
    }

    fn destroy(&mut self) -> io::Result<()> {
        // SAFETY: this window is owned by the current thread and is destroyed once.
        let result = checked(unsafe { DestroyWindow(self.handle) });
        self.handle = null_mut();
        CANVAS.with_borrow_mut(|current| *current = None);
        result
    }
}

impl Drop for Window {
    fn drop(&mut self) {
        if !self.handle.is_null() {
            let _ = self.destroy();
        }
    }
}

impl PaintWindow for Window {
    fn paint(&mut self, damage: Square) -> io::Result<()> {
        budget(self.deadline, Duration::ZERO)?;
        let stride = self.canvas.header.width as usize;
        let mut pixels = self.canvas.pixels.borrow_mut();
        for row in damage.y..damage.y + damage.height {
            let start = row * stride + damage.x;
            pixels[start..start + damage.width].fill(pixel(damage.rgb));
        }
        drop(pixels);
        let rect = capture::Rect {
            left: damage.x as i32,
            top: damage.y as i32,
            right: (damage.x + damage.width) as i32,
            bottom: (damage.y + damage.height) as i32,
        };
        // SAFETY: this window is live and the dirty rectangle is local to its client area.
        checked(unsafe { InvalidateRect(self.handle, &rect, 0) })?;
        // SAFETY: this thread owns the live window; no canvas borrows are held across WM_PAINT.
        checked(unsafe { UpdateWindow(self.handle) })
    }

    fn compose(&mut self, settle: Duration) -> io::Result<()> {
        budget(self.deadline, settle)?;
        let until = Instant::now() + settle;
        while Instant::now() < until {
            let mut message = std::mem::MaybeUninit::uninit();
            // SAFETY: the buffer is writable, and only initialized messages are dispatched.
            if unsafe { PeekMessageW(message.as_mut_ptr(), self.handle, 0, 0, 1) } != 0 {
                // SAFETY: PeekMessageW initialized this message.
                unsafe { DispatchMessageW(message.as_ptr()) };
            } else {
                std::thread::sleep(
                    until
                        .saturating_duration_since(Instant::now())
                        .min(Duration::from_millis(10)),
                );
            }
        }
        Ok(())
    }

    fn capture(&mut self) -> io::Result<Vec<[u8; 3]>> {
        budget(self.deadline, Duration::ZERO)?;
        if self.canvas.failed.get() {
            return Err(io::Error::other("desktop window paint failed"));
        }
        let bytes = capture::pixels(self.x, self.y, self.canvas.header.width, -self.canvas.header.height)
            .map_err(|(function, error)| io::Error::other(format!("{function}: {error}")))?;
        Ok(bytes
            .as_chunks::<4>()
            .0
            .iter()
            .map(|bgra| [bgra[2], bgra[1], bgra[0]])
            .collect())
    }

    fn close(mut self) -> io::Result<()> {
        self.destroy()
    }
}
