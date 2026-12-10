#[cfg(target_os = "linux")]
mod elf;
mod inputs;
mod provision;
pub(crate) use provision::remove_partial as remove_import_partial;
mod recipe;

pub use provision::{Import, import};
pub use recipe::{Build, MAKE_STDIN_STEP, catalog_options, pthread_query, sign_arguments};

use crate::{sha256, sha256_file};
use std::collections::BTreeMap;
use std::ffi::OsString;
use std::fs::{self, File};
use std::io::{self, Write};
use std::os::unix::ffi::OsStrExt;
use std::os::unix::fs::{MetadataExt, PermissionsExt};
use std::path::{Component, Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::{Mutex, OnceLock};
use std::time::{Duration, Instant};

const MANIFEST: &str = "MANIFEST";
const DIGEST: &str = "MANIFEST.sha256";

type Entries = BTreeMap<(&'static str, PathBuf), String>;

fn invalid(message: impl Into<String>) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message.into())
}

fn mode(metadata: &fs::Metadata) -> u32 {
    metadata.permissions().mode() & 0o7777
}

fn hash_mode(path: &Path) -> io::Result<String> {
    Ok(format!(
        "{0}  {1:03o}",
        sha256_file(path)?,
        mode(&fs::symlink_metadata(path)?)
    ))
}

fn path_field(path: &Path) -> io::Result<&str> {
    path.to_str()
        .filter(|value| !value.is_empty() && !value.contains(['\n', '\r']) && !value.contains("  "))
        .ok_or_else(|| invalid(format!("invalid manifest path: {}", path.display())))
}

fn digest_field(value: &str) -> bool {
    value.len() == 64 && value.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

fn safe_path(path: &Path) -> bool {
    !path.as_os_str().is_empty()
        && path
            .components()
            .all(|c| matches!(c, Component::RootDir | Component::Normal(_)))
}

fn manifest_text(entries: &Entries) -> io::Result<String> {
    let mut result = String::new();
    for ((kind, path), value) in entries {
        use std::fmt::Write as _;
        writeln!(&mut result, "{kind}  {value}  {}", path_field(path)?).expect("writing to a String");
    }
    Ok(result)
}

fn parse_manifest(text: &str, rust: bool) -> io::Result<Entries> {
    let mut entries = Entries::new();
    for line in text.lines() {
        let (kind, fields) = if rust {
            ("file", line)
        } else {
            line.split_once("  ").ok_or_else(|| invalid("invalid manifest kind"))?
        };
        let (value, path) = fields
            .rsplit_once("  ")
            .ok_or_else(|| invalid("invalid manifest line"))?;
        let path = PathBuf::from(path);
        let kind = match kind {
            "file" if !path.is_absolute() => "file",
            "system" if path.is_absolute() => "system",
            "link" => "link",
            "host" if inputs::HOST.iter().any(|name| path == Path::new(name)) && value == "-  -" => "host",
            _ => return Err(invalid(format!("invalid manifest entry: {line}"))),
        };
        if matches!(kind, "file" | "system")
            && !value.split_once("  ").is_some_and(|(hash, mode)| {
                digest_field(hash) && (3..=4).contains(&mode.len()) && u32::from_str_radix(mode, 8).is_ok()
            })
        {
            return Err(invalid(format!("invalid manifest digest or mode: {line}")));
        }
        if !safe_path(&path) || entries.insert((kind, path), value.to_owned()).is_some() {
            return Err(invalid(format!("invalid or duplicate manifest entry: {line}")));
        }
    }
    if entries.is_empty() {
        return Err(invalid("empty toolchain manifest"));
    }
    Ok(entries)
}

fn walk(path: &Path, visitor: &mut impl FnMut(&Path, &fs::Metadata) -> io::Result<()>) -> io::Result<()> {
    let metadata = fs::symlink_metadata(path)?;
    visitor(path, &metadata)?;
    if metadata.is_dir() {
        for entry in fs::read_dir(path)? {
            walk(&entry?.path(), visitor)?;
        }
    }
    Ok(())
}

#[derive(serde::Deserialize, serde::Serialize, PartialEq, Eq)]
struct StatKey {
    size: u64,
    mtime: (i64, i64),
    ctime: (i64, i64),
    inode: u64,
    device: u64,
}

impl From<&fs::Metadata> for StatKey {
    fn from(metadata: &fs::Metadata) -> Self {
        Self {
            size: metadata.len(),
            mtime: (metadata.mtime(), metadata.mtime_nsec()),
            ctime: (metadata.ctime(), metadata.ctime_nsec()),
            inode: metadata.ino(),
            device: metadata.dev(),
        }
    }
}

type StatCache = BTreeMap<String, (StatKey, String)>;

fn refresh_cache(path: &Path, entries: &StatCache) -> io::Result<()> {
    use std::os::unix::fs::OpenOptionsExt as _;
    let now = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_err(io::Error::other)?;
    let temporary = path.with_extension(format!("json.{}.{}", std::process::id(), now.as_nanos()));
    let file = File::options()
        .write(true)
        .create_new(true)
        .mode(0o600)
        .open(&temporary)?;
    let result = (|| {
        serde_json::to_writer(&file, entries).map_err(io::Error::other)?;
        file.sync_all()?;
        fs::rename(&temporary, path)
    })();
    if result.is_err() {
        let _ = fs::remove_file(temporary);
    }
    result
}

fn check_deadline(deadline: Instant, now: Instant) -> io::Result<()> {
    if now >= deadline {
        return Err(io::Error::new(io::ErrorKind::TimedOut, "toolchain verification"));
    }
    Ok(())
}

struct DeadlineReader<'a, F> {
    file: &'a mut File,
    check: &'a mut F,
}

impl<F: FnMut() -> io::Result<()>> io::Read for DeadlineReader<'_, F> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        (self.check)()?;
        std::io::Read::read(self.file, buf)
    }
}

#[derive(Debug)]
pub struct Verified {
    root: PathBuf,
    digest: String,
    manifest: Manifest,
}

impl Verified {
    pub fn open(toolchains: &Path, name: &str) -> io::Result<Self> {
        Self::verify_until(toolchains, name, Instant::now() + Duration::from_secs(600), true)
    }

    pub fn open_read_only_until(toolchains: &Path, name: &str, deadline: Instant) -> io::Result<Self> {
        Self::verify_until(toolchains, name, deadline, false)
    }

    fn verify_until(toolchains: &Path, name: &str, deadline: Instant, refresh: bool) -> io::Result<Self> {
        let now = Instant::now;
        let verified = Self::open_inventory_until(toolchains, name, deadline, now, refresh)?;
        if !name.starts_with("rust-") {
            provision::check_manifest_requirements(&verified.root, &verified.manifest.entries, |program, _| {
                invalid(format!("bin/{program}"))
            })
            .map_err(|error| {
                if error.kind() == io::ErrorKind::InvalidData {
                    return invalid(format!("refused: toolchain {name} modified: {error}"));
                }
                error
            })?;
        }
        check_deadline(deadline, now())?;
        Ok(verified)
    }

    pub(crate) fn open_inventory(toolchains: &Path, name: &str) -> io::Result<Self> {
        Self::open_inventory_until(
            toolchains,
            name,
            Instant::now() + Duration::from_secs(600),
            Instant::now,
            true,
        )
    }

    fn open_inventory_until(
        toolchains: &Path,
        name: &str,
        deadline: Instant,
        mut now: impl FnMut() -> Instant,
        refresh: bool,
    ) -> io::Result<Self> {
        let mut check = || check_deadline(deadline, now());
        let rust = name.strip_prefix("rust-").is_some_and(|version| {
            let components: Vec<_> = version.split('.').collect();
            components.len() == 3
                && components
                    .iter()
                    .all(|part| !part.is_empty() && part.bytes().all(|b| b.is_ascii_digit()))
        });
        if !rust && !digest_field(name) {
            return Err(invalid("invalid toolchain name"));
        }
        let root = toolchains.join(name).canonicalize()?;
        let manifest = fs::read_to_string(root.join(MANIFEST))?;
        let digest = sha256(manifest.as_bytes())?;
        if (!rust && name != digest) || fs::read_to_string(root.join(DIGEST))?.trim() != digest {
            return Err(invalid(format!("refused: toolchain {name} modified: {MANIFEST}")));
        }
        let entries = parse_manifest(&manifest, rust)?;
        let mismatch = |path: &Path| invalid(format!("refused: toolchain {name} modified: {}", path.display()));
        let cache_path = toolchains.join(format!("{name}.verified.json"));
        let previous: StatCache = if rust {
            StatCache::new()
        } else {
            fs::read(&cache_path)
                .ok()
                .and_then(|bytes| serde_json::from_slice(&bytes).ok())
                .unwrap_or_default()
        };
        let mut current = StatCache::new();
        for ((kind, path), expected) in &entries {
            check()?;
            let full = root.join(path);
            let actual = match *kind {
                "file" | "system" => {
                    let metadata = fs::symlink_metadata(&full).map_err(|error| {
                        if error.kind() == io::ErrorKind::NotFound {
                            mismatch(path)
                        } else {
                            error
                        }
                    })?;
                    if !metadata.is_file() || (*kind == "file" && mode(&metadata) & 0o222 != 0) {
                        return Err(mismatch(path));
                    }
                    let key = path_field(path)?.to_owned();
                    let stat = StatKey::from(&metadata);
                    let (expected_hash, _) = expected.split_once("  ").expect("validated manifest");
                    let hash = match previous.get(&key) {
                        Some((last_stat, last_hash)) if &stat == last_stat && last_hash == expected_hash => {
                            last_hash.clone()
                        }
                        _ => {
                            let mut file = File::open(&full)?;
                            let hash = sha256(DeadlineReader {
                                file: &mut file,
                                check: &mut check,
                            })?;
                            if StatKey::from(&fs::symlink_metadata(&full)?) != stat {
                                return Err(mismatch(path));
                            }
                            hash
                        }
                    };
                    let permissions = mode(&metadata);
                    if rust {
                        let (expected_hash, expected_mode) = expected.split_once("  ").unwrap();
                        let imported_mode = u32::from_str_radix(expected_mode, 8).unwrap();
                        if hash != expected_hash || permissions & !0o222 != imported_mode & !0o222 {
                            return Err(mismatch(path));
                        }
                        expected.clone()
                    } else {
                        let value = format!("{hash}  {permissions:03o}");
                        current.insert(key, (stat, hash));
                        value
                    }
                }
                "link" => fs::read_link(&full)
                    .map_err(|error| {
                        if matches!(error.kind(), io::ErrorKind::NotFound | io::ErrorKind::InvalidInput) {
                            mismatch(path)
                        } else {
                            error
                        }
                    })?
                    .to_string_lossy()
                    .into_owned(),
                "host" if full.is_file() => expected.clone(),
                _ => return Err(mismatch(path)),
            };
            if &actual != expected {
                return Err(mismatch(path));
            }
        }
        walk(&root, &mut |full, metadata| {
            check()?;
            let relative = full.strip_prefix(&root).expect("walk stays within root");
            if rust && (relative.starts_with("rustup/tmp") || relative.starts_with("rustup/downloads")) {
                return Ok(());
            }
            if metadata.is_dir() {
                if !rust && mode(metadata) & 0o222 != 0 {
                    return Err(mismatch(relative));
                }
                return Ok(());
            }
            if relative == Path::new(MANIFEST) || relative == Path::new(DIGEST) {
                if metadata.is_file() && mode(metadata) & 0o222 == 0 {
                    return Ok(());
                }
                return Err(mismatch(relative));
            }
            let kind = if metadata.is_symlink() { "link" } else { "file" };
            if !entries.contains_key(&(kind, relative.to_owned())) {
                return Err(mismatch(relative));
            }
            Ok(())
        })?;
        if !rust {
            for root in included_roots(&entries) {
                verify_system_root(root, &entries, &mut check, &mismatch)?;
            }
        }
        check()?;
        if refresh && !rust && current != previous {
            let _ = refresh_cache(&cache_path, &current);
            check()?;
        }
        Ok(Self {
            root,
            digest,
            manifest: Manifest { entries },
        })
    }

    /// Return the bin entry after checking that its entire resolution is inventoried.
    pub fn program(&self, name: &str) -> io::Result<PathBuf> {
        let mut components = Path::new(name).components();
        if !matches!(components.next(), Some(Component::Normal(part)) if part == name) || components.next().is_some() {
            return Err(invalid("invalid toolchain program name"));
        }
        let relative = Path::new("bin").join(name);
        let entry = self.root.join(&relative);
        let mismatch = || {
            invalid(format!(
                "refused: toolchain {} modified: {}",
                self.digest,
                relative.display()
            ))
        };
        resolve_program(&self.root, &self.manifest.entries, name).map_err(|error| match error.kind() {
            io::ErrorKind::NotFound | io::ErrorKind::NotADirectory | io::ErrorKind::InvalidData => mismatch(),
            _ => error,
        })?;
        Ok(entry)
    }

    pub fn root(&self) -> &Path {
        &self.root
    }

    pub fn digest(&self) -> &str {
        &self.digest
    }
}

/// Walk physical prefixes, checking each link before it is followed and its
/// destination before continuing with the caller's remaining components.
fn resolve_path(
    path: &Path,
    root: Option<&Path>,
    link: &mut impl FnMut(&Path, &Path) -> io::Result<()>,
    destination: &impl Fn(&Path) -> io::Result<()>,
) -> io::Result<PathBuf> {
    struct Walk<'a, L, D> {
        root: Option<&'a Path>,
        link: L,
        destination: D,
        hops: usize,
    }

    impl<L, D> Walk<'_, L, D>
    where
        L: FnMut(&Path, &Path) -> io::Result<()>,
        D: Fn(&Path) -> io::Result<()>,
    {
        fn resolve(&mut self, mut prefix: PathBuf, path: &Path, confined: bool) -> io::Result<PathBuf> {
            for component in path.components() {
                if !matches!(component, Component::RootDir) && !fs::symlink_metadata(&prefix)?.is_dir() {
                    return Err(io::Error::from(io::ErrorKind::NotADirectory));
                }
                match component {
                    Component::RootDir => prefix = PathBuf::from("/"),
                    Component::CurDir => (),
                    Component::ParentDir => {
                        if confined && self.root == Some(prefix.as_path()) {
                            return Err(invalid("relative link escapes toolchain root"));
                        }
                        prefix.pop();
                    }
                    Component::Normal(name) => {
                        let child = prefix.join(name);
                        if fs::symlink_metadata(&child)?.is_symlink() {
                            self.hops += 1;
                            if self.hops > 40 {
                                return Err(invalid(format!("too many symlinks: {}", child.display())));
                            }
                            let target = fs::read_link(&child)?;
                            (self.link)(&child, &target)?;
                            let local_relative =
                                !target.is_absolute() && self.root.is_some_and(|root| child.starts_with(root));
                            prefix = self.resolve(prefix, &target, local_relative)?;
                            (self.destination)(&prefix)?;
                        } else {
                            prefix = child;
                        }
                    }
                    Component::Prefix(_) => return Err(invalid("unexpected path prefix")),
                }
            }
            Ok(prefix)
        }
    }

    Walk {
        root,
        link,
        destination,
        hops: 0,
    }
    .resolve(PathBuf::from("/"), path, false)
}

fn resolve_program(root: &Path, entries: &Entries, name: &str) -> io::Result<()> {
    let path = root.join("bin").join(name);
    let physical = resolve_path(
        &path,
        Some(root),
        &mut |link, target| {
            let key = link.strip_prefix(root).unwrap_or(link);
            if entries
                .get(&("link", key.into()))
                .is_some_and(|record| target.as_os_str() == record.as_str())
            {
                Ok(())
            } else {
                Err(invalid(format!("unrecorded or changed link: {}", link.display())))
            }
        },
        &|path| {
            let system = ("system", path.to_path_buf());
            if path.starts_with(root)
                || entries.contains_key(&("link", path.into()))
                || entries.contains_key(&system)
                || (path.is_dir()
                    && entries
                        .range(system..)
                        .next()
                        .is_some_and(|((kind, key), _)| *kind == "system" && key.starts_with(path)))
            {
                Ok(())
            } else {
                Err(invalid(format!(
                    "link destination outside allowed roots: {}",
                    path.display()
                )))
            }
        },
    )?;
    let (kind, key) = physical
        .strip_prefix(root)
        .map_or(("system", physical.as_path()), |key| ("file", key));
    let metadata = fs::symlink_metadata(&physical)?;
    if metadata.is_file() && mode(&metadata) & 0o111 != 0 && entries.contains_key(&(kind, key.into())) {
        Ok(())
    } else {
        Err(invalid(format!(
            "unrecorded or non-executable program: {}",
            physical.display()
        )))
    }
}

#[derive(Debug)]
pub struct Manifest {
    entries: Entries,
}

impl Manifest {
    pub fn parse(text: &str) -> io::Result<Self> {
        Ok(Self {
            entries: parse_manifest(text, false)?,
        })
    }
}

/// Assemble view options without checking required content. This allows the
/// completeness proof to deliberately remove an input from a parsed manifest.
pub fn view_args(
    manifest: &Manifest,
    toolchain: &Path,
    rounds_exe: &Path,
    scratch: &Path,
    cache: Option<&Path>,
    cwd: &Path,
) -> io::Result<Vec<OsString>> {
    let mut args = system_view(&manifest.entries)?;
    mount(&mut args, "--ro-bind", toolchain);
    mount(&mut args, "--ro-bind", rounds_exe);
    mount(&mut args, "--bind", scratch);
    if let Some(cache) = cache {
        mount(&mut args, "--bind", cache);
    }
    // DESIGN 16.4 (a): a private 1 GiB /tmp (glibc tmpfile(), xkbcomp output).
    args.extend(["--size", "1073741824", "--tmpfs", "/tmp"].map(OsString::from));
    args.extend(["--chdir".into(), cwd.into(), "--".into()]);
    check_view_limit(&args)?;
    Ok(args)
}

fn mount(args: &mut Vec<OsString>, option: &str, path: &Path) {
    args.extend([option.into(), path.into(), path.into()]);
}

fn check_view_limit(args: &[OsString]) -> io::Result<()> {
    if args.len() > 8000 {
        return Err(io::Error::new(
            io::ErrorKind::ArgumentListTooLong,
            "bubblewrap view exceeds 8,000 arguments",
        ));
    }
    Ok(())
}

fn included_roots(entries: &Entries) -> Vec<&'static Path> {
    inputs::SYSTEM_ROOTS
        .iter()
        .map(Path::new)
        .filter(|root| {
            entries
                .keys()
                .any(|(kind, path)| *kind == "system" && path.starts_with(root))
        })
        .collect()
}

fn excluded(path: &Path, metadata: &fs::Metadata) -> bool {
    path.starts_with("/usr/lib/python3.14")
        && metadata.is_dir()
        && matches!(
            path.file_name().and_then(std::ffi::OsStr::to_str),
            Some("__pycache__" | "site-packages")
        )
}

fn walk_system_root(
    root: &Path,
    visitor: &mut impl FnMut(&Path, &fs::Metadata, bool) -> io::Result<()>,
) -> io::Result<()> {
    let metadata = fs::symlink_metadata(root)?;
    let masked = excluded(root, &metadata);
    visitor(root, &metadata, masked)?;
    if metadata.is_dir() && !masked {
        for entry in fs::read_dir(root)? {
            walk_system_root(&entry?.path(), visitor)?;
        }
    }
    Ok(())
}

fn verify_system_root(
    root: &Path,
    entries: &Entries,
    check: &mut impl FnMut() -> io::Result<()>,
    mismatch: &impl Fn(&Path) -> io::Error,
) -> io::Result<()> {
    walk_system_root(root, &mut |path, metadata, masked| {
        check()?;
        let kind = if metadata.is_symlink() { "link" } else { "system" };
        if !masked && !metadata.is_dir() && !entries.contains_key(&(kind, path.to_owned())) {
            return Err(mismatch(path));
        }
        Ok(())
    })
}

fn system_view(entries: &Entries) -> io::Result<Vec<OsString>> {
    let mut args = [
        "--die-with-parent",
        "--unshare-net",
        "--unshare-ipc",
        "--unshare-uts",
        "--proc",
        "/proc",
        "--dev",
        "/dev",
    ]
    .map(OsString::from)
    .to_vec();
    let roots = included_roots(entries);
    let under_root = |path: &Path| roots.iter().any(|root| path.starts_with(root));
    let mut links: Vec<_> = entries
        .iter()
        .filter(|((kind, path), _)| *kind == "link" && path.is_absolute() && !under_root(path))
        .collect();
    links.sort_by_key(|((_, path), _)| path.components().count());
    for ((_, path), target) in links {
        args.extend(["--symlink".into(), target.into(), path.into()]);
    }
    for root in &roots {
        mount(&mut args, "--ro-bind", root);
    }
    let mut masks = Vec::new();
    if roots.contains(&Path::new("/usr/lib/python3.14")) {
        walk_system_root(Path::new("/usr/lib/python3.14"), &mut |path, _, masked| {
            if masked {
                masks.push(path.to_owned());
            }
            Ok(())
        })?;
    }
    masks.sort();
    for path in masks {
        args.extend(["--tmpfs".into(), path.into_os_string()]);
    }
    for (kind, path) in entries.keys() {
        if matches!(*kind, "system" | "host") && !under_root(path) {
            mount(&mut args, "--ro-bind", path);
        }
    }
    check_view_limit(&args)?;
    Ok(args)
}

// bwrap consumes NUL-terminated arguments from fd 0 and closes it before exec.
fn sandbox(scratch: &Path, args: Vec<OsString>) -> io::Result<Command> {
    let temporary = scratch.join("bwrap.args");
    let (mut command, mut file) = sandbox_input(&temporary, &args)?;
    fs::remove_file(temporary)?;
    use std::io::Seek as _;
    file.rewind()?;
    command.stdin(file);
    Ok(command)
}

fn sandbox_input(path: &Path, args: &[OsString]) -> io::Result<(Command, File)> {
    let mut file = File::options().write(true).read(true).create_new(true).open(path)?;
    let separator = args
        .iter()
        .position(|arg| arg == "--")
        .ok_or_else(|| invalid("missing bubblewrap command"))?;
    {
        let mut writer = io::BufWriter::new(&mut file);
        for arg in &args[..separator] {
            writer.write_all(arg.as_bytes())?;
            writer.write_all(&[0])?;
        }
        writer.flush()?;
    }
    let mut command = Command::new("/usr/bin/bwrap");
    command.args(["--args", "0"]).args(&args[separator..]);
    Ok((command, file))
}

pub const IMPORT_TIMEOUT: Duration = Duration::from_secs(3600);
// Allow 10 s for TERM, up to 30 s to observe the group stop after KILL,
// and 5 s for polling and reaping before forcing the worker down.
const IMPORT_SHUTDOWN_GRACE: Duration = Duration::from_secs(45);

pub fn watch_import(command: &mut Command, timeout: Duration) -> io::Result<u8> {
    watch_import_with_request(command, timeout, &[])
}

pub fn watch_import_with_request(command: &mut Command, timeout: Duration, request: &[u8]) -> io::Result<u8> {
    use std::os::unix::process::CommandExt as _;
    let start = Instant::now();
    let mut shutdown = None;
    let mut child = command.process_group(0).stdin(Stdio::piped()).spawn()?;
    if let Err(error) = child.stdin.as_mut().expect("piped stdin").write_all(request) {
        let _ = child.kill();
        let _ = child.wait();
        return Err(error);
    }
    loop {
        if let Some(status) = child.try_wait()? {
            if shutdown.is_some() {
                break;
            }
            return status
                .code()
                .and_then(|code| u8::try_from(code).ok())
                .ok_or_else(|| io::Error::other(format!("toolchain import worker exited with {status}")));
        }
        let elapsed = start.elapsed();
        if let Some(deadline) = shutdown {
            if elapsed >= deadline {
                crate::job::stop_empty_group(i32::try_from(child.id()).map_err(io::Error::other)?)?;
                child.wait()?;
                break;
            }
        } else if elapsed >= timeout {
            // EOF lets the worker end any active step in its separate group.
            drop(child.stdin.take());
            shutdown = Some(elapsed + IMPORT_SHUTDOWN_GRACE);
        }
        std::thread::sleep(Duration::from_millis(25));
    }
    Err(io::Error::new(io::ErrorKind::TimedOut, "toolchain import timed out"))
}

// The import worker runs one step at a time. Share its child handle across
// threads so either its caller or the EOF monitor can stop and reap it.
static IMPORT_STEP: OnceLock<Mutex<Option<Child>>> = OnceLock::new();

pub fn monitor_import_supervisor() {
    let active = IMPORT_STEP.get_or_init(|| Mutex::new(None));
    std::thread::spawn(move || {
        use std::io::Read as _;
        let _ = std::io::stdin().read(&mut [0]);
        let mut step = active.lock().expect("import step lock poisoned");
        if let Some(child) = step.as_mut()
            && let Err(error) = terminate_step(child)
        {
            eprintln!("stopping import step {}: {error}", child.id());
        }
        // Keep the lock through exit so no new step can start after EOF.
        std::process::exit(4);
    });
}

fn terminate_step(child: &mut Child) -> io::Result<()> {
    #[cfg(test)]
    if let Some(error) = tests::fail_termination_if_armed(child.id()) {
        return Err(error);
    }

    let pgid = i32::try_from(child.id()).map_err(io::Error::other)?;
    crate::job::terminate_group(pgid)?;
    child.wait()?;
    Ok(())
}

pub(crate) fn run(command: &mut Command, timeout: Duration) -> io::Result<()> {
    run_with(command, timeout, &Mutex::new(None), terminate_step)
}

fn run_with(
    command: &mut Command,
    timeout: Duration,
    local: &Mutex<Option<Child>>,
    terminate: impl FnOnce(&mut Child) -> io::Result<()>,
) -> io::Result<()> {
    if let Some(active) = IMPORT_STEP.get() {
        return run_step(command, timeout, active, terminate);
    }
    run_step(command, timeout, local, |child| {
        terminate_local_step(child, terminate, crate::job::signal_group)
    })
}

// DESIGN §8.4 requires a timeout to return a defined status. This is a
// separate reap window after the group termination attempt, not a TERM grace.
const FORCED_REAP_LIMIT: Duration = Duration::from_secs(2);

fn terminate_local_step(
    child: &mut Child,
    terminate: impl FnOnce(&mut Child) -> io::Result<()>,
    signal_group: impl FnOnce(i32, i32) -> io::Result<bool>,
) -> io::Result<()> {
    let Err(error) = terminate(child) else {
        return Ok(());
    };

    // Replay and driver builds have no import supervisor to retry. Keep the
    // leader unreaped until after signaling so the process group ID is reserved.
    let cleanup = (|| -> io::Result<()> {
        let pgid = i32::try_from(child.id()).map_err(io::Error::other)?;
        let group = signal_group(pgid, libc::SIGKILL);
        if !matches!(group, Ok(true)) {
            child.kill()?;
        }
        let start = Instant::now();
        while child.try_wait()?.is_none() {
            let remaining = FORCED_REAP_LIMIT.saturating_sub(start.elapsed());
            if remaining.is_zero() {
                return Err(io::Error::other(format!(
                    "leader {pgid} still live after {} seconds",
                    FORCED_REAP_LIMIT.as_secs()
                )));
            }
            std::thread::sleep(remaining.min(Duration::from_millis(25)));
        }
        group.map(|_| ())
    })();
    match cleanup {
        Ok(()) => Err(error),
        Err(cleanup) => Err(io::Error::new(
            error.kind(),
            format!("{error}; forced step cleanup failed: {cleanup}"),
        )),
    }
}

fn run_step(
    command: &mut Command,
    timeout: Duration,
    active: &Mutex<Option<Child>>,
    terminate: impl FnOnce(&mut Child) -> io::Result<()>,
) -> io::Result<()> {
    use std::os::unix::process::CommandExt as _;
    let mut step = active.lock().expect("step lock poisoned");
    if step.is_some() {
        return Err(io::Error::other("previous import step is still registered"));
    }
    *step = Some(command.process_group(0).spawn()?);
    drop(step);
    wait_step(command, timeout, active, terminate)
}

fn wait_step(
    command: &Command,
    timeout: Duration,
    active: &Mutex<Option<Child>>,
    terminate: impl FnOnce(&mut Child) -> io::Result<()>,
) -> io::Result<()> {
    let start = Instant::now();
    loop {
        let mut step = active.lock().expect("step lock poisoned");
        let child = step.as_mut().expect("missing active step");
        if let Some(status) = child.try_wait()? {
            *step = None;
            return if status.success() {
                Ok(())
            } else {
                Err(io::Error::other(format!("{command:?}: exited with {status}")))
            };
        }
        if start.elapsed() >= timeout {
            // Keep the handle on failure. In the import worker the EOF monitor can retry.
            terminate(child)?;
            *step = None;
            return Err(io::Error::new(io::ErrorKind::TimedOut, format!("{command:?}")));
        }
        drop(step);
        std::thread::sleep(Duration::from_millis(25));
    }
}

fn capture(command: &mut Command, timeout: Duration, scratch: &Path) -> io::Result<Vec<u8>> {
    let output = scratch.join("step.stdout");
    let mut file = File::options().write(true).read(true).create_new(true).open(&output)?;
    fs::remove_file(output)?;
    run(command.stdout(Stdio::from(file.try_clone()?)), timeout)?;
    use std::io::{Read as _, Seek as _};
    file.rewind()?;
    let mut bytes = Vec::new();
    file.read_to_end(&mut bytes)?;
    Ok(bytes)
}

pub fn wine_base_bytes(prefix: &Path) -> io::Result<u64> {
    let mut bytes = 0;
    walk(prefix, &mut |_, metadata| {
        if metadata.is_file() {
            bytes += metadata.len();
        }
        Ok(())
    })?;
    Ok(bytes)
}

/// Check a single absolute system dependency against the content-addressed manifest.
pub fn verify_system_file(toolchains: &Path, digest: &str, path: &Path) -> io::Result<()> {
    if !digest_field(digest) {
        return Err(invalid("invalid toolchain digest"));
    }
    let mismatch = |name: &Path| invalid(format!("refused: toolchain {digest} modified: {}", name.display()));
    let manifest = fs::read_to_string(toolchains.join(digest).join(MANIFEST))?;
    if sha256(manifest.as_bytes())? != digest {
        return Err(mismatch(Path::new(MANIFEST)));
    }
    let entries = parse_manifest(&manifest, false)?;
    let expected = entries.get(&("system", path.into())).ok_or_else(|| mismatch(path))?;
    let actual = sha256_file(path).map_err(|error| {
        if error.kind() == io::ErrorKind::NotFound {
            mismatch(path)
        } else {
            error
        }
    })?;
    if !expected.split_once("  ").is_some_and(|(hash, _)| hash == actual) {
        return Err(mismatch(path));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::symlink;

    pub(super) struct Temporary(pub(super) PathBuf);

    impl Temporary {
        pub(super) fn new() -> Self {
            let path = std::env::temp_dir().join(format!(
                "rounds-toolchain-test-{}-{}",
                std::process::id(),
                std::time::SystemTime::now()
                    .duration_since(std::time::UNIX_EPOCH)
                    .unwrap()
                    .as_nanos()
            ));
            fs::create_dir(&path).unwrap();
            Self(path)
        }
    }

    impl Drop for Temporary {
        fn drop(&mut self) {
            for entry in fs::read_dir(&self.0).unwrap().flatten() {
                if entry.path().is_dir() {
                    fs::set_permissions(entry.path(), fs::Permissions::from_mode(0o700)).unwrap();
                }
            }
            fs::remove_dir_all(&self.0).unwrap();
        }
    }

    fn fixture(parent: &Path) -> (String, PathBuf) {
        let contents = b"pinned bytes";
        let entries = Entries::from([
            (
                ("file", "compiler".into()),
                format!("{}  444", sha256(&contents[..]).unwrap()),
            ),
            (("link", "compiler-link".into()), "compiler".into()),
        ]);
        let manifest = manifest_text(&entries).unwrap();
        let digest = sha256(manifest.as_bytes()).unwrap();
        let root = parent.join(&digest);
        fs::create_dir(&root).unwrap();
        for (name, bytes) in [
            ("compiler", &contents[..]),
            (MANIFEST, manifest.as_bytes()),
            (DIGEST, digest.as_bytes()),
        ] {
            let path = root.join(name);
            fs::write(&path, bytes).unwrap();
            fs::set_permissions(path, fs::Permissions::from_mode(0o444)).unwrap();
        }
        symlink("compiler", root.join("compiler-link")).unwrap();
        fs::set_permissions(&root, fs::Permissions::from_mode(0o555)).unwrap();
        (digest, root)
    }

    #[test]
    fn verify_build_command_shares_job_environment_and_view() -> io::Result<()> {
        let temp = Temporary::new();
        let root = temp.0.canonicalize()?;
        // Use the verified Rust inventory format to exercise command construction
        // without installing the driver toolchain or launching the sandbox.
        let digest = "rust-1.0.0";
        let toolchain = root.join(digest);
        let wine_base = toolchain.join("wine-base");
        fs::create_dir_all(&wine_base)?;
        let contents = b"private Wine fixture";
        fs::write(wine_base.join("fixture"), contents)?;
        fs::set_permissions(wine_base.join("fixture"), fs::Permissions::from_mode(0o444))?;
        let manifest = format!("{}  444  wine-base/fixture\n", sha256(&contents[..])?);
        for (name, value) in [(MANIFEST, manifest.clone()), (DIGEST, sha256(manifest.as_bytes())?)] {
            let path = toolchain.join(name);
            fs::write(&path, value)?;
            fs::set_permissions(path, fs::Permissions::from_mode(0o444))?;
        }

        let job = root.join("scratch");
        let verify = job.join("verify");
        let cache = root.join("cache");
        fs::create_dir_all(&verify)?;
        fs::create_dir(&cache)?;
        let binary = std::env::current_exe()?;
        for scratch in [&job, &verify] {
            let build = Build {
                toolchains: &root,
                digest,
                scratch,
                cache: &cache,
                rounds: &binary,
                driver_ver: "01/01/2026,1.0.0.0",
                source_date_epoch: 0,
                jobs: 1,
            };
            let input = scratch.join("bwrap.args");
            let verified = Verified::open(&root, digest)?;
            let command = build.build_command(&verified, &["wddm-trial-package".into()], &input, &job)?;
            let env: BTreeMap<_, _> = command.get_envs().collect();
            for (name, directory) in [
                ("WINEPREFIX", "wine"),
                ("TMPDIR", "tmp"),
                ("TMP", "tmp"),
                ("TEMP", "tmp"),
                ("CCACHE_TEMPDIR", "tmp"),
            ] {
                assert_eq!(
                    env.get(std::ffi::OsStr::new(name)).copied().flatten(),
                    Some(job.join(directory).as_os_str()),
                    "{name} for {}",
                    scratch.display()
                );
            }
            let bytes = fs::read(input)?;
            let args: Vec<_> = bytes.split(|byte| *byte == 0).collect();
            let job_bytes = job.as_os_str().as_bytes();
            assert!(args.windows(3).any(|args| args == [b"--bind", job_bytes, job_bytes]));
            let cwd = scratch.join("src/windrivers2");
            assert!(
                args.windows(2)
                    .any(|args| args == [b"--chdir", cwd.as_os_str().as_bytes()])
            );
        }
        assert!(!verify.join("wine").exists());
        assert!(!verify.join("tmp").exists());
        Ok(())
    }

    #[test]
    fn system_file_must_match_its_content_addressed_manifest() {
        let temp = Temporary::new();
        let system = temp.0.join("vk.xml");
        fs::write(&system, b"registry").unwrap();
        let hash = sha256_file(&system).unwrap();
        let manifest = format!("system  {hash}  644  {}\n", system.display());
        let digest = sha256(manifest.as_bytes()).unwrap();
        let directory = temp.0.join(&digest);
        fs::create_dir(&directory).unwrap();
        let manifest_path = directory.join(MANIFEST);
        fs::write(&manifest_path, &manifest).unwrap();

        verify_system_file(&temp.0, &digest, &system).unwrap();
        let refused = |path: &Path, name: &Path| {
            assert_eq!(
                verify_system_file(&temp.0, &digest, path).unwrap_err().to_string(),
                format!("refused: toolchain {digest} modified: {}", name.display())
            );
        };
        let unlisted = temp.0.join("unlisted.xml");
        fs::write(&unlisted, b"registry").unwrap();
        refused(&unlisted, &unlisted);
        fs::write(&system, b"changed").unwrap();
        refused(&system, &system);
        fs::remove_file(&system).unwrap();
        refused(&system, &system);
        fs::write(&manifest_path, format!("{manifest}\n")).unwrap();
        refused(&system, Path::new(MANIFEST));
        assert_eq!(
            verify_system_file(&temp.0, "../invalid", &system)
                .unwrap_err()
                .to_string(),
            "invalid toolchain digest"
        );
    }

    #[test]
    fn verify_times_out_in_copied_tree_walk() {
        let temp = Temporary::new();
        let (digest, _) = fixture(&temp.0);
        // Prime the stat cache so the two entries require no hash reads.
        Verified::open_inventory(&temp.0, &digest).unwrap();
        let start = Instant::now();
        let deadline = start + Duration::from_secs(600);
        let mut calls = 0;
        let error = Verified::open_inventory_until(
            &temp.0,
            &digest,
            deadline,
            || {
                calls += 1;
                if calls == 4 { deadline } else { start }
            },
            true,
        )
        .unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::TimedOut);
    }

    #[test]
    fn read_only_inventory_does_not_write_a_verification_cache() {
        let temp = Temporary::new();
        let (digest, _) = fixture(&temp.0);
        Verified::open_inventory_until(
            &temp.0,
            &digest,
            Instant::now() + Duration::from_secs(5),
            Instant::now,
            false,
        )
        .unwrap();
        assert!(!temp.0.join(format!("{digest}.verified.json")).exists());
    }

    #[test]
    fn verify_times_out_in_system_tree_walk() {
        let temp = Temporary::new();
        let file = temp.0.join("system-file");
        fs::write(&file, b"fixture").unwrap();
        let entries = Entries::from([(("system", file), String::new())]);
        let start = Instant::now();
        let deadline = start + Duration::from_secs(600);
        let mut now = start;
        let error = verify_system_root(
            &temp.0,
            &entries,
            &mut || {
                let time = now;
                now = deadline;
                check_deadline(deadline, time)
            },
            &|_| invalid("unexpected mismatch"),
        )
        .unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::TimedOut);
    }

    #[test]
    fn import_watchdog_stops_the_worker() {
        assert_eq!(IMPORT_TIMEOUT, Duration::from_secs(3600));
        let temp = Temporary::new();
        let mut worker = Command::new("/bin/sh");
        worker
            .current_dir(&temp.0)
            .args(["-c", "echo $$ > worker; exec /bin/sleep 60"]);
        let start = Instant::now();
        let error = watch_import(&mut worker, Duration::from_secs(1)).unwrap_err();
        let pid = fs::read_to_string(temp.0.join("worker")).unwrap();
        assert!(!Path::new("/proc").join(pid.trim()).exists(), "worker was not reaped");
        assert!(
            start.elapsed() < Duration::from_secs(50),
            "watchdog waited for worker to exit"
        );
        assert_eq!(error.kind(), io::ErrorKind::TimedOut);
        assert_eq!(error.to_string(), "toolchain import timed out");
    }

    #[test]
    fn import_step_worker() {
        if std::env::var_os("ROUNDS_TEST_IMPORT_STEP").is_none() {
            return;
        }
        monitor_import_supervisor();
        let mut step = Command::new("/bin/sh");
        step.args([
            "-c",
            r#"trap 'echo term > got; wait' TERM; (trap '' TERM; exec /bin/sleep 60) &
               printf '%s %s\n' "$$" "$!" > step; wait"#,
        ]);
        // The monitor must see a step launched by another thread.
        std::thread::spawn(move || run(&mut step, Duration::from_secs(60)).unwrap())
            .join()
            .unwrap();
    }

    #[test]
    fn import_watchdog_ends_the_separate_step_group() {
        let temp = Temporary::new();
        let mut worker = Command::new(std::env::current_exe().unwrap());
        worker
            .current_dir(&temp.0)
            .args(["--exact", "toolchain::tests::import_step_worker"])
            .env("ROUNDS_TEST_IMPORT_STEP", "1")
            .stdout(Stdio::null());
        let error = watch_import(&mut worker, Duration::from_secs(2)).unwrap_err();
        let recorded = fs::read_to_string(temp.0.join("step")).unwrap();
        let mut pids = recorded.split_whitespace();
        let leader = pids.next().unwrap();
        let grandchild = pids.next().unwrap();
        let alive = [leader, grandchild].iter().any(|pid| {
            fs::read_to_string(format!("/proc/{pid}/stat")).is_ok_and(|stat| {
                let (_, rest) = stat.rsplit_once(") ").unwrap();
                !rest.starts_with("Z ") && !rest.starts_with("X ")
            })
        });
        if alive {
            crate::sys_unix::kill_group(leader.parse().unwrap(), libc::SIGKILL).unwrap();
        }
        assert_eq!(error.kind(), io::ErrorKind::TimedOut);
        assert!(!alive, "a member of the separate step group survived import timeout");
        assert!(temp.0.join("got").exists(), "watchdog step did not receive SIGTERM");
        assert!(
            !Path::new("/proc").join(leader).exists(),
            "watchdog did not reap step leader"
        );
    }

    #[test]
    fn step_timeout_sends_sigterm_before_sigkill() {
        let temp = Temporary::new();
        let mut command = Command::new("/bin/sh");
        command
            .current_dir(&temp.0)
            .args(["-c", "trap 'echo term > got; exit 0' TERM; /bin/sleep 14 & wait"]);
        let error = run(&mut command, Duration::from_secs(1)).unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::TimedOut);
        assert!(temp.0.join("got").exists(), "step did not receive SIGTERM");
    }

    #[test]
    fn timeout_kills_grandchild_that_ignores_term() {
        let temp = Temporary::new();
        let mut command = Command::new("/bin/sh");
        command.current_dir(&temp.0).args([
            "-c",
            r#"
            echo $$ > leader
            /bin/sh -c '
                trap "" TERM
                /bin/sleep 15 &
                echo $! > grandchild
                wait
            ' &
            wait
        "#,
        ]);
        let start = Instant::now();
        let result = run(&mut command, Duration::from_secs(1));
        let leader = fs::read_to_string(temp.0.join("leader")).unwrap();
        let grandchild = fs::read_to_string(temp.0.join("grandchild")).unwrap();
        let stat = fs::read_to_string(format!("/proc/{}/stat", grandchild.trim()));
        let alive = stat.is_ok_and(|stat| {
            let (_, rest) = stat.rsplit_once(") ").unwrap();
            !rest.starts_with("Z ") && !rest.starts_with("X ")
        });
        if alive {
            crate::sys_unix::kill_group(leader.trim().parse().unwrap(), libc::SIGKILL).unwrap();
        }
        let elapsed = start.elapsed();
        assert!(
            elapsed >= Duration::from_secs(11),
            "SIGKILL before the 10 s TERM grace: {elapsed:?}"
        );
        assert!(elapsed < Duration::from_secs(14), "step waited for natural exit");
        assert_eq!(result.unwrap_err().kind(), io::ErrorKind::TimedOut);
        assert!(!alive, "grandchild survived the timeout");
    }

    #[test]
    fn step_termination_failure_keeps_child_registered_and_refuses_next_step() {
        let active = Mutex::new(None);
        let mut command = Command::new("/bin/sleep");
        command.arg("30");
        let failure = run_step(&mut command, Duration::ZERO, &active, |_| {
            Err(io::Error::new(
                io::ErrorKind::PermissionDenied,
                "injected termination failure",
            ))
        });
        let mut child = active.lock().unwrap().take().expect("child registration lost");
        terminate_step(&mut child).unwrap();
        // Keep the already reaped handle in the slot to exercise refusal without
        // leaking a live process if the refusal regresses to a panic.
        *active.lock().unwrap() = Some(child);
        assert_eq!(failure.unwrap_err().kind(), io::ErrorKind::PermissionDenied);
        let refusal = run_step(&mut Command::new("/bin/true"), Duration::ZERO, &active, terminate_step);
        assert_eq!(
            refusal.unwrap_err().to_string(),
            "previous import step is still registered"
        );
    }

    fn injected_termination_failure() -> io::Error {
        io::Error::new(io::ErrorKind::PermissionDenied, "injected termination failure")
    }

    enum InjectedStop {
        Armed,
        Failed(u32),
    }

    thread_local! {
        static INJECTED_STOP: std::cell::Cell<Option<InjectedStop>> = const { std::cell::Cell::new(None) };
    }

    pub(super) fn fail_termination_if_armed(pid: u32) -> Option<io::Error> {
        INJECTED_STOP.with(|stop| {
            let previous = stop.take();
            if matches!(previous, Some(InjectedStop::Armed)) {
                stop.set(Some(InjectedStop::Failed(pid)));
                Some(injected_termination_failure())
            } else {
                stop.set(previous);
                None
            }
        })
    }

    #[test]
    fn run_reaps_local_step_after_failed_stop() {
        assert!(IMPORT_STEP.get().is_none());
        let mut command = Command::new("/bin/sleep");
        command.arg("30");

        INJECTED_STOP.set(Some(InjectedStop::Armed));
        let result = run(&mut command, Duration::ZERO);
        let Some(InjectedStop::Failed(pid)) = INJECTED_STOP.take() else {
            panic!("run did not attempt to terminate the step");
        };

        let reaped = !Path::new("/proc").join(pid.to_string()).exists();
        if !reaped {
            // Stop the child before reporting a regression. The unreaped leader
            // still owns this process group ID.
            crate::job::stop_empty_group(i32::try_from(pid).unwrap()).unwrap();
        }
        assert!(reaped, "run did not reap the leader after the failed stop");
        let error = result.unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::PermissionDenied);
        assert_eq!(error.to_string(), "injected termination failure");
    }

    #[test]
    fn import_worker_keeps_live_handle_after_failed_stop() {
        const WORKER: &str = "ROUNDS_TEST_IMPORT_FAILED_STOP";
        if std::env::var_os(WORKER).is_none() {
            // IMPORT_STEP is process-wide and cannot be reset between tests.
            let output = Command::new(std::env::current_exe().unwrap())
                .args([
                    "--exact",
                    "toolchain::tests::import_worker_keeps_live_handle_after_failed_stop",
                ])
                .env(WORKER, "1")
                .stdin(Stdio::null())
                .output()
                .unwrap();
            assert!(
                output.status.success(),
                "import worker test failed: {}",
                String::from_utf8_lossy(&output.stdout)
            );
            return;
        }

        let active = IMPORT_STEP.get_or_init(|| Mutex::new(None));
        let local = Mutex::new(None);
        let mut command = Command::new("/bin/sleep");
        command.arg("30");
        let result = run_with(&mut command, Duration::ZERO, &local, |_| {
            Err(injected_termination_failure())
        });
        let mut child = active
            .lock()
            .unwrap()
            .take()
            .expect("import step lost its registered handle");
        let alive = child.try_wait().unwrap().is_none();
        if alive {
            child.kill().unwrap();
            child.wait().unwrap();
        }

        assert!(local.lock().unwrap().is_none(), "import step used the local slot");
        assert!(
            alive,
            "forced cleanup reaped the import step before the supervisor could retry"
        );
        let error = result.unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::PermissionDenied);
        assert_eq!(error.to_string(), "injected termination failure");
    }

    fn live_group_members(pgid: i32) -> Vec<i32> {
        crate::job::processes()
            .unwrap()
            .into_iter()
            .filter(|stat| stat.pgid == pgid && !stat.zombie)
            .map(|stat| stat.pid)
            .collect()
    }

    #[test]
    fn local_run_kills_and_reaps_sigterm_ignoring_group_after_failed_stop() {
        assert!(IMPORT_STEP.get().is_none());
        let mut command = Command::new("/bin/sh");
        command.args(["-c", "trap '' TERM; /bin/sleep 30 & wait"]);
        let mut pgid = None;
        let mut ignored_term = false;
        let mut injected_at = None;
        let active = Mutex::new(None);
        let failure = run_with(&mut command, Duration::ZERO, &active, |child| {
            let group = i32::try_from(child.id()).unwrap();
            pgid = Some(group);
            let start = Instant::now();
            while live_group_members(group).len() < 2 && start.elapsed() < Duration::from_secs(5) {
                std::thread::sleep(Duration::from_millis(10));
            }
            if live_group_members(group).len() == 2 {
                crate::job::signal_group(group, libc::SIGTERM).unwrap();
                std::thread::sleep(Duration::from_millis(200));
                ignored_term = live_group_members(group).len() == 2;
            }
            injected_at = Some(Instant::now());
            Err(injected_termination_failure())
        });
        let elapsed = injected_at.unwrap().elapsed();
        let pgid = pgid.unwrap();
        let reaped = !Path::new("/proc").join(pgid.to_string()).exists();
        let start = Instant::now();
        let mut live = live_group_members(pgid);
        while !live.is_empty() && start.elapsed() < Duration::from_secs(1) {
            std::thread::sleep(Duration::from_millis(20));
            live = live_group_members(pgid);
        }
        if !live.is_empty() {
            crate::job::signal_group(pgid, libc::SIGKILL).unwrap();
        }
        if !reaped {
            let mut child = active.lock().unwrap().take().unwrap();
            child.kill().unwrap();
            child.wait().unwrap();
        }
        assert!(ignored_term, "leader and grandchild must both ignore SIGTERM");
        assert!(reaped, "leader not reaped");
        assert!(live.is_empty(), "group members survived: {live:?}");
        assert!(elapsed < FORCED_REAP_LIMIT + Duration::from_secs(1), "{elapsed:?}");
        let error = failure.unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::PermissionDenied);
        assert_eq!(error.to_string(), "injected termination failure");
    }

    #[test]
    fn forced_reap_is_bounded_when_the_leader_survives() {
        let mut child = Command::new("/bin/sleep").arg("8").spawn().unwrap();
        let pid = child.id();
        let start = Instant::now();
        let error =
            terminate_local_step(&mut child, |_| Err(injected_termination_failure()), |_, _| Ok(true)).unwrap_err();
        let elapsed = start.elapsed();
        child.kill().unwrap();
        child.wait().unwrap();
        assert!(elapsed >= FORCED_REAP_LIMIT, "{elapsed:?}");
        assert!(elapsed < FORCED_REAP_LIMIT + Duration::from_secs(2), "{elapsed:?}");
        assert_eq!(error.kind(), io::ErrorKind::PermissionDenied);
        assert_eq!(
            error.to_string(),
            format!(
                "injected termination failure; forced step cleanup failed: leader {pid} still live after 2 seconds"
            )
        );
    }

    #[test]
    fn forced_reap_reports_group_signal_failure_after_direct_kill() {
        let mut child = Command::new("/bin/sleep").arg("8").spawn().unwrap();
        let error = terminate_local_step(
            &mut child,
            |_| Err(injected_termination_failure()),
            |_, _| Err(io::Error::other("injected group signal failure")),
        )
        .unwrap_err();
        let status = child.try_wait().unwrap();
        if status.is_none() {
            child.kill().unwrap();
            child.wait().unwrap();
        }
        assert!(status.is_some(), "fallback did not reap the leader");
        assert_eq!(error.kind(), io::ErrorKind::PermissionDenied);
        assert_eq!(
            error.to_string(),
            "injected termination failure; forced step cleanup failed: injected group signal failure"
        );
    }

    // A hop whose destination is an unrecorded directory that
    // is not an ancestor of any system line is refused, even when later `..`
    // components lead back to a recorded executable.
    #[test]
    fn program_refuses_hop_into_unrecorded_directory() {
        use std::os::unix::fs::symlink;

        let temp = Temporary::new();
        let host = temp.0.join("host");
        fs::create_dir_all(host.join("opt/hidden")).unwrap();
        fs::create_dir_all(host.join("usr/lib")).unwrap();
        let real = host.join("opt/real");
        fs::write(&real, "").unwrap();
        fs::set_permissions(&real, fs::Permissions::from_mode(0o755)).unwrap();
        let dir_link = host.join("usr/lib/d");
        symlink(host.join("opt/hidden"), &dir_link).unwrap();
        let root = temp.0.join("toolchain");
        fs::create_dir_all(root.join("bin")).unwrap();
        let target = host.join("usr/lib/d/../real");
        symlink(&target, root.join("bin/x")).unwrap();
        let mut entries = Entries::from([
            (("link", "bin/x".into()), target.to_str().unwrap().into()),
            (
                ("link", dir_link.clone()),
                host.join("opt/hidden").to_str().unwrap().into(),
            ),
            (("system", real.clone()), hash_mode(&real).unwrap()),
        ]);
        let error = resolve_program(&root, &entries, "x").unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::InvalidData);
        assert!(error.to_string().contains("outside allowed roots"), "{error}");
        // Recording a system file below the directory makes it an allowed root.
        let below = host.join("opt/hidden/f");
        fs::write(&below, "").unwrap();
        entries.insert(("system", below.clone()), hash_mode(&below).unwrap());
        resolve_program(&root, &entries, "x").unwrap();
    }

    #[test]
    fn program_resolves_recorded_parent_components_physically() {
        let temp = Temporary::new();
        let host = temp.0.join("host");
        fs::create_dir_all(host.join("usr/bin")).unwrap();
        fs::create_dir_all(host.join("usr/lib/llvm/bin")).unwrap();
        let program = host.join("usr/lib/llvm/clang");
        fs::write(&program, "").unwrap();
        fs::set_permissions(&program, fs::Permissions::from_mode(0o755)).unwrap();
        let compiler = host.join("usr/bin/clang-21");
        let directory_link = host.join("usr/lib/alias");
        symlink("../lib/alias/../clang", &compiler).unwrap();
        symlink("llvm/bin", &directory_link).unwrap();
        let root = temp.0.join("toolchain");
        fs::create_dir_all(root.join("bin")).unwrap();
        let entry = root.join("bin/clang");
        // A parent component at "/" stays at "/".
        let target = Path::new("/..").join(compiler.strip_prefix("/").unwrap());
        symlink(&target, &entry).unwrap();
        let mut verified = Verified {
            root,
            digest: "fixture".into(),
            manifest: Manifest {
                entries: Entries::from([
                    (("link", "bin/clang".into()), target.to_str().unwrap().into()),
                    (("link", compiler.clone()), "../lib/alias/../clang".into()),
                    (("link", directory_link), "llvm/bin".into()),
                    (("system", program.clone()), hash_mode(&program).unwrap()),
                    // Authorize the directory hop to llvm/bin.
                    (("system", host.join("usr/lib/llvm/bin/another")), String::new()),
                ]),
            },
        };
        assert_eq!(verified.program("clang").unwrap(), entry);
        assert_eq!(entry.canonicalize().unwrap(), program);

        // A byte-different spelling of the same destination is a mismatch.
        fs::remove_file(&compiler).unwrap();
        symlink("../lib/./alias/../clang", &compiler).unwrap();
        assert_eq!(entry.canonicalize().unwrap(), program);
        assert_eq!(
            verified.program("clang").unwrap_err().kind(),
            io::ErrorKind::InvalidData
        );
        verified.manifest.entries.remove(&("link", compiler));
        assert_eq!(
            verified.program("clang").unwrap_err().kind(),
            io::ErrorKind::InvalidData
        );
    }

    #[test]
    fn program_refuses_relative_escape_even_to_recorded_system_file() {
        let temp = Temporary::new();
        let root = temp.0.join("toolchain");
        fs::create_dir_all(root.join("bin")).unwrap();
        let program = temp.0.join("escape");
        fs::write(&program, "").unwrap();
        fs::set_permissions(&program, fs::Permissions::from_mode(0o755)).unwrap();
        symlink("../../escape", root.join("bin/escape")).unwrap();
        let verified = Verified {
            root,
            digest: "fixture".into(),
            manifest: Manifest {
                entries: Entries::from([
                    (("link", "bin/escape".into()), "../../escape".into()),
                    (("system", program.clone()), hash_mode(&program).unwrap()),
                ]),
            },
        };
        assert_eq!(
            verified.program("escape").unwrap_err().kind(),
            io::ErrorKind::InvalidData
        );
    }

    #[test]
    fn view_argument_limit_is_checked_before_launch() {
        let args = vec![OsString::new(); 8001];
        assert!(check_view_limit(&args[..8000]).is_ok());
        assert_eq!(
            check_view_limit(&args).unwrap_err().kind(),
            io::ErrorKind::ArgumentListTooLong
        );
    }

    #[test]
    fn refuses_changed_file_even_with_same_size_and_mtime() {
        let temp = Temporary::new();
        let (digest, root) = fixture(&temp.0);
        Verified::open_inventory(&temp.0, &digest).unwrap();
        let path = root.join("compiler");
        let timestamp = fs::metadata(&path).unwrap().modified().unwrap();
        fs::set_permissions(&path, fs::Permissions::from_mode(0o644)).unwrap();
        fs::write(&path, b"Pinned bytes").unwrap();
        File::open(&path)
            .unwrap()
            .set_times(fs::FileTimes::new().set_modified(timestamp))
            .unwrap();
        fs::set_permissions(&path, fs::Permissions::from_mode(0o444)).unwrap();
        let error = Verified::open_inventory(&temp.0, &digest).unwrap_err();
        assert_eq!(
            error.to_string(),
            format!("refused: toolchain {digest} modified: compiler")
        );
    }

    #[test]
    fn refuses_extra_files_and_retargeted_links() {
        let temp = Temporary::new();
        let (digest, root) = fixture(&temp.0);
        fs::set_permissions(&root, fs::Permissions::from_mode(0o755)).unwrap();
        let extra = root.join("extra");
        fs::write(&extra, "unlisted").unwrap();
        fs::set_permissions(&root, fs::Permissions::from_mode(0o555)).unwrap();
        assert!(
            Verified::open_inventory(&temp.0, &digest)
                .unwrap_err()
                .to_string()
                .ends_with(": extra")
        );
        fs::set_permissions(&root, fs::Permissions::from_mode(0o755)).unwrap();
        fs::remove_file(extra).unwrap();
        fs::remove_file(root.join("compiler-link")).unwrap();
        symlink("alternate", root.join("compiler-link")).unwrap();
        fs::set_permissions(&root, fs::Permissions::from_mode(0o555)).unwrap();
        assert!(
            Verified::open_inventory(&temp.0, &digest)
                .unwrap_err()
                .to_string()
                .ends_with(": compiler-link")
        );
    }

    #[test]
    fn view_binds_leaf_files_and_running_binary() {
        let manifest = Manifest {
            entries: Entries::from([
                (("system", "/usr/bin/dash".into()), String::new()),
                (("link", "/bin/sh".into()), "dash".into()),
                (("host", "/etc/passwd".into()), "-  -".into()),
                (("file", "bin/ignored".into()), String::new()),
            ]),
        };
        let args = view_args(
            &manifest,
            Path::new("/toolchain"),
            Path::new("/ROUNDS-EXE"),
            Path::new("/job"),
            Some(Path::new("/cache")),
            Path::new("/job/src/windrivers2"),
        )
        .unwrap();
        assert_eq!(
            args,
            [
                "--die-with-parent",
                "--unshare-net",
                "--unshare-ipc",
                "--unshare-uts",
                "--proc",
                "/proc",
                "--dev",
                "/dev",
                "--symlink",
                "dash",
                "/bin/sh",
                "--ro-bind",
                "/etc/passwd",
                "/etc/passwd",
                "--ro-bind",
                "/usr/bin/dash",
                "/usr/bin/dash",
                "--ro-bind",
                "/toolchain",
                "/toolchain",
                "--ro-bind",
                "/ROUNDS-EXE",
                "/ROUNDS-EXE",
                "--bind",
                "/job",
                "/job",
                "--bind",
                "/cache",
                "/cache",
                "--size",
                "1073741824",
                "--tmpfs",
                "/tmp",
                "--chdir",
                "/job/src/windrivers2",
                "--",
            ]
        );
    }

    /// Build a toolchain under `parent/toolchains/` from `entries`; `inside` creates root-relative files and links.
    fn review_toolchain(parent: &Path, entries: &Entries, inside: &[(&str, Option<&str>, &[u8])]) -> (PathBuf, String) {
        let toolchains = parent.join("toolchains");
        fs::create_dir_all(&toolchains).unwrap();
        let manifest = manifest_text(entries).unwrap();
        let digest = sha256(manifest.as_bytes()).unwrap();
        let root = toolchains.join(&digest);
        fs::create_dir_all(root.join("bin")).unwrap();
        for (path, link, bytes) in inside {
            let full = root.join(path);
            match link {
                Some(target) => symlink(target, &full).unwrap(),
                None => {
                    fs::write(&full, bytes).unwrap();
                    fs::set_permissions(&full, fs::Permissions::from_mode(0o555)).unwrap();
                }
            }
        }
        for (name, bytes) in [(MANIFEST, manifest.as_bytes()), (DIGEST, digest.as_bytes())] {
            let path = root.join(name);
            fs::write(&path, bytes).unwrap();
            fs::set_permissions(path, fs::Permissions::from_mode(0o444)).unwrap();
        }
        fs::set_permissions(root.join("bin"), fs::Permissions::from_mode(0o555)).unwrap();
        fs::set_permissions(&root, fs::Permissions::from_mode(0o555)).unwrap();
        (toolchains, digest)
    }

    fn review_cleanup(toolchains: &Path) {
        for entry in fs::read_dir(toolchains).unwrap().flatten() {
            if entry.path().is_dir() {
                fs::set_permissions(entry.path(), fs::Permissions::from_mode(0o700)).unwrap();
                let _ = fs::set_permissions(entry.path().join("bin"), fs::Permissions::from_mode(0o700));
            }
        }
    }

    fn sys(path: &Path, bytes: &[u8], mode: u32) -> ((&'static str, PathBuf), String) {
        (
            ("system", path.into()),
            format!("{}  {mode:03o}", sha256(bytes).unwrap()),
        )
    }

    #[test]
    fn review_chain_length_matches_kernel_limit() {
        for (links, ok) in [(40usize, true), (41, false)] {
            let temp = Temporary::new();
            let bytes = b"#!/bin/sh\nexit 0\n";
            let hash = sha256(&bytes[..]).unwrap();
            let mut entries = Entries::from([(("file", "bin/end".into()), format!("{hash}  555"))]);
            let mut inside: Vec<(String, Option<String>)> = vec![("bin/end".into(), None)];
            // bin/wineserver -> l1 -> l2 ... -> end ; `links` symlinks in total.
            let names: Vec<String> = std::iter::once("wineserver".to_string())
                .chain((1..links).map(|i| format!("l{i}")))
                .collect();
            for (i, name) in names.iter().enumerate() {
                let target = names.get(i + 1).cloned().unwrap_or_else(|| "end".into());
                entries.insert(("link", format!("bin/{name}").into()), target.clone());
                inside.push((format!("bin/{name}"), Some(target)));
            }
            let borrowed: Vec<(&str, Option<&str>, &[u8])> = inside
                .iter()
                .map(|(p, l)| (p.as_str(), l.as_deref(), &bytes[..]))
                .collect();
            let (toolchains, digest) = review_toolchain(&temp.0, &entries, &borrowed);
            let verified = Verified::open_inventory(&toolchains, &digest).unwrap();
            let program = verified.program("wineserver");
            assert_eq!(program.is_ok(), ok, "links={links}");
            review_cleanup(&toolchains);
        }
    }

    #[test]
    fn review_unlisted_directory_link_outside_root_is_refused() {
        let temp = Temporary::new();
        let host = temp.0.join("host");
        fs::create_dir_all(host.join("real")).unwrap();
        let bytes = b"#!/bin/sh\nexit 0\n";
        fs::write(host.join("real/ws"), bytes).unwrap();
        fs::set_permissions(host.join("real/ws"), fs::Permissions::from_mode(0o755)).unwrap();
        symlink("real", host.join("alias")).unwrap();
        let via = host.join("alias/ws");
        let entries = Entries::from([
            (("link", "bin/wineserver".into()), via.to_str().unwrap().into()),
            sys(&host.join("real/ws"), bytes, 0o755),
        ]);
        let (toolchains, digest) = review_toolchain(
            &temp.0,
            &entries,
            &[("bin/wineserver", Some(via.to_str().unwrap()), b"")],
        );
        let verified = Verified::open_inventory(&toolchains, &digest).unwrap();
        assert!(verified.program("wineserver").is_err(), "unlisted dir link accepted");
        review_cleanup(&toolchains);
    }

    #[test]
    fn review_non_executable_terminal_is_refused() {
        let temp = Temporary::new();
        let host = temp.0.join("host");
        fs::create_dir_all(&host).unwrap();
        let bytes = b"#!/bin/sh\nexit 0\n";
        let target = host.join("ws");
        fs::write(&target, bytes).unwrap();
        fs::set_permissions(&target, fs::Permissions::from_mode(0o644)).unwrap();
        let entries = Entries::from([
            (("link", "bin/wineserver".into()), target.to_str().unwrap().into()),
            sys(&target, bytes, 0o644),
        ]);
        let (toolchains, digest) = review_toolchain(
            &temp.0,
            &entries,
            &[("bin/wineserver", Some(target.to_str().unwrap()), b"")],
        );
        let verified = Verified::open_inventory(&toolchains, &digest).unwrap();
        assert!(verified.program("wineserver").is_err());
        review_cleanup(&toolchains);
    }
}
