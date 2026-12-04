//! Manifest shared by artifact publication and binary binding.

use serde::{Deserialize, Serialize};
use serde_json::Value;

#[derive(Deserialize, Serialize)]
pub struct ArtifactFile {
    pub path: String,
    pub sha256: String,
    pub bytes: u64,
    pub role: String,
    pub unsigned_sha256: Option<String>,
}

#[derive(Deserialize, Serialize)]
pub struct Artifact {
    pub schema: String,
    pub key: String,
    pub key_text: String,
    pub tree: String,
    pub commit: Option<String>,
    pub profile: Value,
    pub toolchain: String,
    pub recipe: u32,
    pub source_date_epoch: u64,
    pub versions: Value,
    pub files: Vec<ArtifactFile>,
    pub build_log: Value,
    pub built_utc: String,
    pub duration_ms: u64,
}

/// Original inputs and manifest digest, sealed with the artifact at publication.
#[derive(Deserialize, Serialize)]
pub struct BuildProvenance {
    pub schema: String,
    pub key: String,
    pub tree: String,
    pub commit: Option<String>,
    pub manifest_sha256: String,
}

impl BuildProvenance {
    pub const FILE: &str = "build-provenance.json";
    pub const SCHEMA: &str = "rounds.build-provenance/1";
}
