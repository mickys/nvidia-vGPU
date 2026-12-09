use super::*;
use rounds_core::exchange::Exchange;
use std::time::Instant;

pub(crate) const TIMEOUT: Duration = Duration::from_secs(120);
pub(crate) const MAX_BYTES: u64 = 256 * 1024 * 1024;
const NAME: &str = "candidate.iso";

pub(crate) fn wire_path(slot: &str) -> String {
    format!("/mnt/vgpu/slots/{slot}/media/{NAME}")
}

fn managed_iso_size(size: &str) -> io::Result<usize> {
    size.parse::<usize>()
        .ok()
        .filter(|size| (1..=MAX_BYTES as usize).contains(size))
        .ok_or_else(|| lifecycle::refuse("invalid managed ISO size"))
}

pub(super) fn put<C: Commands, R: Read>(
    root: &Path,
    [path, size, digest]: [&str; 3],
    open_input: impl FnOnce() -> R + Send + 'static,
    commands: &mut C,
    expected: Option<&str>,
    budget: Duration,
) -> io::Result<(u8, Value)> {
    let slot = path
        .strip_prefix("/mnt/vgpu/slots/")
        .and_then(|path| path.split_once('/'))
        .map(|(slot, _)| slot)
        .filter(|slot| path == wire_path(slot))
        .ok_or_else(|| lifecycle::refuse("invalid managed ISO path"))?;
    let eof = Arc::new(AtomicBool::new(false));
    let cancelled = || eof.load(Ordering::Acquire);
    guard(root, slot, commands, &cancelled, expected, budget, |dir, commands| {
        let size = managed_iso_size(size)?;
        let contents = receive(open_input, size, commands.remaining()?, Arc::clone(&eof))?;
        commands.remaining()?;
        if rounds_core::sha256(contents.as_slice())? != digest {
            return Err(lifecycle::refuse("managed ISO digest differs"));
        }
        commands.remaining()?;
        let media = dir.join("media");
        match fs::create_dir(&media) {
            Ok(()) => fs::File::open(dir)?.sync_all()?,
            Err(error) if error.kind() == io::ErrorKind::AlreadyExists => (),
            Err(error) => return Err(error),
        }
        let media = checked_dir(root, &media)?;
        let pending = media.join("candidate.iso.pending");
        match fs::remove_file(&pending) {
            Ok(()) => (),
            Err(error) if error.kind() == io::ErrorKind::NotFound => (),
            Err(error) => return Err(error),
        }
        let result = (|| {
            let mut file = fs::OpenOptions::new().create_new(true).write(true).open(&pending)?;
            file.write_all(&contents)?;
            file.sync_all()?;
            commands.remaining()?;
            fs::rename(&pending, media.join(NAME))?;
            fs::File::open(&media)?.sync_all()
        })();
        if result.is_err() {
            let _ = fs::remove_file(&pending);
        }
        result?;
        Ok((0, json!({"sha256":digest})))
    })
}

// The host handles one invocation per process. The stdin worker can wait for
// EOF without owning the slot lock. If the sender stalls, the caller times
// out and exits the process, including the blocked reader.
fn receive<R: Read>(
    open_input: impl FnOnce() -> R + Send + 'static,
    size: usize,
    budget: Duration,
    eof: Arc<AtomicBool>,
) -> io::Result<Vec<u8>> {
    let (send, receive) = std::sync::mpsc::sync_channel(1);
    std::thread::Builder::new().spawn(move || {
        let mut input = open_input();
        let mut body = vec![0; size];
        let result = input.read_exact(&mut body).map(|()| body);
        let complete = result.is_ok();
        if send.send(result).is_ok() && complete {
            let _ = io::copy(&mut input, &mut io::sink());
            eof.store(true, Ordering::Release);
        }
    })?;
    match receive.recv_timeout(budget) {
        Ok(result) => result,
        Err(std::sync::mpsc::RecvTimeoutError::Timeout) => {
            Err(io::Error::new(io::ErrorKind::TimedOut, "managed media deadline"))
        }
        Err(std::sync::mpsc::RecvTimeoutError::Disconnected) => Err(io::Error::other("managed ISO reader stopped")),
    }
}

pub(super) fn change(
    root: &Path,
    slot: &str,
    iso: Option<(&str, &str)>,
    commands: &mut impl Commands,
    cancelled: &impl Fn() -> bool,
    expected: Option<&str>,
) -> io::Result<(u8, Value)> {
    guard(root, slot, commands, cancelled, expected, TIMEOUT, |dir, commands| {
        let domain = format!("vgpu-round-{slot}");
        let mut args = vec!["virsh", "change-media", &domain, "sdb"];
        let source;
        if let Some((iso, digest)) = iso {
            if iso != wire_path(slot) {
                return Err(lifecycle::refuse("ISO does not belong to the requested slot"));
            }
            source = checked_dir(root, &dir.join("media"))?.join(NAME);
            if !fs::symlink_metadata(&source).is_ok_and(|meta| meta.is_file()) {
                return Err(lifecycle::refuse("managed ISO is missing or is not a regular file"));
            }
            if rounds_core::sha256_file(&source)? != digest {
                return Err(lifecycle::refuse("managed ISO digest differs"));
            }
            args.push(
                source
                    .to_str()
                    .ok_or_else(|| lifecycle::refuse("invalid managed ISO path"))?,
            );
        } else {
            args.push("--eject");
        }
        args.push("--live");
        let reply = commands.run_with_timeout(&args, TIMEOUT)?;
        if reply.exit != Some(0) {
            return Err(io::Error::other(format!(
                "virsh change-media failed: {}",
                reply.stderr.as_deref().unwrap_or_default()
            )));
        }
        Ok((0, json!({})))
    })
}

fn checked_dir(root: &Path, path: &Path) -> io::Result<PathBuf> {
    let real = path.canonicalize()?;
    if real
        != root
            .canonicalize()?
            .join(path.strip_prefix(root).expect("path under root"))
        || !real.is_dir()
    {
        return Err(lifecycle::refuse("unexpected managed media directory"));
    }
    Ok(real)
}

fn guard<C: Commands, F: Fn() -> bool>(
    root: &Path,
    slot: &str,
    commands: &mut C,
    cancelled: &F,
    expected: Option<&str>,
    budget: Duration,
    operation: impl FnOnce(&Path, &mut Timed<'_, C, F>) -> io::Result<(u8, Value)>,
) -> io::Result<(u8, Value)> {
    let timeout = Instant::now() + budget;
    if !host::SLOTS[1..].contains(&slot) {
        return Err(lifecycle::refuse("invalid managed media slot"));
    }
    if expected.is_none() {
        return Err(lifecycle::refuse("media mutation requires a recorded Edi fingerprint"));
    }
    if let Some(refusal) = mutation_preflight(root)? {
        return Ok(refusal);
    }
    let dir = lifecycle::slot_dir(root, slot)?;
    let mut commands = Timed {
        commands,
        cancelled,
        timeout,
    };
    let _slot = lifecycle::lock(&dir.join("slot.json"), commands.remaining()?, cancelled)?;
    guarded_child_step(
        &mut commands,
        expected,
        false,
        |commands| {
            let ledger = {
                let _lock = lifecycle::lock(&root.join("ledger.lock"), commands.remaining()?, cancelled)?;
                lifecycle::read_state(root)?
            };
            host::child_fingerprint(root, commands, slot, &ledger)
        },
        |commands| operation(&dir, commands),
    )
}

struct Timed<'a, C, F> {
    commands: &'a mut C,
    cancelled: &'a F,
    timeout: Instant,
}

impl<C: Commands, F: Fn() -> bool> Timed<'_, C, F> {
    fn remaining(&self) -> io::Result<Duration> {
        lifecycle::check_cancel(self.cancelled)?;
        let remaining = self.timeout.saturating_duration_since(Instant::now());
        if remaining.is_zero() {
            return Err(io::Error::new(io::ErrorKind::TimedOut, "managed media deadline"));
        }
        Ok(remaining)
    }
}

impl<C: Commands, F: Fn() -> bool> Commands for Timed<'_, C, F> {
    fn run(&mut self, args: &[&str]) -> io::Result<Exchange> {
        self.run_with_timeout(args, Duration::from_secs(30))
    }

    fn run_with_timeout(&mut self, args: &[&str], timeout: Duration) -> io::Result<Exchange> {
        self.commands.run_with_timeout(args, timeout.min(self.remaining()?))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn managed_iso_size_accepts_256_mib_and_refuses_one_byte_more() {
        assert_eq!(managed_iso_size("268435456").unwrap(), 268435456);
        let error = managed_iso_size("268435457").unwrap_err();
        assert!(error.to_string().contains("invalid managed ISO size"));
    }
}
