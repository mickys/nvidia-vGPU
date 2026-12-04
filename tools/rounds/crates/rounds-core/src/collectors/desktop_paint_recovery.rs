//! Offline replay of recover_desktop_paint.py.
use regex::bytes::Regex;
use serde::Serialize;
use std::io::{self, BufRead, Read};
use std::sync::LazyLock;

const MAX_PAIR_BYTES: u64 = 639;
const MAX_FRAMES: u8 = 4;
static CLIENT: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"\Aframe=([1-4]) client_colorref=[0-9A-F]{8} client_guard=[0-9A-F]{8}\r?\n\z")
        .expect("client record pattern")
});
static DESKTOP: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(concat!(
        r"\Aframe=([1-4]) client_xy=-?[0-9]+,-?[0-9]+ screen_xy=-?[0-9]+,-?[0-9]+",
        r" guard_xy=-?[0-9]+,-?[0-9]+ hwnd=[0-9A-Fa-f]+ hit=[0-9A-Fa-f]+",
        r" pid=[0-9]+ observer_pid=[0-9]+ owned=[01] expected_argb=[0-9A-F]{8}",
        r" desktop_colorref=[0-9A-F]{8} desktop_argb=[0-9A-F]{8} desktop_guard=[0-9A-F]{8}",
        r" expected_guard=[0-9A-F]{8} match=[01]\r?\n\z",
    ))
    .expect("desktop record pattern")
});

#[derive(Debug, Serialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum Tail {
    Clean,
    Incomplete,
    Malformed,
}

#[derive(Debug, Serialize, PartialEq, Eq)]
pub struct Frame {
    pub frame: u8,
    pub client: String,
    pub desktop: String,
}

#[derive(Debug, Serialize, PartialEq, Eq)]
pub struct Output {
    pub process_status: i64,
    pub frames: Vec<Frame>,
    pub tail: Tail,
}

impl Output {
    /// Exit status of the recovery CLI, independent of the captured process status.
    pub fn legacy_exit_code(&self) -> u8 {
        u8::from(self.tail == Tail::Malformed)
    }
}

/// Qualification inputs after the guest runner validates custody, identity and inventory.
pub struct Qualification<'a> {
    pub evidence_valid: bool,
    pub watchdog_expired: bool,
    pub task_result: i64,
    pub probe_error: bool,
    pub recovery: Option<&'a Output>,
}

/// Return the legacy guest report's qualification exit code.
pub fn qualification_exit_code(input: Qualification<'_>) -> u8 {
    if !input.evidence_valid {
        return 1;
    }
    if input.watchdog_expired {
        return 124;
    }
    if input.task_result != 0 || input.probe_error {
        return 1;
    }
    match input.recovery {
        Some(output) if output.process_status == 0 => {
            u8::from(output.tail != Tail::Clean || output.frames.len() != usize::from(MAX_FRAMES))
        }
        Some(output) => u8::try_from(output.process_status).unwrap_or(1),
        None => 1,
    }
}

/// Read at most one byte past the 639-byte pair budget before rejecting it.
pub fn collect(mut source: impl BufRead, process_status: i64) -> io::Result<Output> {
    let (frames, tail) = recover(&mut source)?;
    Ok(Output {
        process_status,
        frames,
        tail,
    })
}

fn recover(source: &mut impl BufRead) -> io::Result<(Vec<Frame>, Tail)> {
    let mut frames = Vec::new();
    for frame in 1..=MAX_FRAMES {
        let mut remaining = MAX_PAIR_BYTES;
        let mut pair = [String::new(), String::new()];
        for (index, (pattern, text)) in [&*CLIENT, &*DESKTOP].into_iter().zip(&mut pair).enumerate() {
            let mut record = Vec::new();
            source.take(remaining + 1).read_until(b'\n', &mut record)?;
            if record.len() as u64 > remaining {
                return Ok((frames, Tail::Malformed));
            }
            if record.is_empty() && index == 0 {
                return Ok((frames, Tail::Clean));
            }
            if !record.ends_with(b"\n") {
                return Ok((frames, Tail::Incomplete));
            }
            if !pattern
                .captures(&record)
                .is_some_and(|captures| captures[1] == [b'0' + frame])
            {
                return Ok((frames, Tail::Malformed));
            }
            remaining -= record.len() as u64;
            *text = String::from_utf8(record)
                .expect("matched ASCII record")
                .trim_end_matches(['\r', '\n'])
                .to_owned();
        }
        let [client, desktop] = pair;
        frames.push(Frame { frame, client, desktop });
    }
    let tail = if source.read(&mut [0])? == 0 {
        Tail::Clean
    } else {
        Tail::Malformed
    };
    Ok((frames, tail))
}

#[cfg(test)]
#[path = "desktop_paint_recovery_cases.rs"]
mod cases;
