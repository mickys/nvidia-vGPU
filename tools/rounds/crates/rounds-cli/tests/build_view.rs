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

struct KillOnDrop(std::process::Child);
impl Drop for KillOnDrop {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

fn artifact_created(state: &rounds_core::state::State, tree: &str) -> io::Result<Option<rounds_core::state::Event>> {
    use rounds_core::state::Op;

    let ledger = state.ledger()?;
    let events = ledger.events();
    for created in events
        .iter()
        .filter(|event| event.kind == "artifact" && event.op == Op::Created)
    {
        let path = created.path.as_ref().unwrap();
        let manifest: serde_json::Value = serde_json::from_reader(File::open(path.join("manifest.json"))?)?;
        if manifest["tree"] == tree {
            assert_eq!(manifest["key"], created.id);
            assert_eq!(*path, state.path(format!("artifacts/{}", created.id))?);
            assert!(events.iter().any(|intent| {
                intent.kind == created.kind
                    && intent.id == created.id
                    && intent.op == Op::Intent
                    && intent.seq < created.seq
            }));
            return Ok(Some(created.clone()));
        }
    }
    Ok(None)
}

fn live_steps(path: &Path) -> io::Result<Vec<serde_json::Value>> {
    let log = match fs::read_to_string(path) {
        Ok(log) => log,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(error) => return Err(error),
    };
    log.split_inclusive('\n')
        .filter(|line| line.ends_with('\n'))
        .map(|line| serde_json::from_str(line).map_err(io::Error::from))
        .collect()
}

fn replay_inputs<const N: usize>(names: [&str; N]) -> io::Result<Option<[std::ffi::OsString; N]>> {
    let mut inputs = std::array::from_fn(|_| std::ffi::OsString::new());
    for (name, input) in names.into_iter().zip(&mut inputs) {
        let Some(value) = std::env::var_os(name) else {
            eprintln!("skipped build replay: {name} is unset");
            return Ok(None);
        };
        if value.is_empty() {
            return Err(io::Error::new(io::ErrorKind::InvalidInput, format!("{name} is empty")));
        }
        *input = value;
    }
    Ok(Some(inputs))
}

fn build_replay_inputs(tree_var: &str) -> io::Result<Option<(PathBuf, PathBuf, String)>> {
    let Some([site, binary, tree]) =
        replay_inputs(["ROUNDS_REPLAY_BUILD_ROOT", "ROUNDS_REPLAY_BUILD_BINARY", tree_var])?
    else {
        return Ok(None);
    };
    let tree = tree
        .into_string()
        .map_err(|_| io::Error::new(io::ErrorKind::InvalidInput, format!("{tree_var} is not UTF-8")))?;
    let site = PathBuf::from(site).canonicalize()?;
    let state = rounds_core::state::State::open(&site)?;
    rounds_core::job::Measurement::require_cpu_fixture(&state)?;
    Ok(Some((site, PathBuf::from(binary).canonicalize()?, tree)))
}

fn verify_build_result(site: &Path, binary: &Path, result: &serde_json::Value) -> io::Result<()> {
    let id = result["job_id"].as_str().unwrap();
    let bytes = fs::read(site.join("tmp/runs").join(id).join("result.json"))?;
    let document = rounds_core::result::Document::decode(&bytes)?;
    assert_eq!(document.exit_code, result["exit_code"].as_u64().unwrap() as u8);
    let output = Command::new(binary)
        .arg("--root")
        .arg(site)
        .args(["--json", "result", "verify", id])
        .env("ROUNDS_ROLE", "worker")
        .env("ROUNDS_AGENT", "replay")
        .env_remove("ROUNDS_CARD")
        .output()?;
    assert!(output.status.success(), "{output:?}");
    Ok(())
}

#[test]
#[ignore = "requires a private build site with a mirror and a local imported driver toolchain"]
fn verify_repro_builds_both_sides_with_one_wine_prefix() -> io::Result<()> {
    let Some((site, binary, tree)) = build_replay_inputs("ROUNDS_REPLAY_BUILD_TREE")? else {
        return Ok(());
    };

    for reused in [false, true] {
        let jobs = site.join("tmp/jobs");
        fs::create_dir_all(&jobs)?;
        assert!(fs::read_dir(&jobs)?.next().is_none());
        let state = rounds_core::state::State::open(&site)?;
        if !reused {
            assert!(
                artifact_created(&state, &tree)?.is_none(),
                "expected an unpublished build tree"
            );
        }
        let nonce = std::process::id().wrapping_mul(2) | u32::from(reused);
        let recent_id = format!("build-20000101T000000Z-{nonce:08x}");
        let recent_job = jobs.join(&recent_id);
        {
            let _scheduler = state.lock("scheduler", Duration::from_secs(30))?;
            fs::create_dir(&recent_job)?;
        }
        let recent_lock = state.lock_path(&recent_job.join("job.lock"), Duration::ZERO)?;
        {
            let _scheduler = state.lock("scheduler", Duration::from_secs(30))?;
            rounds_core::admission::Recent::read(&state)?.record(
                &state,
                &recent_id,
                "admission",
                rounds_core::result::Bounds { cpus: 1, mem_gib: 1 },
            )?;
        }
        let stdout = site.join("tmp/repro-test.json");
        let stderr = site.join("tmp/repro-test.stderr");
        let mut rounds = KillOnDrop(
            Command::new(&binary)
                .arg("--root")
                .arg(&site)
                .arg("--json")
                .args(["build", &tree, "--verify-repro", "--profile", "default"])
                .env("ROUNDS_ROLE", "worker")
                .env("ROUNDS_AGENT", "replay")
                .env_remove("ROUNDS_CARD")
                .stdout(File::create(&stdout)?)
                .stderr(File::create(&stderr)?)
                .spawn()?,
        );
        let mut published = None;
        let mut lock_at_admission = Ok(());
        if !reused {
            let deadline = std::time::Instant::now() + TIMEOUT;
            loop {
                for entry in fs::read_dir(&jobs)? {
                    let entry = entry?;
                    if entry.path() == recent_job {
                        continue;
                    }
                    let steps = live_steps(&entry.path().join("steps.jsonl"))?;
                    if let Some(admission) = steps
                        .iter()
                        .find(|step| step["step"] == "build-verify" && step["op"] == "admission")
                    {
                        let job_record: serde_json::Value =
                            serde_json::from_slice(&fs::read(entry.path().join("job.json"))?)?;
                        let created = artifact_created(&state, &tree)?;
                        assert_eq!(
                            job_record["artifact_keys"],
                            serde_json::json!([created.as_ref().unwrap().id])
                        );
                        published = Some((created, admission.clone()));
                        let (created, _) = published.as_ref().unwrap();
                        if let Some(created) = created {
                            let lock = rounds_core::build::artifact_lock(&created.id)?;
                            lock_at_admission = state.lock(&lock, Duration::ZERO).map(drop);
                        }
                        break;
                    }
                }
                if published.is_some() {
                    break;
                }
                assert!(
                    std::time::Instant::now() < deadline && rounds.0.try_wait()?.is_none(),
                    "build exited before observing side B admission: {}",
                    fs::read_to_string(&stderr)?
                );
                std::thread::sleep(Duration::from_millis(20));
            }
        }
        let status = rounds.0.wait()?;
        {
            let _scheduler = state.lock("scheduler", Duration::from_secs(30))?;
            drop(recent_lock);
            fs::remove_dir_all(&recent_job)?;
        }
        let stderr = fs::read_to_string(stderr)?;
        let stdout = fs::read_to_string(stdout)?;
        assert!(status.success(), "{stderr}\n{stdout}");
        let result: serde_json::Value = serde_json::from_str(&stdout)?;
        verify_build_result(&site, &binary, &result)?;
        if let Some((created, admission)) = published {
            let created = created.expect("side B admitted before artifact creation");
            assert!(created.ts.as_str() <= admission["ts"].as_str().unwrap());
            lock_at_admission.expect("artifact lock held during side B admission");
            assert_eq!(result["build"]["artifact"]["key"], created.id);
            eprintln!(
                "artifact {} created at ledger seq {} before side B admission",
                created.id, created.seq
            );
        }
        assert_eq!(result["build"]["artifact"]["reused"], reused);
        assert_eq!(result["build"]["repro"]["outcome"], "identical");
        assert!(result["admission"]["cpu_percent"].is_number());
        assert_eq!(result["admission"]["recent_admitted"], serde_json::json!([recent_id]));
        let build_steps: Vec<_> = result["timings"]["steps"]
            .as_array()
            .unwrap()
            .iter()
            .filter_map(|step| step["name"].as_str())
            .filter(|name| matches!(*name, "build" | "build-verify"))
            .collect();
        assert_eq!(build_steps, ["build", "build-verify"]);
        let id = result["job_id"].as_str().unwrap();
        let log = fs::read_to_string(site.join("tmp/runs").join(id).join("logs/steps.jsonl"))?;
        let steps: Vec<serde_json::Value> = log.lines().map(serde_json::from_str).collect::<Result<_, _>>()?;
        let admissions: Vec<_> = steps.iter().filter(|step| step["op"] == "admission").collect();
        assert!(
            !steps.iter().any(|step| step["step"] == "wineserver -k"),
            "Wine stop ran on an idle prefix: {steps:?}"
        );
        assert_eq!(admissions.len(), 2);
        assert_eq!(admissions[0]["step"], "build");
        assert_eq!(admissions[1]["step"], "build-verify");
        assert!(
            !admissions[1]["admission"]["recent_admitted"]
                .as_array()
                .unwrap()
                .iter()
                .any(|recent| recent == id),
            "side B counted its own job in admission"
        );
        let recent: serde_json::Value =
            serde_json::from_slice(&fs::read(site.join("tmp/state/recent-admissions.json"))?)?;
        assert!(
            recent["entries"]
                .as_array()
                .unwrap()
                .iter()
                .any(|entry| { entry["job_id"] == id && entry["step"] == "build-verify" }),
            "missing side B reservation for {id}: {recent}"
        );
        assert!(stderr.contains("/scratch/verify/src"));
        assert!(!site.join("tmp/jobs").join(id).exists());
        eprintln!("{}", result["build"]["artifact"]["path"].as_str().unwrap());
    }
    Ok(())
}

#[test]
#[ignore = "requires a private build site with a mirror and a local imported driver toolchain"]
fn verify_repro_stops_after_failed_wine_cleanup() -> io::Result<()> {
    verify_failed_wine_stop("ROUNDS_REPLAY_BUILD_TREE", false, false)
}

#[test]
#[ignore = "requires a private site whose mirror contains a separate, unpublished build tree"]
fn verify_repro_publishes_before_failed_wine_cleanup() -> io::Result<()> {
    verify_failed_wine_stop("ROUNDS_REPLAY_FRESH_TREE", true, false)
}

#[test]
#[ignore = "requires a published default artifact and a private build site"]
fn verify_repro_stops_after_failed_side_b_wine_cleanup() -> io::Result<()> {
    verify_failed_wine_stop("ROUNDS_REPLAY_BUILD_TREE", false, true)
}

fn verify_failed_wine_stop(tree_var: &str, fresh: bool, side_b: bool) -> io::Result<()> {
    use std::process::Stdio;
    use std::time::Instant;

    let Some((site, binary, tree)) = build_replay_inputs(tree_var)? else {
        return Ok(());
    };
    let jobs = site.join("tmp/jobs");
    fs::create_dir_all(&jobs)?;
    assert!(fs::read_dir(&jobs)?.next().is_none());
    let state = rounds_core::state::State::open(&site)?;
    let previously_published = artifact_created(&state, &tree)?;
    assert_eq!(
        previously_published.is_none(),
        fresh,
        "unexpected artifact state before probe"
    );
    let stdout = site.join("tmp/wine-stop-test.json");
    let stderr = site.join("tmp/wine-stop-test.stderr");
    let mut rounds = KillOnDrop(
        Command::new(binary)
            .arg("--root")
            .arg(&site)
            .arg("--json")
            .args(["build", &tree, "--verify-repro", "--profile", "default"])
            .env("ROUNDS_ROLE", "worker")
            .env("ROUNDS_AGENT", "replay")
            .env_remove("ROUNDS_CARD")
            .stdout(File::create(&stdout)?)
            .stderr(File::create(stderr)?)
            .spawn()?,
    );

    let deadline = Instant::now() + Duration::from_secs(180);
    let mut wait = || -> io::Result<()> {
        assert!(Instant::now() < deadline, "timed out waiting for Wine stop probe");
        assert!(rounds.0.try_wait()?.is_none(), "build exited before Wine stop probe");
        std::thread::sleep(Duration::from_millis(20));
        Ok(())
    };
    let (id, prefix) = loop {
        if let Some(entry) = fs::read_dir(&jobs)?.next() {
            let entry = entry?;
            let prefix = entry.path().join("scratch/wine");
            if prefix.is_dir()
                && (!side_b
                    || live_steps(&entry.path().join("steps.jsonl"))?
                        .iter()
                        .any(|step| step["step"] == "build-verify" && step["op"] == "admission"))
            {
                break (entry.file_name(), prefix);
            }
        }
        wait()?;
    };
    let mut lingering = KillOnDrop(
        Command::new("/usr/bin/sleep")
            .arg("180")
            .env_clear()
            .env("WINEPREFIX", &prefix)
            .stdin(Stdio::null())
            .spawn()?,
    );
    let publication_at_stop = if fresh {
        let live = jobs.join(&id).join("steps.jsonl");
        let start = loop {
            if let Some(start) = live_steps(&live)?
                .into_iter()
                .find(|step| step["step"] == "wineserver -k" && step["op"] == "start")
            {
                break start;
            }
            wait()?;
        };
        Some((artifact_created(&state, &tree)?, start))
    } else {
        None
    };
    let archived = site.join("tmp/runs").join(id).join("logs/steps.jsonl");
    while !archived.is_file() {
        wait()?;
    }
    lingering.0.kill()?;
    lingering.0.wait()?;

    while rounds.0.try_wait()?.is_none() {
        assert!(Instant::now() < deadline, "timed out finishing Wine stop probe");
        std::thread::sleep(Duration::from_millis(20));
    }
    assert_eq!(rounds.0.wait()?.code(), Some(4), "{}", fs::read_to_string(&stdout)?);
    let result: serde_json::Value = serde_json::from_reader(File::open(stdout)?)?;
    assert_eq!(result["status"], "infra");
    assert!(result["summary"].as_str().unwrap().contains("server-alive"), "{result}");
    let archived = live_steps(&archived)?;
    assert_eq!(archived.iter().any(|step| step["step"] == "build-verify"), side_b);
    let published_key = if let Some((created, stop)) = publication_at_stop {
        let created = created.expect("artifact missing when the after-build Wine stop started");
        let path = created.path.unwrap();
        assert!(path.join("manifest.json").is_file(), "published artifact was removed");
        assert!(created.ts.as_str() <= stop["ts"].as_str().unwrap());
        eprintln!(
            "artifact {} created at ledger seq {} before failed Wine stop",
            created.id, created.seq
        );
        created.id
    } else {
        previously_published.unwrap().id
    };
    assert_eq!(result["build"]["artifact"]["key"], published_key);
    assert_eq!(result["build"].get("repro"), Some(&serde_json::Value::Null));
    let mut stops = archived.iter().filter(|step| step["step"] == "wineserver -k");
    stops
        .find(|step| step["op"] == "start")
        .expect("missing start of failed Wine stop");
    assert!(
        stops.next().is_none_or(|step| step["op"] == "spawning"),
        "failed Wine stop has an end line: {archived:?}"
    );
    Ok(())
}

#[test]
#[ignore = "requires a published default artifact and its imported driver toolchain"]
fn default_artifact_matches_makefile() -> io::Result<()> {
    let Some([artifact, import, source, binary]) = replay_inputs([
        "ROUNDS_REPLAY_ARTIFACT",
        "ROUNDS_REPLAY_TOOLCHAIN",
        "ROUNDS_REPLAY_BASE_SOURCE",
        "ROUNDS_REPLAY_BASE_BINARY",
    ])?
    else {
        return Ok(());
    };
    let artifact = PathBuf::from(artifact).canonicalize()?;
    let import = PathBuf::from(import).canonicalize()?;
    let source = PathBuf::from(source).canonicalize()?;
    let binary = PathBuf::from(binary).canonicalize()?;
    let digest = import.file_name().unwrap().to_str().unwrap();
    let manifest: serde_json::Value = serde_json::from_reader(File::open(artifact.join("manifest.json"))?)?;
    assert_eq!(manifest["profile"]["name"], "default");
    assert_eq!(manifest["toolchain"], digest);
    let epoch = manifest["source_date_epoch"].as_u64().unwrap();
    let version = manifest["versions"]["driver_ver"].as_str().unwrap();
    let run = std::env::temp_dir().join(format!("default-artifact-{}", std::process::id()));
    eprintln!("comparison outputs: {}", run.display());
    let scratch = run.join("scratch");
    let cache = run.join("cache");
    fs::create_dir_all(scratch.join("src"))?;
    fs::create_dir(&cache)?;
    copy_at(
        &source,
        &scratch.join("src/windrivers2"),
        UNIX_EPOCH + Duration::from_secs(epoch),
    )?;
    let toolchains = run.join("toolchain");
    fs::create_dir(&toolchains)?;
    std::os::unix::fs::symlink(&import, toolchains.join(digest))?;
    let build = Build {
        toolchains: &toolchains,
        digest,
        scratch: &scratch,
        cache: &cache,
        rounds: &binary,
        driver_ver: version,
        source_date_epoch: epoch,
        jobs: 4,
    };
    build.make_unrestricted_for_comparison(&["wddm-trial-package".into()], TIMEOUT)?;
    let mut baseline = BTreeMap::new();
    for entry in fs::read_dir(scratch.join("stage/wddm"))? {
        let entry = entry?;
        baseline.insert(entry.file_name(), sha256_file(entry.path())?);
    }
    for name in ["DRIVER-VER", "select.exe", "SHA256SUMS"] {
        baseline.insert(name.into(), sha256_file(scratch.join("stage").join(name))?);
    }
    let mut actual = BTreeMap::new();
    for entry in fs::read_dir(artifact.join("package"))? {
        let entry = entry?;
        actual.insert(entry.file_name(), sha256_file(entry.path())?);
    }
    assert_eq!(actual, baseline);
    for (name, sha) in baseline {
        eprintln!("{sha}  {}", name.to_string_lossy());
    }
    fs::remove_dir_all(run)?;
    Ok(())
}

fn interrupt_between_build_sides(
    site: &Path,
    binary: &Path,
    tree: &str,
    change: impl FnOnce(&Path) -> io::Result<()>,
) -> io::Result<serde_json::Value> {
    let state = rounds_core::state::State::open(site)?;
    let jobs = site.join("tmp/jobs");
    fs::create_dir_all(&jobs)?;
    assert!(fs::read_dir(&jobs)?.next().is_none());
    let stdout = site.join("tmp/verify-failure.json");
    let stderr = site.join("tmp/verify-failure.stderr");
    let mut child = KillOnDrop(
        Command::new(binary)
            .arg("--root")
            .arg(site)
            .arg("--json")
            .args(["build", tree, "--verify-repro", "--profile", "default"])
            .env("ROUNDS_ROLE", "worker")
            .env("ROUNDS_AGENT", "replay")
            .env_remove("ROUNDS_CARD")
            .stdout(File::create(&stdout)?)
            .stderr(File::create(&stderr)?)
            .spawn()?,
    );
    let deadline = std::time::Instant::now() + Duration::from_secs(180);
    let mut wait = || -> io::Result<()> {
        assert!(
            std::time::Instant::now() < deadline && child.0.try_wait()?.is_none(),
            "cannot intercept verify build: {}",
            fs::read_to_string(&stderr)?
        );
        std::thread::sleep(Duration::from_millis(20));
        Ok(())
    };
    let job = loop {
        if let Some(entry) = fs::read_dir(&jobs)?.next() {
            let job = entry?.path();
            if live_steps(&job.join("steps.jsonl"))?
                .iter()
                .any(|step| step["step"] == "build" && step["op"] == "start")
            {
                break job;
            }
        }
        wait()?;
    };
    // Side A can publish without the scheduler lock. Side B needs it to admit.
    let scheduler = state.lock("scheduler", Duration::from_secs(5))?;
    let artifact = loop {
        if let Some(event) = artifact_created(&state, tree)? {
            break event;
        }
        wait()?;
    };
    assert!(
        !live_steps(&job.join("steps.jsonl"))?
            .iter()
            .any(|step| step["step"] == "build-verify")
    );
    change(&job)?;
    drop(scheduler);
    let exit = child.0.wait()?;
    let result: serde_json::Value = serde_json::from_reader(File::open(stdout)?)?;
    assert_eq!(exit.code(), Some(4), "{result}");
    assert_eq!(result["status"], "infra");
    assert_eq!(result["exit_code"], 4);
    assert_eq!(result["build"]["artifact"]["key"], artifact.id);
    assert!(artifact.path.unwrap().join("manifest.json").is_file());
    Ok(result)
}

struct RestoreManifest {
    file: File,
    original: Vec<u8>,
}

impl RestoreManifest {
    fn open(path: &Path) -> io::Result<Self> {
        let original = fs::read(path)?;
        let permissions = fs::metadata(path)?.permissions();
        fs::set_permissions(path, fs::Permissions::from_mode(permissions.mode() | 0o200))?;
        let file = File::options().write(true).open(path);
        fs::set_permissions(path, permissions)?;
        Ok(Self { file: file?, original })
    }
}

impl Drop for RestoreManifest {
    fn drop(&mut self) {
        use std::io::Seek;

        self.file
            .rewind()
            .and_then(|()| self.file.set_len(0))
            .and_then(|()| self.file.write_all(&self.original))
            .expect("restore the private toolchain manifest");
    }
}

#[test]
#[ignore = "requires a private build site and an unpublished fixture tree"]
fn verify_repro_reports_toolchain_changed_after_publication() -> io::Result<()> {
    let Some((site, binary, tree)) = build_replay_inputs("ROUNDS_REPLAY_FRESH_TREE")? else {
        return Ok(());
    };
    let Some([import]) = replay_inputs(["ROUNDS_REPLAY_TOOLCHAIN"])? else {
        return Ok(());
    };
    let import = PathBuf::from(import).canonicalize()?;
    let digest = import.file_name().unwrap().to_str().unwrap();
    assert_eq!(import, site.join("tmp/toolchain").join(digest));
    let state = rounds_core::state::State::open(&site)?;
    assert!(artifact_created(&state, &tree)?.is_none());
    let manifest = import.join("MANIFEST");
    let mut restore = None;
    let result = interrupt_between_build_sides(&site, &binary, &tree, |_| {
        let restore = restore.insert(RestoreManifest::open(&manifest)?);
        restore.file.set_len(0)?;
        restore.file.write_all(b"modified after publication\n")
    })?;
    drop(restore);
    verify_build_result(&site, &binary, &result)?;
    let summary = format!("refused: toolchain {digest} modified: MANIFEST");
    assert_eq!(result["summary"], summary);
    let event = result["infra_events"]
        .as_array()
        .unwrap()
        .iter()
        .find(|event| event["kind"] == "toolchain-unverified")
        .expect("missing toolchain-unverified event");
    assert_eq!(
        event["detail"],
        serde_json::json!({"toolchain": digest, "path": "MANIFEST", "message": summary})
    );
    let id = result["job_id"].as_str().unwrap();
    let steps = live_steps(&site.join("tmp/runs").join(id).join("logs/steps.jsonl"))?;
    assert_eq!(
        steps
            .iter()
            .filter(|row| row["step"] == "build" && row["op"] == "start")
            .count(),
        1
    );
    Ok(())
}

#[test]
#[ignore = "requires a published default artifact and a private build site"]
fn verify_repro_second_compile_failure_is_infra() -> io::Result<()> {
    let Some((site, binary, tree)) = build_replay_inputs("ROUNDS_REPLAY_BUILD_TREE")? else {
        return Ok(());
    };
    let state = rounds_core::state::State::open(&site)?;
    assert!(artifact_created(&state, &tree)?.is_some());
    let result = interrupt_between_build_sides(&site, &binary, &tree, |job| {
        let makefile = job.join("scratch/verify/src/windrivers2/Makefile");
        writeln!(
            File::options().append(true).open(makefile)?,
            "\n$(error injected side B failure)"
        )
    })?;
    assert_eq!(
        result["summary"],
        "side B compile error (log evidence/build/verify-default-b.log): make exited with exit status: 2"
    );
    verify_build_result(&site, &binary, &result)?;
    let expected = "evidence/build/verify-default-b.log";
    assert!(
        result["evidence"]
            .as_array()
            .unwrap()
            .iter()
            .any(|evidence| evidence["path"] == expected)
    );
    let log = site
        .join("tmp/runs")
        .join(result["job_id"].as_str().unwrap())
        .join(expected);
    assert!(fs::read_to_string(log)?.contains("injected side B failure"));
    Ok(())
}

#[test]
#[ignore = "requires a private build site and an unpublished broken fixture tree"]
fn verify_repro_first_compile_failure_is_fail() -> io::Result<()> {
    let Some((site, binary, tree)) = build_replay_inputs("ROUNDS_REPLAY_BROKEN_TREE")? else {
        return Ok(());
    };
    let state = rounds_core::state::State::open(&site)?;
    assert!(artifact_created(&state, &tree)?.is_none());
    let output = Command::new(&binary)
        .arg("--root")
        .arg(&site)
        .args(["--json", "build", &tree, "--verify-repro", "--profile", "default"])
        .env("ROUNDS_ROLE", "worker")
        .env("ROUNDS_AGENT", "replay")
        .env_remove("ROUNDS_CARD")
        .output()?;
    assert_eq!(output.status.code(), Some(1), "{output:?}");
    let result: serde_json::Value = serde_json::from_slice(&output.stdout)?;
    assert_eq!(result["status"], "fail");
    assert_eq!(
        result["build"],
        serde_json::json!({"artifact": null, "compare": null, "compare_unmatched": null, "repro": null})
    );
    verify_build_result(&site, &binary, &result)?;
    let run = site.join("tmp/runs").join(result["job_id"].as_str().unwrap());
    assert!(fs::read_to_string(run.join("evidence/build/build.log"))?.contains("injected side A failure"));
    let steps = live_steps(&run.join("logs/steps.jsonl"))?;
    assert_eq!(
        steps
            .iter()
            .filter(|row| row["step"] == "build" && row["op"] == "start")
            .count(),
        1
    );
    assert!(!steps.iter().any(|row| row["step"] == "build-verify"));
    assert!(artifact_created(&state, &tree)?.is_none());
    let artifacts = site.join("tmp/artifacts");
    if artifacts.try_exists()? {
        for entry in fs::read_dir(artifacts)? {
            assert!(!entry?.file_name().to_string_lossy().contains(".partial"));
        }
    }
    Ok(())
}
