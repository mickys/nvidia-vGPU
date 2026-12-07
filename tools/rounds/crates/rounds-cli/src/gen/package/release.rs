use super::{OsStr, OsString, Path, fs, inspect, invalid, io, read_vulkan_icd_argv, run_command, timed_command};
use std::collections::{BTreeMap, BTreeSet};

fn quote(value: &OsStr) -> io::Result<String> {
    let value = value
        .to_str()
        .ok_or_else(|| invalid("non-UTF-8 compiler staging option"))?;
    Ok(format!("'{}'", value.replace('\'', "'\"'\"'").replace('$', "$$")))
}

fn stage_option(options: &[OsString]) -> io::Result<OsString> {
    let mut options = options;
    let mut normalized = Vec::new();
    while !options.is_empty() {
        options = match options {
            [flag, tool, tail @ ..] if flag == "--objdump" => {
                let tool = if tool.as_encoded_bytes().contains(&b'/') {
                    std::path::absolute(tool)?.into_os_string()
                } else {
                    tool.clone()
                };
                normalized.extend([quote(flag)?, quote(&tool)?]);
                tail
            }
            [flag, build, vkd3d, frontend, gcc, tail @ ..] if flag == "--standalone" => {
                normalized.push(quote(flag)?);
                for path in [build, vkd3d, frontend, gcc] {
                    normalized.push(quote(fs::canonicalize(path)?.as_os_str())?);
                }
                tail
            }
            _ => return Err(invalid("invalid compiler staging arguments")),
        };
    }
    Ok(format!("OSVGPU_COMPILER_STAGE_ARGS={}", normalized.join(" ")).into())
}

fn flags(build: &Path) -> io::Result<(String, Vec<u8>)> {
    let mut total = BTreeMap::new();
    let mut result = String::new();
    for (component, stamp) in [("sys", "kmd-symbols.config"), ("umd", "umd-trace.config")] {
        let stamp = fs::read_to_string(build.join(stamp))?;
        let mut flags = BTreeMap::new();
        for row in stamp.lines() {
            let (name, value) = row
                .split_once('=')
                .ok_or_else(|| invalid("invalid build switch stamp"))?;
            let good_name = name.strip_prefix("OSVGPU_").is_some_and(|suffix| {
                !suffix.is_empty()
                    && suffix
                        .bytes()
                        .all(|c| c.is_ascii_uppercase() || c.is_ascii_digit() || c == b'_')
            });
            if !good_name || flags.contains_key(name) {
                return Err(invalid(format!("invalid {component} build switch: {name}")));
            }
            let value = if name == "OSVGPU_D3D_UMD_INTERFACE_VERSION" {
                let interface = if let Some(hex) = value.strip_prefix("0x").or_else(|| value.strip_prefix("0X")) {
                    u32::from_str_radix(hex, 16)
                } else {
                    value.parse()
                }
                .map_err(invalid)?;
                format!("0x{interface:X}")
            } else if matches!(value, "0" | "1") {
                value.to_owned()
            } else {
                return Err(invalid(format!("{component} {name} must be 0 or 1")));
            };
            if total
                .insert(name.to_owned(), value.clone())
                .is_some_and(|previous| previous != value)
            {
                return Err(invalid(format!("inconsistent SYS and UMD values for {name}")));
            }
            flags.insert(name, value);
        }
        let declarations = fs::read_to_string(build.join(format!("{component}-release-switches")))?;
        let names = declarations.split_whitespace().collect::<BTreeSet<_>>();
        if names.len() != declarations.split_whitespace().count() || !names.into_iter().eq(flags.keys().copied()) {
            return Err(invalid(format!(
                "{component} stamp differs from its declared release switches"
            )));
        }
        result.push_str(&format!("[{}]\n", component.to_ascii_uppercase()));
        for (name, value) in flags {
            result.push_str(&format!("{name}={value}\n"));
        }
    }
    let argv = fs::read(build.join("vulkan-icd-argv.record"))?;
    read_vulkan_icd_argv(&argv).map_err(invalid)?;
    Ok((result, argv))
}

pub(super) fn package(options: &[OsString]) -> io::Result<()> {
    let [
        destination,
        openssl,
        make,
        key,
        cert,
        ca,
        ca_key,
        cert_der,
        ca_der,
        options @ ..,
    ] = options
    else {
        return Err(invalid("missing release package inputs"));
    };
    let separator = options
        .iter()
        .position(|arg| arg == "--")
        .ok_or_else(|| invalid("missing release options separator"))?;
    let staging = stage_option(&options[separator + 1..])?;
    let revision = inspect(
        OsStr::new("git"),
        &["rev-parse", "--verify", "HEAD^{commit}"].map(OsStr::new),
    )?;
    let revision = revision.trim();
    if !inspect(
        OsStr::new("git"),
        &["status", "--porcelain", "--untracked-files=no"].map(OsStr::new),
    )?
    .is_empty()
    {
        return Err(invalid("a release requires a clean tracked Git checkout"));
    }
    let root = inspect(OsStr::new("git"), &["rev-parse", "--show-toplevel"].map(OsStr::new))?;
    let root = Path::new(root.trim_end_matches('\n'));
    let subtree = format!("{revision}:windrivers2");
    let tracked = run_command(
        OsStr::new("git"),
        &[OsStr::new("ls-tree"), OsStr::new("-r"), OsStr::new(&subtree)],
        Some(root),
    )?;
    if tracked
        .lines()
        .any(|entry| !(entry.starts_with("100644 blob ") || entry.starts_with("100755 blob ")))
    {
        return Err(invalid("unsupported source archive entry"));
    }
    let destination = std::path::absolute(destination)?;
    super::check_destination(&destination)?;
    let parent = destination
        .parent()
        .ok_or_else(|| invalid("release needs a destination directory"))?;
    fs::create_dir_all(parent)?;
    let scratch = super::Scratch::new(parent, ".wddm-release")?;
    let source = scratch.0.join("source");
    let source_tar = scratch.0.join("source.tar");
    fs::create_dir(&source)?;
    run_command(
        OsStr::new("git"),
        &[
            OsStr::new("archive"),
            OsStr::new("--format=tar"),
            OsStr::new("-o"),
            source_tar.as_os_str(),
            OsStr::new(&subtree),
        ],
        Some(root),
    )?;
    run_command(
        OsStr::new("tar"),
        &[OsStr::new("-xf"), source_tar.as_os_str()],
        Some(&source),
    )?;
    let stock_inf = fs::read(source.join("src/kmd/osvgpu-wddm.inf"))?;
    let archive = scratch.0.join("archive");
    let package = archive.join("wddm");
    let build = scratch.0.join("build");
    fs::create_dir(&build)?;
    let cert_path = |value: &OsString, name: &str| {
        if value.is_empty() {
            build.join(name)
        } else {
            Path::new(value).to_path_buf()
        }
    };
    let cert = cert_path(cert, "osvgpu-test-leaf.pem");
    let ca = cert_path(ca, "osvgpu-test-ca.pem");
    let ca_key = cert_path(ca_key, "osvgpu-test-ca-key.pem");
    let cert_der = cert_path(cert_der, "osvgpu-test-leaf.cer");
    let ca_der = cert_path(ca_der, "osvgpu-test-ca.cer");
    let assignments = [
        ("BUILD", build.as_os_str()),
        ("OSVGPU_PACKAGE_DIR", package.as_os_str()),
        ("OPENSSL", openssl.as_os_str()),
        ("OSVGPU_CERT", cert.as_os_str()),
        ("OSVGPU_KEY", key.as_os_str()),
        ("OSVGPU_CA_CERT", ca.as_os_str()),
        ("OSVGPU_CA_KEY", ca_key.as_os_str()),
        ("OSVGPU_CERT_DER", cert_der.as_os_str()),
        ("OSVGPU_CA_DER", ca_der.as_os_str()),
    ]
    .map(|(name, value)| {
        let mut arg = OsString::from(format!("{name}="));
        arg.push(value);
        arg
    });
    let executable = std::env::args_os()
        .next()
        .ok_or_else(|| invalid("missing package tool path"))?;
    let executable = if executable.as_encoded_bytes().contains(&b'/') {
        std::path::absolute(executable)?
    } else {
        Path::new(&executable).to_path_buf()
    };
    let multicall = format!("OSVGPU_GEN={}", executable.display());
    let serial = format!(
        "OSVGPU_CA_SERIAL_ARGS=-CAserial \"{}\" -CAcreateserial",
        build.join("ca.srl").display()
    );
    let make_args = [OsStr::new("-j2"), OsStr::new(&serial), OsStr::new(&multicall), &staging]
        .into_iter()
        .chain(assignments.iter().map(OsString::as_os_str))
        .chain(options[..separator].iter().map(OsString::as_os_str))
        .collect::<Vec<_>>();
    let build_goal = |goal| {
        let args = [vec![OsStr::new(goal)], make_args.clone()].concat();
        timed_command(make, &args, Some(&source), "1800s")
    };
    build_goal("release-build-flags")?;
    let provenance = flags(&build)?;
    build_goal("wddm-package")?;
    if provenance != flags(&build)? {
        return Err(invalid(
            "build flags or Vulkan compiler arguments changed during packaging",
        ));
    }
    let inf = fs::read(package.join("osvgpu-wddm.inf"))?;
    if inf != stock_inf {
        return Err(invalid("packaged INF differs from the recorded source revision"));
    }
    let inf = std::str::from_utf8(&inf).map_err(invalid)?;
    let versions = inf
        .lines()
        .filter_map(|line| {
            let (key, value) = line.split_once('=')?;
            key.trim().eq_ignore_ascii_case("DriverVer").then_some(value.trim())
        })
        .collect::<Vec<_>>();
    let [version] = versions.as_slice() else {
        return Err(invalid("packaged INF must have exactly one DriverVer"));
    };
    fs::write(archive.join("SOURCE-REVISION"), format!("{revision}\n"))?;
    fs::write(archive.join("DRIVER-VER"), format!("{version}\n"))?;
    fs::write(archive.join("BUILD-FLAGS"), provenance.0)?;
    fs::write(archive.join("VULKAN-ICD-ARGV"), provenance.1)?;
    let mut files = fs::read_dir(&package)?
        .map(|entry| entry.map(|entry| entry.path()))
        .collect::<io::Result<Vec<_>>>()?;
    files.extend(["SOURCE-REVISION", "DRIVER-VER", "BUILD-FLAGS", "VULKAN-ICD-ARGV"].map(|name| archive.join(name)));
    files.sort();
    let mut manifest = String::new();
    for path in files {
        if !fs::symlink_metadata(&path)?.is_file() {
            return Err(invalid(format!("expected a regular release file: {}", path.display())));
        }
        let bytes = fs::read(&path)?;
        if bytes
            .windows(b"PRIVATE KEY-----".len())
            .any(|part| part == b"PRIVATE KEY-----")
            || bytes
                .windows(b"PRIVATE KEY BLOCK-----".len())
                .any(|part| part == b"PRIVATE KEY BLOCK-----")
        {
            return Err(invalid(format!(
                "private key material in release file: {}",
                path.display()
            )));
        }
        let digest = rounds_core::sha256(bytes.as_slice())?;
        let name = path
            .strip_prefix(&archive)
            .map_err(invalid)?
            .to_str()
            .ok_or_else(|| invalid("non-UTF-8 release file"))?;
        if name.contains(['\\', '\n', '\r']) {
            return Err(invalid("invalid release manifest path"));
        }
        manifest.push_str(&format!("{digest}  {name}\n"));
    }
    let manifest_path = archive.join("SHA256SUMS");
    fs::write(&manifest_path, manifest)?;
    let signature = archive.join("SHA256SUMS.p7s");
    run_command(
        openssl,
        &[
            OsStr::new("cms"),
            OsStr::new("-sign"),
            OsStr::new("-binary"),
            OsStr::new("-md"),
            OsStr::new("sha256"),
            OsStr::new("-in"),
            manifest_path.as_os_str(),
            OsStr::new("-signer"),
            cert.as_os_str(),
            OsStr::new("-inkey"),
            key,
            OsStr::new("-outform"),
            OsStr::new("DER"),
            OsStr::new("-out"),
            signature.as_os_str(),
        ],
        None,
    )?;
    run_command(
        openssl,
        &[
            OsStr::new("cms"),
            OsStr::new("-verify"),
            OsStr::new("-binary"),
            OsStr::new("-inform"),
            OsStr::new("DER"),
            OsStr::new("-in"),
            signature.as_os_str(),
            OsStr::new("-content"),
            manifest_path.as_os_str(),
            OsStr::new("-nointern"),
            OsStr::new("-certfile"),
            cert.as_os_str(),
            OsStr::new("-CAfile"),
            ca.as_os_str(),
            OsStr::new("-purpose"),
            OsStr::new("any"),
            OsStr::new("-out"),
            OsStr::new("/dev/null"),
        ],
        None,
    )?;
    run_command(
        OsStr::new("sha256sum"),
        &["--strict", "--check", "SHA256SUMS"].map(OsStr::new),
        Some(&archive),
    )?;
    super::publish(&archive, &destination)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::r#gen::package::Scratch;

    #[test]
    fn release_flags_reject_disagreement_and_preserve_the_receipt() {
        let scratch = Scratch::new(&std::env::temp_dir(), "package-release").unwrap();
        let build = &scratch.0;
        fs::write(build.join("kmd-symbols.config"), "OSVGPU_FOO=1\n").unwrap();
        fs::write(build.join("sys-release-switches"), "OSVGPU_FOO\n").unwrap();
        fs::write(
            build.join("umd-release-switches"),
            "OSVGPU_FOO OSVGPU_D3D_UMD_INTERFACE_VERSION\n",
        )
        .unwrap();
        let umd = build.join("umd-trace.config");
        fs::write(&umd, "OSVGPU_FOO=1\nOSVGPU_D3D_UMD_INTERFACE_VERSION=0x00ff\n").unwrap();
        let receipt = b"[VULKAN-ICD-ARGV-UTF8-HEX-V1]\n3:612062\n";
        fs::write(build.join("vulkan-icd-argv.record"), receipt).unwrap();
        assert_eq!(
            flags(build).unwrap(),
            (
                "[SYS]\nOSVGPU_FOO=1\n[UMD]\nOSVGPU_D3D_UMD_INTERFACE_VERSION=0xFF\nOSVGPU_FOO=1\n".into(),
                receipt.to_vec(),
            )
        );
        fs::write(&umd, "OSVGPU_FOO=0\nOSVGPU_D3D_UMD_INTERFACE_VERSION=0x00ff\n").unwrap();
        assert!(
            flags(build)
                .unwrap_err()
                .to_string()
                .contains("inconsistent SYS and UMD")
        );
    }
}
