use super::{GENERATORS, GenError, Generator, Inputs, Kind, Row, VK_XML, digest, fixed_inputs, write};
use serde::Serialize;
use std::fs;
use std::io;
use std::path::Path;
use std::time::Duration;

const TIMEOUT: Duration = Duration::from_secs(120);

#[derive(Serialize)]
struct Output {
    name: &'static str,
    output: &'static str,
    expected_sha256: Option<String>,
    actual_sha256: Option<String>,
    status: &'static str,
    error: Option<String>,
}

#[derive(Serialize)]
struct Report {
    schema: &'static str,
    outputs: Vec<Output>,
    exit_code: u8,
}

fn generated_bytes(row: &'static Row, inputs: Inputs) -> Result<Vec<u8>, GenError> {
    let (send, receive) = std::sync::mpsc::sync_channel(1);
    std::thread::spawn(move || {
        let _ = send.send(row.generate(&inputs));
    });
    receive
        .recv_timeout(TIMEOUT)
        .map_err(|error| GenError::Io(row.output.into(), io::Error::other(error)))?
}

fn compare(
    row: &'static Row,
    expected: Result<Option<Vec<u8>>, String>,
    actual: Result<Vec<u8>, GenError>,
    comparable_errors: bool,
) -> Output {
    let (status, error) = match (&expected, &actual) {
        (Ok(Some(expected)), Ok(actual)) if expected == actual => ("matches", None),
        (Ok(_), Ok(_)) => ("differs", None),
        (Err(expected), Err(GenError::Input(actual))) if comparable_errors && expected == actual => {
            ("matches", Some(expected.clone()))
        }
        (Err(expected), Err(actual)) => ("error", Some(format!("legacy: {expected}; Rust: {actual}"))),
        (Err(expected), Ok(_)) => ("error", Some(expected.clone())),
        (Ok(_), Err(error)) => ("error", Some(error.to_string())),
    };
    Output {
        name: row.name,
        output: row.output,
        expected_sha256: expected.ok().flatten().map(|bytes| digest(&bytes)),
        actual_sha256: actual.ok().map(|bytes| digest(&bytes)),
        status,
        error,
    }
}

fn report(evidence: &Path, outputs: Vec<Output>) -> Result<u8, GenError> {
    let exit_code = u8::from(outputs.iter().any(|output| output.status != "matches"));
    let mut bytes = serde_json::to_vec_pretty(&Report {
        schema: "rounds.gen-check/1",
        outputs,
        exit_code,
    })
    .map_err(GenError::input)?;
    bytes.push(b'\n');
    write(evidence, &bytes, true)?;
    Ok(exit_code)
}

#[cfg(target_os = "linux")]
fn toolchain_gate(toolchains: &Path, toolchain: &str) -> Result<(), GenError> {
    let path = Path::new(VK_XML);
    crate::toolchain::verify_system_file(toolchains, toolchain, path).map_err(|error| GenError::Io(path.into(), error))
}

#[cfg(not(target_os = "linux"))]
fn toolchain_gate(_toolchains: &Path, _toolchain: &str) -> Result<(), GenError> {
    Err(GenError::input("generator gate requires the Linux driver toolchain"))
}

/// Receives the gated Git tree, current toolchain and the requested evidence file.
pub fn generated(tree: &Path, toolchains: &Path, toolchain: &str, evidence: &Path) -> Result<u8, GenError> {
    let verified = toolchain_gate(toolchains, toolchain);
    let mut outputs = Vec::new();
    for row in GENERATORS.iter().filter(|row| row.kind == Kind::CheckedIn) {
        let expected = match fs::read(tree.join(row.output)) {
            Ok(bytes) => Ok(Some(bytes)),
            Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(None),
            Err(error) => Err(error.to_string()),
        };
        let inputs = fixed_inputs(row.name, tree).ok_or(GenError::Canonical)?;
        let actual = match &verified {
            Ok(()) => generated_bytes(row, inputs),
            Err(error) => Err(GenError::input(error)),
        };
        outputs.push(compare(row, expected, actual, false));
    }
    report(evidence, outputs)
}

/// Compares the GL fragment generator with its recorded fixture; the Vulkan
/// generators use recorded parity fixtures after cutover.
pub fn gen_parity(
    tree: &Path,
    _toolchains: &Path,
    _toolchain: &str,
    _scratch: &Path,
    evidence: &Path,
) -> Result<u8, GenError> {
    let row = GENERATORS
        .iter()
        .find(|row| row.name == "gl-fragment")
        .ok_or(GenError::Canonical)?;
    let fixture = tree.join("tools/rounds/tests/fixtures/gen/gl-fragment/output");
    let expected = fs::read(fixture.join("expected"))
        .map(Some)
        .map_err(|error| error.to_string());
    let actual = generated_bytes(
        row,
        Inputs::GlFragment {
            source: fixture.join("fragment.cpp"),
        },
    );
    report(evidence, vec![compare(row, expected, actual, false)])
}

#[cfg(all(test, target_os = "linux"))]
mod tests {
    use super::*;

    #[test]
    #[ignore = "requires host vk.xml, python3 and private ROUNDS_GEN_TEST_SCRATCH"]
    fn real_generator_suites() {
        let scratch = std::env::var_os("ROUNDS_GEN_TEST_SCRATCH").expect("private scratch path");
        let scratch = Path::new(&scratch);
        let tree = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../../../..")
            .canonicalize()
            .unwrap();
        let vk_hash = crate::sha256_file(VK_XML).unwrap();
        let manifest = format!("system  {vk_hash}  644  {VK_XML}\n");
        let toolchain = digest(manifest.as_bytes());
        let toolchains = scratch.join("toolchain");
        fs::create_dir_all(toolchains.join(&toolchain)).unwrap();
        fs::write(toolchains.join(&toolchain).join("MANIFEST"), manifest).unwrap();
        assert_eq!(
            generated(&tree, &toolchains, &toolchain, &scratch.join("generated.json")).unwrap(),
            0
        );
        assert_eq!(
            gen_parity(
                &tree,
                &toolchains,
                &toolchain,
                scratch,
                &scratch.join("gen-parity.json")
            )
            .unwrap(),
            0
        );
    }
}
