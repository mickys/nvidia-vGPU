use super::*;
use std::mem::size_of;

#[repr(C)]
#[derive(Clone, Copy, Default, Deserialize, PartialEq, Serialize)]
struct Luid {
    low: u32,
    high: i32,
}

impl Luid {
    fn bits(self) -> u64 {
        (u64::from(self.high as u32) << 32) | u64::from(self.low)
    }
}

#[repr(C)]
#[derive(Clone, Default, Deserialize, PartialEq, Serialize)]
struct PathSource {
    adapter: Luid,
    id: u32,
    mode_index: u32,
    status: u32,
}

#[repr(C)]
#[derive(Clone, Default, Deserialize, PartialEq, Serialize)]
struct PathTarget {
    adapter: Luid,
    id: u32,
    mode_index: u32,
    technology: u32,
    rotation: u32,
    scaling: u32,
    frequency: [u32; 2],
    scanline_order: u32,
    available: i32,
    status: u32,
}

#[repr(C)]
#[derive(Clone, Default, Deserialize, PartialEq, Serialize)]
struct PathInfo {
    source: PathSource,
    target: PathTarget,
    flags: u32,
}

#[repr(C)]
#[derive(Clone, Default, Deserialize, PartialEq, Serialize)]
struct ModeInfo {
    kind: u32,
    id: u32,
    adapter: Luid,
    // Preserve the complete Win32 tagged union for SetDisplayConfig.
    data: [u64; 6],
}

#[repr(C)]
struct SourceName {
    kind: u32,
    size: u32,
    adapter: Luid,
    id: u32,
    name: [u16; 32],
}

#[repr(C)]
struct TargetName {
    kind: u32,
    size: u32,
    adapter: Luid,
    id: u32,
    flags: u32,
    technology: u32,
    manufacturer: u16,
    product: u16,
    connector: u32,
    friendly_name: [u16; 64],
    device_path: [u16; 128],
}

// DEVMODEW's first union uses the display arm (position, orientation, fixed output).
#[repr(C)]
#[derive(Clone, Deserialize, PartialEq, Serialize)]
pub(super) struct DevMode {
    name: [u16; 32],
    spec_version: u16,
    driver_version: u16,
    size: u16,
    driver_extra: u16,
    fields: u32,
    display_fields: [u32; 4],
    printer_fields: [i16; 5],
    form: [u16; 32],
    log_pixels: u16,
    bits_per_pixel: u32,
    width: u32,
    height: u32,
    flags: u32,
    frequency: u32,
    tail: [u32; 8],
}

const _: () = {
    assert!(size_of::<PathInfo>() == 72);
    assert!(size_of::<ModeInfo>() == 64);
    assert!(size_of::<SourceName>() == 84);
    assert!(size_of::<TargetName>() == 420);
    assert!(size_of::<DevMode>() == 220);
};

#[link(name = "user32")]
unsafe extern "system" {
    fn GetDisplayConfigBufferSizes(flags: u32, paths: *mut u32, modes: *mut u32) -> i32;
    fn QueryDisplayConfig(
        flags: u32,
        path_count: *mut u32,
        paths: *mut PathInfo,
        mode_count: *mut u32,
        modes: *mut ModeInfo,
        topology: *mut u32,
    ) -> i32;
    fn SetDisplayConfig(
        paths: u32,
        path_info: *const PathInfo,
        modes: u32,
        mode_info: *const ModeInfo,
        flags: u32,
    ) -> i32;
    fn DisplayConfigGetDeviceInfo(info: *mut std::ffi::c_void) -> i32;
    fn EnumDisplaySettingsW(device: *const u16, index: u32, mode: *mut DevMode) -> i32;
    fn ChangeDisplaySettingsExW(
        device: *const u16,
        mode: *mut DevMode,
        window: RawHandle,
        flags: u32,
        param: RawHandle,
    ) -> i32;
}

fn status(result: i32) -> io::Result<()> {
    if result == 0 {
        Ok(())
    } else {
        Err(io::Error::from_raw_os_error(result))
    }
}

#[derive(Clone, Deserialize, PartialEq, Serialize)]
pub(super) struct Configuration {
    paths: Vec<PathInfo>,
    modes: Vec<ModeInfo>,
}

impl Configuration {
    pub(super) fn read() -> io::Result<Self> {
        const ONLY_ACTIVE: u32 = 2;
        for _ in 0..5 {
            let (mut path_count, mut mode_count) = (0, 0);
            // SAFETY: both counts point to writable outputs.
            status(unsafe { GetDisplayConfigBufferSizes(ONLY_ACTIVE, &mut path_count, &mut mode_count) })?;
            let mut paths = vec![PathInfo::default(); path_count as usize];
            let mut modes = vec![ModeInfo::default(); mode_count as usize];
            // SAFETY: arrays have the stated lengths. The active-only query does not request a topology ID.
            let result = unsafe {
                QueryDisplayConfig(
                    ONLY_ACTIVE,
                    &mut path_count,
                    paths.as_mut_ptr(),
                    &mut mode_count,
                    modes.as_mut_ptr(),
                    null_mut(),
                )
            };
            if result == 122 {
                continue;
            }
            status(result)?;
            paths.truncate(path_count as usize);
            modes.truncate(mode_count as usize);
            if paths.is_empty() || modes.is_empty() {
                return Err(io::Error::other("active display configuration is empty"));
            }
            return Ok(Self { paths, modes });
        }
        Err(io::Error::other("active display configuration kept changing"))
    }

    pub(super) fn sources(&self, adapter: u64) -> io::Result<Vec<String>> {
        self.paths
            .iter()
            .filter(|path| path.source.adapter.bits() == adapter)
            .map(|path| source_name(&path.source))
            .collect()
    }

    pub(super) fn active_modes(&self) -> io::Result<Vec<(String, DevMode)>> {
        self.paths
            .iter()
            .map(|path| {
                let source = source_name(&path.source)?;
                let mode = DevMode::current(&source)?;
                Ok((source, mode))
            })
            .collect()
    }

    pub(super) fn targets(&self) -> io::Result<Vec<String>> {
        self.paths
            .iter()
            .map(|path| {
                let mut target = TargetName {
                    kind: 2,
                    size: size_of::<TargetName>() as u32,
                    adapter: path.target.adapter,
                    id: path.target.id,
                    flags: 0,
                    technology: 0,
                    manufacturer: 0,
                    product: 0,
                    connector: 0,
                    friendly_name: [0; 64],
                    device_path: [0; 128],
                };
                // SAFETY: the tagged header and trailing fields match DISPLAYCONFIG_TARGET_DEVICE_NAME.
                status(unsafe { DisplayConfigGetDeviceInfo((&raw mut target).cast()) })?;
                Ok(display_name(&target.device_path))
            })
            .collect()
    }

    pub(super) fn restore(self) -> io::Result<()> {
        const APPLY_SUPPLIED: u32 = 0x80 | 0x20;
        // SAFETY: both arrays came from QueryDisplayConfig and remain live through the call.
        status(unsafe {
            SetDisplayConfig(
                self.paths.len() as u32,
                self.paths.as_ptr(),
                self.modes.len() as u32,
                self.modes.as_ptr(),
                APPLY_SUPPLIED,
            )
        })
    }
}

fn source_name(source: &PathSource) -> io::Result<String> {
    let mut name = SourceName {
        kind: 1,
        size: size_of::<SourceName>() as u32,
        adapter: source.adapter,
        id: source.id,
        name: [0; 32],
    };
    // SAFETY: the tagged header and trailing name match DISPLAYCONFIG_SOURCE_DEVICE_NAME.
    status(unsafe { DisplayConfigGetDeviceInfo((&raw mut name).cast()) })?;
    Ok(display_name(&name.name))
}

pub(super) fn set_topology(topology: Topology) -> i32 {
    let flag = match topology {
        Topology::Internal => 1,
        Topology::Clone => 2,
        Topology::Extend => 4,
        Topology::External => 8,
    };
    // SAFETY: topology flags use the Windows database and require no supplied arrays.
    unsafe { SetDisplayConfig(0, null(), 0, null(), 0x80 | flag) }
}

impl DevMode {
    fn read(device: &[u16], index: u32) -> Option<Self> {
        // SAFETY: all fields are integers/arrays with valid zero values.
        let mut mode: Self = unsafe { std::mem::zeroed() };
        mode.size = size_of::<Self>() as u16;
        // SAFETY: callers supply the terminated device name from wide(), and mode has no private tail.
        if unsafe { EnumDisplaySettingsW(device.as_ptr(), index, &mut mode) } == 0 {
            return None;
        }
        Some(mode)
    }

    pub(super) fn current(device: &str) -> io::Result<Self> {
        Self::read(&wide(device), u32::MAX).ok_or_else(|| io::Error::other(format!("no current mode for {device}")))
    }

    pub(super) fn mode(&self) -> Mode {
        Mode {
            resolution: Resolution(self.width, self.height),
            hz: self.frequency,
        }
    }

    pub(super) fn offered(device: &str) -> Vec<Mode> {
        let device = wide(device);
        let mut modes = Vec::new();
        for index in 0.. {
            let Some(mode) = Self::read(&device, index) else { break };
            if mode.bits_per_pixel == 32 && !modes.contains(&mode.mode()) {
                modes.push(mode.mode());
            }
        }
        modes
    }

    pub(super) fn request(&mut self, device: &str, Resolution(width, height): Resolution, test: bool) -> i32 {
        self.width = width;
        self.height = height;
        self.fields = 0x180000;
        self.apply(device, if test { 2 } else { 0 })
    }

    pub(super) fn restore(&mut self, device: &str) -> i32 {
        // Restore the original dimensions, pixel depth, and refresh rate.
        self.fields = 0x5c0000;
        self.apply(device, 0)
    }

    fn apply(&mut self, device: &str, flags: u32) -> i32 {
        self.driver_extra = 0;
        // SAFETY: wide() terminates the name and the sized DEVMODEW has no private tail.
        unsafe { ChangeDisplaySettingsExW(wide(device).as_ptr(), self, null_mut(), flags, null_mut()) }
    }
}
