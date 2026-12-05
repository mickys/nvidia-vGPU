//! Deterministic metadata shared by the host base record and the base job result.

use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::io;

#[cfg(unix)]
pub mod build;
pub mod recipe;

pub(crate) fn base_id(id: &str) -> bool {
    id.strip_prefix('b')
        .is_some_and(|number| number.len() == 4 && number.bytes().all(|byte| byte.is_ascii_digit()))
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct Components {
    pub windows_build: String,
    pub virtio_win: SupportIso,
    pub balloon_driver: String,
    pub runner_tool_id: String,
    pub runner_sha256: String,
    pub testsigning: bool,
    pub autologon_user: String,
    pub fast_startup: bool,
    pub registry: Vec<RegistryObservation>,
    #[serde(default, skip_serializing_if = "Browsers::is_empty")]
    pub browsers: Browsers,
}

#[derive(Clone, Debug, Default, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Browsers {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub firefox: Option<BrowserPin>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub edge: Option<BrowserPin>,
}

impl Browsers {
    pub fn is_empty(&self) -> bool {
        self.firefox.is_none() && self.edge.is_none()
    }
}

#[derive(Clone, Debug, Deserialize, Serialize, PartialEq, Eq)]
#[serde(deny_unknown_fields)]
pub struct BrowserPin {
    pub path: String,
    pub sha256: String,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct SupportIso {
    pub iso: String,
    pub sha256: String,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct RegistryObservation {
    pub hive: String,
    pub key: String,
    pub name: String,
    #[serde(rename = "type", deserialize_with = "crate::result::nullable")]
    pub kind: Option<String>,
    pub value: Value,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct Record {
    pub id: String,
    pub parent: String,
    pub tool: String,
    pub recipe: String,
    pub recipe_sha256: String,
    pub driver_version: Option<String>,
    pub package_iso_sha256: Option<String>,
    pub components: Components,
    pub gate: Value,
}

impl Record {
    pub fn new(
        id: String,
        name: String,
        recipe: &recipe::Recipe,
        components: Components,
        gate: Value,
    ) -> io::Result<Self> {
        Ok(Self {
            id,
            parent: recipe.parent().into(),
            tool: "rounds".into(),
            recipe: name,
            recipe_sha256: crate::sha256(&recipe.canonical()?[..])?,
            driver_version: None,
            package_iso_sha256: None,
            components,
            gate,
        })
    }

    pub fn result_block(&self) -> Value {
        let mut gate = self.gate.clone();
        gate["mismatches"] = serde_json::json!([]);
        serde_json::json!({
            "base_id": self.id,
            "recipe": self.recipe,
            "recipe_sha256": self.recipe_sha256,
            "components": self.components,
            "gate": gate,
        })
    }

    #[cfg(unix)]
    pub fn write(&self, state: &crate::state::State, path: &std::path::Path) -> io::Result<()> {
        state.json(path, self)
    }
}

/// Read usable base metadata, including legacy records with only an ID.
#[cfg(any(unix, test))]
pub(crate) fn read_record(root: &std::path::Path, id: &str) -> io::Result<Option<Value>> {
    if !base_id(id) {
        return Ok(None);
    }
    let bytes = match std::fs::read(root.join("bases").join(id).join("base.json")) {
        Ok(bytes) => bytes,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(error) => return Err(error),
    };
    Ok(serde_json::from_slice::<Value>(&bytes)
        .ok()
        .filter(|record| record["id"].as_str() == Some(id)))
}

#[cfg(unix)]
pub fn recorded(root: &std::path::Path, ledger: &crate::host::Ledger, id: &str) -> io::Result<bool> {
    Ok(ledger
        .get(&format!("base/{id}"))
        .is_some_and(|entry| entry["kind"] == "base" && matches!(entry["op"].as_str(), Some("created" | "published")))
        && read_record(root, id)?.is_some())
}

pub(crate) const WINDOWS_UPDATE_VALUES: [(&str, &str, u32); 7] = [
    (
        r"HKLM\SOFTWARE\Policies\Microsoft\Windows\WindowsUpdate\AU",
        "NoAutoUpdate",
        1,
    ),
    (
        r"HKLM\SOFTWARE\Policies\Microsoft\Windows\WindowsUpdate\AU",
        "AUOptions",
        1,
    ),
    (
        r"HKLM\SOFTWARE\Policies\Microsoft\Windows\WindowsUpdate",
        "DisableWindowsUpdateAccess",
        1,
    ),
    (
        r"HKLM\SOFTWARE\Policies\Microsoft\Windows\WindowsUpdate",
        "SetDisableUXWUAccess",
        1,
    ),
    (r"HKLM\SYSTEM\CurrentControlSet\Services\wuauserv", "Start", 4),
    (r"HKLM\SYSTEM\CurrentControlSet\Services\UsoSvc", "Start", 4),
    (r"HKLM\SYSTEM\CurrentControlSet\Services\WaaSMedicSvc", "Start", 4),
];

#[cfg(test)]
pub(crate) fn fixture_components() -> Components {
    Components {
        windows_build: "10.0.26300.1".into(),
        virtio_win: SupportIso {
            iso: "/mnt/support/virtio-win-0.1.302.iso".into(),
            sha256: "303f7ae40dad495d6ae474fdc571df58958a4dbc5c37a522d80f9a203867949d".into(),
        },
        balloon_driver: "100.103.104.30200".into(),
        runner_tool_id: "0123456789abcdef0123456789abcdef01234567".into(),
        runner_sha256: "0".repeat(64),
        testsigning: true,
        autologon_user: "micky".into(),
        fast_startup: false,
        registry: vec![],
        browsers: Browsers::default(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn missing_or_mismatched_base_is_unrecorded() {
        let root = std::env::temp_dir().join(format!("pt29-base-record-{}", std::process::id()));
        let base = root.join("bases/b0003");
        std::fs::create_dir_all(&base).unwrap();
        assert!(read_record(&root, "b0003").unwrap().is_none());
        std::fs::write(base.join("base.json"), br#"{"id":"b0004"}"#).unwrap();
        assert!(read_record(&root, "b0003").unwrap().is_none());
        std::fs::write(base.join("base.json"), br#"{"id":"b0003"}"#).unwrap();
        assert!(read_record(&root, "b0003").unwrap().is_some());
        assert!(read_record(&root, "../b0003").unwrap().is_none());
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[cfg(unix)]
    #[test]
    fn recorded_requires_a_live_ledger_entry_and_matching_metadata() {
        let root = std::env::temp_dir().join(format!("pt29-recorded-{}", std::process::id()));
        let base = root.join("bases/b0003");
        std::fs::create_dir_all(&base).unwrap();
        let metadata = base.join("base.json");
        let live = crate::host::ledger(r#"{"id":"base/b0003","kind":"base","op":"created","seq":1}"#).unwrap();
        assert!(!recorded(&root, &live, "b0003").unwrap());
        std::fs::write(&metadata, br#"{"id":"b0004"}"#).unwrap();
        assert!(!recorded(&root, &live, "b0003").unwrap());
        std::fs::write(&metadata, br#"{"id":"b0003"}"#).unwrap();
        assert!(recorded(&root, &live, "b0003").unwrap());
        assert!(!recorded(&root, &Default::default(), "b0003").unwrap());
        for op in ["published", "removing", "removed"] {
            let mut ledger = live.clone();
            ledger.get_mut("base/b0003").unwrap()["op"] = json!(op);
            assert_eq!(recorded(&root, &ledger, "b0003").unwrap(), op == "published");
        }
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn result_block_uses_recorded_components_and_recipe_bytes() {
        let recipe =
            recipe::Recipe::parse("fake", include_str!("../../../tests/fixtures/base/fake-recipe.toml")).unwrap();
        let record = Record::new(
            "b0004".into(),
            "fake".into(),
            &recipe,
            fixture_components(),
            json!({"result":"pass"}),
        )
        .unwrap();
        assert_eq!(record.parent, "b0003");
        assert_eq!(record.result_block()["recipe"], "fake");
        assert_eq!(record.result_block()["gate"]["mismatches"], json!([]));
        assert_eq!(
            record.result_block()["recipe_sha256"],
            crate::sha256(&recipe.canonical().unwrap()[..]).unwrap()
        );
        assert_eq!(
            record.result_block()["components"],
            serde_json::to_value(fixture_components()).unwrap()
        );
        let metadata = serde_json::to_value(record).unwrap();
        assert!(metadata["driver_version"].is_null());
        assert!(metadata["package_iso_sha256"].is_null());
    }
}
