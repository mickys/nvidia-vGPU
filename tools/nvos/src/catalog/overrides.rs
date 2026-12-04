use super::{Api, Catalog, Row, parse};
use serde::Deserialize;
use serde_json::{Value, json};
use std::collections::{BTreeMap, BTreeSet};

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Document {
    schema: String,
    entries: Vec<Value>,
}

#[derive(Deserialize)]
#[serde(tag = "op", rename_all = "snake_case", deny_unknown_fields)]
enum Operation {
    Set {
        name: String,
        fields: BTreeMap<String, String>,
    },
    Add {
        row: Row,
        after: Value,
    },
    Move {
        name: String,
        after: Value,
    },
    Remove {
        name: String,
    },
    Scope {
        scope: String,
    },
}

impl Operation {
    fn key(&self) -> (&'static str, &str) {
        match self {
            Self::Set { name, .. } => ("set", name),
            Self::Add { row, .. } => ("add", &row[0]),
            Self::Move { name, .. } => ("move", name),
            Self::Remove { name } => ("remove", name),
            Self::Scope { .. } => ("scope", ""),
        }
    }

    fn perform(self, catalog: &mut Catalog, api: &str) -> Result<(), &'static str> {
        if let Self::Scope { scope } = self {
            if let Some(group) = catalog.get_mut(api) {
                if group.scope == scope {
                    return Err("stale");
                }
                group.scope = scope;
            } else {
                catalog.insert(
                    api.to_owned(),
                    Api {
                        scope,
                        ..Api::default()
                    },
                );
            }
            return Ok(());
        }
        let group = catalog.get_mut(api).ok_or("unknown-row")?;
        let row_index = |name: &str| group.rows.iter().position(|row| row[0] == name).ok_or("unknown-row");
        let anchor = |after: Value| match after {
            Value::Null => Ok(0),
            Value::String(name) => row_index(&name).map(|pos| pos + 1).map_err(|_| "unknown-anchor"),
            _ => Err("schema"),
        };
        match self {
            Self::Set { name, fields } => {
                let index = row_index(&name)?;
                let row = &mut group.rows[index];
                let keys = ["description", "status", "scope", "layer", "label", "url"];
                let edits: Vec<_> = fields
                    .into_iter()
                    .map(|(key, value)| {
                        keys.iter()
                            .position(|field| *field == key)
                            .map(|key| (key + 1, value))
                            .ok_or("schema")
                    })
                    .collect::<Result<_, _>>()?;
                if edits.is_empty() {
                    return Err("schema");
                }
                if edits.iter().any(|(index, value)| row[*index] == *value) {
                    return Err("stale");
                }
                for (index, value) in edits {
                    row[index] = value;
                }
            }
            Self::Add { row, after } => {
                if row_index(&row[0]).is_ok() {
                    return Err("exists");
                }
                group.rows.insert(anchor(after)?, row);
            }
            Self::Move { name, after } => {
                let index = row_index(&name)?;
                if after.as_str() == Some(&name) {
                    return Err("unknown-anchor");
                }
                let destination = anchor(after)?;
                let destination = destination - usize::from(index < destination);
                if index == destination {
                    return Err("stale");
                }
                let row = group.rows.remove(index);
                group.rows.insert(destination, row);
            }
            Self::Remove { name } => {
                group.rows.remove(row_index(&name)?);
            }
            Self::Scope { .. } => unreachable!(),
        }
        Ok(())
    }
}

fn entry(mut value: Value) -> Option<(String, Operation)> {
    let object = value.as_object_mut()?;
    let api = object.remove("api")?.as_str()?.to_owned();
    let card = object.remove("card")?;
    let reason = object.remove("reason")?;
    let reason = reason.as_str()?;
    if !(card.is_i64() || card.is_u64())
        || reason.trim().is_empty()
        || reason.contains(['\n', '\r'])
        || reason.chars().count() > 500
    {
        return None;
    }
    Some((api, serde_json::from_value(value).ok()?))
}

pub(super) fn apply(catalog: &mut Catalog, bytes: &[u8], summary: &mut Value) -> Vec<Value> {
    let document = match parse::<Document>(bytes) {
        Ok(document) if document.schema == "nvos.catalog-overrides/1" => document,
        Ok(_) => return vec![json!({"entry":null,"kind":"schema","detail":"Unknown overrides schema"})],
        Err(error) => return vec![json!({"entry":null,"kind":"schema","detail":error.to_string()})],
    };
    summary["entries"] = json!(document.entries.len());
    let mut counts = BTreeMap::<_, usize>::new();
    let mut errors = Vec::new();
    let mut seen = BTreeSet::new();
    let mut applied = BTreeMap::new();
    for (index, raw) in document.entries.into_iter().enumerate() {
        let Some((api, operation)) = entry(raw) else {
            errors.push(json!({"entry":index,"kind":"schema","detail":"Invalid override entry"}));
            continue;
        };
        let (op, name) = operation.key();
        let name = name.to_owned();
        *counts.entry(op).or_default() += 1;
        if !seen.insert((api.clone(), name.clone(), op)) {
            errors.push(json!({"entry":index,"kind":"duplicate","detail":format!("{op} {api} / {name}")}));
            continue;
        }
        if let Err(kind) = operation.perform(catalog, &api) {
            errors.push(json!({"entry":index,"kind":kind,"detail":format!("{op} {api} / {name}")}));
            continue;
        }
        let superseded: &[_] = match op {
            "remove" => &["add", "set", "move"],
            "add" => &["remove"],
            _ => &[],
        };
        for previous in superseded {
            if let Some(previous_entry) = applied.get(&(api.clone(), name.clone(), *previous)) {
                errors.push(json!({"entry":previous_entry,"kind":"superseded","detail":format!("{previous} {api} / {name} superseded by entry {index}")}));
            }
        }
        applied.insert((api, name, op), index);
    }
    for (op, count) in counts {
        summary[op] = json!(count);
    }
    catalog.retain(|_, group| !group.rows.is_empty());
    errors
}
