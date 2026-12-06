use rounds_core::state::State;
use serde_json::json;
use std::collections::BTreeMap;
use std::ffi::OsStr;
use std::fs;
use std::io;
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Output, Stdio};
use std::sync::{Arc, LazyLock, Mutex, Weak};
use std::time::{Duration, Instant};

static DAEMONS: LazyLock<Mutex<BTreeMap<PathBuf, Weak<Daemon>>>> = LazyLock::new(Mutex::default);

pub struct Daemon(Mutex<Child>);

impl Drop for Daemon {
    fn drop(&mut self) {
        let child = self.0.get_mut().unwrap();
        let _ = child.kill();
        let _ = child.wait();
    }
}

pub trait ServeFixture {
    fn serve_session(&mut self) -> io::Result<Option<Arc<Daemon>>>;
    fn serve_output(&mut self) -> io::Result<Output>;
}

impl ServeFixture for Command {
    fn serve_session(&mut self) -> io::Result<Option<Arc<Daemon>>> {
        let Some((root, role, subject)) = fixture_caller(self) else {
            return Ok(None);
        };
        let state = State::open(&root)?;
        let token = rounds_core::sha256(format!("{}:{role}:{subject}", std::process::id()).as_bytes())?;
        let digest = rounds_core::sha256(token.as_bytes())?;
        let path = format!("state/tokens/{digest}.json");
        let mut daemons = DAEMONS.lock().unwrap();
        if !state.path(&path)?.exists() {
            state.json(
                &path,
                &json!({"role": role, "subject": subject, "issued_utc": "2000-01-01T00:00:00Z",
                    "expires_utc": "9999-01-01T00:00:00Z"}),
            )?;
            fs::set_permissions(state.path(&path)?, fs::Permissions::from_mode(0o600))?;
        }
        let daemon = if let Some(daemon) = daemons.get(&root).and_then(Weak::upgrade) {
            daemon
        } else {
            let socket = state.path("state/rounds.sock")?;
            let old = fs::symlink_metadata(&socket).ok();
            let mut command = Command::new(self.get_program());
            command.args(["--root"]).arg(&root).arg("serve");
            if let Some(cwd) = self.get_current_dir() {
                command.current_dir(cwd);
            }
            for (key, value) in self.get_envs() {
                if let Some(value) = value {
                    command.env(key, value);
                } else {
                    command.env_remove(key);
                }
            }
            let mut child = command.stdin(Stdio::null()).stdout(Stdio::null()).spawn()?;
            let deadline = Instant::now() + Duration::from_secs(10);
            use std::os::unix::fs::MetadataExt;
            while !fs::metadata(&socket).is_ok_and(|new| {
                old.as_ref()
                    .is_none_or(|old| (new.ino(), new.ctime_nsec()) != (old.ino(), old.ctime_nsec()))
            }) {
                if child.try_wait()?.is_some() || Instant::now() >= deadline {
                    let _ = child.kill();
                    let _ = child.wait();
                    return Err(io::Error::other("fixture scheduler did not bind"));
                }
                std::thread::sleep(Duration::from_millis(10));
            }
            let daemon = Arc::new(Daemon(Mutex::new(child)));
            daemons.insert(root, Arc::downgrade(&daemon));
            daemon
        };
        drop(daemons);
        self.env("ROUNDS_TOKEN", token);
        Ok(Some(daemon))
    }

    fn serve_output(&mut self) -> io::Result<Output> {
        let _daemon = self.serve_session()?;
        self.output()
    }
}

fn fixture_caller(command: &Command) -> Option<(PathBuf, String, String)> {
    let get = |name| {
        command
            .get_envs()
            .find(|(key, _)| *key == OsStr::new(name))
            .and_then(|(_, value)| value)
    };
    let role = get("ROUNDS_ROLE")?.to_str()?.to_owned();
    let subject = get("ROUNDS_AGENT")
        .and_then(OsStr::to_str)
        .unwrap_or_default()
        .to_owned();
    let args = command.get_args().collect::<Vec<_>>();
    let root = args
        .windows(2)
        .find(|pair| pair[0] == "--root")
        .map(|pair| PathBuf::from(pair[1]))
        .or_else(|| get("ROUNDS_ROOT").map(PathBuf::from))
        .or_else(|| {
            let installation = Path::new(command.get_program()).parent()?.parent()?;
            (installation.file_name()? == "tool")
                .then(|| installation.parent()?.parent())
                .flatten()
                .map(PathBuf::from)
        })?;
    Some((root, role, subject))
}
