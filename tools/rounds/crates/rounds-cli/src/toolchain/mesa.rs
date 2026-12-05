use std::collections::{BTreeMap, BTreeSet};
use std::ffi::OsString;
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Write};
use std::os::unix::fs::{DirBuilderExt, MetadataExt, symlink};
use std::path::{Component, Path, PathBuf};
use std::process::Command;
use std::time::{Duration, Instant};

use rounds_core::exchange::{Exchange, process};
use rounds_core::sha256;
use rounds_core::state::State;
use rounds_core::toolchain::Verified;
use serde::{Deserialize, Serialize};

use super::refusal;

const MESA_26_3: &str = "0a6fa60abb737d26ac8a316a4aad7c9ddf64f9e4";
const TIMEOUT: Duration = Duration::from_secs(600);
const LIBCLANG: &str = "libclang";
const MESON_HOST_TOOLS: [&str; 3] = ["ninja", "bindgen", "cbindgen"];
const PATCH: &str = "tools/patches/mesa-26.3-nak-only.patch";
const PATCH_SHA: &str = "cae9ba6863e136148227c286ca3cd40e967c10aa8bdfb2a2161cf3aee6abab51";
const TARGET_FILE: &str = "src/nouveau/compiler/meson.build";
const DEPS: &str = "idep_nak, idep_vtn, idep_nir, idep_compiler, idep_mesautil, idep_nvidia_headers";
const USAGE: &str = "rounds toolchain mesa-prepare --mode <attach|standalone|full> --out <private-build-root> --mesa <repo> --vkd3d <repo> --recipe <toml>";

#[derive(Clone, Copy, PartialEq, Deserialize, Serialize)]
#[serde(rename_all = "lowercase")]
enum Mode {
    Attach,
    Standalone,
    Full,
}

#[derive(Clone, Copy, PartialEq, Deserialize, Serialize)]
#[serde(rename_all = "lowercase")]
enum Arch {
    Amd64,
    X86,
}

impl Arch {
    fn settings(self) -> (&'static str, &'static str, &'static str, &'static str) {
        match self {
            Self::Amd64 => ("x86_64-w64-mingw32", "x86_64-pc-windows-gnu", "x86_64", "pei-x86-64"),
            Self::X86 => ("i686-w64-mingw32", "i686-pc-windows-gnu", "x86", "pei-i386"),
        }
    }
}

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct Pin {
    path: PathBuf,
    sha256: String,
}

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct Recipe {
    project_commit: String,
    mesa_commit: String,
    vkd3d_commit: String,
    arch: Arch,
    tools: BTreeMap<String, Pin>,
    host_frontend: Option<Pin>,
    windows_frontend: Option<Pin>,
    frontend_dll: Option<Pin>,
}

impl Recipe {
    fn validate(&self, mode: Mode) -> io::Result<()> {
        for rev in [&self.project_commit, &self.mesa_commit, &self.vkd3d_commit] {
            if rev.len() != 40 || !rev.bytes().all(lower_hex) {
                return Err(refusal("recipe revisions must be full lowercase commit IDs"));
            }
        }
        if mode == Mode::Standalone && self.mesa_commit != MESA_26_3 {
            return Err(refusal("standalone requires the pinned Mesa 26.3.0 commit"));
        }
        if mode != Mode::Standalone && self.arch != Arch::Amd64 {
            return Err(refusal("attach and full Mesa preparation require amd64"));
        }
        match (&self.host_frontend, &self.windows_frontend, &self.frontend_dll, mode) {
            (Some(_), Some(_), None, Mode::Attach | Mode::Full) | (None, None, Some(_), Mode::Standalone) => Ok(()),
            _ => Err(refusal("recipe frontend inputs do not match preparation mode")),
        }
    }
}

fn lower_hex(byte: u8) -> bool {
    matches!(byte, b'0'..=b'9' | b'a'..=b'f')
}

fn spelling(path: &Path) -> io::Result<&str> {
    path.to_str()
        .filter(|text| !text.chars().any(|c| c.is_control() || matches!(c, '\'' | '\\' | ':')))
        .ok_or_else(|| refusal("unrepresentable Mesa preparation path"))
}

fn canonical(path: &Path) -> io::Result<PathBuf> {
    spelling(path)?;
    let path = path.canonicalize()?;
    spelling(&path)?;
    Ok(path)
}

fn digest(path: &Path, deadline: Instant) -> io::Result<String> {
    struct DeadlineReader(File, Instant);

    impl Read for DeadlineReader {
        fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
            remaining(self.1)?;
            self.0.read(buf)
        }
    }

    if !path.metadata()?.is_file() {
        return Err(refusal("expected regular file"));
    }
    sha256(DeadlineReader(File::open(path)?, deadline))
}

fn verify_pin(pin: &Pin, deadline: Instant) -> io::Result<()> {
    canonical(&pin.path)?;
    if !pin.path.is_absolute()
        || pin.sha256.len() != 64
        || !pin.sha256.bytes().all(lower_hex)
        || digest(&pin.path, deadline)? != pin.sha256
    {
        return Err(refusal(&format!("invalid input pin: {}", pin.path.display())));
    }
    Ok(())
}

struct Arguments {
    mode: Mode,
    out: PathBuf,
    mesa: PathBuf,
    vkd3d: PathBuf,
    recipe: PathBuf,
}

fn arguments(args: &[OsString]) -> io::Result<Arguments> {
    let bad = || io::Error::new(io::ErrorKind::InvalidInput, USAGE);
    let mut flags = BTreeMap::new();
    for pair in args.chunks(2) {
        let [key, value] = pair else { return Err(bad()) };
        let key = key.to_str().ok_or_else(bad)?;
        if flags.insert(key, value).is_some() {
            return Err(bad());
        }
    }
    if flags.len() != 5 {
        return Err(bad());
    }
    let mode = match flags.remove("--mode").and_then(|mode| mode.to_str()) {
        Some("attach") => Mode::Attach,
        Some("standalone") => Mode::Standalone,
        Some("full") => Mode::Full,
        _ => return Err(bad()),
    };
    let mut take = |key| flags.remove(key).map(PathBuf::from).ok_or_else(bad);
    Ok(Arguments {
        mode,
        out: take("--out")?,
        mesa: take("--mesa")?,
        vkd3d: take("--vkd3d")?,
        recipe: take("--recipe")?,
    })
}

fn output_path(state: &State, out: &Path, inputs: &[&Path]) -> io::Result<PathBuf> {
    spelling(out)?;
    let path = state.path(out)?;
    let parent = path.parent().ok_or_else(|| refusal("missing output parent"))?;
    if !parent.is_dir()
        || path == state.tmp()
        || path.starts_with(state.tmp().join("toolchain"))
        || !path.starts_with(state.tmp())
        || inputs
            .iter()
            .any(|input| path.starts_with(input) || input.starts_with(&path))
    {
        return Err(refusal(
            "output must be a private directory under tmp, separate from inputs",
        ));
    }
    let expected = if out.is_absolute() {
        out.to_path_buf()
    } else {
        state.tmp().join(out)
    };
    if path.as_os_str() != expected.as_os_str() {
        return Err(refusal("aliased preparation output path"));
    }
    spelling(&path)?;
    Ok(path)
}

fn resolve_tools(recipe: &mut Recipe, mode: Mode, verified: Option<&Verified>, deadline: Instant) -> io::Result<()> {
    let (mingw, ..) = recipe.arch.settings();
    let mut needed = BTreeSet::from(["git".to_owned(), "tar".to_owned()]);
    if mode != Mode::Attach {
        needed.extend(["meson", "rustc", "pkg-config"].map(str::to_owned));
        needed.extend(MESON_HOST_TOOLS.map(str::to_owned));
        needed.insert(LIBCLANG.into());
        needed.extend(["gcc-posix", "g++-posix", "ar", "strip", "windres"].map(|tool| format!("{mingw}-{tool}")));
    }
    if mode == Mode::Standalone {
        needed.insert("patch".into());
        needed.extend(["objdump", "dlltool"].map(|tool| format!("{mingw}-{tool}")));
    }
    if mode == Mode::Full {
        needed.extend(["mesa_clc", "spirv-as", "spirv-val"].map(str::to_owned));
    }
    if recipe.tools.keys().any(|name| !needed.contains(name)) {
        return Err(refusal("recipe lists tools outside the preparation mode"));
    }
    for name in needed {
        if name != LIBCLANG
            && let Some(inventory) = verified
            && inventory.root().join("bin").join(&name).symlink_metadata().is_ok()
        {
            let path = inventory.program(&name)?;
            spelling(&path)?;
            let sha256 = digest(&path, deadline)?;
            if recipe.tools.contains_key(&name) {
                return Err(refusal(&format!("recipe overrides verified tool {name}")));
            }
            recipe.tools.insert(name, Pin { path, sha256 });
        } else {
            verify_pin(
                recipe
                    .tools
                    .get(&name)
                    .ok_or_else(|| refusal(&format!("missing pinned tool {name}")))?,
                deadline,
            )?;
        }
        remaining(deadline)?;
    }
    Ok(())
}

fn remaining(deadline: Instant) -> io::Result<Duration> {
    deadline
        .checked_duration_since(Instant::now())
        .ok_or_else(|| io::Error::new(io::ErrorKind::TimedOut, "Mesa preparation deadline expired"))
}

struct Preparation<'a> {
    out: &'a Path,
    deadline: Instant,
    recipe: &'a Recipe,
    argv: Vec<Vec<String>>,
    path: OsString,
    log: File,
}

impl Preparation<'_> {
    fn run(&mut self, tool: &str, cwd: &Path, args: Vec<String>) -> io::Result<Exchange> {
        checked_exchange(tool, self.invoke(tool, cwd, args)?)
    }

    fn invoke(&mut self, tool: &str, cwd: &Path, args: Vec<String>) -> io::Result<Exchange> {
        let program = &self.recipe.tools[tool].path;
        let argv = std::iter::once(spelling(program)?.to_owned())
            .chain(args.iter().cloned())
            .collect::<Vec<_>>();
        let mut command = Command::new(program);
        command
            .args(args)
            .current_dir(cwd)
            .env_clear()
            .env("PATH", &self.path)
            .env("HOME", self.out.join("scratch"))
            .env("TMPDIR", self.out.join("scratch"))
            .env("TMP", self.out.join("scratch"))
            .env("TEMP", self.out.join("scratch"))
            .env("XDG_CACHE_HOME", self.out.join("scratch"))
            .env("LC_ALL", "C")
            .env("PYTHONDONTWRITEBYTECODE", "1")
            .env("GIT_CONFIG_NOSYSTEM", "1")
            .env("GIT_CONFIG_GLOBAL", "/dev/null")
            .env("GIT_NO_REPLACE_OBJECTS", "1")
            .env("GIT_NO_LAZY_FETCH", "1")
            .env("GIT_ALLOW_PROTOCOL", "");
        if matches!(tool, "meson" | "bindgen" | "cbindgen")
            && let Some(libclang) = self.recipe.tools.get(LIBCLANG)
        {
            command.env("LIBCLANG_PATH", &libclang.path);
        }
        self.argv.push(argv.clone());
        writeln!(self.log, "{}", serde_json::json!({"argv": argv, "cwd": cwd}))?;
        let exchange = process::run_bounded(command, argv, remaining(self.deadline)?, 256 * 1024).map_err(|error| {
            let kind = if error.kind() == io::ErrorKind::TimedOut {
                io::ErrorKind::TimedOut
            } else {
                io::ErrorKind::Other
            };
            io::Error::new(kind, format!("{tool}: {error}"))
        })?;
        serde_json::to_writer(&mut self.log, &exchange)?;
        writeln!(self.log)?;
        Ok(exchange)
    }

    fn archive(&mut self, repo: &Path, commit: &str, dest: &str, subpaths: &[&str]) -> io::Result<()> {
        let repo = name(repo);
        let git = vec!["-C".into(), repo];
        let resolved = self.invoke(
            "git",
            self.out,
            [
                git.clone(),
                vec![
                    "rev-parse".into(),
                    "--verify".into(),
                    "--quiet".into(),
                    format!("{commit}^{{commit}}"),
                ],
            ]
            .concat(),
        )?;
        if resolved.exit == Some(1) {
            return Err(refusal(&format!("pinned Git revision is unavailable: {commit}")));
        }
        let resolved = checked_exchange("git", resolved)?;
        if resolved.stdout.as_deref().map(str::trim) != Some(commit) {
            return Err(refusal("resolved revision differs from pinned commit"));
        }
        let archive = self.out.join("scratch/source.tar");
        let target = self.out.join(dest);
        fs::create_dir(&target)?;
        self.run(
            "git",
            self.out,
            [
                git,
                vec![
                    "archive".into(),
                    "--format=tar".into(),
                    "--output".into(),
                    name(&archive),
                    commit.into(),
                ],
                subpaths.iter().map(|path| (*path).to_owned()).collect(),
            ]
            .concat(),
        )?;
        self.run(
            "tar",
            self.out,
            vec!["-xf".into(), name(&archive), "-C".into(), name(&target)],
        )?;
        fs::remove_file(archive)?;
        Ok(())
    }
}

fn checked_exchange(tool: &str, exchange: Exchange) -> io::Result<Exchange> {
    if exchange.exit != Some(0) {
        return Err(io::Error::other(format!(
            "{tool} failed ({:?}, signal {:?})",
            exchange.exit, exchange.signal
        )));
    }
    Ok(exchange)
}

fn name(path: &Path) -> String {
    path.to_str().expect("validated path").to_owned()
}

fn quote(path: &Path) -> String {
    format!("'{}'", name(path))
}

fn definition(output: &str, arch: Arch) -> io::Result<String> {
    let (_, _, _, format) = arch.settings();
    let actual_format = output.lines().find_map(|line| {
        line.rsplit_once(":")
            .and_then(|(_, tail)| tail.trim().strip_prefix("file format "))
    });
    let exports = output
        .lines()
        .filter_map(|line| {
            let (_, symbol) = line.trim().strip_prefix('[')?.split_once(']')?;
            let symbol = symbol.trim();
            let suffix = symbol.strip_prefix("vkd3d_shader_")?;
            (!suffix.is_empty() && suffix.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_')).then_some(symbol)
        })
        .collect::<BTreeSet<_>>();
    let required = ["compile", "serialize_dxbc", "free_messages", "free_shader_code"];
    if actual_format != Some(format)
        || !required
            .iter()
            .all(|suffix| exports.contains(format!("vkd3d_shader_{suffix}").as_str()))
    {
        return Err(refusal(
            "vkd3d frontend has wrong PE format or missing required exports",
        ));
    }
    Ok(format!(
        "LIBRARY libvkd3d-shader-1.dll\nEXPORTS\n{}\n",
        exports.into_iter().collect::<Vec<_>>().join("\n")
    ))
}

fn attachment(mode: Mode, project: &Path, headers: &Path, out: &Path, recipe: &Recipe) -> String {
    let compiler = quote(&project.join("src/compiler/compiler.c"));
    let shader = quote(&project.join("src/shader.c"));
    let exports = quote(&project.join("src/compiler/compiler.def"));
    let includes = quote(&project.join("include"));
    let headers = quote(headers);
    let common = format!(
        "  include_directories : [inc_include, inc_src, include_directories({includes}, {headers})],\n  dependencies : [{DEPS}, osvgpu_frontend_dep],\n  c_args : ['-DOSVGPU_COMPILER_BUILD=1'],\n"
    );
    let bridge = "# OSVGPU in-process compiler bridge";
    if mode == Mode::Standalone {
        let frontend = quote(&out.join("frontend"));
        return format!(
            "\n{bridge}\nosvgpu_frontend_dep = cc.find_library('vkd3d-shader', dirs : [{frontend}])\nshared_library('osvgpu-shader-compiler', files({compiler}, {shader}),\n{common}  vs_module_defs : {exports},\n  link_args : ['-Wl,--no-insert-timestamp,--disable-auto-image-base'],\n  name_prefix : '', link_language : 'cpp')\n"
        );
    }
    let probe = quote(&project.join("tools/nak_shader_probe.c"));
    let host = quote(&recipe.host_frontend.as_ref().unwrap().path);
    let windows = quote(&recipe.windows_frontend.as_ref().unwrap().path);
    format!(
        "\n# OSVGPU offline compiler probe\nexecutable('osvgpu-nak-probe',\n  files({probe}),\n  include_directories : [inc_include, inc_src],\n  dependencies : [{DEPS}],\n  link_language : 'cpp', install : false)\n\n{bridge}\nosvgpu_frontend_lib = host_machine.system() == 'windows' ? {windows} : {host}\nosvgpu_frontend_dep = declare_dependency(link_args : [osvgpu_frontend_lib])\nshared_library('osvgpu-shader-compiler', files({compiler}, {shader}),\n{common}  kwargs : host_machine.system() == 'windows' ? {{'vs_module_defs' : {exports}}} : {{}},\n  name_prefix : host_machine.system() == 'windows' ? '' : 'lib', link_language : 'cpp', install : false)\n"
    )
}

fn add_targets(path: &Path, text: &str) -> io::Result<()> {
    let current = fs::read_to_string(path)?;
    if current.ends_with(text) && target_count(&current) == target_count(text) {
        return Ok(());
    }
    if target_count(&current) != (0, 0)
        || current.contains("# OSVGPU offline compiler probe")
        || current.contains("# OSVGPU in-process compiler bridge")
    {
        return Err(refusal("Mesa source already contains conflicting OSVGPU targets"));
    }
    fs::write(path, current + text)
}

fn target_count(text: &str) -> (usize, usize) {
    (
        text.matches("osvgpu-nak-probe").count(),
        text.matches("osvgpu-shader-compiler").count(),
    )
}

fn config(prep: &Preparation<'_>, mode: Mode) -> io::Result<()> {
    let out = prep.out;
    let (mingw, rust_target, cpu, _) = prep.recipe.arch.settings();
    let config = out.join("compiler-config");
    let pkg = out.join("windows-pkgconfig");
    fs::create_dir(&config)?;
    fs::create_dir(&pkg)?;
    let mut directories = [
        (out.to_owned(), "/osvgpu-build"),
        (out.join("project-source/windrivers2"), "/osvgpu-source"),
        (out.join("vkd3d-source"), "/vkd3d-source"),
    ];
    let mut c = vec!["-D_WIN32_WINNT=0x0A00".to_owned(), "-mno-ms-bitfields".into()];
    let mut rust = Vec::new();
    if mode == Mode::Standalone {
        directories.sort_by_key(|(dir, _)| dir.components().count());
        for (dir, mapped) in directories {
            c.push(format!("-ffile-prefix-map={}/={mapped}/", name(&dir)));
            rust.push(format!("--remap-path-prefix={}={mapped}", name(&dir)));
        }
    }
    let list = |values: &[String]| {
        format!(
            "[{}]",
            values
                .iter()
                .map(|value| format!("'{value}'"))
                .collect::<Vec<_>>()
                .join(", ")
        )
    };
    let binary = |tool: &str| quote(&prep.recipe.tools[tool].path);
    let rustc = binary("rustc");
    let mut cross = "[binaries]\n".to_owned();
    for (key, tool) in [
        ("c", "gcc-posix"),
        ("cpp", "g++-posix"),
        ("ar", "ar"),
        ("strip", "strip"),
        ("windres", "windres"),
    ] {
        cross.push_str(&format!("{key} = {}\n", binary(&format!("{mingw}-{tool}"))));
    }
    cross.push_str(&format!(
        "pkg-config = {}\nrust = [{rustc}, '--target={rust_target}']\n",
        binary("pkg-config")
    ));
    cross.push_str(&format!(
        "\n[host_machine]\nsystem = 'windows'\ncpu_family = '{cpu}'\ncpu = '{cpu}'\nendian = 'little'\n\n[properties]\nneeds_exe_wrapper = true\npkg_config_libdir = {}\n\n[built-in options]\nc_args = {}\ncpp_args = {}\nrust_args = {}\n",
        quote(&pkg), list(&c), list(&c), list(&rust)
    ));
    fs::write(config.join("windows.ini"), cross)?;
    fs::write(config.join("native.ini"), format!("[binaries]\nrust = {rustc}\n"))
}

fn meson_args(out: &Path, mode: Mode) -> Vec<String> {
    let mut args = vec![
        "setup".into(),
        name(&out.join("mesa-nak-windows")),
        name(&out.join("mesa-source")),
        "--cross-file".into(),
        name(&out.join("compiler-config/windows.ini")),
        "--native-file".into(),
        name(&out.join("compiler-config/native.ini")),
        "-Dgallium-drivers=[]".into(),
    ];
    if mode == Mode::Full {
        args.extend(["-Dvulkan-drivers=nouveau".into(), "-Dmesa-clc=system".into()]);
    } else {
        args.push("-Dvulkan-drivers=[]".into());
    }
    args.extend(
        [
            "-Dplatforms=[]",
            "-Dglx=disabled",
            "-Degl=disabled",
            "-Dgbm=disabled",
            "-Dopengl=false",
            "-Dgles1=disabled",
            "-Dgles2=disabled",
            "-Dllvm=disabled",
            "-Dbuild-tests=false",
            "-Dvideo-codecs=[]",
            "-Dzlib=disabled",
            "-Dzstd=disabled",
        ]
        .map(str::to_owned),
    );
    args.push("--wrap-mode=nodownload".into());
    args
}

fn source_link(path: &Path, tree: &Path) -> io::Result<PathBuf> {
    let bad_link = || refusal(&format!("unsafe symlink in Mesa preparation tree: {}", path.display()));
    let relative = path.strip_prefix(tree).map_err(io::Error::other)?;
    let target = fs::read_link(path)?;
    let mut depth = relative.components().count() - 1;
    for component in target.components() {
        match component {
            Component::Normal(_) => depth += 1,
            Component::CurDir => {}
            Component::ParentDir if depth > 0 => depth -= 1,
            _ => return Err(bad_link()),
        }
    }
    // A chain of otherwise relative links must still resolve inside this archive.
    if !path.canonicalize().map_err(|_| bad_link())?.starts_with(tree) {
        return Err(bad_link());
    }
    Ok(target)
}

fn collect(
    dir: &Path,
    tree: &Path,
    root: &Path,
    entries: &mut BTreeMap<PathBuf, String>,
    deadline: Instant,
) -> io::Result<()> {
    for entry in fs::read_dir(dir)? {
        remaining(deadline)?;
        let entry = entry?;
        let path = entry.path();
        let kind = entry.file_type()?;
        if kind.is_dir() {
            collect(&path, tree, root, entries, deadline)?;
            continue;
        }
        let hash = if kind.is_file() {
            digest(&path, deadline)?
        } else if kind.is_symlink() {
            // Hash the link text without opening or walking its referent.
            sha256(source_link(&path, tree)?.as_os_str().as_encoded_bytes())?
        } else {
            return Err(refusal("unexpected special file in Mesa preparation tree"));
        };
        entries.insert(path.strip_prefix(root).map_err(io::Error::other)?.to_owned(), hash);
    }
    Ok(())
}

fn ensure_source_tree(dir: &Path, tree: &Path) -> io::Result<()> {
    for entry in fs::read_dir(dir)? {
        let entry = entry?;
        let kind = entry.file_type()?;
        if kind.is_dir() {
            ensure_source_tree(&entry.path(), tree)?;
        } else if kind.is_symlink() {
            source_link(&entry.path(), tree)?;
        } else if !kind.is_file() || entry.metadata()?.nlink() != 1 {
            return Err(refusal("unexpected hard link or special file in archived source"));
        }
    }
    Ok(())
}

fn check_patch(path: &Path, deadline: Instant) -> io::Result<()> {
    if digest(path, deadline)? != PATCH_SHA {
        return Err(refusal("Mesa portability patch does not match the pinned digest"));
    }
    Ok(())
}

fn prepare(prep: &mut Preparation<'_>, mode: Mode, project: &Path, mesa: &Path, vkd3d: &Path) -> io::Result<()> {
    let out = prep.out;
    let recipe = prep.recipe;
    if mode != Mode::Attach {
        for tool in MESON_HOST_TOOLS {
            prep.run(tool, out, vec!["--version".into()])?;
        }
    }
    let project_paths = [
        // The bridge includes sibling .inc and .h files directly.
        "windrivers2/src/compiler",
        "windrivers2/src/shader.c",
        "windrivers2/include",
        "windrivers2/tools/nak_shader_probe.c",
        "windrivers2/tools/patches/mesa-26.3-nak-only.patch",
    ];
    for (repo, commit, dest, paths) in [
        (
            project,
            &recipe.project_commit,
            "project-source",
            project_paths.as_slice(),
        ),
        (vkd3d, &recipe.vkd3d_commit, "vkd3d-source", &["include"][..]),
        (mesa, &recipe.mesa_commit, "mesa-source", &[][..]),
    ] {
        prep.archive(repo, commit, dest, paths)?;
        let tree = out.join(dest);
        ensure_source_tree(&tree, &tree)?;
    }
    let source = out.join("mesa-source");
    let project = out.join("project-source/windrivers2");
    if mode == Mode::Standalone {
        let patch = project.join(PATCH);
        check_patch(&patch, prep.deadline)?;
        prep.run(
            "patch",
            &source,
            vec!["--batch".into(), "-p1".into(), "-i".into(), name(&patch)],
        )?;
        let dll = &recipe.frontend_dll.as_ref().unwrap().path;
        let (mingw, ..) = recipe.arch.settings();
        let pe = prep.run(&format!("{mingw}-objdump"), out, vec!["-p".into(), name(dll)])?;
        let definition = definition(pe.stdout.as_deref().unwrap_or_default(), recipe.arch)?;
        let frontend = out.join("frontend");
        fs::create_dir(&frontend)?;
        fs::write(frontend.join("vkd3d-shader.def"), definition)?;
        prep.run(
            &format!("{mingw}-dlltool"),
            &frontend,
            [
                "--deterministic-libraries",
                "-t",
                "vkd3d",
                "-d",
                "vkd3d-shader.def",
                "-l",
                "libvkd3d-shader.dll.a",
            ]
            .map(str::to_owned)
            .to_vec(),
        )?;
        if !frontend.join("libvkd3d-shader.dll.a").is_file() {
            return Err(io::Error::other("dlltool did not produce the import library"));
        }
    }
    add_targets(
        &source.join(TARGET_FILE),
        &attachment(mode, &project, &out.join("vkd3d-source/include"), out, recipe),
    )?;
    if mode != Mode::Attach {
        config(prep, mode)?;
        prep.run("meson", out, meson_args(out, mode))?;
        if !out.join("mesa-nak-windows/meson-private/coredata.dat").is_file() {
            return Err(io::Error::other("Meson setup did not produce coredata.dat"));
        }
    }
    Ok(())
}

pub(super) fn execute(state: &State, root: &Path, toolchains: &Path, args: &[OsString]) -> io::Result<PathBuf> {
    let deadline = Instant::now() + TIMEOUT;
    arguments(args)?;
    let config = fs::read_to_string(root.join("src/tools/rounds/config/rounds.toml"))?;
    let driver = super::configured_driver(&config)?;
    let verified = Verified::open_read_only_until(toolchains, &driver, deadline)?;
    execute_verified(state, root, args, Some(&verified), deadline)
}

fn execute_verified(
    state: &State,
    root: &Path,
    args: &[OsString],
    verified: Option<&Verified>,
    deadline: Instant,
) -> io::Result<PathBuf> {
    let Arguments {
        mode,
        out,
        mesa,
        vkd3d,
        recipe: recipe_path,
    } = arguments(args)?;
    let project = canonical(&root.join("src"))?;
    let mesa = canonical(&mesa)?;
    let vkd3d = canonical(&vkd3d)?;
    let recipe_path = canonical(&recipe_path)?;
    let mut recipe: Recipe =
        toml::from_str(&fs::read_to_string(&recipe_path)?).map_err(|error| refusal(&error.to_string()))?;
    recipe.validate(mode)?;
    resolve_tools(&mut recipe, mode, verified, deadline)?;
    let mut inputs = vec![
        project.as_path(),
        mesa.as_path(),
        vkd3d.as_path(),
        recipe_path.as_path(),
    ];
    for pin in [&recipe.host_frontend, &recipe.windows_frontend, &recipe.frontend_dll]
        .into_iter()
        .flatten()
    {
        verify_pin(pin, deadline)?;
        inputs.push(&pin.path);
    }
    inputs.extend(recipe.tools.values().map(|pin| pin.path.as_path()));
    let out = output_path(state, &out, &inputs)?;
    let mut builder = fs::DirBuilder::new();
    builder.mode(0o700);
    match builder.create(&out) {
        Ok(()) => {}
        Err(error) if error.kind() == io::ErrorKind::AlreadyExists => {
            let metadata = fs::symlink_metadata(&out)?;
            if !metadata.is_dir() || metadata.mode() & 0o022 != 0 || fs::read_dir(&out)?.next().is_some() {
                return Err(refusal("preparation output is shared, aliased or nonempty"));
            }
        }
        Err(error) => return Err(error),
    }
    // Meson's build data embeds absolute paths. The atomically renamed receipt
    // publishes those paths only after setup and output verification succeed.
    let log_path = out.join("preparation.log");
    let log = OpenOptions::new().create_new(true).write(true).open(&log_path)?;
    let result: io::Result<PathBuf> = (|| {
        let pinned_bin = verified.map(|toolchain| toolchain.root().join("bin"));
        let path =
            std::env::join_paths(std::iter::once(out.join("bin")).chain(pinned_bin)).map_err(io::Error::other)?;
        let mut prep = Preparation {
            out: &out,
            deadline,
            recipe: &recipe,
            argv: Vec::new(),
            path,
            log,
        };
        fs::create_dir(out.join("scratch"))?;
        fs::create_dir(out.join("bin"))?;
        for (tool, pin) in &recipe.tools {
            if tool != LIBCLANG {
                symlink(&pin.path, out.join("bin").join(tool))?;
            }
        }
        prepare(&mut prep, mode, &project, &mesa, &vkd3d)?;
        fs::remove_dir_all(out.join("scratch"))?;
        let mut files = BTreeMap::new();
        for dir in [
            "mesa-source",
            "project-source",
            "vkd3d-source",
            "frontend",
            "compiler-config",
            "windows-pkgconfig",
            "mesa-nak-windows",
        ] {
            let dir = out.join(dir);
            if dir.exists() {
                collect(&dir, &dir, &out, &mut files, deadline)?;
            }
        }
        remaining(deadline)?;
        let document = serde_json::json!({
            "mode": mode, "inputs": recipe, "toolchain": verified.map(Verified::digest), "repositories": {"project": project, "mesa": mesa, "vkd3d": vkd3d},
            "argv": prep.argv, "files": files,
            "portability_patch_sha256": (mode == Mode::Standalone).then_some(PATCH_SHA),
        });
        let receipt = out.join(".preparation.json");
        let mut file = File::create(&receipt)?;
        serde_json::to_writer_pretty(&mut file, &document)?;
        writeln!(file)?;
        file.sync_all()?;
        fs::rename(receipt, out.join("preparation.json"))?;
        Ok(out.join("preparation.json"))
    })();
    if let Err(error) = &result {
        if let Ok(mut log) = OpenOptions::new().append(true).open(&log_path) {
            let _ = writeln!(log, "{error}");
        }
        let diagnostics = preserve_failure(&out, &builder).unwrap_or(log_path);
        return Err(io::Error::new(
            error.kind(),
            format!("{error}; diagnostics: {}", diagnostics.display()),
        ));
    }
    result
}

fn preserve_failure(out: &Path, builder: &fs::DirBuilder) -> io::Result<PathBuf> {
    let stamp = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map_err(io::Error::other)?
        .as_nanos();
    let failure = out.with_file_name(format!(".mesa-prepare-failed-{}-{stamp}", std::process::id()));
    builder.create(&failure)?;
    let tree = failure.join("tree");
    fs::rename(out, &tree)?;
    Ok(tree.join("preparation.log"))
}

#[cfg(test)]
mod tests;
