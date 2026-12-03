use super::*;
use crate::state::{Event, Op, State};
use std::collections::{BTreeMap, BTreeSet};
use std::ffi::OsStr;
use std::os::unix::fs::symlink;

const STEP: Duration = Duration::from_secs(30);
const WINE_TIMEOUT: Duration = Duration::from_secs(600);

pub struct Import<'a> {
    pub staging: &'a Path,
    pub system_list: &'a Path,
    pub state: &'a State,
    pub shader_compiler_note: Option<&'a str>,
}

pub fn import(request: Import<'_>) -> io::Result<String> {
    let state = request.state;
    // Recover previous intents before taking the reservation shared with recovery.
    state.scheduler()?;
    let publication_lock = state.lock("mirror", STEP)?;
    let id = format!("import-{}", std::process::id());
    let scratch = state.path(format!("toolchain/.{id}"))?;
    let toolchains = state.path("toolchain")?;
    fs::create_dir_all(&toolchains)?;
    let mut scratch_event = Event::path("toolchain-partial", &id, &scratch);
    state.ledger()?.record(&mut scratch_event, Op::Intent)?;
    eprintln!(
        "toolchain import outputs: {}, {}",
        scratch.display(),
        toolchains.display()
    );
    fs::create_dir(&scratch)?;
    let result = import_inner(request, &scratch, &toolchains, &publication_lock);
    state.ledger()?.record(&mut scratch_event, Op::Removing)?;
    state.remove(scratch)?;
    scratch_event.bytes = Some(0);
    state.ledger()?.record(&mut scratch_event, Op::Removed)?;
    result
}

fn import_inner(request: Import<'_>, scratch: &Path, toolchains: &Path, lock: &File) -> io::Result<String> {
    let state = request.state;
    let staging = request.staging.canonicalize()?;
    let mut system = System::read(request.system_list)?;
    check_staging(&staging)?;
    let root = scratch.join("toolchain-import");
    fs::create_dir_all(scratch.join("tmp"))?;
    fs::create_dir_all(scratch.join("home"))?;
    fs::create_dir(&root)?;
    fs::create_dir(root.join("bin"))?;
    copy_tree(&staging.join("sdk"), &root.join("sdk"), false)?;
    copy_tree(&staging.join("wdk"), &root.join("wdk"), false)?;
    for path in inputs::CATALOG_TOOLS {
        copy_file(&staging.join(path), &root.join(path), false)?;
    }
    for (path, hash) in inputs::SHADER_FILES {
        let path = Path::new("shader-compiler").join(path);
        copy_file(&staging.join(&path), &root.join(&path), false)?;
        if sha256_file(root.join(&path))? != *hash
            && request.shader_compiler_note.is_none_or(|note| note.trim().is_empty())
        {
            return Err(invalid(format!(
                "shader compiler input has unexpected digest: {}",
                path.display()
            )));
        }
    }
    if let Some(note) = request.shader_compiler_note {
        fs::write(root.join("SHADER-COMPILER-NOTE"), note)?;
    }
    for path in inputs::CATALOG_TOOLS.iter().skip(1) {
        let path = Path::new(path);
        symlink(
            Path::new("..").join(path),
            root.join("bin").join(path.file_name().unwrap()),
        )?;
    }

    let versions = system.versions(scratch, &root)?;
    system.add_libraries(&root)?;
    fs::write(root.join("SYSTEM-VERSIONS"), versions)?;
    for host in inputs::HOST {
        let path = PathBuf::from(host);
        if !path.is_file() {
            return Err(invalid(format!("missing host file: {host}")));
        }
        system.entries.insert(("host", path), "-  -".into());
    }
    wine_base(&root, scratch, &system.entries)?;
    // The digest covers the final permissions. The manifest files themselves
    // are written after sealing the children.
    seal(&root, false)?;
    walk(&root, &mut |path, metadata| {
        let relative = path.strip_prefix(&root).expect("walk stays within root");
        if metadata.is_file() {
            system.entries.insert(("file", relative.into()), hash_mode(path)?);
        } else if metadata.is_symlink() {
            system
                .entries
                .insert(("link", relative.into()), path_field(&fs::read_link(path)?)?.to_owned());
        }
        Ok(())
    })?;
    let manifest = manifest_text(&system.entries)?;
    let digest = sha256(manifest.as_bytes())?;
    write_read_only(&root.join(MANIFEST), manifest.as_bytes())?;
    write_read_only(&root.join(DIGEST), format!("{digest}\n").as_bytes())?;
    set_mode(&root, mode(&fs::metadata(&root)?) & !0o222)?;

    let destination = state.path(toolchains.join(&digest))?;
    if destination.exists() {
        Verified::open(toolchains, &digest)?;
        return Ok(digest);
    }
    let id = scratch
        .file_name()
        .and_then(OsStr::to_str)
        .ok_or_else(|| invalid("missing import ID"))?;
    let partial = state.path(toolchains.join(format!("{digest}.partial.{id}")))?;
    let mut staged = Event::path("toolchain-partial", &format!("{digest}.{id}"), &partial);
    state.ledger()?.record(&mut staged, Op::Intent)?;
    fs::rename(&root, &partial)?;
    let mut published = Event::path("toolchain", &digest, &destination);
    state.ledger()?.record(&mut published, Op::Intent)?;
    state.publish(&partial, &destination, lock)?;
    published.bytes = Some(crate::job::directory_size(&destination)?);
    state.ledger()?.record(&mut published, Op::Created)?;
    staged.bytes = published.bytes;
    state.ledger()?.record(&mut staged, Op::Removed)?;
    Ok(digest)
}

fn set_mode(path: &Path, mode: u32) -> io::Result<()> {
    fs::set_permissions(path, fs::Permissions::from_mode(mode))
}

fn write_read_only(path: &Path, bytes: &[u8]) -> io::Result<()> {
    let mut file = File::options().write(true).create_new(true).mode(0o444).open(path)?;
    file.write_all(bytes)?;
    file.sync_all()
}

use std::os::unix::fs::OpenOptionsExt as _;

fn seal(path: &Path, include_root: bool) -> io::Result<()> {
    let metadata = fs::symlink_metadata(path)?;
    if metadata.is_dir() {
        for entry in fs::read_dir(path)? {
            seal(&entry?.path(), true)?;
        }
    }
    if include_root && !metadata.is_symlink() {
        set_mode(path, mode(&metadata) & !0o222)?;
        File::open(path)?.sync_all()?;
    }
    Ok(())
}

pub(super) fn copy_tree(source: &Path, destination: &Path, writable: bool) -> io::Result<()> {
    let metadata = fs::symlink_metadata(source)?;
    if metadata.is_symlink() {
        return symlink(fs::read_link(source)?, destination);
    }
    if !metadata.is_dir() {
        return copy_file(source, destination, writable);
    }
    fs::create_dir(destination)?;
    for entry in fs::read_dir(source)? {
        let entry = entry?;
        copy_tree(&entry.path(), &destination.join(entry.file_name()), writable)?;
    }
    let permissions = mode(&metadata) | if writable { 0o200 } else { 0 };
    File::open(destination)?.set_times(fs::FileTimes::new().set_modified(metadata.modified()?))?;
    set_mode(destination, permissions)
}

fn copy_file(source: &Path, destination: &Path, writable: bool) -> io::Result<()> {
    let metadata = fs::symlink_metadata(source).map_err(|error| {
        if error.kind() == io::ErrorKind::NotFound {
            invalid(format!("missing staging file: {}", source.display()))
        } else {
            error
        }
    })?;
    if !metadata.is_file() {
        return Err(invalid(format!("expected regular file: {}", source.display())));
    }
    fs::create_dir_all(destination.parent().expect("destination has a parent"))?;
    let mut file = File::options().write(true).create_new(true).open(destination)?;
    io::copy(&mut File::open(source)?, &mut file)?;
    file.set_times(fs::FileTimes::new().set_modified(metadata.modified()?))?;
    set_mode(destination, mode(&metadata) | if writable { 0o200 } else { 0 })
}

struct System {
    entries: Entries,
    programs: BTreeMap<String, PathBuf>,
}

impl System {
    fn read(path: &Path) -> io::Result<Self> {
        let text = fs::read_to_string(path)?;
        let paths: BTreeSet<_> = text
            .lines()
            .map(str::trim)
            .filter(|line| !line.is_empty() && !line.starts_with('#'))
            .map(PathBuf::from)
            .collect();
        let programs = required_system_paths(&paths)?;
        for root in inputs::SYSTEM_ROOTS {
            if !Path::new(root).is_dir() {
                return Err(invalid(format!("missing system directory: {root}")));
            }
        }
        for file in inputs::SYSTEM_FILES {
            if !Path::new(file).is_file() {
                return Err(invalid(format!("missing system file: {file}")));
            }
        }
        for program in programs.values() {
            if !program.is_file() {
                return Err(invalid(format!("missing system program: {}", program.display())));
            }
        }
        let mut system = Self {
            entries: Entries::new(),
            programs,
        };
        for link in ["/bin", "/sbin", "/lib", "/lib64"] {
            let path = PathBuf::from(link);
            let target = fs::read_link(&path)?;
            system.entries.insert(("link", path), path_field(&target)?.into());
        }
        for path in paths {
            if !path.is_absolute()
                || !safe_path(&path)
                || path.starts_with("/proc")
                || path.starts_with("/dev")
                || path.starts_with("/root")
                || path.starts_with("/tmp")
            {
                return Err(invalid(format!("invalid system path: {}", path.display())));
            }
            system.visit(&path, true)?;
        }
        Ok(system)
    }

    fn resolve(&mut self, path: &Path, depth: u8) -> io::Result<PathBuf> {
        if depth > 40 {
            return Err(invalid(format!("too many symlinks: {}", path.display())));
        }
        let mut resolved = PathBuf::from("/");
        for component in path.components() {
            match component {
                Component::RootDir | Component::CurDir => (),
                Component::ParentDir => {
                    resolved.pop();
                }
                Component::Normal(name) => {
                    let child = resolved.join(name);
                    if fs::symlink_metadata(&child)?.is_symlink() {
                        let target = fs::read_link(&child)?;
                        self.entries.insert(("link", child), path_field(&target)?.into());
                        resolved = self.resolve(&resolved.join(target), depth + 1)?;
                    } else {
                        resolved = child;
                    }
                }
                Component::Prefix(_) => return Err(invalid("unexpected path prefix")),
            }
        }
        Ok(resolved)
    }

    fn visit(&mut self, path: &Path, expand: bool) -> io::Result<()> {
        let resolved = self.resolve(path, 0)?;
        let metadata = fs::metadata(&resolved)?;
        if metadata.is_dir() {
            if expand {
                for entry in fs::read_dir(&resolved)? {
                    let entry = entry?;
                    let metadata = fs::symlink_metadata(entry.path())?;
                    if !excluded(&entry.path(), &metadata) {
                        self.visit(&entry.path(), !metadata.is_symlink())?;
                    }
                }
            }
        } else if metadata.is_file() && !self.entries.contains_key(&("system", resolved.clone())) {
            self.entries.insert(("system", resolved.clone()), hash_mode(&resolved)?);
        }
        Ok(())
    }

    fn versions(&mut self, scratch: &Path, root: &Path) -> io::Result<String> {
        let programs = self.programs.clone();
        let mut versions = BTreeMap::new();
        for (program, path) in programs {
            symlink(&path, root.join("bin").join(&program))?;
            // wineboot has no version switch; it delegates to Wine.
            let (binary, arg) = match program.as_str() {
                "openssl" => (path.as_path(), "version"),
                "wineboot" | "wineserver" | "wineserver-stable" => (Path::new("/usr/bin/wine"), "--version"),
                _ => (path.as_path(), "--version"),
            };
            let output = match program.as_str() {
                "dash" | "sh" => capture(
                    clean_command("/usr/bin/dpkg-query", scratch).args(["-W", "-f=dash ${Version}\n", "dash"]),
                    STEP,
                    scratch,
                )?,
                "test" | "false" => capture(
                    clean_command("/usr/bin/dpkg-query", scratch).args([
                        "-W",
                        "-f=coreutils ${Version}\n",
                        "coreutils",
                    ]),
                    STEP,
                    scratch,
                )?,
                _ => capture(clean_command(binary, scratch).arg(arg), STEP, scratch)?,
            };
            let output = String::from_utf8_lossy(&output);
            let line = output.lines().next().unwrap_or("");
            if program == "make" && !supported_make(line) {
                return Err(invalid(format!("GNU make >= 4.4 required: {line}")));
            }
            versions.insert(path, line.to_owned());
        }
        let mut result = String::new();
        for (path, version) in versions {
            use std::fmt::Write as _;
            writeln!(result, "{}  {version}", path_field(&path)?).expect("writing to a String");
        }
        Ok(result)
    }

    fn add_libraries(&mut self, root: &Path) -> io::Result<()> {
        let mut pending: Vec<_> = self
            .entries
            .keys()
            .filter(|(kind, _)| *kind == "system")
            .map(|(_, path)| path.clone())
            .collect();
        pending.extend(inputs::CATALOG_TOOLS.iter().skip(1).map(|name| root.join(name)));
        let mut seen = BTreeSet::new();
        while let Some(binary) = pending.pop() {
            if !seen.insert(binary.clone()) {
                continue;
            }
            let dependencies = elf::read(&binary)?;
            let mut paths = Vec::new();
            for name in &dependencies.names {
                paths.push(dependencies.resolve(&binary, name)?);
            }
            paths.extend(dependencies.interpreter);
            for path in paths {
                self.visit(&path, false)?;
                pending.push(path.canonicalize()?);
            }
        }
        Ok(())
    }
}

fn required_staging_files() -> impl Iterator<Item = PathBuf> {
    inputs::CATALOG_TOOLS.iter().map(PathBuf::from).chain(
        inputs::SHADER_FILES
            .iter()
            .map(|(path, _)| Path::new("shader-compiler").join(path)),
    )
}

fn check_staging(staging: &Path) -> io::Result<()> {
    for directory in inputs::DIRECTORIES {
        if !fs::symlink_metadata(staging.join(directory)).is_ok_and(|metadata| metadata.is_dir()) {
            return Err(invalid(format!("missing staging directory: {directory}")));
        }
    }
    for file in required_staging_files() {
        if !fs::symlink_metadata(staging.join(&file)).is_ok_and(|metadata| metadata.is_file()) {
            return Err(invalid(format!("missing staging file: {}", file.display())));
        }
    }
    Ok(())
}

pub(super) fn check_manifest_requirements(root: &Path, entries: &Entries) -> io::Result<()> {
    for directory in inputs::DIRECTORIES {
        if !root.join(directory).is_dir() {
            return Err(invalid(*directory));
        }
    }
    for path in required_staging_files().chain(["SYSTEM-VERSIONS", "wine-base/system.reg"].map(PathBuf::from)) {
        if !entries.contains_key(&("file", path.clone())) {
            return Err(invalid(path.display().to_string()));
        }
    }
    let mut system = System {
        entries: Entries::new(),
        programs: BTreeMap::new(),
    };
    let programs = inputs::PROGRAMS
        .split_whitespace()
        .map(|name| Path::new("bin").join(name));
    for program in programs {
        if !entries.contains_key(&("link", program.clone())) {
            return Err(invalid(program.display().to_string()));
        }
        let target = fs::read_link(root.join(&program))?;
        let physical = system.resolve(&target, 0).map_err(|error| {
            if error.kind() == io::ErrorKind::NotFound {
                invalid(target.display().to_string())
            } else {
                error
            }
        })?;
        if !entries.contains_key(&("system", physical)) {
            return Err(invalid(target.display().to_string()));
        }
    }
    for path in inputs::SYSTEM_FILES {
        let physical = system.resolve(Path::new(path), 0).map_err(|error| {
            if error.kind() == io::ErrorKind::NotFound {
                invalid(*path)
            } else {
                error
            }
        })?;
        if !entries.contains_key(&("system", physical)) {
            return Err(invalid(*path));
        }
    }
    for (key, value) in system.entries {
        if entries.get(&key) != Some(&value) {
            return Err(invalid(key.1.display().to_string()));
        }
    }
    for path in inputs::SYSTEM_ROOTS {
        if !included_roots(entries).contains(&Path::new(path)) {
            return Err(invalid(*path));
        }
    }
    for path in inputs::HOST {
        if !entries.contains_key(&("host", PathBuf::from(path))) {
            return Err(invalid(*path));
        }
    }
    Ok(())
}

fn required_system_paths(paths: &BTreeSet<PathBuf>) -> io::Result<BTreeMap<String, PathBuf>> {
    let mut programs = BTreeMap::new();
    let mut missing = Vec::new();
    for program in inputs::PROGRAMS.split_whitespace() {
        let path = Path::new("/usr/bin").join(program);
        let bin = Path::new("/bin").join(program);
        let llvm = Path::new("/usr/lib/llvm-21/bin").join(program);
        if let Some(found) = paths
            .get(&path)
            .or_else(|| paths.get(&bin))
            .or_else(|| paths.get(&llvm))
        {
            programs.insert(program.into(), found.clone());
        } else {
            missing.push(path);
        }
    }
    for required in inputs::SYSTEM_ROOTS.iter().chain(inputs::SYSTEM_FILES) {
        let path = Path::new(required);
        if !paths.contains(path) {
            missing.push(path.into());
        }
    }
    if !missing.is_empty() {
        return Err(invalid(format!("missing system inputs: {missing:?}")));
    }
    Ok(programs)
}

fn supported_make(line: &str) -> bool {
    line.strip_prefix("GNU Make ").is_some_and(|version| {
        let mut fields = version.split('.');
        let major = fields.next().and_then(|part| part.parse::<u32>().ok());
        let minor = fields.next().and_then(|part| part.parse::<u32>().ok());
        matches!((major, minor), (Some(4), Some(4..)) | (Some(5..), Some(_)))
    })
}

pub(super) fn clean_command(program: impl AsRef<Path>, scratch: &Path) -> Command {
    let mut command = Command::new(program.as_ref());
    command
        .env_clear()
        .env("PATH", "/usr/bin:/bin")
        .env("LC_ALL", "C")
        .env("TZ", "UTC")
        .env("HOME", scratch.join("home"))
        .env("TMPDIR", scratch.join("tmp"))
        .env("TMP", scratch.join("tmp"))
        .env("TEMP", scratch.join("tmp"))
        .env("WINEPREFIX", scratch.join("wine"))
        .env("WINEDEBUG", "-all")
        .env("WINEDLLOVERRIDES", "mscoree,mshtml=d");
    command
}

fn wine_base(root: &Path, scratch: &Path, entries: &Entries) -> io::Result<()> {
    for directory in ["tmp", "home"] {
        fs::create_dir_all(scratch.join(directory))?;
    }
    let mut args = system_view(entries)?;
    args.push("--unshare-pid".into());
    mount(&mut args, "--bind", scratch);
    args.extend([
        "--".into(),
        "/bin/sh".into(),
        "-c".into(),
        "wineboot --init && wineserver --wait".into(),
    ]);
    let mut command = sandbox(scratch, args)?;
    command.env_clear();
    command
        .envs(
            clean_command("/usr/bin/wine", scratch)
                .get_envs()
                .filter_map(|(name, value)| value.map(|value| (name, value))),
        )
        .env("PATH", root.join("bin"))
        .env("WINEPREFIX", root.join("wine-base"));
    run(&mut command, WINE_TIMEOUT)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rejects_make_without_shell_environment_propagation() {
        assert!(!supported_make("GNU Make 4.3"));
        assert!(!supported_make("Other Make 9.9"));
        assert!(supported_make("GNU Make 4.4"));
        assert!(supported_make("GNU Make 4.4.1"));
        assert!(supported_make("GNU Make 5.0"));
    }
}

#[cfg(test)]
mod requirements {
    use super::*;

    #[test]
    fn names_every_required_staging_input_omitted_from_import() {
        let temp = super::super::tests::Temporary::new();
        let staging = &temp.0;
        for directory in inputs::DIRECTORIES {
            fs::create_dir_all(staging.join(directory)).unwrap();
        }
        for file in required_staging_files() {
            let file = staging.join(file);
            fs::create_dir_all(file.parent().unwrap()).unwrap();
            fs::write(file, "fixture").unwrap();
        }
        check_staging(staging).unwrap();
        let omitted = staging.join("omitted-input");
        for path in inputs::DIRECTORIES
            .iter()
            .map(PathBuf::from)
            .chain(required_staging_files())
        {
            let original = staging.join(&path);
            fs::rename(&original, &omitted).unwrap();
            let error = check_staging(staging).unwrap_err();
            assert!(error.to_string().ends_with(path.to_str().unwrap()), "{error}");
            fs::rename(&omitted, &original).unwrap();
        }
    }

    #[test]
    fn names_every_required_program_or_system_input_omitted_from_import() {
        let paths: BTreeSet<_> = inputs::PROGRAMS
            .split_whitespace()
            .map(|program| Path::new("/usr/bin").join(program))
            .chain(
                inputs::SYSTEM_ROOTS
                    .iter()
                    .chain(inputs::SYSTEM_FILES)
                    .map(PathBuf::from),
            )
            .collect();
        required_system_paths(&paths).unwrap();
        for path in &paths {
            let mut variant = paths.clone();
            variant.remove(path);
            let error = required_system_paths(&variant).unwrap_err();
            assert!(error.to_string().contains(path.to_str().unwrap()), "{error}");
        }
    }
}
