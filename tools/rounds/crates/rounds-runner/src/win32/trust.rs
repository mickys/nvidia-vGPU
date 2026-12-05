use super::*;

#[link(name = "kernel32")]
unsafe extern "system" {
    fn LoadLibraryExW(name: *const u16, file: RawHandle, flags: u32) -> RawHandle;
    fn GetProcAddress(module: RawHandle, name: *const u8) -> *mut c_void;
    fn FreeLibrary(module: RawHandle) -> i32;
}

pub(super) struct SystemLibrary(RawHandle);

impl SystemLibrary {
    pub(super) fn load(name: &str) -> io::Result<Self> {
        // SAFETY: name is terminated and the search is restricted to System32.
        let module = unsafe { LoadLibraryExW(wide(name).as_ptr(), null_mut(), 0x800) };
        if module.is_null() {
            Err(io::Error::last_os_error())
        } else {
            Ok(Self(module))
        }
    }

    pub(super) fn symbol(&self, name: &std::ffi::CStr) -> io::Result<*mut c_void> {
        // SAFETY: the library is live and name is terminated.
        let address = unsafe { GetProcAddress(self.0, name.as_ptr().cast()) };
        if address.is_null() {
            Err(io::Error::last_os_error())
        } else {
            Ok(address)
        }
    }
}

impl Drop for SystemLibrary {
    fn drop(&mut self) {
        // SAFETY: this wrapper owns one reference to the library.
        unsafe { FreeLibrary(self.0) };
    }
}

#[repr(C)]
struct TrustFile {
    size: u32,
    path: *const u16,
    file: RawHandle,
    subject: *const c_void,
}

#[repr(C)]
struct TrustData {
    size: u32,
    policy: *mut c_void,
    sip: *mut c_void,
    ui: u32,
    revocation: u32,
    choice: u32,
    file: *const TrustFile,
    action: u32,
    state: RawHandle,
    reference: *mut u16,
    flags: u32,
    context: u32,
    settings: *mut c_void,
}

#[repr(C)]
struct SignerPrefix {
    size: u32,
    timestamp: [u32; 2],
    cert_count: u32,
    chain: *const CertPrefix,
}

#[repr(C)]
struct CertPrefix {
    size: u32,
    context: *const c_void,
}

#[repr(C)]
pub(super) struct Guid(pub u32, pub u16, pub u16, pub [u8; 8]);

pub(super) fn signature(path: &Path, file: &File) -> io::Result<(bool, Option<String>)> {
    use std::os::windows::ffi::OsStrExt;
    let trust = SystemLibrary::load("wintrust.dll")?;
    let crypto = SystemLibrary::load("crypt32.dll")?;
    // SAFETY: each symbol is resolved in its owning System32 DLL with its documented ABI.
    let (verify, provider, signer, cert_name) = unsafe {
        (
            std::mem::transmute::<*mut c_void, unsafe extern "system" fn(RawHandle, *const Guid, *mut TrustData) -> i32>(
                trust.symbol(c"WinVerifyTrust")?,
            ),
            std::mem::transmute::<*mut c_void, unsafe extern "system" fn(RawHandle) -> *const c_void>(
                trust.symbol(c"WTHelperProvDataFromStateData")?,
            ),
            std::mem::transmute::<
                *mut c_void,
                unsafe extern "system" fn(*const c_void, u32, i32, u32) -> *const SignerPrefix,
            >(trust.symbol(c"WTHelperGetProvSignerFromChain")?),
            std::mem::transmute::<
                *mut c_void,
                unsafe extern "system" fn(*const c_void, u32, u32, *const c_void, *mut u16, u32) -> u32,
            >(crypto.symbol(c"CertGetNameStringW")?),
        )
    };
    let path: Vec<u16> = path.as_os_str().encode_wide().chain([0]).collect();
    let subject = TrustFile {
        size: std::mem::size_of::<TrustFile>() as u32,
        path: path.as_ptr(),
        file: file.as_raw_handle(),
        subject: null(),
    };
    let mut data = TrustData {
        size: std::mem::size_of::<TrustData>() as u32,
        policy: null_mut(),
        sip: null_mut(),
        ui: 2,
        revocation: 0,
        choice: 1,
        file: &subject,
        action: 1,
        state: null_mut(),
        reference: null_mut(),
        flags: 0x1000,
        context: 0,
        settings: null_mut(),
    };
    let policy = Guid(
        0x00aac56b,
        0xcd44,
        0x11d0,
        [0x8c, 0xc2, 0, 0xc0, 0x4f, 0xc2, 0x95, 0xee],
    );
    // SAFETY: all trust inputs remain live through verification and state close.
    let valid = unsafe { verify(-1isize as RawHandle, &policy, &mut data) } == 0;
    let name = (|| {
        if data.state.is_null() {
            return None;
        }
        // SAFETY: provider and signer memory belong to the still-open trust state.
        let provider = unsafe { provider(data.state) };
        if provider.is_null() {
            return None;
        }
        // SAFETY: provider is live and index zero selects the primary signer.
        let signer = unsafe { signer(provider, 0, 0, 0).as_ref()? };
        if signer.cert_count == 0 {
            return None;
        }
        // SAFETY: a nonempty certificate chain has a live first entry.
        let cert = unsafe { signer.chain.as_ref()?.context };
        let mut name = [0; 512];
        // SAFETY: certificate context is live and name has the specified capacity.
        let len = unsafe {
            cert_name(
                cert,
                3,
                0,
                c"2.5.4.3".as_ptr().cast(),
                name.as_mut_ptr(),
                name.len() as u32,
            )
        };
        (len > 1 && len as usize <= name.len()).then(|| String::from_utf16_lossy(&name[..len as usize - 1]))
    })();
    data.action = 2;
    // SAFETY: the verification state and its original inputs are still live.
    unsafe { verify(-1isize as RawHandle, &policy, &mut data) };
    Ok((valid, name))
}
