//! The build's final ledger row attests to the completed sequence and binds
//! the evidence bytes to this base. Publication runs under the same ledger lock.

use super::{TIDY, lifecycle, refuse};
use crate::base::{Record, base_id, recipe::Recipe};
use crate::host::Ledger;
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use std::collections::BTreeMap;
use std::fs;
use std::io::{self, Read};
use std::os::unix::ffi::OsStrExt;
use std::path::Path;

#[derive(Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub(super) enum Step {
    Preconditions,
    BalloonDecision,
    BuildFiles,
    FirstBoot,
    UpdatePolicy,
    RunnerBootstrap,
    Balloon,
    FastStartup,
    Tidy,
    Restart,
    FinalUpdateVerification,
    RunnerGate,
    CleanShutdown,
    BaseCopy,
    Cleanup,
}

#[derive(PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
enum Outcome {
    Pass,
    Inherited,
    RecordedFailure,
}

#[derive(PartialEq, Eq, Serialize, Deserialize)]
struct Check {
    step: Step,
    outcome: Outcome,
    build_id: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    boot: Option<u32>,
}

#[derive(Serialize, Deserialize)]
struct FileProof {
    build_id: String,
    digest: String,
}

#[derive(Serialize, Deserialize)]
pub(super) struct Proof {
    build_id: String,
    final_boot: u32,
    steps: Vec<Check>,
    tidy: Vec<Value>,
    sha256: BTreeMap<String, FileProof>,
}

const FILES: [&str; 5] = [
    "recipe.json",
    "qga.jsonl",
    "wuauserv-original.sddl",
    "final-update.jsonl",
    "runner-gate.json",
];

const PAYLOAD: [&str; 4] = ["disk.qcow2", "work.qcow2", "nvram.fd", "tpm-state"];

// Each directory hashes sorted, length-prefixed names and child digests.
// The type tag keeps a directory distinct from a regular file with those bytes.
fn tpm_digest(path: &Path) -> io::Result<String> {
    let metadata = path.symlink_metadata()?;
    if metadata.is_file() {
        return crate::sha256(b"tpm-file\0".as_slice().chain(fs::File::open(path)?));
    }
    if !metadata.is_dir() {
        return Err(io::Error::other("expected regular TPM file or directory"));
    }
    let mut entries = fs::read_dir(path)?.collect::<io::Result<Vec<_>>>()?;
    entries.sort_by_key(fs::DirEntry::file_name);
    let mut digest = Sha256::new();
    digest.update(b"tpm-directory\0");
    for entry in entries {
        let name = entry.file_name();
        let name = name.as_bytes();
        let path = entry.path();
        digest.update((name.len() as u64).to_be_bytes());
        digest.update(name);
        digest.update(tpm_digest(&path)?.as_bytes());
    }
    Ok(format!("{:x}", digest.finalize()))
}

fn payload_digest(path: &Path, name: &str) -> io::Result<String> {
    let path = path.join(name);
    if name == "tpm-state" {
        return tpm_digest(&path);
    }
    let metadata = path.symlink_metadata()?;
    if !metadata.is_file() || metadata.len() == 0 {
        return Err(io::Error::other("expected a nonempty regular file"));
    }
    crate::sha256_file(path)
}

impl Proof {
    pub(super) fn prepared(id: &str) -> Self {
        let mut proof = Self {
            build_id: id.into(),
            final_boot: 0,
            steps: Vec::new(),
            tidy: Vec::new(),
            sha256: BTreeMap::new(),
        };
        // prepare_build returns only after the preconditions, builder files and first boot succeed.
        for step in [
            Step::Preconditions,
            Step::BalloonDecision,
            Step::BuildFiles,
            Step::FirstBoot,
        ] {
            proof.passed(step);
        }
        proof
    }

    pub(super) fn guest_configured(&mut self, media: bool, tidy: &[Value], final_boot: u32) {
        self.passed(Step::UpdatePolicy);
        self.passed(Step::RunnerBootstrap);
        self.record(
            Step::Balloon,
            if media { Outcome::Pass } else { Outcome::Inherited },
            None,
        );
        self.passed(Step::FastStartup);
        // DESIGN §16.1 allows tidy failures when recorded.
        let outcome = if tidy.iter().all(|row| row["exit_code"] == 0) {
            Outcome::Pass
        } else {
            Outcome::RecordedFailure
        };
        self.record(Step::Tidy, outcome, None);
        self.tidy = tidy.to_vec();
        self.final_boot = final_boot;
        self.record(Step::Restart, Outcome::Pass, Some(final_boot));
        self.record(Step::FinalUpdateVerification, Outcome::Pass, Some(final_boot));
    }

    fn record(&mut self, step: Step, outcome: Outcome, boot: Option<u32>) {
        self.steps.push(Check {
            step,
            outcome,
            build_id: self.build_id.clone(),
            boot,
        });
    }

    pub(super) fn passed(&mut self, step: Step) {
        self.record(step, Outcome::Pass, None);
    }

    pub(super) fn seal(mut self, root: &Path) -> io::Result<Value> {
        let evidence = root.join("evidence/build").join(&self.build_id);
        let base = root.join("bases").join(&self.build_id);
        for name in FILES.into_iter().chain(["base.json"]).chain(PAYLOAD) {
            let digest = match name {
                "base.json" => crate::sha256_file(base.join(name))?,
                name if PAYLOAD.contains(&name) => payload_digest(&base, name)?,
                name => crate::sha256_file(evidence.join(name))?,
            };
            self.sha256.insert(
                name.into(),
                FileProof {
                    build_id: self.build_id.clone(),
                    digest,
                },
            );
        }
        Ok(json!({"proof": self}))
    }
}

pub(super) fn publishable(root: &Path, ledger: &Ledger, id: &str) -> io::Result<Proof> {
    let invalid = |reason| refuse(format!("{id} {reason}"));
    if !base_id(id) {
        return Err(invalid("is not a live base"));
    }
    let base = ledger
        .get(&format!("base/{id}"))
        .filter(|entry| {
            entry["kind"] == "base"
                && entry["tool"] == "rounds"
                && matches!(entry["op"].as_str(), Some("created" | "published"))
        })
        .ok_or_else(|| invalid("is not a live recipe base"))?;
    let build = ledger
        .get(&format!("build/{id}"))
        .filter(|entry| {
            entry["kind"] == "build" && entry["tool"] == "rounds" && entry["op"] == "removed" && entry["keep"].is_null()
        })
        .ok_or_else(|| invalid("did not complete builder cleanup"))?;
    let proof: Proof = serde_json::from_value(build["proof"].clone())
        .map_err(|_| invalid("has no complete build proof; run a fresh qualified build"))?;
    let slot = root.join("slots/c00");
    let paths = build["paths"]
        .as_array()
        .ok_or_else(|| invalid("has no builder paths"))?;
    let media = paths.contains(&json!(slot.join("media")));
    if build["paths"] != json!(lifecycle::builder_paths(&slot, media)) {
        return Err(invalid("has incomplete or inconsistent builder paths"));
    }
    // The first boot is 1. Media installation adds one restart before the final restart.
    let final_boot = if media { 3 } else { 2 };
    let mut expected = Proof::prepared(id);
    expected.guest_configured(media, &proof.tidy, final_boot);
    for step in [Step::RunnerGate, Step::CleanShutdown, Step::BaseCopy, Step::Cleanup] {
        expected.passed(step);
    }
    if proof.build_id != id
        || proof.final_boot != final_boot
        || proof.steps != expected.steps
        || !valid_tidy(&proof.tidy)
    {
        return Err(invalid("has missing or inconsistent build steps"));
    }
    let evidence = root.join("evidence/build").join(id);
    let base_dir = root.join("bases").join(id);
    if base["path"] != json!(base_dir)
        || !ledger.get(&format!("evidence/build/{id}")).is_some_and(|entry| {
            entry["kind"] == "evidence" && entry["op"] == "created" && entry["path"] == json!(evidence)
        })
    {
        return Err(invalid("has inconsistent ledger paths"));
    }

    if proof.sha256.values().any(|file| file.build_id != id) {
        return Err(invalid("has file proof from another build"));
    }
    let digest = |name: &str| proof.sha256.get(name).map(|file| &file.digest);
    for name in PAYLOAD {
        let checked = (|| {
            let path = lifecycle::fixed_dir(root, &base_dir)?;
            if digest(name) != Some(&payload_digest(&path, name)?) {
                return Err(io::Error::other("SHA-256 mismatch"));
            }
            Ok(())
        })();
        checked.map_err(|error| refuse(format!("{id} invalid {name}: {error}")))?;
    }

    let checked = |dir: &Path, name: &str| -> io::Result<Vec<u8>> {
        (|| {
            let path = lifecycle::fixed_dir(root, dir)?.join(name);
            if !path.symlink_metadata()?.is_file() {
                return Err(io::Error::other("expected a regular file"));
            }
            let bytes = fs::read(&path)?;
            if bytes.is_empty() || digest(name) != Some(&crate::sha256(bytes.as_slice())?) {
                return Err(io::Error::other("empty file or SHA-256 mismatch"));
            }
            Ok(bytes)
        })()
        .map_err(|error| refuse(format!("{id} invalid {name}: {error}")))
    };
    let record: Record = serde_json::from_slice(&checked(&base_dir, "base.json")?)
        .map_err(|_| invalid("has invalid recipe base metadata"))?;
    let canonical = checked(&evidence, "recipe.json")?;
    let recipe = Recipe::parse_canonical(&record.recipe, &canonical)
        .map_err(|error| refuse(format!("{id} invalid recipe evidence: {error}")))?;
    let parent = format!("base/{}", recipe.parent());
    if record.id != id
        || record.tool != "rounds"
        || record.parent != recipe.parent()
        || base["parent"] != parent
        || build["parent"] != parent
        || build["recipe"] != record.recipe
        || build["recipe_sha256"] != record.recipe_sha256
        || digest("recipe.json") != Some(&record.recipe_sha256)
        || build["runner_input"] != format!("input/runner/{}", recipe.runner_tool_id())
    {
        return Err(invalid("has inconsistent recipe metadata"));
    }
    checked(&evidence, "qga.jsonl")?;
    let verification = checked(&evidence, "final-update.jsonl")?;
    let transcript =
        std::str::from_utf8(&verification).map_err(|_| invalid("has unreadable final Windows Update evidence"))?;
    for line in transcript.lines() {
        let row: Value =
            serde_json::from_str(line).map_err(|_| invalid("has unreadable final Windows Update evidence"))?;
        if row["build_id"] != id || row["boot"] != final_boot {
            return Err(invalid("has Windows Update evidence from a different build or boot"));
        }
    }
    checked(&evidence, "wuauserv-original.sddl")?;
    let gate: Value = serde_json::from_slice(&checked(&evidence, "runner-gate.json")?)
        .map_err(|_| invalid("has unreadable runner gate evidence"))?;
    if record.gate["result"] != "pass"
        || !gate["mismatches"].as_array().is_some_and(Vec::is_empty)
        || gate["pins"].as_array().is_none_or(Vec::is_empty)
        || record.gate["detail"]["pins"] != gate["pins"]
    {
        return Err(invalid("has inconsistent runner gate evidence"));
    }
    Ok(proof)
}

fn valid_tidy(tidy: &[Value]) -> bool {
    tidy.len() == TIDY.len()
        && tidy.iter().zip(TIDY).all(|(row, (program, args, _))| {
            row["program"] == program
                && row["args"] == json!(args)
                && (row["exit_code"].is_i64() || row["error"].is_string())
        })
}
