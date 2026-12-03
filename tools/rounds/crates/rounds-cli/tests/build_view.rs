#![cfg(target_os = "linux")]

use rounds_core::{
    sha256_file,
    toolchain::{Build, Manifest, view_args},
};
use std::collections::BTreeMap;
use std::fs::{self, File};
use std::io::{self, Seek, Write};
use std::os::unix::ffi::OsStrExt;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::{Duration, UNIX_EPOCH};

const TIMEOUT: Duration = Duration::from_secs(3600);
const EPOCH: u64 = 1796256000;

// Run offline with:
//   ROUNDS_REPLAY_TOOLCHAIN=<imported digest directory> TMPDIR=<private run directory>
//   cargo test --offline --locked --target x86_64-unknown-linux-musl
//     -p rounds-cli --test build_view -- --ignored --nocapture
// Optional comparison inputs: ROUNDS_REPLAY_BASE_SOURCE (windrivers2 directory)
// and ROUNDS_REPLAY_BASE_BINARY (its already built static rounds executable).
#[test]
#[ignore = "requires a local imported driver toolchain and bubblewrap namespaces"]
fn build_view_replay() -> io::Result<()> {
    let Some(import) = std::env::var_os("ROUNDS_REPLAY_TOOLCHAIN").map(PathBuf::from) else {
        eprintln!("skipped build-view replay: ROUNDS_REPLAY_TOOLCHAIN does not name an imported driver toolchain");
        return Ok(());
    };
    if !import.join("MANIFEST").try_exists()? {
        eprintln!(
            "skipped build-view replay: no imported driver toolchain at {}",
            import.display()
        );
        return Ok(());
    }
    let import = import.canonicalize()?;
    let digest = import
        .file_name()
        .and_then(|name| name.to_str())
        .expect("digest directory");
    let temp = PathBuf::from(std::env::var_os("TMPDIR").expect("set TMPDIR to a private run directory"));
    let run = temp.canonicalize()?.join(format!("build-view-{}", std::process::id()));
    eprintln!("replay outputs (including private Wine prefixes): {}", run.display());
    fs::create_dir(&run)?;
    let toolchains = run.join("toolchain");
    let cache = run.join("cache");
    fs::create_dir(&toolchains)?;
    fs::create_dir(&cache)?;
    // Verification writes its stat cache next to the digest directory.
    std::os::unix::fs::symlink(&import, toolchains.join(digest))?;

    let source = Path::new(env!("CARGO_MANIFEST_DIR"))
        .join("../../../../windrivers2")
        .canonicalize()?;
    let binary = Path::new(env!("CARGO_BIN_EXE_rounds")).canonicalize()?;
    let base_source = std::env::var_os("ROUNDS_REPLAY_BASE_SOURCE").map_or_else(|| source.clone(), PathBuf::from);
    let base_binary = std::env::var_os("ROUNDS_REPLAY_BASE_BINARY").map_or_else(|| binary.clone(), PathBuf::from);
    let restricted = run.join("restricted");
    let unrestricted = run.join("unrestricted");
    for (scratch, source) in [(&restricted, &source), (&unrestricted, &base_source)] {
        fs::create_dir_all(scratch.join("src"))?;
        copy_at(
            source,
            &scratch.join("src/windrivers2"),
            UNIX_EPOCH + Duration::from_secs(EPOCH),
        )?;
    }

    let build = Build {
        toolchains: &toolchains,
        digest,
        scratch: &restricted,
        cache: &cache,
        rounds: &binary,
        driver_ver: "12/03/2026,2026.12.3.20000",
        source_date_epoch: EPOCH,
        jobs: 4,
    };
    // Inspect make's fd rather than the recipe's stdin, which make manages itself.
    let stdin_probe = "--eval=stdin-probe: ; @test /proc/$$PPID/fd/0 -ef /dev/null";
    build.make(&["-j1".into(), stdin_probe.into(), "stdin-probe".into()], TIMEOUT)?;
    build.make(&["wddm-trial-package".into()], TIMEOUT)?;
    let log = fs::read_to_string(restricted.join("logs/multicall.jsonl"))?;
    let rows = log
        .lines()
        .map(serde_json::from_str::<serde_json::Value>)
        .collect::<Result<Vec<_>, _>>()?;
    assert!(rows.iter().any(
        |row| row["argv"][0].as_str() == restricted.join("bin/osvgpu-catgen").to_str()
            && row["cwd"] == "../../stage/wddm"
    ));
    assert!(
        rows.iter()
            .any(|row| row["argv"][0].as_str() == restricted.join("bin/osvgpu-sign").to_str() && row["cwd"] == ".")
    );
    let generator = restricted.join("bin/osvgpu-gen");
    assert_eq!(fs::read_link(&generator)?, binary);

    if source.join("mk/tests/native-harness.mk").is_file() {
        let archive = restricted.join("build/libnative-harness.a");
        build.make(&[archive.clone().into_os_string()], TIMEOUT)?;
        eprintln!("{}  {}", sha256_file(&archive)?, archive.display());
    } else {
        eprintln!("skipped native harness archive: the source tree predates PT-23");
    }
    let comparison = Build {
        scratch: &unrestricted,
        rounds: &base_binary,
        ..build
    };
    comparison.make_unrestricted_for_comparison(&["wddm-trial-package".into()], TIMEOUT)?;

    let mut manifests = Vec::new();
    for scratch in [&restricted, &unrestricted] {
        let mut hashes = BTreeMap::new();
        for entry in fs::read_dir(scratch.join("stage/wddm"))? {
            let entry = entry?;
            hashes.insert(
                PathBuf::from("stage/wddm").join(entry.file_name()),
                sha256_file(entry.path())?,
            );
        }
        for file in ["osvgpu-wddm.sys", "osvgpu-wddm-umd.dll", "osvgpu-vulkan-icd.dll"] {
            let path = PathBuf::from("build").join(file);
            hashes.insert(path.clone(), sha256_file(scratch.join(path))?);
        }
        hashes.insert(PathBuf::from("out.iso"), make_iso(scratch, &import.join("bin"))?);
        let mut manifest = File::create(scratch.join("default.sha256"))?;
        for (path, hash) in &hashes {
            writeln!(manifest, "{hash}  {}", path.display())?;
        }
        manifests.push(hashes);
    }
    assert_eq!(
        manifests[0], manifests[1],
        "default package, unsigned PE and ISO digests"
    );
    pthread_query(&build, &import)?;
    fs::remove_file(&generator)?;
    let generator_probe = r#"--eval=generator-probe: ; @test -x "$(OSVGPU_GEN)""#;
    build.gate_make(
        &["-j1".into(), generator_probe.into(), "generator-probe".into()],
        TIMEOUT,
    )?;
    assert_eq!(fs::read_link(generator)?, binary);
    build.gate_make(&["test-umd".into()], TIMEOUT)
}

fn make_iso(scratch: &Path, bin: &Path) -> io::Result<String> {
    let root = scratch.join("iso-root");
    fs::create_dir(&root)?;
    let epoch = UNIX_EPOCH + Duration::from_secs(EPOCH);
    copy_at(&scratch.join("stage/wddm"), &root.join("wddm"), epoch)?;
    File::open(root)?.set_times(fs::FileTimes::new().set_modified(epoch).set_accessed(epoch))?;
    let output = scratch.join("out.iso");
    let status = Command::new(bin.join("genisoimage"))
        .current_dir(scratch)
        .env_clear()
        .env("PATH", bin)
        .env("TZ", "UTC")
        .env("LC_ALL", "C")
        .env("HOME", scratch.join("home"))
        .env("TMPDIR", scratch.join("tmp"))
        .env("TMP", scratch.join("tmp"))
        .env("TEMP", scratch.join("tmp"))
        .args([
            "-quiet",
            "-J",
            "-joliet-long",
            "-V",
            "OSVGPU_20261203_20000",
            "-creation-date",
        ])
        .arg(EPOCH.to_string())
        .arg("-o")
        .arg(&output)
        .arg("iso-root")
        .status()?;
    assert!(status.success(), "genisoimage failed");
    sha256_file(output)
}

fn pthread_query(build: &Build<'_>, root: &Path) -> io::Result<()> {
    let manifest = Manifest::parse(&fs::read_to_string(root.join("MANIFEST"))?)?;
    let args = view_args(
        &manifest,
        root,
        build.rounds,
        build.scratch,
        None,
        &build.scratch.join("src/windrivers2"),
    )?;
    let path = build.scratch.join("pthread-query.args");
    let mut input = File::options().create_new(true).read(true).write(true).open(&path)?;
    fs::remove_file(path)?;
    for arg in &args[..args.len() - 1] {
        input.write_all(arg.as_bytes())?;
        input.write_all(&[0])?;
    }
    input.rewind()?;
    let output = Command::new("/usr/bin/bwrap")
        .args(["--args", "0", "--"])
        .arg(build.scratch.join("bin/x86_64-w64-mingw32-gcc-posix"))
        .arg("-print-file-name=libwinpthread-1.dll")
        .stdin(input)
        .env_clear()
        .env("ROUNDS_DRIVER_TOOLCHAIN", root)
        .output()?;
    assert!(output.status.success(), "{output:?}");
    assert_eq!(
        String::from_utf8_lossy(&output.stdout),
        format!("{}\n", root.join("shader-compiler/libwinpthread-1.dll").display())
    );
    Ok(())
}

fn copy_at(source: &Path, output: &Path, epoch: std::time::SystemTime) -> std::io::Result<()> {
    use std::fs;
    if source.is_dir() {
        fs::create_dir(output)?;
        for entry in fs::read_dir(source)? {
            let entry = entry?;
            copy_at(&entry.path(), &output.join(entry.file_name()), epoch)?;
        }
    } else {
        use std::os::unix::fs::MetadataExt;
        fs::copy(source, output)?;
        let original = fs::metadata(source)?;
        let copy = fs::symlink_metadata(output)?;
        assert!(copy.is_file());
        assert_ne!((original.dev(), original.ino()), (copy.dev(), copy.ino()));
    }
    fs::File::open(output)?.set_times(fs::FileTimes::new().set_modified(epoch).set_accessed(epoch))
}
