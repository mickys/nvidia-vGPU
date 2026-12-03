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
use std::process::{Command, Stdio};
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
        let deadline = Instant::now() + Duration::from_secs(600);
        let now = Instant::now;
        let verified = Self::open_inventory_until(toolchains, name, deadline, now)?;
        if !name.starts_with("rust-") {
            provision::check_manifest_requirements(&verified.root, &verified.manifest.entries).map_err(|error| {
                if error.kind() == io::ErrorKind::InvalidData {
                    invalid(format!("refused: toolchain {name} modified: {error}"))
                } else {
                    error
                }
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
        )
    }

    fn open_inventory_until(
        toolchains: &Path,
        name: &str,
        deadline: Instant,
        mut now: impl FnMut() -> Instant,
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
        if !rust && current != previous {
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
        let mut pending = entry.clone();
        // Follow at most the kernel's symlink limit, checking directory links too.
        'resolve: for _ in 0..=40 {
            let mut resolved = PathBuf::new();
            let mut components = pending.components();
            while let Some(component) = components.next() {
                resolved.push(component.as_os_str());
                let metadata = fs::symlink_metadata(&resolved).map_err(|error| {
                    if error.kind() == io::ErrorKind::NotFound {
                        mismatch()
                    } else {
                        error
                    }
                })?;
                let local = resolved.strip_prefix(&self.root).ok();
                let key = local.unwrap_or(&resolved);
                if metadata.is_symlink() {
                    let target = fs::read_link(&resolved)?;
                    if !safe_path(&target)
                        || !self
                            .manifest
                            .entries
                            .get(&("link", key.to_owned()))
                            .is_some_and(|expected| target.as_os_str() == expected.as_str())
                    {
                        return Err(mismatch());
                    }
                    pending = resolved
                        .parent()
                        .ok_or_else(mismatch)?
                        .join(target)
                        .join(components.as_path());
                    continue 'resolve;
                }
                if components.as_path().as_os_str().is_empty() {
                    let kind = if local.is_some() { "file" } else { "system" };
                    if metadata.is_file()
                        && mode(&metadata) & 0o111 != 0
                        && self.manifest.entries.contains_key(&(kind, key.to_owned()))
                    {
                        return Ok(entry);
                    }
                    return Err(mismatch());
                }
            }
        }
        Err(mismatch())
    }

    pub fn digest(&self) -> &str {
        &self.digest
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
    let mut file = File::options()
        .write(true)
        .read(true)
        .create_new(true)
        .open(&temporary)?;
    fs::remove_file(temporary)?;
    let separator = args
        .iter()
        .position(|arg| arg == "--")
        .ok_or_else(|| invalid("missing bubblewrap command"))?;
    for arg in &args[..separator] {
        file.write_all(arg.as_bytes())?;
        file.write_all(&[0])?;
    }
    use std::io::Seek as _;
    file.rewind()?;
    let mut command = Command::new("/usr/bin/bwrap");
    command.args(["--args", "0"]).args(&args[separator..]).stdin(file);
    Ok(command)
}

fn run(command: &mut Command, timeout: Duration) -> io::Result<()> {
    use std::os::unix::process::CommandExt as _;
    let mut child = command.process_group(0).spawn()?;
    let start = Instant::now();
    loop {
        if let Some(status) = child.try_wait()? {
            return if status.success() {
                Ok(())
            } else {
                Err(io::Error::other(format!("{command:?}: exited with {status}")))
            };
        }
        if start.elapsed() >= timeout {
            crate::job::stop_child(&mut child, true)?;
            return Err(io::Error::new(io::ErrorKind::TimedOut, format!("{command:?}")));
        }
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
    fn verify_times_out_in_copied_tree_walk() {
        let temp = Temporary::new();
        let (digest, _) = fixture(&temp.0);
        // Prime the stat cache so the two entries require no hash reads.
        Verified::open_inventory(&temp.0, &digest).unwrap();
        let start = Instant::now();
        let deadline = start + Duration::from_secs(600);
        let mut calls = 0;
        let error = Verified::open_inventory_until(&temp.0, &digest, deadline, || {
            calls += 1;
            if calls == 4 { deadline } else { start }
        })
        .unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::TimedOut);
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
    fn timeout_kills_grandchild_that_ignores_term() {
        let temp = Temporary::new();
        let mut command = Command::new("/bin/sh");
        command.current_dir(&temp.0).args([
            "-c",
            r#"
            echo $$ > leader
            /bin/sh -c '
                trap "" TERM
                /bin/sleep 60 &
                echo $! > grandchild
                wait
            ' &
            wait
        "#,
        ]);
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
        assert_eq!(result.unwrap_err().kind(), io::ErrorKind::TimedOut);
        assert!(!alive, "grandchild survived the timeout");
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
                "--chdir",
                "/job/src/windrivers2",
                "--",
            ]
        );
    }
}
