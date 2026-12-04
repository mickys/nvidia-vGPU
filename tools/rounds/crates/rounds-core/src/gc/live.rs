//! On-disk providers for the ledger retention planner.

use super::*;
use crate::handoff;
use serde::Deserialize;

#[derive(Deserialize)]
struct ArtifactPin {
    schema: String,
    key: String,
    tree: String,
    toolchain: String,
}

fn artifacts(state: &State, inventory: &Inventory) -> io::Result<Vec<(String, Option<ArtifactPin>)>> {
    inventory
        .latest
        .values()
        .filter(|entry| entry.kind == "artifact" && entry.op == Op::Created)
        .map(|entry| {
            let path = checked_path(state, entry)?;
            let manifest = read_json::<ArtifactPin>(&state.path(path.join("manifest.json"))?)?.filter(|manifest| {
                manifest.schema == "rounds.artifact/1" && manifest.key == entry.id && digest(&manifest.toolchain)
            });
            Ok((entry.id.clone(), manifest))
        })
        .collect()
}

pub(super) fn manifest_toolchains(
    state: &State,
    inventory: &Inventory,
) -> io::Result<Option<BTreeMap<String, String>>> {
    Ok(artifacts(state, inventory)?
        .into_iter()
        .map(|(key, manifest)| manifest.map(|manifest| (key, manifest.toolchain)))
        .collect())
}

pub(super) fn artifact_toolchains(objects: Option<&Objects>, removing: &BTreeSet<&str>) -> Option<BTreeSet<String>> {
    let objects = objects?;
    if objects.incomplete_manifests {
        return None;
    }
    Some(
        objects
            .artifact_toolchains
            .iter()
            .filter(|(key, _)| !removing.contains(key.as_str()))
            .map(|(_, toolchain)| toolchain.clone())
            .collect(),
    )
}

pub(super) fn configured_toolchains(state: &State, path: &Path) -> io::Result<Option<BTreeSet<String>>> {
    #[derive(Deserialize)]
    struct Config {
        toolchain: Option<Toolchains>,
    }
    #[derive(Deserialize)]
    struct Toolchains {
        driver: String,
        rust: String,
    }
    let source = match fs::read_to_string(path) {
        Ok(source) => source,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(error) => return Err(error),
    };
    let config: Config = toml::from_str(&source).map_err(io::Error::other)?;
    let Some(config) = config.toolchain else {
        return Ok(None);
    };
    if !digest(&config.driver) {
        return Ok(None);
    }
    let mut pins = BTreeSet::from([config.driver]);
    if digest(&config.rust) {
        pins.insert(config.rust);
    } else if config
        .rust
        .strip_prefix("rust-")
        .is_some_and(|version| !version.is_empty() && version.bytes().all(|byte| byte.is_ascii_digit() || byte == b'.'))
    {
        let path = state.path(format!("toolchain/{}/MANIFEST.sha256", config.rust))?;
        match fs::read_to_string(path) {
            Ok(source) if digest(source.trim()) => {
                pins.insert(source.trim().into());
            }
            Ok(_) => return Ok(None),
            Err(error) if error.kind() == io::ErrorKind::NotFound => {}
            Err(error) => return Err(error),
        }
    } else {
        return Ok(None);
    }
    Ok(Some(pins))
}

pub(super) fn objects(state: &State, inventory: &Inventory, main: Option<&str>) -> io::Result<Objects> {
    let inputs = open_inputs(state, true)?;
    let mut objects = Objects {
        // Until job records carry capture keys, a live or queued native run
        // can be using any capture, including one it has yet to bind.
        hold_captures: ["jobs", "state/queue"].into_iter().try_fold(false, |hold, dir| {
            let directory = state.path(dir)?;
            if directory.try_exists()? {
                for entry in fs::read_dir(directory)? {
                    let entry = entry?;
                    let name = entry.file_name();
                    let name = name.to_string_lossy();
                    if job::job_id_kind(name.trim_end_matches(".json")) == Some("run") {
                        return Ok::<_, io::Error>(true);
                    }
                }
            }
            Ok(hold)
        })?,
        ..Objects::default()
    };
    for (key, manifest) in artifacts(state, inventory)? {
        let Some(manifest) = manifest else {
            objects.incomplete_manifests = true;
            objects.main_artifacts.insert(key);
            continue;
        };
        if main.is_none_or(|tree| tree == manifest.tree)
            || inputs.iter().any(|inputs| {
                inputs.as_ref().is_none_or(|inputs| {
                    inputs.tree == manifest.tree || inputs.base_tree.as_deref() == Some(&manifest.tree)
                })
            })
        {
            objects.main_artifacts.insert(key.clone());
        }
        objects.artifact_toolchains.insert(key, manifest.toolchain);
    }

    for entry in inventory
        .latest
        .values()
        .filter(|entry| entry.kind == "run" && entry.op == Op::Created)
    {
        let path = run_path(state, entry)?;
        let Some(result) = read_json::<Document>(&state.path(path.join("result.json"))?)? else {
            objects.unknown_artifact_runs.insert(entry.id.clone());
            objects.unknown_capture_runs.insert(entry.id.clone());
            continue;
        };
        if result.job_id != entry.id || job::job_id_kind(&entry.id) != Some(result.kind.as_str()) {
            return Err(invalid("GC result does not match ledger run"));
        }
        let keys = objects.artifacts_by_run.entry(entry.id.clone()).or_default();
        match result.kind.as_str() {
            "build" => {
                let build = result
                    .block
                    .get("build")
                    .ok_or_else(|| invalid("missing build result block"))?;
                // Recovery can finish a build before it has populated its result block.
                if result.status != crate::result::Status::Infra || build.as_object().is_none_or(|b| !b.is_empty()) {
                    let build: crate::result::BuildBlock = serde_json::from_value(build.clone())?;
                    if let Some(artifact) = build.artifact {
                        if !artifact.reused
                            && result.schema == "rounds.result/1"
                            && let Some(package) = inventory.latest.get(&("artifact".into(), artifact.key.clone()))
                            && package.op == Op::Created
                        {
                            let path = checked_path(state, package)?;
                            if path.try_exists()?
                                && !state
                                    .path(path.join(crate::artifact::BuildProvenance::FILE))?
                                    .try_exists()?
                            {
                                objects
                                    .legacy_artifacts_by_original_run
                                    .insert(entry.id.clone(), artifact.key.clone());
                            }
                        }
                        keys.insert(artifact.key);
                    }
                    keys.extend(build.compare.into_iter().flatten().map(|side| side.base_key));
                }
            }
            "run" => {
                let run = result.run_block()?;
                let captures = objects.captures_by_run.entry(entry.id.clone()).or_default();
                captures.extend(run.tests.into_iter().filter_map(|test| test.reference.capture_key));
                if result.binding.is_some() {
                    let binding = result.binding_block()?;
                    keys.insert(binding.artifact_key.clone());
                    captures.extend(binding.reference_capture_keys);
                    if run.snapshot.is_some() {
                        objects.artifacts_by_live_snapshot.insert(binding.artifact_key);
                    }
                }
                // A retained result is the only durable local evidence of its
                // snapshot association until PT-25 exposes a host inventory.
                if run.snapshot.is_some() {
                    objects.snapshot_runs.insert(entry.id.clone());
                    if result.binding.is_none() {
                        objects.unknown_artifact_runs.insert(entry.id.clone());
                    }
                }
            }
            _ => {}
        }
        if let Some(record) = read_json::<JobRecord>(&state.path(path.join("logs/job.json"))?)? {
            keys.extend(record.artifact_keys.into_iter().flatten());
        }
    }
    Ok(objects)
}

pub(super) fn queue_holds_tree(state: &State, tree: &str) -> io::Result<bool> {
    let inventory = Inventory::read(state)?;
    Ok(handoff::live_queue_entries(state)?.iter().any(|entry| {
        entry.tree == tree
            && inventory
                .queue_seq(entry)
                .is_none_or(|seq| seq > inventory.boundaries.get(&entry.card).copied().unwrap_or(0))
    }))
}

pub(super) fn clean_work(state: &State) -> io::Result<BTreeSet<u64>> {
    let mut clean = BTreeSet::new();
    for entry in Inventory::read(state)?
        .latest
        .into_values()
        .filter(|entry| entry.kind == "work" && entry.op == Op::Created)
    {
        if crate::work::gc_clean(state, &entry) {
            clean.insert(entry.seq);
        }
    }
    Ok(clean)
}

pub(super) fn finish_work(state: &State, removals: &mut [Removal]) -> io::Result<()> {
    for removal in removals.iter_mut().filter(|removal| removal.entry.kind == "work") {
        let entry = &mut removal.entry;
        let path = crate::work::reservation_path(state, &entry.id)?;
        let _reservation = match state.lock_existing_path(&path) {
            Ok(lock) => lock,
            Err(error) if matches!(error.kind(), io::ErrorKind::NotFound | io::ErrorKind::TimedOut) => continue,
            Err(error) => return Err(error),
        };
        if crate::work::gc_clean(state, entry) {
            remove_path(state, entry)?;
            if entry.op == Op::Removed {
                state.remove(&path)?;
            }
        }
    }
    Ok(())
}
