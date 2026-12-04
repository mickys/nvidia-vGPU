//! Shared result envelope. Job commands supply their own kind-specific block.

use serde::{Deserialize, Serialize};
use serde_json::Value;

#[cfg(unix)]
pub(crate) fn batch_from_request(request: &Value) -> std::io::Result<Option<Batch>> {
    Ok(serde_json::from_value(request["batch"].clone())?)
}

#[derive(Clone, Copy, Debug, Deserialize, Eq, PartialEq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Status {
    Pass,
    Fail,
    Invalid,
    Infra,
    Quarantined,
}

impl Status {
    pub fn exit_code(self) -> u8 {
        match self {
            Self::Pass => 0,
            Self::Fail => 1,
            Self::Invalid => 3,
            Self::Infra => 4,
            Self::Quarantined => 5,
        }
    }
}

/// Deserialize a required field whose value may be JSON null.
pub fn nullable<'de, D, T>(deserializer: D) -> Result<Option<T>, D::Error>
where
    D: serde::Deserializer<'de>,
    T: Deserialize<'de>,
{
    Option::deserialize(deserializer)
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct Caller {
    pub role: Role,
    pub agent: String,
    #[serde(deserialize_with = "nullable")]
    pub card: Option<u32>,
}

#[derive(Clone, Copy, Debug, Deserialize, Eq, PartialEq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Role {
    Worker,
    Fixer,
    Reviewer,
    Coordinator,
    Publisher,
    Owner,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct Tool {
    pub tool_id: String,
    pub commit: String,
    pub binary_sha256: String,
    pub rust_toolchain: String,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct Inputs {
    pub tree: String,
    #[serde(deserialize_with = "nullable")]
    pub commit: Option<String>,
    #[serde(deserialize_with = "nullable")]
    pub base_tree: Option<String>,
    #[serde(deserialize_with = "nullable")]
    pub profile: Option<String>,
    pub toolchain: String,
}

#[derive(Clone, Copy, Debug, Deserialize, Serialize)]
pub struct Bounds {
    pub cpus: u32,
    pub mem_gib: u32,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct Admission {
    pub checked_utc: String,
    #[serde(deserialize_with = "nullable")]
    pub cpu_percent: Option<f64>,
    #[serde(deserialize_with = "nullable")]
    pub mem_percent: Option<f64>,
    #[serde(deserialize_with = "nullable")]
    pub mem_available_gib: Option<f64>,
    #[serde(deserialize_with = "nullable")]
    pub free_gib: Option<f64>,
    pub job_dir_gib_max: f64,
    pub waited_ms: u64,
    pub planned: Bounds,
    pub recent_admitted: Vec<String>,
    #[serde(deserialize_with = "nullable")]
    pub edi: Option<Value>,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct Timings {
    pub total_ms: u64,
    pub steps: Vec<StepTiming>,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct StepTiming {
    pub name: String,
    pub started_utc: String,
    pub duration_ms: u64,
    pub status: String,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct InfraEvent {
    pub kind: String,
    pub at_utc: String,
    pub step: String,
    pub detail: serde_json::Value,
    #[serde(deserialize_with = "nullable")]
    pub evidence: Option<String>,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct Evidence {
    pub path: String,
    pub sha256: String,
    pub bytes: u64,
    pub kind: String,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct Document {
    pub schema: String,
    pub kind: String,
    pub job_id: String,
    pub status: Status,
    pub exit_code: u8,
    pub summary: String,
    pub created_utc: String,
    pub started_utc: String,
    pub finished_utc: String,
    pub tool: Tool,
    pub caller: Caller,
    pub request: Value,
    pub inputs: Inputs,
    pub admission: Admission,
    pub timings: Timings,
    pub infra_events: Vec<InfraEvent>,
    pub evidence: Vec<Evidence>,
    #[serde(deserialize_with = "nullable")]
    pub binding: Option<Value>,
    #[serde(flatten)]
    pub block: std::collections::BTreeMap<String, Value>,
}

fn is_result_kind(kind: &str) -> bool {
    matches!(kind, "gate" | "build" | "run" | "merge" | "base" | "child" | "self")
}

impl Document {
    #[cfg(unix)]
    pub(crate) fn initialize_unbound_run(&mut self) -> std::io::Result<()> {
        if self.kind != "run"
            || self.binding.is_some()
            || self
                .block
                .get("run")
                .is_some_and(|block| block.as_object().is_none_or(|fields| !fields.is_empty()))
        {
            return Ok(());
        }
        let slot = self
            .admission
            .edi
            .as_ref()
            .and_then(|edi| edi["slot"].as_str())
            .or_else(|| self.request["slot"].as_str())
            .unwrap_or_default();
        let run = RunBlock {
            slot: slot.into(),
            // The schema requires a string, but no base has been observed yet.
            base_id: String::new(),
            snapshot: None,
            cold: self.request["cold"].as_bool().unwrap_or_default(),
            // The slot queue does not yet persist resolved test manifests.
            tests: Vec::new(),
            collectors: Vec::new(),
            ring_log: None,
            batch: batch_from_request(&self.request)?,
            quarantine: None,
        };
        self.block.insert("run".into(), serde_json::to_value(run)?);
        Ok(())
    }

    #[cfg(unix)]
    pub(crate) fn completion_status<'a>(
        &self,
        verdict: Status,
        job_status: Status,
        summary: &'a str,
    ) -> std::io::Result<(Status, &'a str)> {
        if self.kind != "run" || self.binding.is_none() && self.run_block()?.allows_null_binding(job_status) {
            return Ok((job_status, summary));
        }
        let binding = self.binding_block()?;
        if matches!(job_status, Status::Infra | Status::Quarantined) {
            return Ok((job_status, summary));
        }
        if verdict != Status::Quarantined {
            if !binding.base_recorded {
                return Ok((Status::Invalid, "base is unrecorded"));
            }
            if binding.invalid_for(&self.inputs.tree) {
                return Ok((Status::Invalid, "binary binding mismatch"));
            }
        }
        Ok((verdict, summary))
    }

    pub(crate) fn completion_exit_code(&self, status: Status) -> u8 {
        if self.kind == "merge" && status == Status::Fail && matches!(self.exit_code, 2 | 6) {
            return self.exit_code;
        }
        if self.kind == "child"
            && status == Status::Infra
            && self
                .block
                .get("child")
                .is_some_and(|child| child["action"] == "start" && child["host_exit"] == 64)
        {
            return 70;
        }
        status.exit_code()
    }

    fn validate_envelope(&self) -> std::io::Result<()> {
        if self.schema != "rounds.result/1"
            || self.exit_code != self.completion_exit_code(self.status)
            || self.summary.contains(['\n', '\r'])
            || self.summary.chars().count() > 200
            || self.block.keys().any(|key| key != &self.kind && is_result_kind(key))
            || !self.block.get(&self.kind).is_some_and(Value::is_object)
        {
            return Err(std::io::Error::new(
                std::io::ErrorKind::InvalidData,
                "invalid result envelope",
            ));
        }
        Ok(())
    }

    pub fn encode(&self) -> std::io::Result<Vec<u8>> {
        self.validate()?;
        let mut bytes = serde_json::to_vec_pretty(self)?;
        bytes.push(b'\n');
        Ok(bytes)
    }
}

/// The durable request, before execution supplies any result fields.
#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct Pending {
    pub schema: String,
    pub kind: String,
    pub job_id: String,
    pub created_utc: String,
    pub tool: Tool,
    pub caller: Caller,
    pub request: Value,
    pub inputs: Inputs,
    pub admission: Option<Admission>,
}

impl From<&Document> for Pending {
    fn from(doc: &Document) -> Self {
        Self {
            schema: doc.schema.clone(),
            kind: doc.kind.clone(),
            job_id: doc.job_id.clone(),
            created_utc: doc.created_utc.clone(),
            tool: doc.tool.clone(),
            caller: doc.caller.clone(),
            request: doc.request.clone(),
            inputs: doc.inputs.clone(),
            admission: Some(doc.admission.clone()),
        }
    }
}

#[cfg(unix)]
impl Pending {
    pub(crate) fn result(self, admission: Admission) -> Document {
        let body = if self.kind == "build" {
            serde_json::json!({"artifact": null, "compare": null, "compare_unmatched": null, "repro": null})
        } else {
            serde_json::json!({})
        };
        let block = std::collections::BTreeMap::from([(self.kind.clone(), body)]);
        Document {
            schema: self.schema,
            kind: self.kind,
            job_id: self.job_id,
            status: Status::Infra,
            exit_code: Status::Infra.exit_code(),
            summary: String::new(),
            started_utc: self.created_utc.clone(),
            created_utc: self.created_utc,
            finished_utc: String::new(),
            tool: self.tool,
            caller: self.caller,
            request: self.request,
            inputs: self.inputs,
            admission,
            timings: Timings {
                total_ms: 0,
                steps: Vec::new(),
            },
            infra_events: Vec::new(),
            evidence: Vec::new(),
            binding: None,
            block,
        }
    }
}

mod schema;
pub use schema::*;

pub fn job_id_kind(id: &str) -> Option<&str> {
    let (kind, tail) = id.split_once('-')?;
    if !matches!(kind, "build" | "gate" | "run" | "merge" | "base" | "child" | "self")
        && !(cfg!(test) && kind == "test")
    {
        return None;
    }
    let (stamp, suffix) = tail.split_once('-')?;
    let valid_stamp = stamp.len() == 16
        && stamp.bytes().enumerate().all(|(i, b)| match i {
            8 => b == b'T',
            15 => b == b'Z',
            _ => b.is_ascii_digit(),
        });
    let valid_suffix = suffix.len() == 8 && suffix.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b));
    (valid_stamp && valid_suffix).then_some(kind)
}
