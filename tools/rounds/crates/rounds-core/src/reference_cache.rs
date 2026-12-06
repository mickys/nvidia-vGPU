//! Microsoft software reference capture identity and storage (DESIGN §§2.2, 6.9).

use crate::manifests::{Reference, Session};
use crate::state::{Event, Op, State, invalid};
use serde::{Deserialize, Serialize};
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::time::Duration;

#[derive(Clone, Copy)]
pub struct KeyInput<'a> {
    pub binary_sha256: &'a str,
    pub argv: &'a [String],
    pub windows_build: [u32; 4],
    pub kind: Reference,
    pub description: &'a str,
    pub vendor_id: u16,
    pub device_id: u16,
    pub session: Session,
}

/// Returns the lowercase digest and the canonical UTF-8 key text.
pub fn key(input: KeyInput<'_>) -> io::Result<(String, String)> {
    crate::build::artifact_lock(input.binary_sha256)?;
    if input.description.contains(['\r', '\n']) {
        return Err(invalid("reference device description must be one line"));
    }
    let kind = match input.kind {
        Reference::Warp => "warp",
        Reference::BasicRender => "basic-render",
        Reference::None => return Err(invalid("a reference key requires a reference kind")),
    };
    let session = match input.session {
        Session::System => "system",
        Session::Interactive => "interactive",
    };
    let [major, minor, build, ubr] = input.windows_build;
    let text = format!(
        "rounds-reference-key v1\ntest-binary {}\nargs {}\nwindows-build {major}.{minor}.{build}.{ubr}\n\
         reference {kind}\ndevice {}|{:04x}|{:04x}\nsession {session}\n",
        input.binary_sha256,
        serde_json::to_string(input.argv)?,
        input.description,
        input.vendor_id,
        input.device_id,
    );
    Ok((crate::sha256(text.as_bytes())?, text))
}

#[derive(Debug, Deserialize, Eq, PartialEq, Serialize)]
pub struct Capture {
    pub stdout: Vec<u8>,
    pub stderr: Vec<u8>,
    pub exit_code: i32,
}

/// A published capture and its output directory. The caller must retain the
/// key through the job's result so GC can follow the reference.
#[derive(Debug)]
pub struct Entry {
    pub capture: Capture,
    pub files: PathBuf,
}

fn entry_path(state: &State, key: &str) -> io::Result<PathBuf> {
    crate::build::artifact_lock(key)?;
    state.path(format!("artifacts/references/{key}"))
}

pub(crate) fn read_entry(state: &State, path: &Path) -> io::Result<Entry> {
    let capture = serde_json::from_slice(&fs::read(state.path(path.join("capture.json"))?)?)?;
    let files = state.path(path.join("files"))?;
    if !fs::metadata(&files)?.is_dir() {
        return Err(invalid("reference capture files must be a directory"));
    }
    Ok(Entry { capture, files })
}

pub fn lookup(state: &State, key: &str) -> io::Result<Option<Entry>> {
    let path = entry_path(state, key)?;
    if !path.try_exists()? {
        return Ok(None);
    }
    read_entry(state, &path).map(Some)
}

/// Publish a capture already accepted by the reference verdict. Input files
/// come from a job-private directory under tmp, or are absent for empty output.
/// A competing publisher uses the existing capture.
pub fn publish(state: &State, key: &str, job: &str, capture: &Capture, files: Option<&Path>) -> io::Result<Entry> {
    publish_entry(state, key, job, |partial| {
        state.json(partial.join("capture.json"), capture)?;
        let destination = partial.join("files");
        match files {
            Some(source) => copy_files(&state.path(source)?, &destination),
            None => fs::create_dir(destination),
        }
    })
}

fn publish_entry(
    state: &State,
    key: &str,
    job: &str,
    stage: impl FnOnce(&Path) -> io::Result<()>,
) -> io::Result<Entry> {
    if crate::job::job_id_kind(job).is_none() {
        return Err(invalid("invalid reference publisher job ID"));
    }
    let destination = entry_path(state, key)?;
    let lock = state.lock(&crate::build::artifact_lock(key)?, Duration::from_secs(30))?;
    if destination.try_exists()? {
        let entry = read_entry(state, &destination)?;
        // A retry can find the complete directory after a crash between
        // rename and the Created record.
        let mut ledger = state.ledger()?;
        let mut event = Event::path("reference", key, &destination);
        if ledger.current(&event).is_some_and(|last| last.op == Op::Intent) {
            event.bytes = Some(crate::job::directory_size(&destination)?);
            ledger.record(&mut event, Op::Created)?;
        }
        return Ok(entry);
    }

    fs::create_dir_all(state.path("artifacts/references")?)?;
    let partial = state.path(format!("artifacts/references/{key}.partial.{job}"))?;
    let mut staged = Event::path("artifact-partial", &format!("{key}.{job}"), &partial);
    state.ledger()?.record(&mut staged, Op::Intent)?;

    let result = (|| {
        state.remove(&partial)?;
        fs::create_dir(&partial)?;
        stage(&partial)?;
        crate::job::checkpoint("reference-staged");
        let bytes = crate::job::directory_size(&partial)?;
        let mut event = Event::path("reference", key, &destination);
        state.ledger()?.record(&mut event, Op::Intent)?;
        state.publish(&partial, &destination, &lock)?;
        crate::job::checkpoint("reference-published");
        event.bytes = Some(bytes);
        let mut ledger = state.ledger()?;
        ledger.record(&mut event, Op::Created)?;
        ledger.record(&mut staged, Op::Removed)?;
        read_entry(state, &destination)
    })();
    if result.is_err() {
        state.remove(&partial)?;
        state.ledger()?.record(&mut staged, Op::Failed)?;
    }
    result
}

fn copy_files(source: &Path, destination: &Path) -> io::Result<()> {
    fs::create_dir(destination)?;
    for item in fs::read_dir(source)? {
        let item = item?;
        let target = destination.join(item.file_name());
        let kind = item.file_type()?;
        if kind.is_dir() {
            copy_files(&item.path(), &target)?;
        } else if kind.is_file() {
            fs::copy(item.path(), target)?;
        } else {
            return Err(invalid("reference output must contain regular files and directories"));
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests;
