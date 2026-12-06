use std::collections::{BTreeMap, BTreeSet};
use std::path::Path;

use rounds_core::sha256_file;
use rounds_core::state::State;
use rounds_core::work::{Error, git};
use serde::Serialize;
use toml::{Table, Value};

use crate::local::{error, json_output};

const LEDGER: &str = "tools/rounds/migration.toml";
const SCRIPT_KINDS: &[&str] = &["py", "ps1", "sh", "cmd"];

#[derive(Serialize)]
struct Failure<'a> {
    check: &'static str,
    path: &'a str,
    detail: String,
}

fn blob(repo: &Path, tree: &str, path: &str) -> Result<Vec<u8>, Error> {
    git(repo, ["cat-file", "blob", &format!("{tree}:{path}")])
}

pub fn resolve(repo: &Path, reference: &str) -> Result<String, Error> {
    let candidate = git(
        repo,
        [
            "rev-parse",
            "--verify",
            "--end-of-options",
            &format!("{reference}^{{tree}}"),
        ],
    )
    .map_err(|err| {
        if matches!(
            err.detail,
            Some(rounds_core::work::ErrorDetail::External { timeout_s: Some(_), .. })
        ) {
            err
        } else {
            error(2, format!("unknown tree {reference}"))
        }
    })?;
    Ok(String::from_utf8_lossy(&candidate).trim().to_owned())
}

fn files(repo: &Path, tree: &str) -> Result<BTreeSet<String>, Error> {
    let listing = git(repo, ["ls-tree", "-r", "-z", "--name-only", tree])?;
    Ok(listing
        .split(|byte| *byte == 0)
        .filter(|path| !path.is_empty())
        .map(|path| String::from_utf8_lossy(path).into_owned())
        .collect())
}

pub fn list(repo: &Path, tree: &str, open: bool, json: bool) -> Result<String, Error> {
    let bytes = blob(repo, tree, LEDGER)?;
    let ledger = parse_ledger(&bytes).ok_or_else(|| error(2, "invalid ledger TOML"))?;
    let mut rows = Vec::new();
    for key in ["script", "untracked_helper"] {
        let Some(entries) = ledger.get(key) else {
            continue;
        };
        let entries = entries
            .as_array()
            .ok_or_else(|| error(2, format!("{key} must be an array")))?;
        for entry in entries {
            let row = entry.as_table().ok_or_else(|| error(2, format!("invalid {key} row")))?;
            if !open || row.get("status").and_then(Value::as_str) == Some("open") {
                rows.push(row);
            }
        }
    }
    if json {
        #[derive(Serialize)]
        struct MigrationList<'a> {
            schema: &'static str,
            rows: Vec<&'a Table>,
            exit_code: u8,
        }
        json_output(&MigrationList {
            schema: "rounds.migration-list/1",
            rows,
            exit_code: 0,
        })
    } else {
        Ok(rows
            .iter()
            .map(|row| {
                let text = |key| row.get(key).and_then(Value::as_str).unwrap_or_default();
                format!("{} {}\n", text("status"), text("path"))
            })
            .collect())
    }
}

fn parse_ledger(bytes: &[u8]) -> Option<Table> {
    std::str::from_utf8(bytes).ok()?.parse().ok()
}

pub fn execute(state: &State, repo: &Path, tree: &str, cutover: bool, json: bool) -> Result<(String, u8), Error> {
    let invalid = |detail| {
        finish(
            vec![Failure {
                check: "ledger",
                path: LEDGER,
                detail,
            }],
            json,
        )
    };
    let paths = files(repo, tree)?;
    if !paths.contains(LEDGER) {
        return invalid("ledger missing".into());
    }
    let bytes = blob(repo, tree, LEDGER)?;
    let ledger = match parse_ledger(&bytes) {
        Some(table) => table,
        None => return invalid("invalid ledger TOML".into()),
    };
    let Some(header) = ledger.get("ledger").and_then(Value::as_table) else {
        return invalid("missing [ledger]".into());
    };
    if !header.keys().map(String::as_str).eq(["schema", "generated_from"])
        || header["schema"].as_integer() != Some(1)
        || ledger
            .keys()
            .any(|key| !matches!(key.as_str(), "ledger" | "script" | "untracked_helper"))
    {
        return invalid("invalid header or top-level keys".into());
    }
    let Some(origin) = header["generated_from"].as_str().filter(|value| hex(value, 40)) else {
        return invalid("invalid generated_from".into());
    };
    if !git(repo, ["cat-file", "-t", origin]).is_ok_and(|kind| kind == b"commit\n") {
        return invalid("generated_from does not name a commit in the mirror".into());
    }
    let origin_paths = files(repo, origin)?;
    let mut scripts = BTreeMap::new();
    for path in &origin_paths {
        if SCRIPT_KINDS.contains(&extension(path)) {
            let bytes = blob(repo, origin, path)?;
            scripts.insert(path.as_str(), bytes.iter().filter(|byte| **byte == b'\n').count());
        }
    }
    let mut targets = BTreeSet::new();
    for path in &paths {
        if path == "windrivers2/Makefile" || path.starts_with("windrivers2/mk/") {
            let bytes = blob(repo, tree, path)?;
            targets.extend(make_targets(&String::from_utf8_lossy(&bytes)));
        }
    }

    let mut failures = Vec::new();
    for (key, helper) in [("script", false), ("untracked_helper", true)] {
        let rows = match ledger.get(key) {
            Some(Value::Array(rows)) => rows.as_slice(),
            None => &[],
            _ => {
                failures.push(Failure {
                    check: "ledger",
                    path: LEDGER,
                    detail: format!("{key} must be an array"),
                });
                continue;
            }
        };
        let mut previous = None;
        for row in rows {
            let Some(row) = row.as_table() else {
                failures.push(Failure {
                    check: "row",
                    path: LEDGER,
                    detail: format!("invalid {key} row"),
                });
                continue;
            };
            let path = row.get("path").and_then(Value::as_str).unwrap_or_default();
            let mut fail = |check, detail: &str| {
                failures.push(Failure {
                    check,
                    path,
                    detail: detail.into(),
                })
            };
            if previous.is_some_and(|last| last >= path) {
                fail("order", "duplicate or out-of-order path");
            }
            previous = Some(path);
            let text = |name| row.get(name).and_then(Value::as_str).unwrap_or_default();
            let kind = text("kind");
            let destination = text("dest_kind");
            let status = text("status");
            let obsolete = destination == "obsolete";
            let verified = matches!(status, "verified" | "removed");
            if !ordered_keys(row, helper, obsolete, verified) {
                fail("keys", "invalid key sequence");
            }
            if path.is_empty()
                || text("purpose").is_empty()
                || text("dest_detail").is_empty()
                || !matches!(
                    destination,
                    "tool-command" | "c-test" | "collector" | "guest-runner" | "nvos" | "obsolete"
                )
                || !matches!(status, "open" | "ported" | "verified" | "removed")
                || !text("owner_card")
                    .strip_prefix("PT-")
                    .is_some_and(|id| id.len() == 2 && id.bytes().all(|b| b.is_ascii_digit()))
                || obsolete == text("reason").trim().is_empty()
                || verified == text("evidence").trim().is_empty()
            {
                fail("row", "invalid field value");
            }
            if cutover && (!verified || (path.starts_with("/usr/") && !text("evidence").contains("PT-18"))) {
                fail("cutover", "unresolved row or unverified deployment");
            }
            let valid_callers = row.get("callers").and_then(Value::as_array).is_some_and(|callers| {
                callers.iter().all(|value| {
                    let Some((prefix, subject)) = value.as_str().and_then(|s| s.split_once(':')) else {
                        return false;
                    };
                    !subject.is_empty()
                        && match prefix {
                            "make" => !obsolete && !subject.starts_with('.') && targets.contains(subject),
                            "import" | "script" => !obsolete,
                            "doc" | "brief" | "test" => true,
                            _ => false,
                        }
                })
            });
            if !valid_callers {
                fail("callers", "invalid caller or missing make rule");
            }

            let lines = row
                .get("lines")
                .and_then(Value::as_integer)
                .and_then(|n| usize::try_from(n).ok());
            if helper {
                let preserved = text("preserved");
                let digest = text("sha256");
                let basename = Path::new(path).file_name();
                // The ledger records W/tmp/migration-helpers/<sha256>/<basename> with the
                // owner's absolute W. The copy is read below the gated root's tmp/, so a
                // private gate site or a rehearsal root (4.0) checks its own copy.
                let tail = basename.map(|name| Path::new("migration-helpers").join(digest).join(name));
                let expected = tail.as_ref().map(|tail| state.tmp().join(tail));
                let recorded = tail.as_ref().is_some_and(|tail| {
                    Path::new(preserved).is_absolute() && Path::new(preserved).ends_with(Path::new("tmp").join(tail))
                });
                if (!path.starts_with('/') && !path.starts_with("tmp/"))
                    || Path::new(path)
                        .components()
                        .any(|part| matches!(part, std::path::Component::ParentDir))
                    || !hex(digest, 64)
                    || !recorded
                    || !expected
                        .as_deref()
                        .is_some_and(|copy| sha256_file(copy).is_ok_and(|actual| actual == digest))
                {
                    fail("preserved", "invalid helper path or missing or modified preserved copy");
                }
                let expected_kind = if extension(path).is_empty()
                    && Path::new(preserved).file_name() == basename
                    && recorded
                    && hex(digest, 64)
                {
                    std::fs::read_to_string(expected.as_deref().unwrap())
                        .ok()
                        .and_then(|text| {
                            let (_, interpreter) = text.lines().next()?.split_once("#!")?;
                            interpreter
                                .split_ascii_whitespace()
                                .last()
                                .filter(|name| {
                                    name.ends_with("/sh") || name.ends_with("/bash") || matches!(*name, "sh" | "bash")
                                })
                                .map(|_| "sh")
                        })
                        .unwrap_or_default()
                } else {
                    extension(path)
                };
                if lines.is_none() || !(SCRIPT_KINDS.contains(&kind) || kind == "mk") || kind != expected_kind {
                    fail("helper", "invalid kind or lines");
                }
            } else {
                let expected_lines = scripts.remove(path);
                if expected_lines.is_none() || lines != expected_lines || extension(path) != kind {
                    fail(
                        "inventory",
                        "script absent from generated_from or kind/line count differs",
                    );
                }
                if status != "removed" && !paths.contains(path) {
                    fail("inventory", "script absent from checked tree");
                }
            }
        }
    }
    failures.extend(scripts.into_keys().map(|path| Failure {
        check: "inventory",
        path,
        detail: "tracked script missing from ledger".into(),
    }));
    finish(failures, json)
}

fn finish(failures: Vec<Failure<'_>>, json: bool) -> Result<(String, u8), Error> {
    let code = u8::from(!failures.is_empty());
    let output = if json {
        #[derive(Serialize)]
        struct Report<'a> {
            schema: &'static str,
            failures: Vec<Failure<'a>>,
            exit_code: u8,
        }
        json_output(&Report {
            schema: "rounds.migration-check/1",
            failures,
            exit_code: code,
        })?
    } else if failures.is_empty() {
        "Migration ledger passed\n".into()
    } else {
        failures
            .into_iter()
            .map(|row| format!("{} {} — {}\n", row.check, row.path, row.detail))
            .collect()
    };
    Ok((output, code))
}

fn extension(path: &str) -> &str {
    Path::new(path)
        .extension()
        .and_then(|part| part.to_str())
        .unwrap_or_default()
}

fn hex(value: &str, len: usize) -> bool {
    value.len() == len && value.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

fn ordered_keys(row: &Table, helper: bool, obsolete: bool, verified: bool) -> bool {
    let mut keys = vec![
        "path",
        "kind",
        "lines",
        "purpose",
        "callers",
        "dest_kind",
        "dest_detail",
        "owner_card",
        "status",
    ];
    if helper {
        keys.extend(["sha256", "preserved"]);
    }
    if obsolete {
        keys.push("reason");
    }
    if verified {
        keys.push("evidence");
    }
    row.keys().map(String::as_str).eq(keys)
}

fn make_targets(text: &str) -> BTreeSet<String> {
    let joined = text.replace("\\\n", " ");
    joined
        .lines()
        .filter(|line| !line.starts_with('\t'))
        .filter_map(|line| {
            let (targets, rest) = line.split('#').next()?.split_once(':')?;
            (!targets.contains('=') && !rest.starts_with('=') && !rest.starts_with(":=")).then_some(targets)
        })
        .flat_map(str::split_ascii_whitespace)
        .filter(|target| !target.starts_with('.'))
        .map(str::to_owned)
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn migration_reads_preserved_helper_under_rehearsal_root() {
        let root = std::env::temp_dir().join(format!("rounds-migration-rehearsal-{}", std::process::id()));
        let repo = root.join("src");
        std::fs::create_dir_all(repo.join("tools/rounds")).unwrap();
        git(&repo, ["init", "-q"]).unwrap();
        git(
            &repo,
            [
                "-c",
                "user.name=Test",
                "-c",
                "user.email=test@example.com",
                "commit",
                "-qm",
                "origin",
                "--allow-empty",
            ],
        )
        .unwrap();
        let origin = String::from_utf8(git(&repo, ["rev-parse", "HEAD"]).unwrap()).unwrap();
        let helper: &[u8] = b"#!/bin/bash\n";
        let digest = rounds_core::sha256(helper).unwrap();
        let copy = root.join(format!("tmp/migration-helpers/{digest}/windres"));
        std::fs::create_dir_all(copy.parent().unwrap()).unwrap();
        std::fs::write(&copy, helper).unwrap();
        std::fs::write(
            repo.join(LEDGER),
            format!(
                r#"
[ledger]
schema = 1
generated_from = "{}"

[[untracked_helper]]
path = "tmp/host/windres"
kind = "sh"
lines = 1
purpose = "rehearsal fixture"
callers = []
dest_kind = "tool-command"
dest_detail = "windres"
owner_card = "PT-07"
status = "open"
sha256 = "{digest}"
preserved = "/original-workspace/tmp/migration-helpers/{digest}/windres"
"#,
                origin.trim()
            ),
        )
        .unwrap();
        git(&repo, ["add", LEDGER]).unwrap();
        let tree = String::from_utf8(git(&repo, ["write-tree"]).unwrap()).unwrap();
        let state = State::open(&root).unwrap();
        let result = execute(&state, &repo, tree.trim(), false, false).unwrap();
        std::fs::remove_dir_all(&root).unwrap();
        assert_eq!(result.1, 0, "{}", result.0);
    }

    #[test]
    fn ledger_keys_must_follow_written_order() {
        let row: Table = "kind='sh'\npath='test.sh'\nlines=1\npurpose='test'\ncallers=[]\ndest_kind='c-test'\ndest_detail='test'\nowner_card='PT-12'\nstatus='open'".parse().unwrap();
        assert!(!ordered_keys(&row, false, false, false));
    }

    #[test]
    fn special_targets_and_assignments_are_not_make_callers() {
        let targets = make_targets(".PHONY: test\n$(BUILD)/%-version.rc: input\nFOO := x\nfirst \\\n second: foo\n");
        assert_eq!(
            targets,
            ["$(BUILD)/%-version.rc", "first", "second"].map(str::to_owned).into()
        );
    }
}
