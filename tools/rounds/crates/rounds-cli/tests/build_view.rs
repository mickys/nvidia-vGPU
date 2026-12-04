#![cfg(target_os = "linux")]

use rounds_core::{
    repro::{FileDigest, Outcome, Reason, Repro, ScratchBuild, compare_builds, make_iso as make_repro_iso},
    sha256_file,
    toolchain::{Build, Manifest, Verified, view_args},
};
use std::collections::BTreeMap;
use std::fs::{self, File};
use std::io::{self, Seek, Write};
use std::os::unix::ffi::OsStrExt;
use std::os::unix::fs::PermissionsExt;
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

    let verified = Verified::open(&toolchains, digest)?;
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
        for name in ["DRIVER-VER", "select.exe", "SHA256SUMS"] {
            let path = PathBuf::from("stage").join(name);
            hashes.insert(path.clone(), sha256_file(scratch.join(path))?);
        }
        for file in ["osvgpu-wddm.sys", "osvgpu-wddm-umd.dll", "osvgpu-vulkan-icd.dll"] {
            let path = PathBuf::from("build").join(file);
            hashes.insert(path.clone(), sha256_file(scratch.join(path))?);
        }
        hashes.insert(PathBuf::from("out.iso"), make_iso(scratch, &verified)?);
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

fn make_iso(scratch: &Path, toolchain: &Verified) -> io::Result<String> {
    let build = repro_build(scratch, toolchain);
    make_repro_iso(&build, &scratch.join("stage/wddm"), scratch)?;
    sha256_file(scratch.join("out.iso"))
}

fn repro_build<'a>(root: &'a Path, toolchain: &'a Verified) -> ScratchBuild<'a> {
    ScratchBuild {
        root,
        toolchain,
        driver_ver: "12/03/2026,2026.12.3.20000",
        epoch: EPOCH,
        iso_label: "OSVGPU_20261203_20000",
        programs: &[],
    }
}

#[test]
#[ignore = "requires a local imported driver toolchain"]
fn repro_codeview_replay() -> io::Result<()> {
    let Some(import) = std::env::var_os("ROUNDS_REPLAY_TOOLCHAIN").map(PathBuf::from) else {
        eprintln!("skipped CodeView replay: ROUNDS_REPLAY_TOOLCHAIN does not name an imported driver toolchain");
        return Ok(());
    };
    let import = import.canonicalize()?;
    let run = std::env::temp_dir().join(format!("repro-codeview-{}", std::process::id()));
    eprintln!("replay outputs (including private Wine prefixes): {}", run.display());
    fs::create_dir(&run)?;
    let toolchains = run.join("toolchain");
    fs::create_dir(&toolchains)?;
    let digest = import.file_name().unwrap().to_str().unwrap();
    std::os::unix::fs::symlink(&import, toolchains.join(digest))?;
    let rounds = Path::new(env!("CARGO_BIN_EXE_rounds")).canonicalize()?;
    let cache = run.join("cache");
    fs::create_dir(&cache)?;
    let source = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../../windrivers2");
    let scratch_a = run.join("symbols-a");
    let scratch_b = run.join("symbols-b");
    let verified = Verified::open(&toolchains, digest)?;
    let build_symbols = |scratch: &Path, change: Option<(&str, &str, &str)>| -> io::Result<()> {
        fs::create_dir_all(scratch.join("src"))?;
        copy_at(
            &source,
            &scratch.join("src/windrivers2"),
            UNIX_EPOCH + Duration::from_secs(EPOCH),
        )?;
        if let Some((file, from, to)) = change {
            let path = scratch.join("src/windrivers2").join(file);
            let text = fs::read_to_string(&path)?;
            assert_eq!(text.matches(from).count(), 1, "{file}");
            fs::write(&path, text.replace(from, to))?;
        }
        Build {
            scratch,
            toolchains: &toolchains,
            digest,
            cache: &cache,
            rounds: &rounds,
            driver_ver: repro_build(scratch, &verified).driver_ver,
            source_date_epoch: EPOCH,
            jobs: 4,
        }
        .make_unrestricted_for_comparison(&["wddm-trial-package".into(), "OSVGPU_KMD_SYMBOLS=1".into()], TIMEOUT)?;
        // The build created a private copy of the imported Wine base. The
        // derivative proof needs only the source, package, and build outputs.
        fs::remove_dir_all(scratch.join("wine"))?;
        make_iso(scratch, &verified)?;
        Ok(())
    };
    build_symbols(&scratch_a, None)?;
    build_symbols(&scratch_b, None)?;
    let a = repro_build(&scratch_a, &verified);
    let b = repro_build(&scratch_b, &verified);
    let files_a = inventory(&scratch_a)?;
    let compare = |symbols, fresh: bool| -> io::Result<_> {
        let files_b = inventory(&scratch_b)?;
        compare_builds(
            &digests(&files_a),
            &digests(&files_b),
            symbols,
            fresh.then_some([&a, &b]),
        )
    };
    a.verify_derivatives()?;
    b.verify_derivatives()?;
    let stale = scratch_b.join("repro");
    fs::create_dir(&stale)?;
    fs::write(stale.join("partial"), b"interrupted replay")?;
    let result = compare(true, true)?;
    assert_eq!(result.outcome, Outcome::MaskedCodeview, "{:?}", result.reason_detail);
    assert!(!stale.try_exists()?);
    assert_eq!((result.reason, result.reason_detail), (None, None));
    assert!(!result.identical);
    assert_eq!(result.differences.len(), 5);
    assert!(result.differences.iter().all(|entry| entry.masked));
    let sys = result
        .differences
        .iter()
        .find(|row| row.path.ends_with(".sys"))
        .unwrap();
    assert!(sys.masked_sha256_a.is_some());
    assert_eq!(sys.masked_sha256_a, sys.masked_sha256_b);
    for (symbols, fresh) in [(true, false), (false, true)] {
        let result = compare(symbols, fresh)?;
        assert_different(&result, None, "mask unavailable");
    }

    let signer = verified.program("osslsigncode")?;
    let sys = scratch_b.join("stage/wddm/osvgpu-wddm.sys");
    let no_time = scratch_b.join("without-time.sys");
    let keys = scratch_b.join("src/windrivers2/keys");
    let status = Command::new(signer)
        .env_clear()
        .env("TMPDIR", scratch_b.join("tmp"))
        .args(["sign", "-certs"])
        .arg(keys.join("osvgpu-test-leaf.pem"))
        .arg("-key")
        .arg(keys.join("osvgpu-key.pem"))
        .arg("-ac")
        .arg(keys.join("osvgpu-test-ca.pem"))
        .args(["-h", "sha256", "-n", "osvgpu experimental WDDM miniport", "-in"])
        .arg(scratch_b.join("build/osvgpu-wddm.sys"))
        .arg("-out")
        .arg(&no_time)
        .status()?;
    assert!(status.success(), "real signer without -time");
    let signed = fs::read(&sys)?;
    fs::copy(&no_time, &sys)?;
    let result = compare(true, true)?;
    assert_different(&result, Some(Reason::ReplayMismatch), "signed SYS without -time");
    let reason = result.reason_detail.expect("failed derivative proof detail");
    assert!(
        reason.contains("replay differs") && reason.contains("osvgpu-wddm.sys"),
        "{reason}"
    );
    eprintln!("signed SYS without -time: different ({reason})");
    fs::write(&sys, signed)?;

    for (path, offset, mutant, reason) in [
        (
            "stage/wddm/osvgpu-wddm.cat",
            0,
            "catalogue corrupted by one byte",
            Reason::ReplayMismatch,
        ),
        (
            "build/osvgpu-wddm.sys",
            2,
            "unsigned SYS changed outside the GUID",
            Reason::Rsds,
        ),
    ] {
        let path = scratch_b.join(path);
        let mut bytes = fs::read(&path)?;
        bytes[offset] ^= 1;
        fs::write(&path, &bytes)?;
        assert_different(&compare(true, true)?, Some(reason), mutant);
        bytes[offset] ^= 1;
        fs::write(&path, &bytes)?;
    }
    assert_eq!(compare(true, true)?.outcome, Outcome::MaskedCodeview);
    eprintln!("unmodified symbol builds: masked-codeview");

    let key = keys.join("osvgpu-key.pem");
    let original_key = fs::read(&key)?;
    fs::write(&key, b"invalid key")?;
    let result = compare(true, true);
    fs::write(&key, original_key)?;
    let result = result?;
    let reason = result.reason_detail.as_deref().expect("key mismatch detail");
    assert!(
        reason.starts_with("replay differs: ") && reason.contains("osvgpu-key.pem"),
        "{reason}"
    );
    assert_different(&result, Some(Reason::ReplayMismatch), "side B signing key differs");

    let files_b = inventory(&scratch_b)?;
    for (field, changed_identity) in [
        ("epoch", ScratchBuild { epoch: EPOCH + 1, ..b }),
        (
            "iso_label",
            ScratchBuild {
                iso_label: "OTHER",
                ..b
            },
        ),
        (
            "programs",
            ScratchBuild {
                programs: &["openssl"],
                ..b
            },
        ),
    ] {
        let result = compare_builds(
            &digests(&files_a),
            &digests(&files_b),
            true,
            Some([&a, &changed_identity]),
        )?;
        assert_eq!(
            result.reason_detail.as_deref(),
            Some("build identities differ"),
            "{field}"
        );
        assert_different(&result, Some(Reason::ReplayMismatch), field);
    }

    let catalogue = scratch_b.join("stage/wddm/osvgpu-wddm.cat");
    let saved_catalogue = scratch_b.join("saved.cat");
    fs::rename(&catalogue, &saved_catalogue)?;
    let result = compare(true, true);
    fs::rename(&saved_catalogue, &catalogue)?;
    let result = result?;
    assert_different(&result, None, "catalogue exists only on side A");
    let difference = result
        .differences
        .iter()
        .find(|entry| entry.path == "wddm/osvgpu-wddm.cat")
        .expect("one-sided catalogue difference");
    assert!(difference.sha256_a.is_some());
    assert!(difference.sha256_b.is_none());

    for (name, change, reason, changed_path) in [
        (
            "symbols-c",
            (
                "src/um/wddm_status.c",
                "Usage: osvgpu-wddm-status.exe",
                "Usage: osvgpu-wddm-status.EXE",
            ),
            None,
            "wddm/osvgpu-wddm-status.exe",
        ),
        (
            "symbols-d",
            (
                "Makefile",
                "osvgpu experimental WDDM miniport\"",
                "osvgpu experimental WDDM miniporT\"",
            ),
            Some(Reason::ReplayMismatch),
            "wddm/osvgpu-wddm.sys",
        ),
    ] {
        let scratch = run.join(name);
        build_symbols(&scratch, Some(change))?;
        let side = repro_build(&scratch, &verified);
        side.verify_derivatives()?;
        let result = compare_builds(
            &digests(&files_a),
            &digests(&inventory(&scratch)?),
            true,
            Some([&a, &side]),
        )?;
        assert_different(&result, reason, name);
        assert!(
            result.differences.iter().any(|entry| entry.path == changed_path),
            "{name}"
        );
        if reason.is_some() {
            assert_eq!(result.reason_detail.as_deref(), Some("replay recipes differ"));
        }
    }

    let log_path = scratch_b.join("logs/multicall.jsonl");
    let log = fs::read(&log_path)?;
    fs::remove_file(&log_path)?;
    assert_different(&compare(true, true)?, Some(Reason::MulticallLog), "missing log");
    fs::write(&log_path, b"{ malformed")?;
    assert_different(&compare(true, true)?, Some(Reason::MulticallLog), "malformed log");
    fs::write(&log_path, log)?;

    fs::write(&stale, b"obstruction")?;
    assert_different(&compare(true, true)?, Some(Reason::Scratch), "scratch obstruction");
    fs::remove_file(&stale)?;

    // Both sides use the same invalid key so the cross-side check succeeds
    // and the verified signer itself rejects the fixture.
    for scratch in [&scratch_a, &scratch_b] {
        fs::write(scratch.join("src/windrivers2/keys/osvgpu-key.pem"), b"invalid key")?;
    }
    assert_different(&compare(true, true)?, Some(Reason::ReplayFailed), "signer failure");

    // A verified, deliberately minimal inventory has no signer to resolve.
    let fixture = toolchains.join("rust-0.0.0");
    fs::create_dir(&fixture)?;
    fs::write(fixture.join("fixture"), b"fixture")?;
    let manifest = format!("{}  444  fixture\n", sha256_file(fixture.join("fixture"))?);
    fs::write(fixture.join("MANIFEST"), manifest)?;
    fs::write(fixture.join("MANIFEST.sha256"), sha256_file(fixture.join("MANIFEST"))?)?;
    for name in ["fixture", "MANIFEST", "MANIFEST.sha256"] {
        fs::set_permissions(fixture.join(name), fs::Permissions::from_mode(0o444))?;
    }
    let missing_signer = Verified::open(&toolchains, "rust-0.0.0")?;
    let result = compare_builds(
        &digests(&files_a),
        &digests(&inventory(&scratch_b)?),
        true,
        Some([
            &repro_build(&scratch_a, &missing_signer),
            &repro_build(&scratch_b, &missing_signer),
        ]),
    )?;
    assert_different(
        &result,
        Some(Reason::Toolchain),
        "signer absent from verified toolchain",
    );
    fs::remove_dir_all(run)
}

fn assert_different(result: &Repro, reason: Option<Reason>, scenario: &str) {
    assert_eq!(result.outcome, Outcome::Different, "{scenario}");
    assert!(result.differences.iter().all(|entry| !entry.masked), "{scenario}");
    assert_eq!(result.reason, reason, "{scenario}: {:?}", result.reason_detail);
    assert_eq!(result.reason_detail.is_some(), reason.is_some(), "{scenario}");
    eprintln!("{scenario}: different ({reason:?})");
}

fn inventory(scratch: &Path) -> io::Result<BTreeMap<String, String>> {
    let mut files = BTreeMap::new();
    for entry in fs::read_dir(scratch.join("stage/wddm"))? {
        let entry = entry?;
        files.insert(
            format!("wddm/{}", entry.file_name().to_str().unwrap()),
            sha256_file(entry.path())?,
        );
    }
    for name in ["DRIVER-VER", "select.exe", "SHA256SUMS"] {
        files.insert(name.into(), sha256_file(scratch.join("stage").join(name))?);
    }
    files.insert("out.iso".into(), sha256_file(scratch.join("out.iso"))?);
    Ok(files)
}

fn digests(files: &BTreeMap<String, String>) -> Vec<FileDigest<'_>> {
    files
        .iter()
        .map(|(path, sha256)| FileDigest {
            path,
            sha256,
            unsigned_sha256: None,
        })
        .collect()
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
