use super::*;
use crate::result::Caller;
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
    pub caller: &'a Caller,
}

pub fn import(request: Import<'_>) -> io::Result<String> {
    import_with(
        request.state,
        request.caller,
        |scratch| {
            let root = scratch.join("toolchain-import");
            let digest = prepare(request, scratch, &root)?;
            Ok((root, digest))
        },
        |toolchains, digest| Verified::open(toolchains, digest).map(|_| ()),
    )
}

fn import_with(
    state: &State,
    caller: &Caller,
    prepare: impl FnOnce(&Path) -> io::Result<(PathBuf, String)>,
    verify_existing: impl FnOnce(&Path, &str) -> io::Result<()>,
) -> io::Result<String> {
    let scheduler = state.scheduler()?;
    // DESIGN §4.4 step 2: acquire toolchain before releasing scheduler.
    let publication_lock = state
        .try_toolchain_lock()?
        .ok_or_else(|| invalid("refused: toolchain lock held (another import or gc)"))?;
    drop(scheduler);
    let id = format!("import-{}", std::process::id());
    let scratch = state.path(format!("toolchain/.{id}"))?;
    let toolchains = state.path("toolchain")?;
    fs::create_dir_all(&toolchains)?;
    let mut scratch_event = Event::path("toolchain-partial", &id, &scratch);
    checkpoint("before-intent");
    state.ledger()?.record(&mut scratch_event, Op::Intent)?;
    checkpoint("after-intent");
    eprintln!(
        "toolchain import outputs: {}, {}",
        scratch.display(),
        toolchains.display()
    );
    fs::create_dir(&scratch)?;
    checkpoint("after-mkdir");
    let result = prepare(&scratch).and_then(|(root, digest)| {
        let destination = state.path(toolchains.join(&digest))?;
        let mut published = Event::path("toolchain", &digest, &destination);
        published.card = caller.card;
        published.owner = Some(caller.agent.clone());
        if destination.try_exists()? {
            verify_existing(&toolchains, &digest)?;
            published.bytes = Some(crate::job::directory_size(&destination)?);
            state.ledger()?.record(&mut published, Op::Created)?;
        } else {
            publish(state, &scratch, &publication_lock, &root, &mut published)?;
        }
        Ok(digest)
    });
    state.ledger()?.record(&mut scratch_event, Op::Removing)?;
    checkpoint("scratch-removing");
    remove_partial(state, &scratch)?;
    checkpoint("scratch-removed");
    scratch_event.bytes = Some(0);
    state.ledger()?.record(&mut scratch_event, Op::Removed)?;
    checkpoint("scratch-recorded");
    result
}

fn prepare(request: Import<'_>, scratch: &Path, root: &Path) -> io::Result<String> {
    let staging = request.staging.canonicalize()?;
    let system_list = fs::read_to_string(request.system_list)?;
    check_staging(&staging)?;
    fs::create_dir_all(scratch.join("tmp"))?;
    fs::create_dir_all(scratch.join("home"))?;
    fs::create_dir(root)?;
    fs::create_dir(root.join("bin"))?;
    stage_d3dcompiler(&staging, root, inputs::D3DCOMPILER, request.shader_compiler_note)?;
    stage_cuda_fixture(&staging, root)?;
    let mut system = System::parse(&system_list)?;
    copy_tree(&staging.join("sdk"), &root.join("sdk"), false)?;
    checkpoint("during-copy");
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
    for path in inputs::CATALOG_TOOLS.iter().skip(1) {
        let path = Path::new(path);
        symlink(
            Path::new("..").join(path),
            root.join("bin").join(path.file_name().unwrap()),
        )?;
    }

    let versions = system.versions(scratch, root)?;
    system.add_libraries(root)?;
    fs::write(root.join("SYSTEM-VERSIONS"), versions)?;
    for host in inputs::HOST {
        let path = PathBuf::from(host);
        if !path.is_file() {
            return Err(invalid(format!("missing host file: {host}")));
        }
        system.entries.insert(("host", path), "-  -".into());
    }
    wine_base(root, scratch, &system.entries)?;
    // The digest covers the final permissions. The manifest files themselves
    // are written after sealing the children.
    seal(root, false)?;
    record_staged_entries(root, &mut system.entries)?;
    check_manifest_requirements(root, &system.entries, import_program_error)?;
    let manifest = manifest_text(&system.entries)?;
    let digest = sha256(manifest.as_bytes())?;
    write_read_only(&root.join(MANIFEST), manifest.as_bytes())?;
    write_read_only(&root.join(DIGEST), format!("{digest}\n").as_bytes())?;

    Ok(digest)
}

fn stage_cuda_fixture(staging: &Path, root: &Path) -> io::Result<()> {
    let source = staging.join("cuda-fixture");
    match fs::symlink_metadata(&source) {
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(()),
        Err(err) => return Err(err),
        Ok(meta) if !meta.is_dir() => return Err(invalid("expected cuda-fixture directory")),
        Ok(_) => {}
    }
    let entries = fs::read_dir(&source)?.collect::<io::Result<Vec<_>>>()?;
    let extra = if entries.len() == inputs::CUDA_FIXTURE.len() {
        &[][..]
    } else if entries.len() == inputs::CUDA_FIXTURE.len() + inputs::NVUMD_FIXTURE.len() {
        inputs::NVUMD_FIXTURE
    } else {
        return Err(invalid("cuda-fixture requires the base or complete nvumd input set"));
    };
    for (name, expected) in inputs::CUDA_FIXTURE.iter().chain(extra) {
        let destination = root.join("cuda-fixture").join(name);
        copy_file(&source.join(name), &destination, false)?;
        if sha256_file(&destination)? != *expected {
            return Err(invalid(format!("CUDA fixture has unexpected digest: {name}")));
        }
    }
    Ok(())
}

fn stage_d3dcompiler(
    staging: &Path,
    root: &Path,
    (path, expected_digest): (&str, &str),
    shader_compiler_note: Option<&str>,
) -> io::Result<()> {
    copy_file(&staging.join(path), &root.join(path), false)?;
    if sha256_file(root.join(path))? != expected_digest
        && shader_compiler_note.is_none_or(|note| note.trim().is_empty())
    {
        return Err(invalid(format!("d3dcompiler input has unexpected digest: {path}")));
    }
    if let Some(note) = shader_compiler_note {
        fs::write(root.join("SHADER-COMPILER-NOTE"), note)?;
    }
    Ok(())
}

fn record_staged_entries(root: &Path, entries: &mut Entries) -> io::Result<()> {
    walk(root, &mut |path, metadata| {
        let relative = path.strip_prefix(root).expect("walk stays within root");
        if metadata.is_file() {
            entries.insert(("file", relative.into()), hash_mode(path)?);
        } else if metadata.is_symlink() {
            entries.insert(("link", relative.into()), path_field(&fs::read_link(path)?)?.to_owned());
        }
        Ok(())
    })
}

fn publish(
    state: &State,
    scratch: &Path,
    lock: &crate::state::StateLock,
    root: &Path,
    published: &mut Event,
) -> io::Result<()> {
    let destination = published
        .path
        .clone()
        .ok_or_else(|| invalid("missing publication path"))?;
    let digest = &published.id;
    let id = scratch
        .file_name()
        .and_then(OsStr::to_str)
        .and_then(|name| name.strip_prefix('.'))
        .ok_or_else(|| invalid("missing import ID"))?;
    let partial = state.path(format!("toolchain/{digest}.partial.{id}"))?;
    let mut staged = Event::path("toolchain-partial", &format!("{digest}.{id}"), &partial);
    state.ledger()?.record(&mut staged, Op::Intent)?;
    checkpoint("before-stage-rename");
    fs::rename(root, &partial)?;
    checkpoint("after-stage-rename");
    // A cross-directory rename on Linux requires write permission on the
    // moved directory to update its parent entry. Seal it in the final parent.
    set_mode(&partial, mode(&fs::metadata(&partial)?) & !0o222)?;
    state.ledger()?.record(published, Op::Intent)?;
    checkpoint("before-publish-rename");
    state.publish(&partial, &destination, lock)?;
    checkpoint("after-publish-rename");
    published.bytes = Some(crate::job::directory_size(&destination)?);
    state.ledger()?.record(published, Op::Created)?;
    checkpoint("after-created");
    staged.bytes = published.bytes;
    state.ledger()?.record(&mut staged, Op::Removed)?;
    checkpoint("after-staged-removed");
    Ok(())
}

pub(crate) fn remove_partial(state: &State, path: &Path) -> io::Result<()> {
    // Imported trees are sealed before publication. Make only the private
    // directories writable so an unprivileged coordinator can remove them.
    fn unseal(path: &Path) -> io::Result<()> {
        let metadata = match fs::symlink_metadata(path) {
            Ok(metadata) => metadata,
            Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(()),
            Err(error) => return Err(error),
        };
        if metadata.is_dir() {
            set_mode(path, mode(&metadata) | 0o700)?;
            for entry in fs::read_dir(path)? {
                unseal(&entry?.path())?;
            }
        }
        Ok(())
    }
    let path = state.path(path)?;
    state.check_removal(&path)?;
    unseal(&path)?;
    state.remove(path)
}

fn checkpoint(_name: &str) {
    #[cfg(test)]
    if std::env::var("ROUNDS_TEST_IMPORT_CUT").as_deref() == Ok(_name) {
        fs::write(std::env::var_os("ROUNDS_TEST_IMPORT_READY").unwrap(), _name).unwrap();
        loop {
            std::thread::park();
        }
    }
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
    fn parse(text: &str) -> io::Result<Self> {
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

    fn resolve(&mut self, path: &Path) -> io::Result<PathBuf> {
        resolve_path(
            path,
            None,
            &mut |link, target| {
                self.entries.insert(("link", link.into()), path_field(target)?.into());
                Ok(())
            },
            &|_| Ok(()),
        )
    }

    fn visit(&mut self, path: &Path, expand: bool) -> io::Result<()> {
        let resolved = self.resolve(path)?;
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
                // Xvfb has no version switch; xkbcomp's is -version.
                "Xvfb" | "xkbcomp" => capture(
                    clean_command("/usr/bin/dpkg-query", scratch).args([
                        "-W",
                        "-f=${Package} ${Version}\n",
                        if program == "Xvfb" { "xvfb" } else { "x11-xkb-utils" },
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
    inputs::CATALOG_TOOLS
        .iter()
        .chain([&inputs::D3DCOMPILER.0])
        .map(PathBuf::from)
        .chain(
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

fn import_program_error(name: &str, reason: &str) -> io::Error {
    invalid(format!("refused: toolchain program {name} does not resolve: {reason}"))
}

pub(super) fn check_manifest_requirements(
    root: &Path,
    entries: &Entries,
    program_error: impl Fn(&str, &str) -> io::Error,
) -> io::Result<()> {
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
    for name in inputs::PROGRAMS.split_whitespace() {
        let program = Path::new("bin").join(name);
        if !entries.contains_key(&("link", program)) {
            return Err(program_error(name, "missing bin link"));
        }
        resolve_program(root, entries, name).map_err(|error| program_error(name, &error.to_string()))?;
    }
    for path in inputs::SYSTEM_FILES {
        let physical = system.resolve(Path::new(path)).map_err(|error| {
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
        .stdin(Stdio::null())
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
    use super::super::tests::Temporary;
    use super::*;

    fn caller(card: Option<u32>) -> Caller {
        Caller {
            role: crate::result::Role::Coordinator,
            agent: "import-fixture".into(),
            card,
        }
    }

    #[test]
    fn gc_keeps_new_and_reused_imports_until_all_caller_cards_are_done() {
        use crate::board::{Board, BoardError, CardRead};

        struct ClosedCards<'a>(&'a [u32]);
        impl Board for ClosedCards<'_> {
            fn card_column(&self, card: u32) -> Result<CardRead, BoardError> {
                Ok(CardRead {
                    card,
                    column: if self.0.contains(&card) { "done" } else { "in_progress" }.into(),
                    read_utc: crate::state::utc_now(),
                })
            }
        }

        let temp = Temporary::new();
        fs::create_dir_all(temp.0.join("src/.git")).unwrap();
        fs::create_dir(temp.0.join("tmp")).unwrap();
        let state = State::open(&temp.0).unwrap();
        let config = temp.0.join("src/rounds.toml");
        fs::write(
            &config,
            format!(
                "[toolchain]\ndriver = \"{}\"\nrust = \"rust-1.100.0\"\n",
                "a".repeat(64)
            ),
        )
        .unwrap();

        // Substitute a small manifest for system provisioning; keep the real
        // import transaction, digest verification, ledger and GC provider.
        let import = |card| {
            import_with(
                &state,
                &caller(Some(card)),
                |scratch| {
                    let root = scratch.join("toolchain-import");
                    fs::create_dir(&root)?;
                    let payload = b"fixture compiler";
                    write_read_only(&root.join("compiler"), payload)?;
                    set_mode(&root.join("compiler"), 0o444)?;
                    let entries = Entries::from([(
                        ("file", PathBuf::from("compiler")),
                        format!("{}  444", sha256(payload.as_slice())?),
                    )]);
                    let manifest = manifest_text(&entries)?;
                    let digest = sha256(manifest.as_bytes())?;
                    write_read_only(&root.join(MANIFEST), manifest.as_bytes())?;
                    write_read_only(&root.join(DIGEST), digest.as_bytes())?;
                    Ok((root, digest))
                },
                |toolchains, digest| Verified::open_inventory(toolchains, digest).map(|_| ()),
            )
            .unwrap()
        };
        let collect = |closed, apply| {
            crate::gc::collect_live(&state, &ClosedCards(closed), &config, apply)
                .unwrap()
                .removals
        };
        let digest = import(475);
        let path = state.path(format!("toolchain/{digest}")).unwrap();
        assert!(
            collect(&[], true).is_empty() && path.exists(),
            "new import lost its open caller card"
        );

        assert_eq!(import(476), digest);
        assert!(
            collect(&[476], false).is_empty(),
            "reuse discarded the original open caller card"
        );
        assert!(
            collect(&[475], true).is_empty() && path.exists(),
            "reused import lost its open caller card"
        );

        assert_eq!(collect(&[475, 476], true).len(), 1);
        assert!(!path.exists());
        let ledger = state.ledger().unwrap();
        let operations: Vec<_> = ledger
            .events()
            .iter()
            .filter(|event| event.id == digest)
            .map(|event| event.op)
            .collect();
        assert_eq!(
            operations,
            [Op::Intent, Op::Created, Op::Created, Op::Removing, Op::Removed]
        );
    }

    #[test]
    fn import_checkpoint_worker() {
        let Some(workspace) = std::env::var_os("ROUNDS_TEST_IMPORT_WORKSPACE") else {
            return;
        };
        let state = State::open(Path::new(&workspace)).unwrap();
        import_with(
            &state,
            &caller(None),
            |scratch| {
                let input = Path::new(&workspace).join("input");
                let root = scratch.join("toolchain-import");
                fs::create_dir(&root)?;
                copy_file(&input, &root.join("payload"), false)?;
                checkpoint("during-copy");
                write_read_only(&root.join(MANIFEST), b"manifest fixture")?;
                seal(&root, false)?;
                Ok((root, sha256(b"manifest fixture".as_slice())?))
            },
            |_, _| unreachable!(),
        )
        .unwrap();
    }

    #[test]
    fn recovery_removes_legacy_double_dot_partial() {
        let temp = Temporary::new();
        fs::create_dir_all(temp.0.join("src/.git")).unwrap();
        fs::create_dir(temp.0.join("tmp")).unwrap();
        let state = State::open(&temp.0).unwrap();
        let digest = "a".repeat(64);
        let id = format!("{digest}..import-123");
        let path = state.path(format!("toolchain/{digest}.partial..import-123")).unwrap();
        fs::create_dir_all(path.join("subdir")).unwrap();
        fs::write(path.join("subdir/payload"), b"legacy partial").unwrap();
        seal(&path, true).unwrap();
        let mut event = Event::path("toolchain-partial", &id, &path);
        state.ledger().unwrap().record(&mut event, Op::Intent).unwrap();

        drop(state.scheduler().unwrap());
        assert!(!path.exists());
        assert_eq!(state.ledger().unwrap().events().last().unwrap().op, Op::Failed);
    }

    fn check_live_import(state: &State, pid: u32, cut: &str, workspace: &Path) -> io::Result<()> {
        // Fail promptly if either unrelated lock is still held by the importer.
        drop(state.lock("scheduler", Duration::ZERO)?);
        drop(state.lock("mirror", Duration::ZERO)?);
        let ledger = state.path("state/ledger.jsonl")?;
        let before = fs::read(&ledger)?;
        drop(state.scheduler()?);
        let refused = import(Import {
            staging: workspace,
            system_list: &workspace.join("unused-system-list"),
            state,
            shader_compiler_note: None,
            caller: &caller(None),
        });
        if !matches!(refused, Err(ref error) if error.kind() == io::ErrorKind::InvalidData
            && error.to_string() == "refused: toolchain lock held (another import or gc)")
        {
            return Err(io::Error::other(format!("{cut}: second import returned {refused:?}")));
        }
        let scratch = state.path(format!("toolchain/.import-{pid}"))?;
        if !scratch.is_dir() || fs::read(ledger)? != before {
            return Err(io::Error::other(format!("{cut}: recovery changed live import state")));
        }
        let digest = sha256(b"manifest fixture".as_slice())?;
        let entry = match cut {
            "during-copy" => scratch.join("toolchain-import/payload"),
            "after-stage-rename" => state.path(format!("toolchain/{digest}.partial.import-{pid}/payload"))?,
            _ => state.path(format!("toolchain/{digest}/payload"))?,
        };
        if fs::read(&entry)? != b"import fixture" {
            return Err(io::Error::other(format!("{cut}: live import payload changed")));
        }
        Ok(())
    }

    #[test]
    fn import_recovers_after_each_ledger_boundary() {
        let cuts = [
            "before-intent",
            "after-intent",
            "after-mkdir",
            "during-copy",
            "before-stage-rename",
            "after-stage-rename",
            "before-publish-rename",
            "after-publish-rename",
            "after-created",
            "after-staged-removed",
            "scratch-removing",
            "scratch-removed",
            "scratch-recorded",
        ];
        for (index, cut) in cuts.into_iter().enumerate() {
            let temp = Temporary::new();
            let workspace = &temp.0;
            fs::create_dir_all(workspace.join("src/.git")).unwrap();
            fs::create_dir(workspace.join("tmp")).unwrap();
            fs::write(workspace.join("input"), b"import fixture").unwrap();
            let ready = workspace.join("ready");
            let mut worker = Command::new(std::env::current_exe().unwrap())
                .args([
                    "--exact",
                    "toolchain::provision::tests::import_checkpoint_worker",
                    "--nocapture",
                ])
                .env("ROUNDS_TEST_IMPORT_WORKSPACE", workspace)
                .env("ROUNDS_TEST_IMPORT_READY", &ready)
                .env("ROUNDS_TEST_IMPORT_CUT", cut)
                .stdout(Stdio::null())
                .spawn()
                .unwrap();
            let start = Instant::now();
            let reached = loop {
                if ready.exists() {
                    break true;
                }
                if worker.try_wait().unwrap().is_some() || start.elapsed() >= Duration::from_secs(5) {
                    break false;
                }
                std::thread::sleep(Duration::from_millis(5));
            };
            let worker_id = worker.id();
            let state = State::open(workspace).unwrap();
            let live_check = if reached
                && matches!(
                    cut,
                    "during-copy" | "after-stage-rename" | "after-publish-rename" | "scratch-removing"
                ) {
                check_live_import(&state, worker_id, cut, workspace)
            } else {
                Ok(())
            };
            let _ = worker.kill();
            worker.wait().unwrap();
            assert!(reached, "{cut}: worker did not reach checkpoint");
            live_check.unwrap();

            drop(state.scheduler().unwrap());
            let toolchains = state.path("toolchain").unwrap();
            let entries: Vec<_> = fs::read_dir(&toolchains).unwrap().collect::<Result<_, _>>().unwrap();
            let published = index >= 7;
            assert_eq!(entries.len(), usize::from(published), "{cut}: stranded partial");
            if published {
                let root = entries[0].path();
                assert_eq!(fs::read(root.join("payload")).unwrap(), b"import fixture", "{cut}");
                assert_eq!(fs::read(root.join(MANIFEST)).unwrap(), b"manifest fixture", "{cut}");
                fs::set_permissions(root, fs::Permissions::from_mode(0o700)).unwrap();
            }
            let ledger_path = state.path("state/ledger.jsonl").unwrap();
            if index == 0 {
                assert!(!ledger_path.exists(), "{cut}");
                continue;
            }
            let events = crate::state::read_lines::<Event>(&ledger_path).unwrap();
            let terminal = |kind, id: &str| {
                events
                    .iter()
                    .rev()
                    .find(|event| event.kind == kind && event.id == id)
                    .unwrap_or_else(|| panic!("{cut}: missing {kind} {id} in {events:?}"))
            };
            let scratch = format!("import-{worker_id}");
            assert_eq!(
                terminal("toolchain-partial", &scratch).op,
                if index >= 10 { Op::Removed } else { Op::Failed },
                "{cut}: scratch ledger",
            );
            if index >= 4 {
                let digest = sha256(b"manifest fixture".as_slice()).unwrap();
                let staged = terminal("toolchain-partial", &format!("{digest}.{scratch}"));
                assert_eq!(
                    staged.path.as_deref().and_then(Path::file_name),
                    Some(OsStr::new(&format!("{digest}.partial.{scratch}"))),
                    "{cut}: staging path",
                );
                assert_eq!(
                    staged.op,
                    if index >= 9 { Op::Removed } else { Op::Failed },
                    "{cut}: staging ledger",
                );
                if index >= 6 {
                    let publication = terminal("toolchain", &digest);
                    assert_eq!(
                        publication.op,
                        if index >= 8 { Op::Created } else { Op::Failed },
                        "{cut}"
                    );
                    assert_eq!(publication.keep, (index == 7).then_some(true), "{cut}");
                }
            }
            let ledger = fs::read(&ledger_path).unwrap();
            drop(state.scheduler().unwrap());
            assert_eq!(
                fs::read(ledger_path).unwrap(),
                ledger,
                "{cut}: second recovery mutated ledger"
            );
        }
    }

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
    fn cuda_fixture_is_optional_and_rejects_a_mismatched_binary() {
        let temp = super::super::tests::Temporary::new();
        let staging = temp.0.join("staging");
        let root = temp.0.join("output");
        fs::create_dir(&staging).unwrap();
        stage_cuda_fixture(&staging, &root).unwrap();
        let fixture = staging.join("cuda-fixture");
        fs::create_dir(&fixture).unwrap();
        for (name, _) in inputs::CUDA_FIXTURE {
            fs::write(fixture.join(name), b"wrong version").unwrap();
        }
        let error = stage_cuda_fixture(&staging, &root).unwrap_err();
        assert_eq!(error.to_string(), "CUDA fixture has unexpected digest: nvcuda64.dll");
    }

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
    fn stages_pinned_d3dcompiler_without_note() {
        let temp = super::super::tests::Temporary::new();
        let staging = temp.0.join("staging");
        let root = temp.0.join("toolchain");
        let (path, _) = inputs::D3DCOMPILER;
        let dll = b"pinned DLL fixture";
        let expected_digest = sha256(dll.as_slice()).unwrap();
        fs::create_dir_all(staging.join(path).parent().unwrap()).unwrap();
        fs::write(staging.join(path), dll).unwrap();

        stage_d3dcompiler(&staging, &root, (path, &expected_digest), None).unwrap();

        assert_eq!(fs::read(root.join(path)).unwrap(), dll);
        assert!(!root.join("SHADER-COMPILER-NOTE").exists());
    }

    #[test]
    fn stages_alternate_d3dcompiler_with_note_and_records_both() {
        let temp = super::super::tests::Temporary::new();
        let staging = temp.0.join("staging");
        let root = temp.0.join("toolchain");
        let (path, pinned_digest) = inputs::D3DCOMPILER;
        let dll = b"alternate DLL fixture";
        let note = "Use the redistributable from the alternate kit.";
        let actual_digest = sha256(dll.as_slice()).unwrap();
        assert_ne!(actual_digest, pinned_digest);
        fs::create_dir_all(staging.join(path).parent().unwrap()).unwrap();
        fs::write(staging.join(path), dll).unwrap();

        stage_d3dcompiler(&staging, &root, inputs::D3DCOMPILER, Some(note)).unwrap();

        let note_path = "SHADER-COMPILER-NOTE";
        assert_eq!(fs::read_to_string(root.join(note_path)).unwrap(), note);
        let mut entries = Entries::new();
        record_staged_entries(&root, &mut entries).unwrap();
        let manifest = manifest_text(&entries).unwrap();
        let note_digest = sha256(note.as_bytes()).unwrap();
        assert!(
            manifest
                .lines()
                .any(|line| line.starts_with(&format!("file  {actual_digest}  "))
                    && line.ends_with(&format!("  {path}")))
        );
        assert!(manifest.lines().any(
            |line| line.starts_with(&format!("file  {note_digest}  ")) && line.ends_with(&format!("  {note_path}"))
        ));
    }

    #[test]
    fn import_refuses_missing_or_modified_d3dcompiler() {
        let temp = super::super::tests::Temporary::new();
        let root = &temp.0;
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        let state = State::open(root).unwrap();
        let staging = root.join("staging");
        for directory in inputs::DIRECTORIES {
            fs::create_dir_all(staging.join(directory)).unwrap();
        }
        let compiler = staging.join("d3dcompiler/d3dcompiler_47.dll");
        for path in required_staging_files() {
            let file = staging.join(path);
            fs::create_dir_all(file.parent().unwrap()).unwrap();
            if file != compiler {
                fs::write(file, "fixture").unwrap();
            }
        }
        let system_list = root.join("system-list");
        fs::write(&system_list, "").unwrap();
        let caller = Caller {
            role: crate::result::Role::Coordinator,
            agent: "import-fixture".into(),
            card: None,
        };
        let request = |shader_compiler_note| Import {
            state: &state,
            caller: &caller,
            staging: &staging,
            system_list: &system_list,
            shader_compiler_note,
        };
        let missing = import(request(Some("Alternate kit"))).unwrap_err();
        assert_eq!(
            missing.to_string(),
            "missing staging file: d3dcompiler/d3dcompiler_47.dll"
        );
        fs::create_dir_all(compiler.parent().unwrap()).unwrap();
        fs::write(compiler, "modified DLL").unwrap();
        let modified = import(request(None)).unwrap_err();
        assert_eq!(
            modified.to_string(),
            "d3dcompiler input has unexpected digest: d3dcompiler/d3dcompiler_47.dll"
        );
    }

    #[test]
    fn verify_refusal_names_missing_bin_link() {
        assert_verify_refusal_names_bin_link(false);
    }

    #[test]
    fn verify_refusal_names_unresolved_bin_link() {
        assert_verify_refusal_names_bin_link(true);
    }

    fn assert_verify_refusal_names_bin_link(record_dangling_link: bool) {
        let temp = super::super::tests::Temporary::new();
        let root = temp.0.join("toolchain");
        for directory in inputs::DIRECTORIES {
            fs::create_dir_all(root.join(directory)).unwrap();
        }
        let mut entries = Entries::new();
        for path in required_staging_files().chain(["SYSTEM-VERSIONS", "wine-base/system.reg"].map(PathBuf::from)) {
            let file = root.join(&path);
            fs::create_dir_all(file.parent().unwrap()).unwrap();
            write_read_only(&file, b"fixture").unwrap();
            entries.insert(("file", path), hash_mode(&file).unwrap());
        }
        let program = inputs::PROGRAMS.split_whitespace().next().unwrap();
        if record_dangling_link {
            let path = Path::new("bin").join(program);
            let target = temp.0.join("missing").join(program);
            fs::create_dir_all(root.join("bin")).unwrap();
            symlink(&target, root.join(&path)).unwrap();
            entries.insert(("link", path), target.to_str().unwrap().into());
        }
        let manifest = manifest_text(&entries).unwrap();
        let digest = sha256(manifest.as_bytes()).unwrap();
        write_read_only(&root.join(MANIFEST), manifest.as_bytes()).unwrap();
        write_read_only(&root.join(DIGEST), digest.as_bytes()).unwrap();
        seal(&root, true).unwrap();
        let published = temp.0.join(&digest);
        fs::rename(root, &published).unwrap();

        // The inventory is valid; the refusal must come from the program check.
        let inventory = Verified::open_inventory(&temp.0, &digest);
        let verified = Verified::open(&temp.0, &digest);
        walk(&published, &mut |path, metadata| {
            if metadata.is_dir() {
                set_mode(path, 0o700)?;
            }
            Ok(())
        })
        .unwrap();

        assert!(inventory.is_ok(), "{:?}", inventory.err());
        let error = verified.map(|_| ()).expect_err("invalid bin link must be refused");
        assert_eq!(error.kind(), io::ErrorKind::InvalidData);
        assert_eq!(
            error.to_string(),
            format!("refused: toolchain {digest} modified: bin/{program}")
        );
    }

    #[test]
    fn import_requirements_refuse_a_recorded_program_chain_that_escapes() {
        use crate::toolchain::tests::Temporary;
        let temp = Temporary::new();
        let root = temp.0.join("toolchain");
        fs::create_dir_all(root.join("bin")).unwrap();
        for directory in inputs::DIRECTORIES {
            fs::create_dir_all(root.join(directory)).unwrap();
        }
        let mut entries: Entries = required_staging_files()
            .chain(["SYSTEM-VERSIONS", "wine-base/system.reg"].map(PathBuf::from))
            .map(|path| (("file", path), String::new()))
            .collect();
        let name = inputs::PROGRAMS.split_whitespace().next().unwrap();
        let target = temp.0.join("escape");
        fs::write(&target, "").unwrap();
        fs::set_permissions(&target, fs::Permissions::from_mode(0o755)).unwrap();
        let program = Path::new("bin").join(name);
        symlink("../../escape", root.join(&program)).unwrap();
        entries.insert(("link", program), "../../escape".into());
        entries.insert(("system", target.clone()), hash_mode(&target).unwrap());
        let error = check_manifest_requirements(&root, &entries, import_program_error).unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::InvalidData);
        assert!(
            error.to_string().contains(&format!(
                "refused: toolchain program {name} does not resolve: relative link escapes toolchain root"
            )),
            "{error}"
        );
    }

    #[test]
    fn import_system_list_requires_recipe_programs() {
        for program in [
            "x86_64-w64-mingw32-ar",
            "grep",
            "tail",
            "as",
            "spirv-as",
            "realpath",
            "timeout",
            "spirv-val",
            "x86_64-w64-mingw32-dlltool",
        ] {
            let omitted = Path::new("/usr/bin").join(program);
            let paths = inputs::PROGRAMS
                .split_whitespace()
                .map(|name| Path::new("/usr/bin").join(name))
                .chain(
                    inputs::SYSTEM_ROOTS
                        .iter()
                        .chain(inputs::SYSTEM_FILES)
                        .map(PathBuf::from),
                )
                .filter(|path| *path != omitted)
                .collect();
            let error = required_system_paths(&paths).expect_err("recipe program omission must be refused");
            assert_eq!(error.kind(), io::ErrorKind::InvalidData);
            assert!(error.to_string().contains(omitted.to_str().unwrap()), "{error}");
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
