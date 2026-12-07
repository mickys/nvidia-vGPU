//! WMI query in a short-lived runner helper bounded by the ordinary exec job.
use super::trust::SystemLibrary;
use super::{io, null, null_mut, registry, wide, win32_call};
use rounds_core::collectors::dwm_soak::managed::{Stamp, boot_filetime};
use std::ffi::c_void;

type Ptr = *mut c_void;
type HResult = i32;

#[repr(C)]
struct Guid(u32, u16, u16, [u8; 8]);

const CLSID_LOCATOR: Guid = Guid(0x4590f811, 0x1d3a, 0x11d0, [0x89, 0x1f, 0, 0xaa, 0, 0x4b, 0x2e, 0x24]);
const IID_LOCATOR: Guid = Guid(0xdc12a687, 0x737f, 0x11cf, [0x88, 0x4d, 0, 0xaa, 0, 0x4b, 0x2e, 0x24]);

#[repr(C)]
struct Variant {
    kind: u16,
    reserved: [u16; 3],
    bstr: *const u16,
    record_info: Ptr,
}

fn check(hr: HResult, operation: &str) -> io::Result<()> {
    if hr < 0 {
        return Err(io::Error::other(format!("{operation} failed (HRESULT {hr:#010x})")));
    }
    Ok(())
}

struct Interface(Ptr);

impl Interface {
    fn new(raw: Ptr) -> io::Result<Self> {
        if raw.is_null() {
            Err(io::Error::other("WMI returned a null interface"))
        } else {
            Ok(Self(raw))
        }
    }

    unsafe fn slot(&self, index: usize) -> Ptr {
        // SAFETY: callers select an existing slot on the requested COM interface.
        unsafe { *(*self.0.cast::<*const Ptr>()).add(index) }
    }
}

impl Drop for Interface {
    fn drop(&mut self) {
        // SAFETY: slot 2 is IUnknown::Release on each owned interface.
        unsafe {
            let release: unsafe extern "system" fn(Ptr) -> u32 = std::mem::transmute(self.slot(2));
            release(self.0);
        }
    }
}

struct Apartment(unsafe extern "system" fn());

impl Drop for Apartment {
    fn drop(&mut self) {
        // SAFETY: this guard balances successful initialization on this thread.
        unsafe { (self.0)() };
    }
}

pub(super) fn query(path: &str, property: &str) -> io::Result<u64> {
    let com = SystemLibrary::load("ole32.dll").map_err(|error| win32_call("LoadLibraryExW(ole32.dll)", error))?;
    let automation =
        SystemLibrary::load("oleaut32.dll").map_err(|error| win32_call("LoadLibraryExW(oleaut32.dll)", error))?;
    let symbol = |dll: &SystemLibrary, name: &std::ffi::CStr| {
        dll.symbol(name)
            .map_err(|error| win32_call(&format!("GetProcAddress({})", name.to_string_lossy()), error))
    };
    // SAFETY: every dynamically loaded symbol is called with its Windows SDK signature.
    let text = unsafe {
        let initialize: unsafe extern "system" fn(Ptr, u32) -> HResult =
            std::mem::transmute(symbol(&com, c"CoInitializeEx")?);
        let create: unsafe extern "system" fn(*const Guid, Ptr, u32, *const Guid, *mut Ptr) -> HResult =
            std::mem::transmute(symbol(&com, c"CoCreateInstance")?);
        let proxy: unsafe extern "system" fn(Ptr, u32, u32, *const u16, u32, u32, Ptr, u32) -> HResult =
            std::mem::transmute(symbol(&com, c"CoSetProxyBlanket")?);
        let allocate: unsafe extern "system" fn(*const u16) -> *const u16 =
            std::mem::transmute(symbol(&automation, c"SysAllocString")?);
        let free: unsafe extern "system" fn(*const u16) = std::mem::transmute(symbol(&automation, c"SysFreeString")?);
        let length: unsafe extern "system" fn(*const u16) -> u32 =
            std::mem::transmute(symbol(&automation, c"SysStringLen")?);
        let clear: unsafe extern "system" fn(*mut Variant) -> i32 =
            std::mem::transmute(symbol(&automation, c"VariantClear")?);

        let uninitialize: unsafe extern "system" fn() = std::mem::transmute(symbol(&com, c"CoUninitialize")?);
        check(initialize(null_mut(), 0), "CoInitializeEx")?;
        let _apartment = Apartment(uninitialize);
        let mut raw = null_mut();
        check(
            create(&CLSID_LOCATOR, null_mut(), 1, &IID_LOCATOR, &mut raw),
            "CoCreateInstance",
        )?;
        let locator = Interface::new(raw)?;
        let connect: unsafe extern "system" fn(
            Ptr,
            *const u16,
            *const u16,
            *const u16,
            *const u16,
            i32,
            *const u16,
            Ptr,
            *mut Ptr,
        ) -> HResult = std::mem::transmute(locator.slot(3));
        let root = allocate(wide(r"ROOT\CIMV2").as_ptr());
        if root.is_null() {
            return Err(io::Error::other("SysAllocString failed for WMI namespace"));
        }
        let hr = connect(
            locator.0,
            root,
            null(),
            null(),
            null(),
            0x80,
            null(),
            null_mut(),
            &mut raw,
        );
        free(root);
        check(hr, "IWbemLocator::ConnectServer")?;
        let services = Interface::new(raw)?;
        check(
            proxy(services.0, 10, 0, null(), 3, 3, null_mut(), 0),
            "CoSetProxyBlanket",
        )?;

        let get_object: unsafe extern "system" fn(Ptr, *const u16, i32, Ptr, *mut Ptr, *mut Ptr) -> HResult =
            std::mem::transmute(services.slot(6));
        let path = allocate(wide(path).as_ptr());
        if path.is_null() {
            return Err(io::Error::other("SysAllocString failed for WMI object path"));
        }
        let hr = get_object(services.0, path, 0, null_mut(), &mut raw, null_mut());
        free(path);
        check(hr, "IWbemServices::GetObject")?;
        let os = Interface::new(raw)?;
        let get: unsafe extern "system" fn(Ptr, *const u16, i32, *mut Variant, *mut i32, *mut i32) -> HResult =
            std::mem::transmute(os.slot(4));
        let mut value = Variant {
            kind: 0,
            reserved: [0; 3],
            bstr: null(),
            record_info: null_mut(),
        };
        let hr = get(os.0, wide(property).as_ptr(), 0, &mut value, null_mut(), null_mut());
        let text = if hr >= 0 && value.kind == 8 && !value.bstr.is_null() && length(value.bstr) == 25 {
            String::from_utf16(std::slice::from_raw_parts(value.bstr, 25)).ok()
        } else {
            None
        };
        clear(&mut value);
        check(hr, &format!("IWbemClassObject::Get({property})"))?;
        text
    };
    text.as_deref()
        .and_then(boot_filetime)
        .ok_or_else(|| io::Error::other(format!("missing or invalid WMI {property}")))
}

pub(crate) fn write() -> io::Result<()> {
    let boot_id = registry::boot_id()?;
    let utc = query("Win32_OperatingSystem=@", "LastBootUpTime")?;
    serde_json::to_writer(io::stdout().lock(), &Stamp { boot_id, utc }).map_err(io::Error::from)
}
