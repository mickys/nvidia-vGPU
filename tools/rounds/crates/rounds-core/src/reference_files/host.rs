use super::{OutputFile, inspect, invalid, valid_component};
use crate::runner_client::{Client, Transfers};
use crate::runner_session::WorkVolume;
use serde_json::{Value, json};
use std::collections::{BTreeMap, BTreeSet};
use std::fs::{self, File};
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

const RUNNER: &str = r"C:\ProgramData\rounds\bin\rounds-runner.exe";
const RUNNER_CWD: &str = r"C:\ProgramData\rounds\bin";
const FILE_LIMIT: u64 = 2 * 1024 * 1024 * 1024;

/// Per-test paths for a single job. Preparing an existing leaf fails so a
/// retried launch cannot silently consume stale files.
pub struct GuestOutputs {
    reference_out: String,
    test_out: String,
    reference_input: String,
}

impl GuestOutputs {
    pub fn new(volume: &WorkVolume, job: &str, test: &str) -> io::Result<Self> {
        if crate::result::job_id_kind(job) != Some("run") || !valid_component(test) {
            return Err(invalid("invalid reference output job or test"));
        }
        let root = match volume {
            WorkVolume::W => r"W:\rounds",
            WorkVolume::C => r"C:\ProgramData\rounds\work",
        };
        let base = format!(r"{root}\tests\{job}\{test}");
        Ok(Self {
            reference_out: format!(r"{base}\out\reference"),
            test_out: format!(r"{base}\out\test"),
            reference_input: format!(r"{base}\reference"),
        })
    }

    pub fn prepare_reference(
        &self,
        client: &mut Client<impl Read + Write>,
        deadline: Instant,
    ) -> io::Result<BTreeMap<String, String>> {
        helper(client, "--create-output-dir", &self.reference_out, deadline)?;
        Ok(BTreeMap::from([("ROUNDS_OUT_DIR".into(), self.reference_out.clone())]))
    }

    /// Download into a new directory under job scratch. Pass this directory
    /// as the files input to reference_cache::publish after judging the capture.
    pub fn collect(
        &self,
        client: &mut Client<impl Read + Write>,
        destination: &Path,
        deadline: Instant,
    ) -> io::Result<()> {
        let listing = helper(client, "--list-output-files", &self.reference_out, deadline)?;
        let files: Vec<OutputFile> = serde_json::from_slice(&listing)?;
        let mut seen = BTreeSet::new();
        fs::create_dir(destination)?;
        for file in files {
            if file.components.is_empty()
                || file.components.iter().any(|name| !valid_component(name))
                || !seen.insert(file.components.join("\\"))
                || file.bytes > FILE_LIMIT
            {
                return Err(invalid("invalid reference output listing"));
            }
            let relative: PathBuf = file.components.iter().collect();
            let local = destination.join(relative);
            fs::create_dir_all(local.parent().expect("reference file parent"))?;
            let mut output = File::create_new(local)?;
            let guest = format!(r"{}\{}", self.reference_out, file.components.join("\\"));
            call(
                client,
                "get",
                json!({"guest_path":guest,"max_bytes":file.bytes}),
                Transfers {
                    payload: Some(&mut output),
                    ..Transfers::default()
                },
                deadline,
            )?;
            if output.metadata()?.len() != file.bytes {
                return Err(invalid("reference file size changed during collection"));
            }
        }
        Ok(())
    }

    /// Accept the files directory from a collected capture or cache entry.
    /// The environment is returned only after all reference files are restored.
    pub fn prepare_test(
        &self,
        client: &mut Client<impl Read + Write>,
        files: Option<&Path>,
        deadline: Instant,
    ) -> io::Result<BTreeMap<String, String>> {
        helper(client, "--create-output-dir", &self.test_out, deadline)?;
        let mut env = BTreeMap::from([("ROUNDS_OUT_DIR".into(), self.test_out.clone())]);
        if let Some(root) = files {
            let files = inspect(root)?;
            if !files.is_empty() {
                helper(client, "--create-output-dir", &self.reference_input, deadline)?;
                for file in files {
                    let relative: PathBuf = file.components.iter().collect();
                    let mut input = File::open(root.join(relative))?;
                    let digest = crate::sha256(&input)?;
                    use std::io::Seek;
                    input.rewind()?;
                    let guest = format!(r"{}\{}", self.reference_input, file.components.join("\\"));
                    call(
                        client,
                        "put",
                        json!({"guest_path":guest,"bytes":file.bytes,"sha256":digest}),
                        Transfers {
                            upload: Some(&mut input),
                            ..Transfers::default()
                        },
                        deadline,
                    )?;
                }
                env.insert("ROUNDS_REFERENCE_DIR".into(), self.reference_input.clone());
            }
        }
        Ok(env)
    }
}

fn helper(client: &mut Client<impl Read + Write>, mode: &str, path: &str, deadline: Instant) -> io::Result<Vec<u8>> {
    let mut stdout = Vec::new();
    let mut stderr = Vec::new();
    let result = call(
        client,
        "exec",
        json!({"path":RUNNER,"args":[mode,path],"env":{},"cwd":RUNNER_CWD,"session":"system","stdin":null}),
        Transfers {
            stdout: Some(&mut stdout),
            stderr: Some(&mut stderr),
            ..Transfers::default()
        },
        deadline,
    )?;
    if result["exit_code"] != 0 || result["stdout_truncated"] != false || result["stderr_truncated"] != false {
        return Err(io::Error::other(format!(
            "{mode} failed: {}",
            String::from_utf8_lossy(&stderr)
        )));
    }
    Ok(stdout)
}

fn call(
    client: &mut Client<impl Read + Write>,
    op: &str,
    args: Value,
    transfers: Transfers<'_>,
    deadline: Instant,
) -> io::Result<Value> {
    let remaining = deadline.saturating_duration_since(Instant::now());
    if remaining.is_zero() {
        return Err(io::Error::new(
            io::ErrorKind::TimedOut,
            "reference transfer deadline expired",
        ));
    }
    let timeout = remaining.min(Duration::from_secs(120)).as_millis().max(1) as u64;
    client
        .call_bounded(op, args, timeout, deadline, transfers)?
        .map_err(|error| io::Error::other(format!("{op}: {:?}: {}", error.code, error.message)))
}

#[cfg(test)]
mod tests;
