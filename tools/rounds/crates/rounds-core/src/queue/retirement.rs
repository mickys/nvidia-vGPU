use crate::state::State;
use std::io;
use std::os::linux::net::SocketAddrExt;
use std::os::unix::fs::MetadataExt;
use std::os::unix::net::{SocketAddr, UnixDatagram};
use std::time::Duration;

/// An advisory wake-up for an active job waiting for Edi capacity. The socket
/// lives in the Linux abstract namespace and disappears when its owner closes it.
pub struct JobRetirement(UnixDatagram);

fn address(scope: &str, job: &str) -> io::Result<SocketAddr> {
    SocketAddr::from_abstract_name(format!("rounds-retired-{scope}-{job}"))
}

fn scope(state: &State) -> io::Result<String> {
    let dir = state.path("jobs")?.metadata()?;
    Ok(format!("{:x}-{:x}", dir.dev(), dir.ino()))
}

impl JobRetirement {
    pub fn watch(state: &State, job: &str) -> io::Result<Self> {
        UnixDatagram::bind_addr(&address(&scope(state)?, job)?).map(Self)
    }

    pub fn wait(&self, timeout: Duration) -> io::Result<bool> {
        self.0.set_read_timeout(Some(timeout))?;
        match self.0.recv(&mut [0]) {
            Ok(_) => Ok(true),
            Err(error) if matches!(error.kind(), io::ErrorKind::WouldBlock | io::ErrorKind::TimedOut) => Ok(false),
            Err(error) => Err(error),
        }
    }
}

/// Best effort. An absent listener or a full socket must never delay retirement.
pub(crate) fn notify(state: &State) -> io::Result<()> {
    let scope = scope(state)?;
    let socket = UnixDatagram::unbound()?;
    socket.set_nonblocking(true)?;
    for job in state.path("jobs")?.read_dir()?.flatten() {
        if let Some(name) = job.file_name().to_str()
            && let Ok(target) = address(&scope, name)
        {
            let _ = socket.send_to_addr(b"r", &target);
        }
    }
    Ok(())
}
