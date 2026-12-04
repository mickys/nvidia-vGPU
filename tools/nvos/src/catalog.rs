//! NVOS catalogue generation from the pinned registry and SDK inputs.
mod extract;
mod overrides;
mod registry;
pub mod snapshot;

use serde::Deserialize;
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::fs;
use std::io;
use std::path::Path;

type Row = [String; 7];
type Catalog = BTreeMap<String, Api>;
type Key = (String, String);

#[derive(Default, Deserialize)]
struct Api {
    scope: String,
    rows: Vec<Row>,
    #[serde(skip)]
    positions: HashMap<String, usize>,
}

impl Api {
    fn push(&mut self, row: Row) {
        if let std::collections::hash_map::Entry::Vacant(slot) = self.positions.entry(row[0].clone()) {
            slot.insert(self.rows.len());
            self.rows.push(row);
        }
    }

    fn get_mut(&mut self, name: &str) -> Option<&mut Row> {
        self.positions.get(name).map(|&index| &mut self.rows[index])
    }
}

fn guide(api: &str) -> Option<&'static str> {
    Some(match api {
        "Direct3D 11" => "DirectX 11",
        "Direct3D 12" => "DirectX 12",
        "OpenGL" => "OpenGL 4.6",
        "Vulkan" => "Vulkan 1.3",
        "OpenCL" => "OpenCL 3.0",
        "CUDA" => "CUDA 13.0",
        "DXVA" => "DXVA",
        "Direct2D" => "Direct2D",
        "NVIDIA RTX" => "NVIDIA RTX",
        "vGPU SDK" => "Remote graphics acceleration SDK",
        _ => return None,
    })
}

fn add_row(catalog: &mut Catalog, api: &str, row: Row) {
    catalog
        .entry(api.into())
        .or_insert_with(|| Api {
            scope: format!(
                "{}Optional capabilities depend on the installed runtime, profile and driver.",
                guide(api).map_or_else(String::new, |version| format!("NVIDIA vGPU 19 lists {version}. "))
            ),
            ..Api::default()
        })
        .push(row);
}

fn add(catalog: &mut Catalog, api: &str, fields: [&str; 7]) {
    add_row(catalog, api, fields.map(str::to_owned));
}

fn words(name: &str) -> String {
    let mut result = String::new();
    let mut previous = ' ';
    for current in name.chars() {
        if (previous.is_ascii_lowercase() || previous.is_ascii_digit()) && current.is_ascii_uppercase() {
            result.push(' ');
        }
        result.push(if current == '_' { ' ' } else { current });
        previous = current;
    }
    result.trim().to_owned()
}

fn invalid(error: impl Into<Box<dyn std::error::Error + Send + Sync>>) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, error)
}

fn parse<T: serde::de::DeserializeOwned>(data: &[u8]) -> io::Result<T> {
    serde_json::from_slice(data).map_err(invalid)
}

#[derive(Deserialize)]
struct Fixed {
    initial: Vec<Operation>,
    scope: Vec<Operation>,
    checkpoints: Vec<Operation>,
    before_evidence: Vec<Operation>,
    after_evidence: Vec<Operation>,
}

#[derive(Deserialize)]
#[serde(rename_all = "snake_case")]
enum Operation {
    Add(String, Row),
    Edit(String, String, usize, Vec<String>),
}

fn apply_fixed(catalog: &mut Catalog, operations: Vec<Operation>) -> io::Result<()> {
    for operation in operations {
        match operation {
            Operation::Add(api, row) => add_row(catalog, &api, row),
            Operation::Edit(api, name, first, values) => {
                let row = catalog
                    .get_mut(&api)
                    .and_then(|group| group.get_mut(&name))
                    .ok_or_else(|| invalid(format!("Missing legacy edit row: {api} / {name}")))?;
                for (field, value) in row[first..].iter_mut().zip(values) {
                    *field = value.replace("{{previous description}}", field);
                }
            }
        }
    }
    Ok(())
}

#[derive(Deserialize)]
struct Overlay {
    rows: Vec<Evidence>,
}

#[derive(Deserialize)]
struct Evidence {
    api: String,
    name: String,
    description: String,
}

fn apply_evidence(catalog: &mut Catalog, tracked: &Catalog, overlay: Overlay) -> io::Result<BTreeSet<Key>> {
    let mut seen: BTreeSet<Key> = BTreeSet::new();
    let mut carried = BTreeSet::new();
    for item in overlay.rows {
        let key = (item.api, item.name);
        let (api, name) = (&key.0, &key.1);
        if !seen.insert(key.clone()) {
            return Err(invalid(format!("Duplicate accepted evidence row: {api} / {name}")));
        }
        if let Some(row) = catalog.get_mut(api).and_then(|group| group.get_mut(name)) {
            row[1] = item.description;
        } else if tracked
            .get(api)
            .is_some_and(|group| group.rows.iter().any(|row| row[0] == *name))
        {
            carried.insert(key);
        } else {
            return Err(invalid(format!("Missing accepted evidence row: {api} / {name}")));
        }
    }

    for (api, checked_in) in tracked {
        if !carried.iter().any(|(name, _)| name == api) {
            continue;
        }
        let group = catalog.entry(api.clone()).or_insert_with(|| Api {
            scope: checked_in.scope.clone(),
            ..Api::default()
        });
        // Keep generated order. Place each carried row after its nearest
        // preceding generated row in the checked-in order.
        let mut insertions = BTreeMap::<usize, Vec<Row>>::new();
        let mut position = 0;
        for row in &checked_in.rows {
            if let Some(index) = group.positions.get(&row[0]) {
                position = index + 1;
            } else if carried.contains(&(api.clone(), row[0].clone())) {
                insertions.entry(position).or_default().push(row.clone());
            }
        }
        let generated = std::mem::take(&mut group.rows);
        group.positions.clear();
        for (index, row) in generated.into_iter().enumerate() {
            for carried_row in insertions.remove(&index).unwrap_or_default() {
                group.push(carried_row);
            }
            group.push(row);
        }
        for row in insertions.into_values().flatten() {
            group.push(row);
        }
    }
    Ok(carried)
}

fn block_unqualified(catalog: &mut Catalog) {
    for (api, group) in catalog {
        for row in &mut group.rows {
            if row[2] != "Unassessed" {
                continue;
            }
            let name = &row[0];
            let message = match api.as_str() {
                "Direct3D 12"
                    if starts_with(
                        name,
                        &[
                            "ID3D12Device",
                            "ID3D12Command",
                            "ID3D12Graphics",
                            "ID3D12Resource",
                            "ID3D12Fence",
                        ],
                    ) =>
                {
                    " Public D3D12 device creation is pending."
                }
                "D3D12 Video" => " Requires a working D3D12 device.",
                "Vulkan"
                    if starts_with(
                        name,
                        &[
                            "vkCmd",
                            "vkQueue",
                            "vkAllocate",
                            "vkBind",
                            "vkCreateDevice",
                            "vkCreateGraphics",
                            "vkCreateCompute",
                        ],
                    ) =>
                {
                    ""
                }
                "NVDEC" if name.starts_with("cuvid") => " Native decoder submission is pending.",
                "D3D11 Video" if name.contains("Decoder") => " No decoder profiles are advertised.",
                "DirectCompute" => " Native compute dispatch is pending.",
                _ => continue,
            };
            row[2] = "Blocked".into();
            row[1].push_str(message);
        }
    }
}

fn starts_with(name: &str, prefixes: &[&str]) -> bool {
    prefixes.iter().any(|prefix| name.starts_with(prefix))
}

fn generate(inputs: &Path, sdk: &Path, evidence: &[u8], tracked: &Catalog) -> io::Result<(Catalog, BTreeSet<Key>)> {
    let fixed: Fixed = parse(include_bytes!("catalog/fixed.json"))?;
    let mut catalog = Catalog::new();
    apply_fixed(&mut catalog, fixed.initial)?;
    registry::commands(&mut catalog, inputs)?;
    extract::sdk(&mut catalog, sdk)?;
    extract::cuda_driver(&mut catalog, inputs)?;
    extract::headers_and_idl(&mut catalog, inputs)?;
    apply_fixed(&mut catalog, fixed.scope)?;
    registry::enums_and_formats(&mut catalog, inputs)?;
    extract::cuda_remaining(&mut catalog, inputs)?;
    apply_fixed(&mut catalog, fixed.checkpoints)?;
    block_unqualified(&mut catalog);
    apply_fixed(&mut catalog, fixed.before_evidence)?;
    let carried = apply_evidence(&mut catalog, tracked, parse(evidence)?)?;
    apply_fixed(&mut catalog, fixed.after_evidence)?;
    for (api, name) in &carried {
        let original = tracked[api]
            .rows
            .iter()
            .find(|row| &row[0] == name)
            .expect("validated carried row");
        *catalog
            .get_mut(api)
            .and_then(|group| group.get_mut(name))
            .expect("inserted carried row") = original.clone();
    }
    Ok((catalog, carried))
}

fn write_string(output: &mut String, value: &str) {
    use std::fmt::Write as _;
    output.push('"');
    for c in value.chars() {
        match c {
            '"' => output.push_str(r#"\""#),
            '\\' => output.push_str(r"\\"),
            '\u{8}' => output.push_str(r"\b"),
            '\u{c}' => output.push_str(r"\f"),
            '\n' => output.push_str(r"\n"),
            '\r' => output.push_str(r"\r"),
            '\t' => output.push_str(r"\t"),
            '\0'..='\u{1f}' => write!(output, "\\u{:04x}", u32::from(c)).expect("writing to String"),
            _ => output.push(c),
        }
    }
    output.push('"');
}

fn canonical(catalog: &Catalog) -> String {
    let mut output = String::from("{");
    for (i, (name, api)) in catalog.iter().enumerate() {
        if i != 0 {
            output.push(',');
        }
        write_string(&mut output, name);
        output.push_str(r#":{"scope":"#);
        write_string(&mut output, &api.scope);
        output.push_str(r#","rows":["#);
        for (index, row) in api.rows.iter().enumerate() {
            if index != 0 {
                output.push(',');
            }
            output.push('[');
            for (field, value) in row.iter().enumerate() {
                if field != 0 {
                    output.push(',');
                }
                write_string(&mut output, value);
            }
            output.push(']');
        }
        output.push_str("]}");
    }
    output.push('}');
    output
}

pub fn sha256(bytes: &[u8]) -> String {
    format!("{:x}", Sha256::digest(bytes))
}

pub const RELATIVE_OUTPUT: &str = "windrivers2/nvos/catalog.json";
pub const RELATIVE_MANIFEST: &str = "windrivers2/nvos/inputs.manifest";
const EVIDENCE: &str = "windrivers2/nvos/accepted-row-evidence.json";
const OVERRIDES: &str = "windrivers2/nvos/catalog-overrides.json";

pub struct Output {
    pub verdict: serde_json::Value,
    pub write: Option<String>,
    pub code: u8,
}

pub struct Inputs<'a> {
    pub registry: &'a Path,
    pub sdk: &'a Path,
    pub clone: &'a Path,
    pub digest: &'a str,
    pub driver: &'a str,
    pub sdk_files: usize,
}

fn optional_file(path: &Path) -> io::Result<Option<Vec<u8>>> {
    match fs::read(path) {
        Ok(bytes) => Ok(Some(bytes)),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(None),
        Err(error) => Err(error),
    }
}

fn first_difference(actual: &str, expected: &[u8], parsed: Option<&Catalog>, result: &Catalog) -> serde_json::Value {
    let offset = actual
        .bytes()
        .zip(expected)
        .position(|(a, b)| a != *b)
        .unwrap_or(actual.len().min(expected.len()));
    let row = parsed.and_then(|tracked| {
        result.iter().find_map(|(api, group)| {
            let other = tracked.get(api);
            let name = group
                .rows
                .iter()
                .enumerate()
                .find(|(index, row)| other.and_then(|group| group.rows.get(*index)) != Some(*row))
                .map(|(_, row)| &row[0]);
            name.map(|name| (api, name))
        })
    });
    serde_json::json!({"offset": offset, "api": row.map(|pair| pair.0), "name": row.map(|pair| pair.1)})
}

fn differences(result: &Catalog, tracked: &Catalog, carried: &BTreeSet<Key>, api: Option<&str>) -> serde_json::Value {
    use serde_json::json;
    let tokens = api.map(|_| regex::Regex::new(&format!("^(?:{})$", extract::NVDEC)).expect("static pattern"));
    let keys = |catalog: &Catalog| {
        let mut keys = BTreeSet::new();
        for (group, entry) in catalog {
            if api.is_some_and(|name| name != group) {
                continue;
            }
            for row in &entry.rows {
                if tokens.as_ref().is_none_or(|pattern| pattern.is_match(&row[0])) {
                    keys.insert((group.clone(), row[0].clone()));
                }
            }
        }
        keys
    };
    let original = keys(tracked);
    let generated = keys(result);
    let carry: Vec<_> = generated.intersection(carried).collect();
    let bundle: Vec<_> = generated.difference(&original).collect();
    let missing: Vec<_> = original.difference(&generated).collect();
    json!({
        "matched": generated.intersection(&original).count() - carry.len(),
        "carried": carry.len(),
        "bundle_only": bundle.len(),
        "tracked_only": missing.len(),
        "carried_rows": carry,
        "bundle_only_rows": bundle,
        "tracked_only_rows": missing,
    })
}

pub fn evaluate(inputs: &Inputs<'_>, check: bool) -> io::Result<Output> {
    use serde_json::json;
    let expected = optional_file(&inputs.clone.join(RELATIVE_OUTPUT))?;
    let evidence = fs::read(inputs.clone.join(EVIDENCE))?;
    let overrides = optional_file(&inputs.clone.join(OVERRIDES))?;
    let mut verdict = json!({
        "schema": "nvos.catalog/1",
        "mode": if check { "check" } else { "write" },
        "path": inputs.clone,
        "output": RELATIVE_OUTPUT,
        "inputs": {
            "digest": inputs.digest, "manifest": RELATIVE_MANIFEST, "driver_toolchain": inputs.driver,
            "sdk_files": inputs.sdk_files, "accepted_evidence_sha256": sha256(&evidence),
            "overrides": {"path": OVERRIDES, "sha256": overrides.as_deref().map(sha256),
                "entries": 0, "set": 0, "add": 0, "move": 0, "remove": 0, "scope": 0},
        },
        "base_sha256": null, "sha256": null, "bytes": null,
        "expected_sha256": expected.as_deref().map(sha256),
        "status": "error", "first_difference": null, "errors": [], "exit_code": 1,
    });
    // A malformed output is still a byte mismatch if the evidence can be
    // resolved without it.
    let tracked = expected.as_deref().and_then(|bytes| parse::<Catalog>(bytes).ok());
    let no_rows = Catalog::new();
    let generated = generate(
        inputs.registry,
        inputs.sdk,
        &evidence,
        tracked.as_ref().unwrap_or(&no_rows),
    );
    let (mut catalog, carried) = match generated {
        Ok(generated) => generated,
        Err(error) if error.kind() == io::ErrorKind::InvalidData => {
            verdict["errors"] = json!([{"entry": null, "kind": "generator", "detail": error.to_string()}]);
            return Ok(Output {
                verdict,
                write: None,
                code: 1,
            });
        }
        Err(error) => return Err(error),
    };
    let base = canonical(&catalog);
    verdict["base_sha256"] = json!(sha256(base.as_bytes()));
    let empty = Catalog::new();
    verdict["summary"] = differences(&catalog, tracked.as_ref().unwrap_or(&empty), &carried, None);
    verdict["summary"]["nvdec"] = differences(&catalog, tracked.as_ref().unwrap_or(&empty), &carried, Some("NVDEC"));
    if let Some(overrides) = overrides {
        let errors = overrides::apply(&mut catalog, &overrides, &mut verdict["inputs"]["overrides"]);
        if !errors.is_empty() {
            verdict["errors"] = json!(errors);
            return Ok(Output {
                verdict,
                write: None,
                code: 1,
            });
        }
    }
    let bytes = canonical(&catalog);
    let matches = expected.as_deref() == Some(bytes.as_bytes());
    let (status, code) = match (check, matches) {
        (true, true) => ("matches", 0),
        (true, false) => ("differs", 1),
        (false, true) => ("unchanged", 0),
        (false, false) => ("written", 0),
    };
    verdict["status"] = json!(status);
    verdict["exit_code"] = json!(code);
    verdict["sha256"] = json!(sha256(bytes.as_bytes()));
    verdict["bytes"] = json!(bytes.len());
    if status == "differs" {
        verdict["first_difference"] = first_difference(
            &bytes,
            expected.as_deref().unwrap_or_default(),
            tracked.as_ref(),
            &catalog,
        );
    }
    Ok(Output {
        verdict,
        write: (!check && !matches).then_some(bytes),
        code,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn carry_fixture() -> (Catalog, Catalog) {
        let tracked: Catalog = parse(include_bytes!("../tests/fixtures/catalog/carry.json")).unwrap();
        let mut generated = Catalog::new();
        for row in tracked["Example"].rows.iter().filter(|row| row[0] != "carry") {
            add_row(&mut generated, "Example", row.clone());
        }
        (tracked, generated)
    }

    fn overlay(name: &str) -> Evidence {
        Evidence {
            api: "Example".into(),
            name: name.into(),
            description: "overlay description".into(),
        }
    }

    #[test]
    fn carried_row_is_verbatim_and_follows_tracked_predecessor() {
        let (tracked, mut generated) = carry_fixture();
        let rows = Overlay {
            rows: vec![overlay("carry"), overlay("first")],
        };
        assert_eq!(
            apply_evidence(&mut generated, &tracked, rows).unwrap(),
            BTreeSet::from([("Example".into(), "carry".into())])
        );
        assert_eq!(generated["Example"].rows[1], tracked["Example"].rows[1]);
        assert_eq!(generated["Example"].rows[0][1], "overlay description");
        assert_eq!(generated["Example"].rows[2][0], "last");
    }

    #[test]
    fn evidence_absent_from_both_catalogues_is_an_error() {
        let (tracked, mut generated) = carry_fixture();
        let rows = Overlay {
            rows: vec![overlay("absent")],
        };
        assert!(
            apply_evidence(&mut generated, &tracked, rows)
                .unwrap_err()
                .to_string()
                .contains("Missing accepted evidence row")
        );
    }

    #[test]
    fn duplicate_carried_evidence_is_an_error() {
        let (tracked, mut generated) = carry_fixture();
        let rows = Overlay {
            rows: vec![overlay("carry"), overlay("carry")],
        };
        assert!(
            apply_evidence(&mut generated, &tracked, rows)
                .unwrap_err()
                .to_string()
                .contains("Duplicate accepted evidence row")
        );
    }

    #[test]
    fn canonical_writer_preserves_python_escapes_and_utf8() {
        let mut output = String::new();
        write_string(&mut output, "\"\\\x08\x0c\n\r\t\x00\x1f\x7f\u{2028}×");
        assert_eq!(output, "\"\\\"\\\\\\b\\f\\n\\r\\t\\u0000\\u001f\x7f\u{2028}×\"");
    }

    #[test]
    #[ignore = "requires the recorded registry bundle, driver SDK and private work clones"]
    fn recorded_check_verdicts() {
        let path = |name| std::path::PathBuf::from(std::env::var_os(name).expect(name));
        let registry = path("NVOS_RECORDING_INPUTS");
        let sdk = path("NVOS_RECORDING_SDK");
        let clone = path("NVOS_RECORDING_CLONE");
        let inputs = Inputs {
            registry: &registry,
            sdk: &sdk,
            clone: &clone,
            digest: "e3a51512ddb31dd19f9bb827bb6b50c09fac0f4c60e174581de6b07024853e00",
            driver: "194d07dc6039b457f0e4abdd7725635f8dfc225fb100b10ce4fa44437bcf66b2",
            sdk_files: 59,
        };
        let report = evaluate(&inputs, true).unwrap();
        assert_eq!(report.code, 1);
        assert!(report.write.is_none());
        assert_eq!(report.verdict["status"], "differs");
        let nvdec = &report.verdict["summary"]["nvdec"];
        assert_eq!(nvdec["matched"], 49);
        assert_eq!(nvdec["carried"], 0);
        assert_eq!(nvdec["bundle_only"], 10);
        assert_eq!(nvdec["tracked_only"], 13);
        assert_eq!(report.verdict["summary"]["carried"], 54);
        assert!(report.verdict["first_difference"]["offset"].is_u64());

        let generated = path("NVOS_RECORDING_GENERATED_CLONE");
        let report = evaluate(
            &Inputs {
                clone: &generated,
                ..inputs
            },
            true,
        )
        .unwrap();
        assert_eq!(report.code, 0);
        assert_eq!(report.verdict["status"], "matches");
        assert!(report.write.is_none());
    }

    #[test]
    #[ignore = "requires the recorded registry bundle and driver SDK"]
    fn recorded_legacy_parity() {
        let path = |name| std::path::PathBuf::from(std::env::var_os(name).expect(name));
        let clone = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../windrivers2/nvos");
        let tracked = parse(&fs::read(clone.join("catalog.json")).unwrap()).unwrap();
        let evidence = fs::read(clone.join("accepted-row-evidence.json")).unwrap();
        let (catalog, carried) = generate(
            &path("NVOS_RECORDING_INPUTS"),
            &path("NVOS_RECORDING_SDK"),
            &evidence,
            &tracked,
        )
        .unwrap();
        let expected = fs::read(path("NVOS_RECORDING_LEGACY")).unwrap();
        let output = canonical(&catalog);
        if output.as_bytes() != expected {
            let legacy: Catalog = parse(&expected).unwrap();
            for (api, reference) in &legacy {
                let actual = &catalog[api];
                if actual.rows != reference.rows || actual.scope != reference.scope {
                    let first = actual.rows.iter().zip(&reference.rows).find(|(a, b)| a != b);
                    eprintln!(
                        "{api}: {} vs {} rows; first difference {first:?}",
                        actual.rows.len(),
                        reference.rows.len()
                    );
                }
            }
            panic!(
                "generated {} != recorded {}",
                sha256(output.as_bytes()),
                sha256(&expected)
            );
        }
        assert_eq!(carried.len(), 54);
        assert_eq!(
            sha256(&expected),
            "a5786cd25ea89685c9e1c30e74c5fa44f48c519b930be1b1a9d7e75385508297"
        );
    }
}
