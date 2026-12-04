use super::{FileDigest, Outcome, Reason, Repro, compare};
use crate::{sha256_file, toolchain};
use serde::Deserialize;
use sha2::{Digest, Sha256};
use std::ffi::OsString;
use std::fs::{self, File, FileTimes};
use std::io::{self, Write};
use std::path::{Component, Path};
use std::process::{Command, Stdio};
use std::time::{Duration, UNIX_EPOCH};

const SYS: &str = "wddm/osvgpu-wddm.sys";
const CAT: &str = "wddm/osvgpu-wddm.cat";
const PDB: &str = "wddm/osvgpu-wddm.pdb";
const UNSIGNED_SYS: &str = "build/osvgpu-wddm.sys";
const UNSIGNED_CAT: &str = "wddm/osvgpu-wddm.cat.unsigned";
const SUMS: &str = "SHA256SUMS";
const ISO: &str = "out.iso";
const TIMEOUT: Duration = Duration::from_secs(60);
const KEYS: [&str; 3] = [
    "src/windrivers2/keys/osvgpu-test-leaf.pem",
    "src/windrivers2/keys/osvgpu-key.pem",
    "src/windrivers2/keys/osvgpu-test-ca.pem",
];

/// Scratch inputs for a side built by this job. Artifact reuse supplies no scratch side.
pub struct ScratchBuild<'a> {
    pub root: &'a Path,
    pub toolchain: &'a toolchain::Verified,
    pub driver_ver: &'a str,
    pub epoch: u64,
    pub iso_label: &'a str,
    pub programs: &'a [&'a str],
}

/// Compare complete inventories using stage-relative package paths and the ISO name.
/// Both fresh sides and the symbol switch are required to attempt the mask.
pub fn compare_builds(
    a: &[FileDigest<'_>],
    b: &[FileDigest<'_>],
    symbols: bool,
    scratch: Option<[&ScratchBuild<'_>; 2]>,
) -> io::Result<Repro> {
    let mut result = compare(a, b)?;
    let Some([a, b]) = scratch.filter(|_| symbols && !result.identical) else {
        return Ok(result);
    };
    if check_paths(&result.differences).is_err() {
        return Ok(result);
    }
    let proof = with_replay(a.root, |replay_a| {
        with_replay(b.root, |replay_b| {
            let first = read_unsigned_sys(a.root).map_err(failure(Reason::Rsds))?;
            let second = read_unsigned_sys(b.root).map_err(failure(Reason::Rsds))?;
            let digests = masked_digests(&first, &second).ok_or_else(|| {
                failure(Reason::Rsds)(proof_error("unsigned SYS images fail the CodeView GUID comparison"))
            })?;
            if (a.toolchain.digest(), a.driver_ver, a.epoch, a.iso_label, a.programs)
                != (b.toolchain.digest(), b.driver_ver, b.epoch, b.iso_label, b.programs)
            {
                return Err(failure(Reason::ReplayMismatch)(proof_error("build identities differ")));
            }
            check_keys(a.root, b.root).map_err(failure(Reason::ReplayMismatch))?;
            check_recipes(&a.replay_derivatives(replay_a)?, &b.replay_derivatives(replay_b)?)
                .map_err(failure(Reason::ReplayMismatch))?;
            Ok(digests)
        })
    });
    finish_proof(&mut result, proof);
    Ok(result)
}

struct ProofFailure {
    reason: Reason,
    error: io::Error,
}

fn failure(reason: Reason) -> impl FnOnce(io::Error) -> ProofFailure {
    move |error| ProofFailure { reason, error }
}

impl From<io::Error> for ProofFailure {
    fn from(error: io::Error) -> Self {
        failure(Reason::ReplayFailed)(error)
    }
}

fn finish_proof(result: &mut Repro, proof: Result<[String; 2], ProofFailure>) {
    let [first, second] = match proof {
        Ok(digests) => digests,
        Err(failure) => {
            let mut detail = failure.error.to_string().replace(['\r', '\n'], " ");
            detail.truncate(detail.floor_char_boundary(4096));
            eprintln!("{detail}");
            result.reason = Some(failure.reason);
            result.reason_detail = Some(detail);
            return;
        }
    };
    result.outcome = Outcome::MaskedCodeview;
    for difference in &mut result.differences {
        difference.masked = true;
        if difference.path == SYS {
            difference.masked_sha256_a = Some(first.clone());
            difference.masked_sha256_b = Some(second.clone());
        }
    }
}

fn check_paths(differences: &[super::Difference]) -> io::Result<()> {
    for entry in differences {
        if !matches!(entry.path.as_str(), SYS | CAT | PDB | SUMS | ISO)
            || entry.sha256_a.is_none()
            || entry.sha256_b.is_none()
        {
            return Err(proof_error(format!(
                "difference is outside the CodeView mask: {}",
                entry.path
            )));
        }
    }
    Ok(())
}

fn read_unsigned_sys(root: &Path) -> io::Result<Vec<u8>> {
    let path = root.join(UNSIGNED_SYS);
    fs::read(&path).map_err(|error| error_with_path(&path, error))
}

fn check_keys(a: &Path, b: &Path) -> io::Result<()> {
    for key in KEYS {
        check_bytes(&a.join(key), &b.join(key))?;
    }
    Ok(())
}

fn check_recipes(a: &[Vec<String>], b: &[Vec<String>]) -> io::Result<()> {
    if a != b {
        return Err(proof_error("replay recipes differ"));
    }
    Ok(())
}

fn with_replay<T>(root: &Path, replay: impl FnOnce(&Path) -> Result<T, ProofFailure>) -> Result<T, ProofFailure> {
    let path = root.join("repro");
    let scratch_failure = |error| failure(Reason::Scratch)(error_with_path(&path, error));
    match fs::remove_dir_all(&path) {
        Ok(()) => {}
        Err(error) if error.kind() == io::ErrorKind::NotFound => {}
        Err(error) => return Err(scratch_failure(error)),
    }
    fs::create_dir(&path).map_err(scratch_failure)?;
    let result = replay(&path);
    let cleanup = fs::remove_dir_all(&path).map_err(scratch_failure);
    let value = result?;
    cleanup?;
    Ok(value)
}

fn masked_digests(a: &[u8], b: &[u8]) -> Option<[String; 2]> {
    let start = guid_offset(a)?;
    if guid_offset(b)? != start || a.len() != b.len() || a[..start] != b[..start] || a[start + 16..] != b[start + 16..]
    {
        return None;
    }
    Some([a, b].map(|image| {
        let mut digest = Sha256::new();
        digest.update(&image[..start]);
        digest.update([0; 16]);
        digest.update(&image[start + 16..]);
        format!("{:x}", digest.finalize())
    }))
}

fn guid_offset(image: &[u8]) -> Option<usize> {
    fn u16_at(bytes: &[u8], offset: usize) -> Option<usize> {
        Some(u16::from_le_bytes(bytes.get(offset..)?.get(..2)?.try_into().ok()?) as usize)
    }
    fn u32_at(bytes: &[u8], offset: usize) -> Option<usize> {
        Some(u32::from_le_bytes(bytes.get(offset..)?.get(..4)?.try_into().ok()?) as usize)
    }

    if !image.starts_with(b"MZ") {
        return None;
    }
    let pe = image.get(u32_at(image, 0x3c)?..)?;
    if !pe.starts_with(b"PE\0\0") {
        return None;
    }
    let optional_end = 24 + u16_at(pe, 20)?;
    let optional = pe.get(24..optional_end)?;
    let directories = match u16_at(optional, 0)? {
        0x10b => 96,
        0x20b => 112,
        _ => return None,
    };
    if u32_at(optional, directories - 4)? <= 6 {
        return None;
    }
    let rva = u32_at(optional, directories + 6 * 8)?;
    let size = u32_at(optional, directories + 6 * 8 + 4)?;
    if rva == 0 || size == 0 || size % 28 != 0 {
        return None;
    }
    let section_table = pe.get(optional_end..)?.get(..40 * u16_at(pe, 6)?)?;
    let mut directory = None;
    for section in section_table.as_chunks::<40>().0 {
        let Some(delta) = rva.checked_sub(u32_at(section, 12)?) else {
            continue;
        };
        if delta.checked_add(size)? <= u32_at(section, 16)? {
            let offset = u32_at(section, 20)?.checked_add(delta)?;
            let bytes = image.get(offset..)?.get(..size)?;
            if directory.replace(bytes).is_some() {
                return None;
            }
        }
    }
    let mut guid = None;
    for entry in directory?.as_chunks::<28>().0 {
        if u32_at(entry, 12)? == 2 {
            let offset = u32_at(entry, 24)?;
            let record = image.get(offset..)?.get(..u32_at(entry, 16)?)?;
            if !record.starts_with(b"RSDS")
                || record.get(24..)?.last() != Some(&0)
                || guid.replace(offset.checked_add(4)?).is_some()
            {
                return None;
            }
        }
    }
    guid
}

#[derive(Deserialize)]
struct Invocation {
    argv: Vec<String>,
    cwd: String,
}

impl ScratchBuild<'_> {
    /// Replay from side-local inputs in a new private directory without editing build outputs.
    pub fn verify_derivatives(&self) -> io::Result<()> {
        with_replay(self.root, |replay| self.replay_derivatives(replay))
            .map(drop)
            .map_err(|failure| failure.error)
    }

    fn replay_derivatives(&self, replay: &Path) -> Result<Vec<Vec<String>>, ProofFailure> {
        let stage = self.root.join("stage");
        let rebuilt = replay.join("stage");
        copy_tree(&stage, &rebuilt, &[SYS, CAT, SUMS])?;

        let log_path = self.root.join("logs/multicall.jsonl");
        let log = fs::read_to_string(&log_path)
            .map_err(|error| failure(Reason::MulticallLog)(error_with_path(&log_path, error)))?;
        let rows: Vec<Invocation> = log
            .lines()
            .map(serde_json::from_str)
            .collect::<Result<_, _>>()
            .map_err(|error| failure(Reason::MulticallLog)(error_with_path(&log_path, error.into())))?;
        let signer = self
            .toolchain
            .program("osslsigncode")
            .map_err(failure(Reason::Toolchain))?;
        let genisoimage = self
            .toolchain
            .program("genisoimage")
            .map_err(failure(Reason::Toolchain))?;
        let mut recipe = Vec::new();
        for (program, cwd, out_flag, original_output, input) in [
            (
                "osvgpu-sign",
                ".",
                "-out",
                stage.join(SYS),
                Some(self.root.join(UNSIGNED_SYS)),
            ),
            (
                "osvgpu-catgen",
                "../../stage/wddm",
                "-o",
                Path::new("osvgpu-wddm.cat.unsigned").into(),
                None,
            ),
            (
                "osvgpu-sign",
                ".",
                "-out",
                stage.join(CAT),
                Some(stage.join(UNSIGNED_CAT)),
            ),
        ] {
            let executable = self.root.join("bin").join(program);
            let mut matching = rows.iter().filter(|row| {
                row.cwd == cwd
                    && row.argv.first().is_some_and(|arg| Path::new(arg) == executable)
                    && option(&row.argv, out_flag) == original_output.to_str()
            });
            let log_error = |detail| {
                failure(Reason::MulticallLog)(proof_error(format!(
                    "{detail} in {} for {program} output {}",
                    log_path.display(),
                    original_output.display()
                )))
            };
            let row = matching.next().ok_or_else(|| log_error("missing row"))?;
            if matching.next().is_some() {
                return Err(log_error("duplicate row"));
            }
            if let Some(input) = input {
                let actual = option(&row.argv, "-in").ok_or_else(|| log_error("invalid input argument"))?;
                let actual = Path::new(actual);
                let actual = if actual == Path::new("../../build/osvgpu-wddm.sys") {
                    self.root.join(UNSIGNED_SYS)
                } else {
                    actual.to_owned()
                };
                let source = self.root.join("src/windrivers2");
                let [
                    _,
                    sign,
                    cert_flag,
                    cert,
                    key_flag,
                    key,
                    ca_flag,
                    ca,
                    hash_flag,
                    hash,
                    name_flag,
                    _,
                    in_flag,
                    _,
                    out_flag,
                    _,
                ] = row.argv.as_slice()
                else {
                    return Err(log_error("invalid arguments"));
                };
                if actual != input
                    || [
                        sign, cert_flag, key_flag, ca_flag, hash_flag, hash, name_flag, in_flag, out_flag,
                    ] != ["sign", "-certs", "-key", "-ac", "-h", "sha256", "-n", "-in", "-out"]
                    || [cert, key, ca]
                        .into_iter()
                        .zip(KEYS)
                        .any(|(arg, path)| Path::new(arg) != self.root.join(path))
                {
                    return Err(log_error("invalid arguments"));
                }
                let args: Vec<_> = row.argv[1..]
                    .iter()
                    .map(|arg| {
                        Path::new(arg)
                            .strip_prefix(&stage)
                            .map_or_else(|_| OsString::from(arg), |path| rebuilt.join(path).into_os_string())
                    })
                    .collect();
                toolchain::run(
                    self.command(&signer)
                        .current_dir(source)
                        .args(toolchain::sign_arguments(&args, Some(self.epoch))?),
                    TIMEOUT,
                )?;
            } else {
                let args: Vec<OsString> = row.argv[1..].iter().map(OsString::from).collect();
                toolchain::catalog_options(&args, self.driver_ver, self.epoch)
                    .map_err(failure(Reason::MulticallLog))?;
                if row.argv[9..].iter().any(|file| {
                    let mut parts = Path::new(file).components();
                    !matches!(parts.next(), Some(Component::Normal(_))) || parts.next().is_some()
                }) {
                    return Err(log_error("invalid arguments"));
                }
                crate::catgen::generate_at(&rebuilt.join("wddm"), &args, self.driver_ver, self.epoch)?;
            }
            recipe.push(
                row.argv
                    .iter()
                    .map(|arg| {
                        Path::new(arg).strip_prefix(self.root).map_or_else(
                            |_| arg.to_owned(),
                            |path| Path::new(".").join(path).to_string_lossy().into_owned(),
                        )
                    })
                    .collect(),
            );
        }
        fs::remove_file(rebuilt.join(UNSIGNED_CAT))?;
        write_sums(&rebuilt)?;
        make_iso_with_program(self, &rebuilt.join("wddm"), replay, &genisoimage)?;
        for path in [SYS, CAT, SUMS] {
            check_bytes(&stage.join(path), &rebuilt.join(path)).map_err(failure(Reason::ReplayMismatch))?;
        }
        check_bytes(&self.root.join(ISO), &replay.join(ISO)).map_err(failure(Reason::ReplayMismatch))?;
        Ok(recipe)
    }

    fn command(&self, executable: &Path) -> Command {
        let mut command = Command::new(executable);
        let temp = self.root.join("tmp");
        command
            .env_clear()
            .stdin(Stdio::null())
            .env("HOME", self.root.join("home"))
            .env("TMPDIR", &temp)
            .env("TMP", &temp)
            .env("TEMP", &temp)
            .env("LC_ALL", "C")
            .env("TZ", "UTC")
            .env("WDDM_DRIVER_VER", self.driver_ver)
            .env("SOURCE_DATE_EPOCH", self.epoch.to_string());
        command
    }
}

fn option<'a>(argv: &'a [String], flag: &str) -> Option<&'a str> {
    let mut values = argv.windows(2).filter(|pair| pair[0] == flag);
    let value = values.next()?;
    values.next().is_none().then_some(value[1].as_str())
}

fn invalid() -> io::Error {
    proof_error("invalid CodeView replay inputs")
}

fn proof_error(reason: impl Into<String>) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, reason.into())
}

fn error_with_path(path: &Path, error: io::Error) -> io::Error {
    io::Error::new(error.kind(), format!("{}: {error}", path.display()))
}

fn check_bytes(original: &Path, rebuilt: &Path) -> io::Result<()> {
    // Stream the ISO comparison and bound memory use even for large media.
    let mut original_file = io::BufReader::new(File::open(original).map_err(|error| error_with_path(original, error))?);
    let mut rebuilt_file = io::BufReader::new(File::open(rebuilt).map_err(|error| error_with_path(rebuilt, error))?);
    use io::BufRead as _;
    loop {
        let a = original_file.fill_buf()?;
        let b = rebuilt_file.fill_buf()?;
        let count = a.len().min(b.len());
        if a[..count] != b[..count] || (count == 0 && a.len() != b.len()) {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                format!("replay differs: {}", original.display()),
            ));
        }
        if count == 0 {
            return Ok(());
        }
        original_file.consume(count);
        rebuilt_file.consume(count);
    }
}

fn copy_tree(source: &Path, target: &Path, skip: &[&str]) -> io::Result<()> {
    fs::create_dir(target)?;
    for item in fs::read_dir(source)? {
        let item = item?;
        let name = item.file_name();
        let kind = item.file_type()?;
        if skip.iter().any(|path| name == *path) {
            continue;
        }
        if kind.is_dir() {
            let child_skip: Vec<_> = skip
                .iter()
                .filter_map(|path| path.strip_prefix(name.to_str()?)?.strip_prefix('/'))
                .collect();
            copy_tree(&item.path(), &target.join(name), &child_skip)?;
        } else if kind.is_file() {
            fs::copy(item.path(), target.join(name))?;
        } else {
            return Err(invalid());
        }
    }
    Ok(())
}

fn write_sums(stage: &Path) -> io::Result<()> {
    use std::os::unix::ffi::OsStrExt as _;
    let mut package_entries = Vec::new();
    for entry in fs::read_dir(stage.join("wddm"))? {
        let entry = entry?;
        if !entry.file_name().as_bytes().starts_with(b".") {
            package_entries.push(Path::new("wddm").join(entry.file_name()));
        }
    }
    package_entries.sort_unstable_by(|a, b| a.as_os_str().as_bytes().cmp(b.as_os_str().as_bytes()));
    let mut output = File::create_new(stage.join(SUMS))?;
    for path in [Path::new("DRIVER-VER"), Path::new("select.exe")]
        .into_iter()
        .chain(package_entries.iter().map(|path| path.as_path()))
    {
        let digest = sha256_file(stage.join(path))?;
        let name = path.as_os_str().as_bytes();
        if name.contains(&b'\\') || name.contains(&b'\n') || name.contains(&b'\r') {
            output.write_all(b"\\")?;
            write!(output, "{digest}  ")?;
            for byte in name {
                match byte {
                    b'\\' => output.write_all(b"\\\\")?,
                    b'\n' => output.write_all(b"\\n")?,
                    b'\r' => output.write_all(b"\\r")?,
                    _ => output.write_all(&[*byte])?,
                }
            }
        } else {
            write!(output, "{digest}  ")?;
            output.write_all(name)?;
        }
        output.write_all(b"\n")?;
    }
    Ok(())
}

/// Build the ISO using the same fixed-time recipe for the build and its replay.
/// The output directory must be private and have no existing ISO root or output.
pub fn make_iso(build: &ScratchBuild<'_>, package: &Path, output: &Path) -> io::Result<()> {
    let genisoimage = build.toolchain.program("genisoimage")?;
    make_iso_with_program(build, package, output, &genisoimage)
}

pub(crate) fn make_iso_with_program(
    build: &ScratchBuild<'_>,
    package: &Path,
    output: &Path,
    genisoimage: &Path,
) -> io::Result<()> {
    let output = std::path::absolute(output)?;
    let root = output.join("iso-root");
    fs::create_dir(&root)?;
    copy_tree(package, &root.join("wddm"), &[])?;
    for program in build.programs {
        let path = Path::new(program);
        if path.as_os_str().is_empty() || !path.components().all(|part| matches!(part, Component::Normal(_))) {
            return Err(invalid());
        }
        let source = build.root.join("build").join(path);
        if !fs::symlink_metadata(&source)?.is_file() {
            return Err(invalid());
        }
        let target = root.join("tests").join(path);
        fs::create_dir_all(target.parent().ok_or_else(invalid)?)?;
        fs::copy(source, target)?;
    }
    fn set_times(path: &Path, times: FileTimes) -> io::Result<()> {
        if path.is_dir() {
            for item in fs::read_dir(path)? {
                set_times(&item?.path(), times)?;
            }
        }
        File::open(path)?.set_times(times)
    }
    let time = UNIX_EPOCH
        .checked_add(Duration::from_secs(build.epoch))
        .ok_or_else(invalid)?;
    set_times(&root, FileTimes::new().set_accessed(time).set_modified(time))?;
    let mut command = build.command(genisoimage);
    command
        .current_dir(&output)
        .args(iso_arguments(build.iso_label, build.epoch, &output));
    toolchain::run(&mut command, TIMEOUT)
}

pub(crate) fn iso_arguments(label: &str, epoch: u64, output: &Path) -> Vec<OsString> {
    let mut args = ["-quiet", "-J", "-joliet-long", "-V", label, "-creation-date"]
        .map(OsString::from)
        .to_vec();
    args.extend([
        epoch.to_string().into(),
        "-o".into(),
        output.join(ISO).into_os_string(),
        "iso-root".into(),
    ]);
    args
}

#[cfg(test)]
mod tests {
    use super::*;

    const DIRECTORY: usize = 0x200;
    const RSDS: usize = 0x250;

    fn image() -> Vec<u8> {
        fn word(image: &mut [u8], offset: usize, value: u32) {
            image[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
        }
        let mut pe = vec![0; 0x300];
        pe[..2].copy_from_slice(b"MZ");
        word(&mut pe, 0x3c, 0x40);
        pe[0x40..0x44].copy_from_slice(b"PE\0\0");
        pe[0x46] = 1;
        pe[0x54] = 168;
        pe[0x58..0x5a].copy_from_slice(&0x20b_u16.to_le_bytes());
        word(&mut pe, 0x58 + 108, 7);
        word(&mut pe, 0x58 + 160, 0x1000);
        word(&mut pe, 0x58 + 164, 28);
        word(&mut pe, 0x100 + 12, 0x1000);
        word(&mut pe, 0x100 + 16, 0x100);
        word(&mut pe, 0x100 + 20, DIRECTORY as u32);
        word(&mut pe, DIRECTORY + 12, 2);
        word(&mut pe, DIRECTORY + 16, 30);
        word(&mut pe, DIRECTORY + 24, RSDS as u32);
        pe[RSDS..RSDS + 4].copy_from_slice(b"RSDS");
        pe[RSDS + 20] = 1;
        pe[RSDS + 24..RSDS + 30].copy_from_slice(b"a.pdb\0");
        pe
    }

    fn changed_path(path: &str) -> Repro {
        let digest = |sha256| FileDigest {
            path,
            sha256,
            unsigned_sha256: None,
        };
        compare(&[digest("a")], &[digest("b")]).unwrap()
    }

    #[test]
    fn only_complete_allowed_paths_can_be_masked() {
        for path in [SYS, CAT, PDB, SUMS, ISO] {
            check_paths(&changed_path(path).differences).unwrap();
        }
        let other = changed_path("wddm/osvgpu-wddm-status.exe");
        assert!(check_paths(&other.differences).is_err());
        let mut missing = changed_path(CAT);
        missing.differences[0].sha256_b = None;
        assert!(check_paths(&missing.differences).is_err());
    }

    #[test]
    fn both_sides_must_use_the_same_recipe() {
        let recipe = |description: &str| vec![vec!["-n".to_owned(), description.to_owned()]];
        check_recipes(&recipe("original"), &recipe("original")).unwrap();
        assert!(check_recipes(&recipe("original"), &recipe("modified")).is_err());
    }

    #[test]
    fn both_sides_must_use_the_same_keys() -> io::Result<()> {
        let root = std::env::temp_dir().join(format!("rounds-repro-keys-{}", std::process::id()));
        fs::create_dir(&root)?;
        let result = (|| {
            let a = root.join("a");
            let b = root.join("b");
            for side in [&a, &b] {
                fs::create_dir_all(side.join("src/windrivers2/keys"))?;
                for key in KEYS {
                    fs::write(side.join(key), b"same")?;
                }
            }
            check_keys(&a, &b)?;
            for key in KEYS {
                fs::write(b.join(key), b"diff")?;
                let rejected = check_keys(&a, &b).is_err();
                fs::write(b.join(key), b"same")?;
                if !rejected {
                    return Err(io::Error::other(format!("changed key accepted: {key}")));
                }
            }
            Ok(())
        })();
        let cleanup = fs::remove_dir_all(root);
        result.and(cleanup)
    }

    #[test]
    fn replay_recreates_stale_scratch_and_reports_obstructions() -> io::Result<()> {
        let root = std::env::temp_dir().join(format!("rounds-repro-scratch-{}", std::process::id()));
        let path = root.join("repro");
        fs::create_dir(&root)?;
        let result = (|| {
            fs::create_dir(&path)?;
            fs::write(path.join("partial"), b"interrupted replay")?;
            let replay = with_replay(&root, |fresh| {
                assert!(fresh.is_dir());
                assert!(!fresh.join("partial").try_exists()?);
                Ok(())
            });
            assert!(replay.is_ok(), "{:?}", replay.err().map(|failure| failure.error));
            assert!(!path.try_exists()?);

            fs::write(&path, b"obstruction")?;
            let obstruction = with_replay(&root, |_| panic!("obstructed replay started"));
            let Err::<(), _>(failure) = obstruction else {
                panic!("obstructed replay succeeded");
            };
            assert_eq!(failure.reason, Reason::Scratch);
            assert!(failure.error.to_string().contains("repro"));
            Ok(())
        })();
        let cleanup = fs::remove_dir_all(root);
        result.and(cleanup)
    }

    #[test]
    fn failed_proof_preserves_differences_and_records_reason() {
        let mut result = changed_path(SYS);
        let error = io::Error::new(io::ErrorKind::TimedOut, format!("replay timeout\n{}", "é".repeat(4096)));
        finish_proof(&mut result, Err(error.into()));
        assert_eq!(result.outcome, Outcome::Different);
        assert!(result.differences.iter().all(|entry| !entry.masked));
        let json = serde_json::to_value(result).unwrap();
        assert_eq!(json["reason"], "replay-failed");
        let detail = json["reason_detail"].as_str().unwrap();
        assert!(detail.starts_with("replay timeout "));
        assert!(!detail.contains('\n'));
        assert!(detail.len() <= 4096);
        assert!(detail.len() > 4094);
    }

    #[test]
    fn only_a_single_same_offset_guid_can_differ() {
        let a = image();
        let mut b = a.clone();
        b[RSDS + 4] = 1;
        let [masked_a, masked_b] = masked_digests(&a, &b).unwrap();
        assert_eq!(masked_a, masked_b);
        for changed in [RSDS, RSDS + 20, RSDS + 24, RSDS + 40] {
            b[changed] ^= 1;
            assert!(masked_digests(&a, &b).is_none());
            b[changed] ^= 1;
        }
        assert!(masked_digests(&a, &b[..b.len() - 1]).is_none());

        b.copy_within(RSDS..RSDS + 30, RSDS + 32);
        b[DIRECTORY + 24..DIRECTORY + 28].copy_from_slice(&((RSDS + 32) as u32).to_le_bytes());
        assert_eq!(guid_offset(&b), Some(RSDS + 36));
        assert!(masked_digests(&a, &b).is_none());

        b[0x58 + 164] = 56;
        b.copy_within(DIRECTORY..DIRECTORY + 28, DIRECTORY + 28);
        assert!(guid_offset(&b).is_none());
    }
}
