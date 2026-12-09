use super::*;
use std::ffi::OsStr;
use std::os::unix::fs::symlink;

const XRUN: &str = "osvgpu-xrun";
pub const MAKE_STDIN_STEP: &str = "__rounds-make-stdin";

const MAKE_BUILD: &str = "../../build";
const PTHREAD_DLL: &str = "shader-compiler/libwinpthread-1.dll";

pub fn pthread_query(toolchain: &Path, args: &[OsString]) -> io::Result<PathBuf> {
    if args == [OsStr::new("-print-file-name=libwinpthread-1.dll")] {
        Ok(toolchain.join(PTHREAD_DLL))
    } else {
        Err(invalid(format!("rounds pthread-query: unexpected call: {args:?}")))
    }
}

pub struct Build<'a> {
    pub toolchains: &'a Path,
    pub digest: &'a str,
    pub scratch: &'a Path,
    /// Parent of the per-digest directories, normally W/tmp/cache/cc.
    pub cache: &'a Path,
    pub rounds: &'a Path,
    pub driver_ver: &'a str,
    pub source_date_epoch: u64,
    pub jobs: u32,
}

enum View<'a> {
    Verified,
    Proof(&'a Manifest),
    Unrestricted,
}

impl Build<'_> {
    /// The caller checks out the tree in scratch/src and validates the profile.
    /// This step checks the toolchain again on every make invocation.
    pub fn make(&self, goals_and_switches: &[OsString], timeout: Duration) -> io::Result<()> {
        self.make_inner(goals_and_switches, timeout, View::Verified, true)
    }

    /// The same verified environment without the view, for completeness checks.
    pub fn make_unrestricted_for_comparison(
        &self,
        goals_and_switches: &[OsString],
        timeout: Duration,
    ) -> io::Result<()> {
        self.make_inner(goals_and_switches, timeout, View::Unrestricted, true)
    }

    pub fn gate_make(&self, goals_and_switches: &[OsString], timeout: Duration) -> io::Result<()> {
        self.make_inner(goals_and_switches, timeout, View::Verified, false)
    }

    /// Run the completeness proof with an edited view. The installed
    /// toolchain is still verified before executing the test.
    pub fn make_with_manifest_for_proof(
        &self,
        manifest: &Manifest,
        goals_and_switches: &[OsString],
        timeout: Duration,
    ) -> io::Result<()> {
        self.make_inner(goals_and_switches, timeout, View::Proof(manifest), true)
    }

    fn make_inner(
        &self,
        goals_and_switches: &[OsString],
        timeout: Duration,
        view: View<'_>,
        use_ccache: bool,
    ) -> io::Result<()> {
        let toolchain = Verified::open(self.toolchains, self.digest)?;
        let wine = self.scratch.canonicalize()?.join("wine");
        let mut command = self.make_command(
            &toolchain,
            goals_and_switches,
            view,
            use_ccache,
            Some(&wine),
            None,
            None,
            None,
        )?;
        run(&mut command, timeout)
    }

    /// Build a gate make command to be supervised by the job runtime.
    pub fn gate_command(&self, toolchain: &Verified, goals: &[OsString], wine: Option<&Path>) -> io::Result<Command> {
        self.make_command(toolchain, goals, View::Verified, false, wine, None, None, None)
    }

    /// DESIGN 16.4 (b): a gate make goal run as `osvgpu-xrun -- make ...` in the view.
    pub fn gate_xrun_command(
        &self,
        toolchain: &Verified,
        goals: &[OsString],
        wine: Option<&Path>,
    ) -> io::Result<Command> {
        self.make_command(toolchain, goals, View::Verified, false, wine, None, None, Some(XRUN))
    }

    /// Run a gate test program in the same build view as gate Make targets.
    pub fn gate_program(&self, toolchain: &Verified, command: &[OsString], wine: Option<&Path>) -> io::Result<Command> {
        self.make_command(toolchain, &[], View::Verified, false, wine, Some(command), None, None)
    }

    pub(crate) fn build_command(
        &self,
        toolchain: &Verified,
        arguments: &[OsString],
        input: &Path,
        job_scratch: &Path,
    ) -> io::Result<Command> {
        let wine = job_scratch.canonicalize()?.join("wine");
        self.make_command(
            toolchain,
            arguments,
            View::Verified,
            true,
            Some(&wine),
            None,
            Some((input, job_scratch)),
            None,
        )
    }

    #[allow(clippy::too_many_arguments)]
    fn make_command(
        &self,
        toolchain: &Verified,
        goals_and_switches: &[OsString],
        view: View<'_>,
        use_ccache: bool,
        wine: Option<&Path>,
        gate_program: Option<&[OsString]>,
        input: Option<(&Path, &Path)>,
        xrun: Option<&str>,
    ) -> io::Result<Command> {
        let scratch = self.scratch.canonicalize()?;
        let job_scratch = input.map_or(self.scratch, |(_, root)| root).canonicalize()?;
        let cache = self.cache.canonicalize()?.join(toolchain.digest());
        let cwd = scratch.join("src/windrivers2");
        let binary = self.rounds.canonicalize()?;
        let helpers = scratch.join("bin");
        fs::create_dir_all(&helpers)?;
        for name in [
            "osvgpu-catgen",
            "osvgpu-sign",
            "osvgpu-gen",
            "osvgpu-xrun",
            "x86_64-w64-mingw32-gcc-posix",
        ] {
            let link = helpers.join(name);
            match fs::read_link(&link) {
                Ok(target) if target == binary => (),
                Err(error) if error.kind() == io::ErrorKind::NotFound => symlink(&binary, link)?,
                _ => return Err(invalid(format!("unexpected multicall link: {}", link.display()))),
            }
        }
        for directory in ["home", "cargo-home", "cargo-target", "build", "stage/wddm", "logs"] {
            fs::create_dir_all(scratch.join(directory))?;
        }
        if use_ccache {
            fs::create_dir_all(&cache)?;
        }
        fs::create_dir_all(job_scratch.join("tmp"))?;
        if let Some(wine) = wine
            && !wine.is_dir()
        {
            fs::create_dir_all(wine.with_file_name("tmp"))?;
            let partial = wine.with_extension("partial");
            provision::copy_tree(&toolchain.root.join("wine-base"), &partial, true)?;
            fs::rename(partial, wine)?;
        }
        let make_args = self.make_argv(&scratch, &toolchain.root, goals_and_switches, use_ccache);
        let manifest = match view {
            View::Verified => Some(&toolchain.manifest),
            View::Proof(manifest) => Some(manifest),
            View::Unrestricted => None,
        };
        let mut command = if let Some(manifest) = manifest {
            let mount_cache = use_ccache.then_some(cache.as_path());
            let mut args = view_args(manifest, &toolchain.root, &binary, &job_scratch, mount_cache, &cwd)?;
            if let Some(wine) = wine
                && !wine.starts_with(&job_scratch)
            {
                let mut bind = Vec::new();
                mount(&mut bind, "--bind", wine);
                mount(&mut bind, "--bind", &wine.with_file_name("tmp"));
                args.splice(..0, bind);
                check_view_limit(&args)?;
            }
            if !use_ccache {
                args.insert(0, "--unshare-pid".into());
            }
            if let Some(program) = gate_program {
                args.extend_from_slice(program);
            } else {
                if let Some(xrun) = xrun {
                    args.extend([helpers.join(xrun).into_os_string(), "--".into()]);
                }
                args.extend([binary.into_os_string(), MAKE_STDIN_STEP.into()]);
                args.extend(make_args);
            }
            if let Some((input, _)) = input {
                super::sandbox_input(input, &args)?.0
            } else {
                sandbox(&scratch, args)?
            }
        } else {
            let mut command = Command::new(&make_args[0]);
            command.args(&make_args[1..]).current_dir(cwd).stdin(Stdio::null());
            command
        };
        eprintln!("build outputs: {}", scratch.display());
        if use_ccache {
            eprintln!("compiler cache: {}", cache.display());
        }
        self.make_environment(
            &mut command,
            &scratch,
            &job_scratch,
            &toolchain.root,
            &cache,
            use_ccache,
        )?;
        if let Some(wine) = wine {
            wine_environment(&mut command, wine);
        } else {
            command.env_remove("WINEPREFIX");
        }
        Ok(command)
    }
    pub(crate) fn make_argv(
        &self,
        scratch: &Path,
        toolchain: &Path,
        goals_and_switches: &[OsString],
        use_ccache: bool,
    ) -> Vec<OsString> {
        let bin = toolchain.join("bin");
        let cwd = scratch.join("src/windrivers2");
        let compiler = toolchain.join("shader-compiler");
        let mut make_args = vec![
            bin.join("make").into_os_string(),
            "-C".into(),
            cwd.clone().into_os_string(),
        ];
        let path_arg = |name, path: PathBuf| format!("{name}={}", path.display());
        for (name, path) in [
            ("SDK_SHARED", "sdk/shared"),
            ("SDK_UM", "sdk/um"),
            ("WDK_SHARED", "wdk/shared"),
            ("WDK_UM", "wdk/um"),
            ("WDK_KM", "wdk/km"),
            ("WDK_KM_LIB", "wdk/km-lib-x64"),
            ("WINDOWS_TEST_RUNNER", "bin/wine"),
        ] {
            make_args.push(path_arg(name, toolchain.join(path)).into());
        }
        for (name, path) in [
            ("OSVGPU_KEY", "keys/osvgpu-key.pem"),
            ("OSVGPU_CERT", "keys/osvgpu-test-leaf.pem"),
            ("OSVGPU_CA_CERT", "keys/osvgpu-test-ca.pem"),
        ] {
            make_args.push(path_arg(name, cwd.join(path)).into());
        }
        for (name, path) in [
            ("OSVGPU_PACKAGE_DIR", "stage/wddm"),
            ("OSVGPU_CATGEN", "bin/osvgpu-catgen"),
            ("OSVGPU_SIGN", "bin/osvgpu-sign"),
            ("OSVGPU_GEN", "bin/osvgpu-gen"),
        ] {
            make_args.push(path_arg(name, scratch.join(path)).into());
        }
        make_args.extend([
            "VULKAN_HEADERS=/usr/include".into(),
            format!("BUILD={MAKE_BUILD}").into(),
            format!("WDDM_DRIVER_VER={}", self.driver_ver).into(),
            format!(
                "WINRC={} --preprocessor={} --preprocessor-arg=-E --preprocessor-arg=-xc-header --preprocessor-arg=-DRC_INVOKED",
                bin.join("x86_64-w64-mingw32-windres").display(),
                bin.join("x86_64-w64-mingw32-gcc-posix").display(),
            ).into(),
            format!("OSVGPU_COMPILER_STAGE_ARGS=--standalone {0}/build {0}/vkd3d {0}/libvkd3d-shader-1.dll {0}/libgcc_s_seh-1.dll", compiler.display()).into(),
        ]);
        if use_ccache {
            make_args.extend(
                [
                    "CC=ccache gcc",
                    "CLANG=ccache clang",
                    "CLANGXX=ccache clang++ --sysroot=/usr",
                    "WINCC=ccache x86_64-w64-mingw32-gcc",
                    "WINCXX=ccache x86_64-w64-mingw32-g++",
                    "WIN32CC=ccache i686-w64-mingw32-gcc",
                    "WIN32CXX=ccache i686-w64-mingw32-g++",
                ]
                .map(OsString::from),
            );
        }
        let build_directory = scratch.join("build");
        make_args.extend(
            goals_and_switches
                .iter()
                .map(|argument| make_goal(argument, &build_directory)),
        );
        make_args
    }

    pub(crate) fn make_environment(
        &self,
        command: &mut Command,
        scratch: &Path,
        job_scratch: &Path,
        toolchain: &Path,
        cache: &Path,
        use_ccache: bool,
    ) -> io::Result<()> {
        let bin = toolchain.join("bin");
        let path = std::env::join_paths([scratch.join("bin"), bin]).map_err(io::Error::other)?;
        command.env_clear();
        let cuda_fixture = toolchain.join("cuda-fixture");
        if cuda_fixture.is_dir() {
            command.env("CUDA_FIXTURE_DIR", cuda_fixture);
        }
        if !use_ccache {
            command.env("CCACHE_DISABLE", "1");
        }
        command
            .env("PATH", path)
            .env("HOME", scratch.join("home"))
            .env("TMPDIR", job_scratch.join("tmp"))
            .env("TMP", job_scratch.join("tmp"))
            .env("TEMP", job_scratch.join("tmp"))
            .env("WINEPREFIX", job_scratch.join("wine"))
            .env("WINEDEBUG", "-all")
            .env("WINEDLLOVERRIDES", "mscoree,mshtml=d")
            .env("ROUNDS_DRIVER_TOOLCHAIN", toolchain)
            .env("ROUNDS_BUILD_SCRATCH", scratch)
            .env("CARGO_HOME", scratch.join("cargo-home"))
            .env("CARGO_TARGET_DIR", scratch.join("cargo-target"))
            .env("CCACHE_CONFIGPATH", "/dev/null")
            .env("CCACHE_DIR", cache)
            .env("CCACHE_BASEDIR", scratch)
            .env("CCACHE_TEMPDIR", job_scratch.join("tmp"))
            .env("CCACHE_NOHASHDIR", "1")
            .env("CCACHE_COMPILERCHECK", "content")
            .env("PYTHONDONTWRITEBYTECODE", "1")
            .env("LC_ALL", "C")
            .env("TZ", "UTC")
            .env("WDDM_DRIVER_VER", self.driver_ver)
            .env(
                "SOURCE_DATE_EPOCH",
                if use_ccache { self.source_date_epoch } else { 0 }.to_string(),
            )
            .env("MAKEFLAGS", format!("-j{}", self.jobs));
        Ok(())
    }
}

fn make_goal(argument: &OsStr, build_directory: &Path) -> OsString {
    Path::new(argument).strip_prefix(build_directory).map_or_else(
        |_| argument.to_os_string(),
        |goal| Path::new(MAKE_BUILD).join(goal).into_os_string(),
    )
}

pub fn catalog_options(args: &[OsString], driver_ver: &str, epoch: u64) -> io::Result<Vec<OsString>> {
    let [o, output, h, _, os_flag, _, attr_flag, _, files @ ..] = args else {
        return Err(unexpected("osvgpu-catgen", args));
    };
    if [o, h, os_flag, attr_flag] != ["-o", "-h", "-O", "-A"] || files.is_empty() {
        return Err(unexpected("osvgpu-catgen", args));
    }
    let basename = Path::new(output)
        .file_name()
        .and_then(OsStr::to_str)
        .ok_or_else(|| unexpected("osvgpu-catgen", args))?;
    Ok(vec![
        "-G".into(),
        catalog_guid(driver_ver, basename).into(),
        "-T".into(),
        catalog_time(epoch)?.into(),
    ])
}

pub fn sign_arguments(args: &[OsString], epoch: Option<u64>) -> io::Result<Vec<OsString>> {
    match args {
        [operation, ..] if operation == "verify" => Ok(args.to_vec()),
        [operation, rest @ ..] if operation == "sign" && !rest.iter().any(|arg| arg == "-time") => {
            let time = epoch.ok_or_else(|| invalid("missing or invalid SOURCE_DATE_EPOCH"))?;
            let mut result = vec!["sign".into(), "-time".into(), time.to_string().into()];
            result.extend_from_slice(rest);
            Ok(result)
        }
        _ => Err(unexpected("osvgpu-sign", args)),
    }
}

fn unexpected(name: &str, args: &[OsString]) -> io::Error {
    io::Error::new(
        io::ErrorKind::InvalidInput,
        format!("rounds {name}: unexpected call: {args:?}"),
    )
}

fn catalog_guid(driver_ver: &str, basename: &str) -> String {
    use sha2::{Digest as _, Sha256};
    use std::fmt::Write as _;
    let mut digest = Sha256::digest(format!("rounds-cat-guid v2\n{driver_ver}\n{basename}\n"));
    digest[6] = 0x40 | (digest[6] & 0x0f);
    digest[8] = 0x80 | (digest[8] & 0x3f);
    let mut guid = String::with_capacity(36);
    for (index, byte) in digest[..16].iter().enumerate() {
        if matches!(index, 4 | 6 | 8 | 10) {
            guid.push('-');
        }
        write!(guid, "{byte:02x}").expect("writing to a String");
    }
    guid
}

fn catalog_time(epoch: u64) -> io::Result<String> {
    let mut days = epoch / 86_400;
    let seconds = epoch % 86_400;
    let leap = |year: u64| year.is_multiple_of(4) && (!year.is_multiple_of(100) || year.is_multiple_of(400));
    for year in 1970..=9999 {
        let year_days = 365 + u64::from(leap(year));
        if days >= year_days {
            days -= year_days;
            continue;
        }
        for (index, month_days) in [31, 28 + u64::from(leap(year)), 31, 30, 31, 30, 31, 31, 30, 31, 30, 31]
            .into_iter()
            .enumerate()
        {
            if days < month_days {
                return Ok(format!(
                    "{:02}{:02}{:02}{:02}{:02}{:02}Z",
                    year % 100,
                    index + 1,
                    days + 1,
                    seconds / 3600,
                    seconds / 60 % 60,
                    seconds % 60
                ));
            }
            days -= month_days;
        }
    }
    Err(invalid("SOURCE_DATE_EPOCH is out of catalogue date range"))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn driver_make_targets_use_a_checkout_independent_output_spelling() {
        let first = Path::new("/job-a/build");
        let second = Path::new("/job-b/build");
        let first_test = first.join("test_umd_draw.exe");
        let second_test = second.join("test_umd_draw.exe");
        let expected = OsStr::new("../../build/test_umd_draw.exe");
        assert_eq!(MAKE_BUILD, "../../build");
        assert_eq!(make_goal(first_test.as_os_str(), first), expected);
        assert_eq!(make_goal(second_test.as_os_str(), second), expected);
        assert_eq!(make_goal(OsStr::new("wddm-trial-package"), first), "wddm-trial-package");
        assert_eq!(make_goal(OsStr::new("OSVGPU_SWITCH=1"), second), "OSVGPU_SWITCH=1");
    }

    #[test]
    fn catalog_identity_and_sign_arguments_are_deterministic() {
        let args = [
            "-o",
            "package.cat",
            "-h",
            "PCI_TEST",
            "-O",
            "10X64",
            "-A",
            "2:10.0",
            "alpha.inf",
        ]
        .map(OsString::from);
        let mut args = args;
        for (basename, guid) in [
            ("osvgpu-wddm.cat.unsigned", "56a979b3-f005-41fc-a643-02425473f90d"),
            ("osvgpu-wgl.cat.unsigned", "9e803ee5-129a-40c7-a7a5-52f73b6fc388"),
        ] {
            for directory in ["/first/stage", "/second/build"] {
                args[1] = Path::new(directory).join(basename).into_os_string();
                let options = catalog_options(&args, "12/03/2026,2026.12.3.20000", 1796256000).unwrap();
                assert_eq!(options, ["-G", guid, "-T", "261203000000Z"]);
            }
        }
        assert_eq!(catalog_time(951782400).unwrap(), "000229000000Z");
        assert!(catalog_options(&args[..8], "12/03/2026,2026.12.3.20000", 1796256000).is_err());
        let sign = ["sign", "-in", "unsigned", "-out", "signed"].map(OsString::from);
        assert_eq!(
            sign_arguments(&sign, Some(1796256000)).unwrap(),
            ["sign", "-time", "1796256000", "-in", "unsigned", "-out", "signed"]
        );
        let override_time = ["sign", "-time", "0"].map(OsString::from);
        assert!(sign_arguments(&override_time, Some(1796256000)).is_err());
        let verify = ["verify", "-in", "signed"].map(OsString::from);
        assert_eq!(sign_arguments(&verify, None).unwrap(), verify);
    }

    #[test]
    fn pthread_query_only_accepts_the_staging_lookup() {
        let root = Path::new("/toolchain");
        assert_eq!(
            pthread_query(root, &["-print-file-name=libwinpthread-1.dll".into()]).unwrap(),
            root.join("shader-compiler/libwinpthread-1.dll")
        );
        assert!(pthread_query(root, &["-E".into(), "resource.rc".into()]).is_err());
    }
}

fn wine_environment(command: &mut Command, wine: &Path) {
    let tmp = wine.with_file_name("tmp");
    command
        .env("WINEPREFIX", wine)
        .env("TMPDIR", &tmp)
        .env("TMP", &tmp)
        .env("TEMP", &tmp);
}

#[cfg(test)]
mod gate_tests {
    use super::*;

    #[test]
    fn wine_suite_make_uses_job_prefix_and_tmp() {
        let scratch = Path::new("/job/scratch/suites/python-tests");
        let wine = Path::new("/job/scratch/wine");
        let mut command = Command::new("make");
        command.env("TMPDIR", scratch.join("tmp"));
        wine_environment(&mut command, wine);
        let env = command.get_envs().collect::<std::collections::BTreeMap<_, _>>();
        assert_eq!(env[OsStr::new("WINEPREFIX")], Some(wine.as_os_str()));
        for name in ["TMPDIR", "TMP", "TEMP"] {
            assert_eq!(env[OsStr::new(name)], Some(OsStr::new("/job/scratch/tmp")));
        }
    }
}
