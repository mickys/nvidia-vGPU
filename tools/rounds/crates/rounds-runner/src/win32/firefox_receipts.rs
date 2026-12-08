use super::*;
use crate::catalog_member::{member_tag, verify_member};
use rounds_core::runner_session::ErrorCode;
use std::io::Seek;

#[link(name = "kernel32")]
unsafe extern "system" {
    fn QueryDosDeviceW(device: *const u16, target: *mut u16, length: u32) -> u32;
    fn GetFinalPathNameByHandleW(file: RawHandle, path: *mut u16, len: u32, flags: u32) -> u32;
    fn LoadLibraryExW(name: *const u16, file: RawHandle, flags: u32) -> RawHandle;
    fn GetProcAddress(module: RawHandle, name: *const u8) -> *mut c_void;
    fn FreeLibrary(module: RawHandle) -> i32;
}

pub(super) fn drive_mapping() -> io::Result<std::collections::BTreeMap<String, String>> {
    let mut mapping = std::collections::BTreeMap::new();
    let mut target = vec![0u16; 32768];
    for drive in b'A'..=b'Z' {
        let name = [u16::from(drive), b':' as u16, 0];
        // SAFETY: the DOS name is terminated and target provides the stated writable capacity.
        let len = unsafe { QueryDosDeviceW(name.as_ptr(), target.as_mut_ptr(), target.len() as u32) };
        if len == 0 {
            let error = io::Error::last_os_error();
            if matches!(error.raw_os_error(), Some(2 | 3)) {
                continue;
            }
            return Err(error);
        }
        let first = target[..len as usize]
            .split(|unit| *unit == 0)
            .next()
            .unwrap_or_default();
        let device = String::from_utf16(first).map_err(io::Error::other)?;
        if device.to_ascii_lowercase().starts_with(r"\device\") {
            mapping.insert(format!("{}:", char::from(drive)), device);
        }
    }
    Ok(mapping)
}

pub(super) fn nt_path(file: &File) -> io::Result<String> {
    let mut path = vec![0; 32768];
    // SAFETY: the file and writable buffer remain live; VOLUME_NAME_NT resolves this handle's volume.
    let len = unsafe { GetFinalPathNameByHandleW(file.as_raw_handle(), path.as_mut_ptr(), path.len() as u32, 2) };
    if len == 0 || len as usize >= path.len() {
        return Err(io::Error::last_os_error());
    }
    String::from_utf16(&path[..len as usize]).map_err(io::Error::other)
}

struct Dll(RawHandle);
impl Drop for Dll {
    fn drop(&mut self) {
        // SAFETY: the handle came from a successful LoadLibraryExW and has one owner.
        unsafe { FreeLibrary(self.0) };
    }
}

impl Dll {
    fn symbol(&self, name: &'static [u8]) -> io::Result<*mut c_void> {
        // SAFETY: the library is live and names passed by the callers are NUL-terminated.
        let symbol = unsafe { GetProcAddress(self.0, name.as_ptr()) };
        if symbol.is_null() {
            Err(io::Error::last_os_error())
        } else {
            Ok(symbol)
        }
    }
}

#[repr(C)]
struct CatalogInfo {
    size: u32,
    version: u32,
    catalog: *const u16,
    tag: *const u16,
    member: *const u16,
    file: RawHandle,
    hash: *const u8,
    hash_len: u32,
    context: *const c_void,
    admin: RawHandle,
}

#[repr(C)]
struct TrustData {
    size: u32,
    policy: *mut c_void,
    sip: *mut c_void,
    ui: u32,
    revocation: u32,
    choice: u32,
    catalog: *const CatalogInfo,
    action: u32,
    state: RawHandle,
    url: *const u16,
    flags: u32,
    context: u32,
    signature: *const c_void,
}

#[repr(C)]
struct CertificateContext {
    encoding: u32,
    encoded: *const u8,
    encoded_len: u32,
}

#[repr(C)]
struct ProviderCertificate {
    size: u32,
    certificate: *const CertificateContext,
}

#[repr(C)]
struct ProviderSigner {
    size: u32,
    verified_at: [u32; 2],
    certificate_count: u32,
    certificates: *const ProviderCertificate,
}

/// Check membership and signature in the exact pinned catalog, not in any
/// catalog Windows happens to have installed for this member.
pub(super) fn verify_catalog(
    catalog_file: &Path,
    member_path: &Path,
    member_file: &File,
) -> Result<(u32, Option<String>), Failure> {
    let name = wide("wintrust.dll");
    // SAFETY: fixed system DLL name and LOAD_LIBRARY_SEARCH_SYSTEM32; no ambient DLL search.
    let module = unsafe { LoadLibraryExW(name.as_ptr(), null_mut(), 0x800) };
    if module.is_null() {
        return Err(io::Error::last_os_error().into());
    }
    let dll = Dll(module);
    type Acquire = unsafe extern "system" fn(*mut RawHandle, *const c_void, *const u16, *const c_void, u32) -> i32;
    type Release = unsafe extern "system" fn(RawHandle, u32) -> i32;
    type Calculate = unsafe extern "system" fn(RawHandle, RawHandle, *mut u32, *mut u8, u32) -> i32;
    type Verify = unsafe extern "system" fn(RawHandle, *const [u32; 4], *mut TrustData) -> i32;
    type Provider = unsafe extern "system" fn(RawHandle) -> *const c_void;
    type Signer = unsafe extern "system" fn(*const c_void, u32, i32, u32) -> *const ProviderSigner;
    // SAFETY: the two fixed trust-provider exports have the declared Win32 ABI.
    let (provider, signer) = unsafe {
        (
            std::mem::transmute::<*mut c_void, Provider>(dll.symbol(b"WTHelperProvDataFromStateData\0")?),
            std::mem::transmute::<*mut c_void, Signer>(dll.symbol(b"WTHelperGetProvSignerFromChain\0")?),
        )
    };
    // SAFETY: these four fixed exports have the Win32 ABI and signatures above.
    let (acquire, release, calculate, verify) = unsafe {
        (
            std::mem::transmute::<*mut c_void, Acquire>(dll.symbol(b"CryptCATAdminAcquireContext2\0")?),
            std::mem::transmute::<*mut c_void, Release>(dll.symbol(b"CryptCATAdminReleaseContext\0")?),
            std::mem::transmute::<*mut c_void, Calculate>(dll.symbol(b"CryptCATAdminCalcHashFromFileHandle2\0")?),
            std::mem::transmute::<*mut c_void, Verify>(dll.symbol(b"WinVerifyTrust\0")?),
        )
    };
    verify_member(|algorithm, expected_size| {
        let algorithm = wide(algorithm);
        let mut admin = null_mut();
        // SAFETY: writable handle storage and a live algorithm string; optional inputs are null.
        checked(unsafe { acquire(&mut admin, null(), algorithm.as_ptr(), null(), 0) })?;
        struct Admin(RawHandle, Release);
        impl Drop for Admin {
            fn drop(&mut self) {
                // SAFETY: this is the live catalog admin context acquired above.
                unsafe { (self.1)(self.0, 0) };
            }
        }
        let admin = Admin(admin, release);
        let mut hash = [0u8; 32];
        let mut len = expected_size;
        let mut member_file = member_file;
        member_file.rewind()?;
        // SAFETY: valid catalog context, open member file and writable buffer of at least the requested size.
        checked(unsafe { calculate(admin.0, member_file.as_raw_handle(), &mut len, hash.as_mut_ptr(), 0) })?;
        if len != expected_size {
            return Err(Failure::new(
                ErrorCode::ToolFailed,
                "unexpected catalog member hash length",
            ));
        }
        let tag = member_tag(&hash[..len as usize]);
        let catalog_path = wide(&catalog_file.to_string_lossy());
        let member = wide(&member_path.to_string_lossy());
        let info = CatalogInfo {
            size: std::mem::size_of::<CatalogInfo>() as u32,
            version: 0,
            catalog: catalog_path.as_ptr(),
            tag: tag.as_ptr(),
            member: member.as_ptr(),
            file: member_file.as_raw_handle(),
            hash: hash.as_ptr(),
            hash_len: len,
            context: null(),
            admin: admin.0,
        };
        let mut data = TrustData {
            size: std::mem::size_of::<TrustData>() as u32,
            policy: null_mut(),
            sip: null_mut(),
            ui: 2,
            revocation: 0,
            choice: 2,
            catalog: &info,
            action: 1,
            state: null_mut(),
            url: null(),
            flags: 0x1000,
            context: 0,
            signature: null(),
        };
        // WINTRUST_ACTION_GENERIC_VERIFY_V2 checks Authenticode for the UMD.
        // DRIVER_ACTION_VERIFY adds WHQL driver policy.
        let policy = [0x00aac56b, 0x11d0cd44, 0xc000c28c, 0xee95c24f];
        let window = (-1isize) as RawHandle;
        member_file.rewind()?;
        // SAFETY: trust structures, paths and borrowed handles are live throughout this no-UI call.
        let status = unsafe { verify(window, &policy, &mut data) } as u32;
        let fingerprint = (|| {
            // Preserve the leaf for a root-only policy error. Other errors may
            // indicate invalid membership or a bad signature.
            if !matches!(status, 0 | 0x800B_0109 | 0x800B_010D) || data.state.is_null() {
                return Ok(None);
            }
            // SAFETY: provider data and its signer chain belong to the still-open verification state.
            let information = unsafe { provider(data.state) };
            if information.is_null() {
                return Ok(None);
            }
            // SAFETY: index zero selects the primary signer in the live provider state.
            let Some(signer) = (unsafe { signer(information, 0, 0, 0).as_ref() }) else {
                return Ok(None);
            };
            if signer.certificate_count == 0 {
                return Ok(None);
            }
            // SAFETY: the provider owns at least one certificate and all referenced storage until close.
            let certificate = unsafe { signer.certificates.as_ref().and_then(|row| row.certificate.as_ref()) };
            let Some(certificate) = certificate.filter(|cert| !cert.encoded.is_null() && cert.encoded_len != 0) else {
                return Ok(None);
            };
            // SAFETY: the certificate context supplies its exact encoded byte range.
            let encoded = unsafe { std::slice::from_raw_parts(certificate.encoded, certificate.encoded_len as usize) };
            rounds_core::sha256(encoded).map(Some)
        })();
        if !data.state.is_null() {
            data.action = 2;
            // SAFETY: close the verification state once, using the same parameters.
            unsafe { verify(window, &policy, &mut data) };
        }
        Ok((status, fingerprint?))
    })
}
