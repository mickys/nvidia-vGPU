use super::{Scratch, driver_source, invalid};
use std::ffi::{OsStr, OsString};
use std::fs;
use std::io;
use std::path::{Component, Path, PathBuf};
use std::process::Command;

const SDK_PIN: &str = "1ad8f0f6a3e4d9be7e54ca52640ac12b6565ab0c";
const MATH_PIN: &str = "6ac6a3c51d4d99237656f22486ae5177c14c565d";
const SAMPLE: &str = "Direct3D11Tutorials/Tutorial07";
const READBACK_HASH: &str = "06304a392dd7a26c673e74b78381fd8f7088e42c437d8aad1eff57bf283af2ce";
const CAPTURE_SOURCES: &[&str] = &["readback.cpp", "placement.h", "staging.h"];

pub(super) fn build(args: &[OsString]) -> io::Result<()> {
    let [sdk, math, legacy, qualification, wine_patches, destination] = args else {
        return Err(invalid(
            "expected SDK_GIT DIRECTXMATH_GIT LEGACY_EVIDENCE QUALIFICATION_ARTIFACTS WINE_PATCHES NEW_OUTPUT",
        ));
    };
    let sdk = fs::canonicalize(sdk)?;
    let math = fs::canonicalize(math)?;
    let legacy = fs::canonicalize(legacy)?;
    let qualification = fs::canonicalize(qualification)?;
    let wine_patches = fs::canonicalize(wine_patches)?;
    let destination = Path::new(destination);
    let name = destination.file_name().ok_or_else(|| invalid("invalid destination"))?;
    let parent = destination
        .parent()
        .filter(|path| !path.as_os_str().is_empty())
        .unwrap_or(Path::new("."))
        .canonicalize()?;
    let destination = parent.join(name);
    require_absent(&destination)?;

    let manifest = driver_source("tools/patches/tutorial07-paired-retained.sha256")?;
    let readback_patch = driver_source("tools/patches/tutorial07-round46-readback-base.patch")?;
    let scratch = Scratch::new(&parent, ".tutorial07-build")?;
    let output = &scratch.0;
    for directory in ["sample", "math", "retained", "base"] {
        fs::create_dir(output.join(directory))?;
    }
    let retained = stage_retained(&legacy, &qualification, output, &manifest)?;
    export_sources(&sdk, &math, output)?;
    println!(
        "{}  sample/Tutorial07.res",
        rounds_core::sha256_file(output.join("sample/Tutorial07.res"))?
    );

    let base = output.join("base");
    fs::copy(retained.join("placement.h"), base.join("placement.h"))?;
    fs::copy(retained.join("staging.h"), base.join("staging.h"))?;
    let source = fs::read_to_string(output.join("sample/Tutorial07.cpp"))?;
    fs::write(base.join("Tutorial07.cpp"), source.replace("\r\n", "\n"))?;
    for name in ["Tutorial07-instrumentation.diff", "Tutorial07-placement.diff"] {
        run(
            output,
            &base,
            "patch",
            &[
                "--forward".into(),
                "--batch".into(),
                "--fuzz=0".into(),
                "-i".into(),
                retained.join(name).into_os_string(),
                "Tutorial07.cpp".into(),
            ],
        )?;
    }
    let readback_patch_path = retained.join("readback-base.patch");
    fs::write(&readback_patch_path, readback_patch)?;
    patch(output, &base, &readback_patch_path)?;
    fs::rename(base.join("Tutorial07.cpp"), base.join("readback.cpp"))?;
    verify(&base.join("readback.cpp"), READBACK_HASH)?;
    patch(output, &base, &retained.join("paired-capture.patch"))?;

    let native = copy_variant(output, "base", "native")?;
    patch(output, &native, &retained.join("phase-markers.patch"))?;
    for (source, directory) in [
        ("native", "wine-clean"),
        ("base", "wine-base-interrupt"),
        ("wine-clean", "wine-interrupt"),
    ] {
        let variant = copy_variant(output, source, directory)?;
        patch(output, &variant, &wine_patches.join(format!("{directory}.patch")))?;
    }
    for (directory, executable) in [
        ("base", "paired-capture.exe"),
        ("native", "paired-capture.exe"),
        ("wine-clean", "wine-clean.exe"),
        ("wine-base-interrupt", "wine-interrupt.exe"),
        ("wine-interrupt", "wine-interrupt.exe"),
    ] {
        compile(output, directory, executable)?;
        println!(
            "{}  {directory}/{executable}",
            rounds_core::sha256_file(output.join(directory).join(executable))?
        );
    }

    run(
        output,
        &parent,
        "mv",
        &[
            "-T".into(),
            "--no-copy".into(),
            "--update=none-fail".into(),
            "--".into(),
            output.clone().into_os_string(),
            destination.into_os_string(),
        ],
    )?;
    Ok(())
}

fn require_absent(path: &Path) -> io::Result<()> {
    match fs::symlink_metadata(path) {
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(error) => Err(error),
        Ok(_) => Err(io::Error::new(
            io::ErrorKind::AlreadyExists,
            format!("{} already exists", path.display()),
        )),
    }
}

fn stage_retained(legacy: &Path, qualification: &Path, output: &Path, manifest: &str) -> io::Result<PathBuf> {
    let retained = output.join("retained");
    for (root, source, name) in [
        (
            legacy,
            "g02-344/Tutorial07-instrumentation.diff",
            "Tutorial07-instrumentation.diff",
        ),
        (
            legacy,
            "g02-345-output/Tutorial07-placement.diff",
            "Tutorial07-placement.diff",
        ),
        (legacy, "g02-345-output/placement.h", "placement.h"),
        (legacy, "g02-345-output/followup/staging.h", "staging.h"),
        (
            qualification,
            "G01-round46/paired-capture.patch",
            "paired-capture.patch",
        ),
        (qualification, "G01-round51/phase-markers.patch", "phase-markers.patch"),
    ] {
        let local = retained.join(name);
        let receipt = format!("retained/{name}");
        let digest = manifest
            .lines()
            .filter_map(|line| line.split_once("  "))
            .find_map(|(digest, path)| (path == receipt).then_some(digest))
            .ok_or_else(|| invalid(format!("missing pin for {name}")))?;
        fs::copy(root.join(source), &local)
            .map_err(|error| io::Error::other(format!("{}: {error}", root.join(source).display())))?;
        verify(&local, digest)?;
    }
    Ok(retained)
}

fn verify(path: &Path, expected: &str) -> io::Result<()> {
    let actual = rounds_core::sha256_file(path)?;
    if actual == expected {
        Ok(())
    } else {
        Err(invalid(format!(
            "{}: SHA-256 {actual}, expected {expected}",
            path.display()
        )))
    }
}

fn export_sources(sdk: &Path, math: &Path, output: &Path) -> io::Result<()> {
    let sample = output.join("sample");
    for name in [
        "Tutorial07.cpp",
        "Tutorial07.rc",
        "Resource.h",
        "directx.ico",
        "DDSTextureLoader.cpp",
        "DDSTextureLoader.h",
        "Tutorial07.fxh",
        "seafloor.dds",
    ] {
        fs::write(
            sample.join(name),
            blob(sdk, output, SDK_PIN, &format!("{SAMPLE}/{name}"))?,
        )?;
    }
    fs::write(sample.join("LICENSE"), blob(sdk, output, SDK_PIN, "LICENSE")?)?;
    let entries = git(
        math,
        output,
        &["ls-tree", "-r", "--name-only", "-z", MATH_PIN, "--", "Inc", "LICENSE"],
    )?;
    let entries = entries
        .strip_suffix(&[0])
        .ok_or_else(|| invalid("empty or incomplete DirectXMath tree"))?;
    for entry in entries.split(|byte| *byte == 0) {
        let name = std::str::from_utf8(entry).map_err(invalid)?;
        let relative = Path::new(name);
        if !relative.components().all(|part| matches!(part, Component::Normal(_))) {
            return Err(invalid(format!("invalid DirectXMath tree path {name}")));
        }
        let path = output.join("math").join(relative);
        fs::create_dir_all(path.parent().ok_or_else(|| invalid("missing parent"))?)?;
        fs::write(path, blob(math, output, MATH_PIN, name)?)?;
    }
    let resource = sample.join("Tutorial07.rc");
    fs::write(
        &resource,
        fs::read_to_string(&resource)?.replace("\"resource.h\"", "\"Resource.h\""),
    )?;
    run(
        output,
        &sample,
        "x86_64-w64-mingw32-windres",
        &[
            "-O".into(),
            "coff".into(),
            "Tutorial07.rc".into(),
            "Tutorial07.res".into(),
        ],
    )?;
    Ok(())
}

fn blob(repo: &Path, output: &Path, pin: &str, name: &str) -> io::Result<Vec<u8>> {
    git(repo, output, &["cat-file", "blob", &format!("{pin}:{name}")])
}

fn git(repo: &Path, output: &Path, args: &[&str]) -> io::Result<Vec<u8>> {
    let args = ["-C".into(), repo.as_os_str().to_owned()]
        .into_iter()
        .chain(args.iter().map(OsString::from))
        .collect::<Vec<_>>();
    run(output, output, "git", &args)
}

fn patch(output: &Path, cwd: &Path, file: &Path) -> io::Result<()> {
    run(output, cwd, "patch", &patch_args(file))?;
    Ok(())
}

fn patch_args(file: &Path) -> [OsString; 6] {
    [
        "--forward".into(),
        "--batch".into(),
        "--fuzz=0".into(),
        "-p1".into(),
        "-i".into(),
        file.as_os_str().to_owned(),
    ]
}

fn copy_variant(output: &Path, source: &str, destination: &str) -> io::Result<PathBuf> {
    let directory = output.join(destination);
    fs::create_dir(&directory)?;
    for name in CAPTURE_SOURCES {
        fs::copy(output.join(source).join(name), directory.join(name))?;
    }
    Ok(directory)
}

fn prefixed(prefix: &str, path: &Path, suffix: &str) -> OsString {
    let mut argument = OsString::from(prefix);
    argument.push(path);
    argument.push(suffix);
    argument
}

fn compile(output: &Path, directory: &str, executable: &str) -> io::Result<()> {
    let sample = output.join("sample");
    let math = output.join("math/Inc");
    let label = if directory == "base" {
        "=/tmp/g02-dxmath-344/Inc"
    } else {
        "=/root/.t3/qualification-artifacts/G01-round51/software/math-input"
    };
    let mut args = ["-O2", "-std=c++17", "-municode", "-DUNICODE", "-D_UNICODE"]
        .map(OsString::from)
        .to_vec();
    args.extend([
        prefixed("-fmacro-prefix-map=", &math, label),
        prefixed("-fmacro-prefix-map=", &sample, "=/mnt/data/g02-344"),
        prefixed("-I", &sample, ""),
        prefixed("-I", &math, ""),
    ]);
    args.extend(["-static", "-Wl,--no-insert-timestamp", "-o", executable, "readback.cpp"].map(OsString::from));
    args.extend([
        sample.join("DDSTextureLoader.cpp").into_os_string(),
        sample.join("Tutorial07.res").into_os_string(),
    ]);
    args.extend(
        [
            "-ld3d11",
            "-ld3dcompiler",
            "-ldxgi",
            "-ldxguid",
            "-luuid",
            "-ldwmapi",
            "-lgdi32",
        ]
        .map(OsString::from),
    );
    run(output, &output.join(directory), "x86_64-w64-mingw32-g++", &args)?;
    Ok(())
}

fn run(output: &Path, cwd: &Path, program: &str, args: &[OsString]) -> io::Result<Vec<u8>> {
    let result = Command::new("timeout")
        .args(["-k", "5s", "120s"])
        .arg(OsStr::new(program))
        .args(args)
        .current_dir(cwd)
        .envs([
            ("LC_ALL", "C"),
            ("SOURCE_DATE_EPOCH", "0"),
            ("GIT_NO_LAZY_FETCH", "1"),
            ("GIT_NO_REPLACE_OBJECTS", "1"),
            ("GIT_ALLOW_PROTOCOL", ""),
        ])
        .env("TMPDIR", output)
        .output()?;
    if !result.status.success() {
        return Err(io::Error::other(format!(
            "{program} {:?} exited with {}: {}{}",
            args,
            result.status,
            String::from_utf8_lossy(&result.stdout),
            String::from_utf8_lossy(&result.stderr)
        )));
    }
    Ok(result.stdout)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn retained_digest_refuses_modified_input() {
        let scratch = Scratch::new(&std::env::temp_dir(), "tutorial07-hash-test").unwrap();
        let file = scratch.0.join("fixture");
        fs::write(&file, b"abc").unwrap();
        let digest = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
        verify(&file, digest).unwrap();
        fs::write(&file, b"abd").unwrap();
        assert_eq!(verify(&file, digest).unwrap_err().kind(), io::ErrorKind::InvalidData);
    }

    #[test]
    fn patch_requires_exact_context_and_strips_archive_prefix() {
        let args = patch_args(Path::new("evidence/phase-markers.patch"));
        assert_eq!(
            args,
            [
                "--forward",
                "--batch",
                "--fuzz=0",
                "-p1",
                "-i",
                "evidence/phase-markers.patch"
            ]
        );
    }

    #[test]
    #[ignore = "requires GNU patch on PATH outside the gate's sealed Rust tool view"]
    fn patch_refuses_mismatched_context() {
        let scratch = Scratch::new(&std::env::temp_dir(), "tutorial07-patch-test").unwrap();
        let dir = &scratch.0;
        let file = dir.join("readback.cpp");
        let delta = dir.join("adapt.patch");
        fs::write(
            &delta,
            "--- a/readback.cpp\n+++ b/readback.cpp\n@@ -1,3 +1,3 @@\n before\n-native\n+wine\n after\n",
        )
        .unwrap();
        fs::write(&file, "before\nnative\nafter\n").unwrap();
        patch(dir, dir, &delta).unwrap();
        assert_eq!(fs::read_to_string(&file).unwrap(), "before\nwine\nafter\n");
        fs::write(&file, "other\nnative\nafter\n").unwrap();
        assert!(patch(dir, dir, &delta).is_err());
        assert_eq!(fs::read_to_string(&file).unwrap(), "other\nnative\nafter\n");
    }
}
