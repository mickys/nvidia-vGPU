//! Firefox qualification verdict assembly (§§6.9, 9.4.9, 16.8).
//!
//! The dispatcher supplies the verified manifest selection, managed acquisition
//! and native collector adapters. This plan has no diagnostic collector path.

use crate::collectors::visible_canvas::{self, Capture, Checkpoint, Frame, Launch, Page};
use crate::result::Status;
use serde::de::DeserializeOwned;
use sha2::{Digest, Sha256};
use std::time::Instant;

pub const WORKLOAD: &str = "windrivers2/tests/browser/angle.html";

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Attempt {
    pub job: String,
    pub test: String,
    pub attempt: u32,
    pub child: String,
    pub boot: String,
    pub console_session: u32,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum WebGl {
    One = 1,
    Two = 2,
}

/// Inputs from the verified registry selection, leased base and run binding.
pub struct Request<'a> {
    pub attempt: &'a Attempt,
    pub webgl: WebGl,
    pub source_tree: &'a str,
    pub browser_path: &'a str,
    pub browser_sha256: &'a str,
    pub pci_device: u16,
    pub deadline: Instant,
}

/// The inventory describes the original bytes, before any text decoding.
pub struct Evidence {
    pub attempt: Attempt,
    pub size: usize,
    pub sha256: String,
    pub bytes: Vec<u8>,
}

impl Evidence {
    fn verify(&self, attempt: &Attempt, input: &str) -> Result<(), Failure> {
        if self.attempt != *attempt {
            return Err(Failure::new(Status::Invalid, format!("{input}: custody mismatch")));
        }
        if self.size != self.bytes.len()
            || !self
                .sha256
                .eq_ignore_ascii_case(&format!("{:x}", Sha256::digest(&self.bytes)))
        {
            return Err(Failure::new(
                Status::Invalid,
                format!("{input}: evidence size or digest mismatch"),
            ));
        }
        Ok(())
    }

    fn json<T: DeserializeOwned>(&self, input: &str) -> Result<T, Failure> {
        // Decode only after verification, leaving the inventory bytes intact.
        let mut bytes = self.bytes.as_slice();
        let decoded;
        if let [a, b, payload @ ..] = bytes
            && matches!((*a, *b), (0xff, 0xfe) | (0xfe, 0xff))
        {
            let (words, tail) = payload.as_chunks::<2>();
            let endian = if *a == 0xff {
                u16::from_le_bytes
            } else {
                u16::from_be_bytes
            };
            if !tail.is_empty() {
                return Err(Failure::new(Status::Infra, format!("{input}: truncated UTF-16")));
            }
            let utf16: Vec<_> = words.iter().copied().map(endian).collect();
            decoded =
                String::from_utf16(&utf16).map_err(|error| Failure::new(Status::Infra, format!("{input}: {error}")))?;
            bytes = decoded.as_bytes();
        }
        serde_json::from_slice(bytes.strip_prefix(b"\xef\xbb\xbf").unwrap_or(bytes))
            .map_err(|error| Failure::new(Status::Infra, format!("{input}: {error}")))
    }
}

pub struct CheckpointEvidence {
    /// The window/capture projection includes the UIA page record.
    pub observation: Evidence,
    pub png: Evidence,
}

pub struct Acquired<T> {
    pub launch: Evidence,
    pub first: CheckpointEvidence,
    pub complete: CheckpointEvidence,
    pub process_receipt: Evidence,
    pub module_receipt: Evidence,
    /// Receipt digests bound in the verified launch journal and activity capture.
    pub journal_process_sha256: String,
    pub activity_module_sha256: String,
    /// Adapter-owned inputs from the single finalized trace capture. The
    /// acquisition adapter verifies its inventory and binding before return.
    pub trace: T,
}

#[derive(Debug, Eq, PartialEq)]
pub struct Failure {
    pub status: Status,
    pub reason: String,
}

impl Failure {
    pub fn new(status: Status, reason: impl Into<String>) -> Self {
        Self {
            status,
            reason: reason.into(),
        }
    }
}

/// The owner and interval from the same verified UIA projection as the frames.
pub struct Workload<'a> {
    pub owner_pid: u32,
    pub owner_created_utc: &'a str,
    pub start_utc: &'a str,
    pub end_utc: &'a str,
}

/// Boundary for the managed runner and strict collectors. Acquiring runs the
/// managed lifetime, including final wait/stop and trace sealing, and retains
/// partial evidence on error. Collector adapters publish their typed reports.
pub trait Dispatch {
    type Trace;
    type LaunchJudgment;
    type ActivityJudgment;

    fn acquire(&mut self, request: &Request<'_>, workload: &str) -> Result<Acquired<Self::Trace>, Failure>;

    fn launch_boundary(
        &mut self,
        capture: &Self::Trace,
        native_process_receipt: &[u8],
        workload: &Workload<'_>,
    ) -> Result<Self::LaunchJudgment, Failure>;

    fn strict_activity(
        &mut self,
        capture: &Self::Trace,
        launch: &Self::LaunchJudgment,
        native_module_receipt: &[u8],
        workload: &Workload<'_>,
    ) -> Result<Self::ActivityJudgment, Failure>;
}

#[derive(Debug)]
pub struct Judgment<L, A> {
    pub frames: [Frame; 2],
    pub renderer: String,
    pub launch_boundary: L,
    pub strict_activity: A,
}

// angle.html appends the first set of six RGBA samples to the final set.
// Include alpha and check the exact count and order.
const READBACK: [u8; 24] = [
    255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 0, 255, 255, 255, 255, 255, 0, 0, 0, 255,
];

fn check_readback(page: &Page, expected: &[u8], phase: &str) -> Result<(), Failure> {
    let rgba = page
        .actual_rgba
        .as_deref()
        .ok_or_else(|| Failure::new(Status::Infra, format!("{phase}: UIA readback missing")))?;
    if crate::exchange::decode_qga_output(rgba).as_deref().ok() != Some(expected) {
        return Err(Failure::new(Status::Fail, format!("{phase}: wrong RGBA readback")));
    }
    Ok(())
}

fn renderer(first: &Page, complete: &Page, pci_device: u16) -> Result<String, Failure> {
    let renderer = complete.renderer.as_deref().unwrap_or_default();
    // Require the unmasked ANGLE D3D11 renderer and the OSVGPU adapter
    // identity. The strict collector independently proves GPU attribution.
    if first.renderer.as_deref() != Some(renderer)
        || !renderer.starts_with("ANGLE (")
        || !renderer.contains("Direct3D11")
        || !(renderer.contains("Open Source vGPU WDDM Miniport") || renderer.contains(&format!("0x{pci_device:08X}")))
    {
        return Err(Failure::new(Status::Fail, "wrong or inconsistent Firefox renderer"));
    }
    Ok(renderer.to_owned())
}

pub fn execute<D: Dispatch>(
    dispatch: &mut D,
    request: &Request<'_>,
) -> Result<Judgment<D::LaunchJudgment, D::ActivityJudgment>, Failure> {
    let acquired = dispatch.acquire(request, WORKLOAD)?;
    for (name, evidence) in [
        ("launch", &acquired.launch),
        ("frame1 observation", &acquired.first.observation),
        ("frame1 PNG", &acquired.first.png),
        ("complete observation", &acquired.complete.observation),
        ("complete PNG", &acquired.complete.png),
        ("process receipt", &acquired.process_receipt),
        ("module receipt", &acquired.module_receipt),
    ] {
        evidence.verify(request.attempt, name)?;
    }
    if !acquired
        .journal_process_sha256
        .eq_ignore_ascii_case(&acquired.process_receipt.sha256)
        || !acquired
            .activity_module_sha256
            .eq_ignore_ascii_case(&acquired.module_receipt.sha256)
    {
        return Err(Failure::new(
            Status::Invalid,
            "Firefox receipt digest does not match capture",
        ));
    }

    let launch: Launch = acquired.launch.json("launch")?;
    let first: Checkpoint = acquired.first.observation.json("frame1")?;
    let complete: Checkpoint = acquired.complete.observation.json("complete")?;
    if launch.webgl != request.webgl as u8 {
        return Err(Failure::new(
            Status::Invalid,
            "launch WebGL mode does not match manifest",
        ));
    }
    for (name, checkpoint, evidence) in [
        ("frame1", &first, &acquired.first.png),
        ("complete", &complete, &acquired.complete.png),
    ] {
        if !checkpoint.matches_launch(&launch) {
            return Err(Failure::new(
                Status::Invalid,
                format!("{name}: page does not match launch"),
            ));
        }
        if !checkpoint
            .matches_window_owner(&launch)
            .map_err(|reason| Failure::new(Status::Infra, format!("{name}: {reason}")))?
        {
            return Err(Failure::new(
                Status::Invalid,
                format!("{name}: window or owner lifetime does not match launch"),
            ));
        }
        if !checkpoint.sha256.eq_ignore_ascii_case(&evidence.sha256) {
            return Err(Failure::new(
                Status::Invalid,
                format!("{name}: PNG does not match checkpoint"),
            ));
        }
    }

    let frames = visible_canvas::collect(
        &launch,
        Capture {
            checkpoint: &first,
            png: &acquired.first.png.bytes,
        },
        Capture {
            checkpoint: &complete,
            png: &acquired.complete.png.bytes,
        },
    )
    .map_err(|reason| Failure::new(Status::Fail, reason))?;
    check_readback(&first.page, &READBACK, "frame1")?;
    check_readback(&complete.page, &READBACK.repeat(2), "complete")?;
    let renderer = renderer(&first.page, &complete.page, request.pci_device)?;
    let workload = Workload {
        owner_pid: launch.owner_pid,
        owner_created_utc: &launch.owner_created_utc,
        start_utc: &complete.page.start_utc,
        end_utc: complete
            .page
            .end_utc
            .as_deref()
            .ok_or_else(|| Failure::new(Status::Infra, "complete: UIA workload end missing"))?,
    };

    let launch_boundary = dispatch.launch_boundary(&acquired.trace, &acquired.process_receipt.bytes, &workload)?;
    let strict_activity = dispatch.strict_activity(
        &acquired.trace,
        &launch_boundary,
        &acquired.module_receipt.bytes,
        &workload,
    )?;
    Ok(Judgment {
        frames,
        renderer,
        launch_boundary,
        strict_activity,
    })
}

#[cfg(test)]
mod tests;
