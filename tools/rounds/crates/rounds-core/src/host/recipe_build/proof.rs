//! The build's final ledger row attests to the completed sequence and binds
//! the evidence bytes to this base. Publication runs under the same ledger lock.

use super::{TIDY, lifecycle, refuse};
use crate::base::{Record, base_id, recipe::Recipe};
use crate::host::Ledger;
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::collections::BTreeMap;
use std::fs;
use std::io;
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
}

#[derive(Serialize, Deserialize)]
pub(super) struct Proof {
    steps: Vec<Check>,
    tidy: Vec<Value>,
    sha256: BTreeMap<String, String>,
}

const FILES: [&str; 5] = [
    "recipe.json",
    "qga.jsonl",
    "wuauserv-original.sddl",
    "final-update.jsonl",
    "runner-gate.json",
];

impl Proof {
    pub(super) fn prepared() -> Self {
        let mut proof = Self {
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

    pub(super) fn guest_configured(&mut self, media: bool, tidy: &[Value]) {
        self.passed(Step::UpdatePolicy);
        self.passed(Step::RunnerBootstrap);
        self.steps.push(Check {
            step: Step::Balloon,
            outcome: if media { Outcome::Pass } else { Outcome::Inherited },
        });
        self.passed(Step::FastStartup);
        self.steps.push(Check {
            step: Step::Tidy,
            outcome: if tidy.iter().all(|row| row["exit_code"] == 0) {
                Outcome::Pass
            } else {
                // DESIGN §16.1 allows tidy failures when recorded.
                Outcome::RecordedFailure
            },
        });
        self.tidy = tidy.to_vec();
        self.passed(Step::Restart);
        self.passed(Step::FinalUpdateVerification);
    }

    pub(super) fn passed(&mut self, step: Step) {
        self.steps.push(Check {
            step,
            outcome: Outcome::Pass,
        });
    }

    pub(super) fn seal(mut self, root: &Path, id: &str) -> io::Result<Value> {
        let dir = root.join("evidence/build").join(id);
        for name in FILES {
            self.sha256.insert(name.into(), crate::sha256_file(dir.join(name))?);
        }
        self.sha256.insert(
            "base.json".into(),
            crate::sha256_file(root.join("bases").join(id).join("base.json"))?,
        );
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
    let proof: Proof =
        serde_json::from_value(build["proof"].clone()).map_err(|_| invalid("has no complete build proof"))?;
    let slot = root.join("slots/c00");
    let paths = build["paths"]
        .as_array()
        .ok_or_else(|| invalid("has no builder paths"))?;
    let media = paths.contains(&json!(slot.join("media")));
    let mut expected = Proof::prepared();
    expected.guest_configured(media, &proof.tidy);
    for step in [Step::RunnerGate, Step::CleanShutdown, Step::BaseCopy, Step::Cleanup] {
        expected.passed(step);
    }
    if proof.steps != expected.steps || !valid_tidy(&proof.tidy) {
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

    let checked = |dir: &Path, name: &str| -> io::Result<Vec<u8>> {
        (|| {
            let path = lifecycle::fixed_dir(root, dir)?.join(name);
            if !path.symlink_metadata()?.is_file() {
                return Err(io::Error::other("expected a regular file"));
            }
            let bytes = fs::read(&path)?;
            if bytes.is_empty() || proof.sha256.get(name) != Some(&crate::sha256(bytes.as_slice())?) {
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
        || proof.sha256.get("recipe.json") != Some(&record.recipe_sha256)
        || build["runner_input"] != format!("input/runner/{}", recipe.runner_tool_id())
    {
        return Err(invalid("has inconsistent recipe metadata"));
    }
    checked(&evidence, "qga.jsonl")?;
    checked(&evidence, "final-update.jsonl")?;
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
