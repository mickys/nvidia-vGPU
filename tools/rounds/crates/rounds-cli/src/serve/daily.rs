use crate::local::{BuildSettings, error, scheduled_build_request};
use rounds_core::queue;
use rounds_core::result::{Caller, Role};
use rounds_core::state::State;
use rounds_core::work::Error;
use serde::Deserialize;
use std::collections::BTreeSet;
use std::ffi::OsString;
use std::fs;
use std::io;
use std::time::{Duration, SystemTime};

#[derive(Deserialize)]
struct Entry {
    name: String,
    at_utc: String,
    argv: Vec<String>,
}

impl Entry {
    fn offset(&self) -> Option<u64> {
        let bytes = self.at_utc.as_bytes();
        let [h1, h2, b':', m1, m2] = *bytes else {
            return None;
        };
        if ![h1, h2, m1, m2].iter().all(u8::is_ascii_digit) {
            return None;
        }
        let hour = u64::from((h1 - b'0') * 10 + h2 - b'0');
        let minute = u64::from((m1 - b'0') * 10 + m2 - b'0');
        (hour < 24 && minute < 60).then_some(hour * 3600 + minute * 60)
    }
}

pub(super) struct Daily {
    entries: Vec<(Entry, u64)>,
    pub(super) build: BuildSettings,
}

impl Daily {
    pub(super) fn installed() -> Result<Option<Self>, Error> {
        let rounds = std::env::current_exe()?.canonicalize()?;
        if crate::local::installed_root(&rounds).is_none() {
            return Ok(None);
        }
        let config: toml::Value = toml::from_str(&fs::read_to_string(
            rounds.with_file_name("config").join("rounds.toml"),
        )?)
        .map_err(|err: toml::de::Error| error(2, err.to_string()))?;
        let entries = Self::build_entries(&config)?;
        if entries.is_empty() {
            return Ok(None);
        }
        Ok(Some(Self {
            entries,
            build: BuildSettings::load(rounds, &config)?,
        }))
    }

    fn build_entries(config: &toml::Value) -> Result<Vec<(Entry, u64)>, Error> {
        #[derive(Deserialize)]
        struct Schedule {
            #[serde(default)]
            schedule: Vec<Entry>,
        }
        let parsed: Schedule = config
            .clone()
            .try_into()
            .map_err(|err: toml::de::Error| error(2, err.to_string()))?;
        let mut entries = Vec::new();
        let mut names = BTreeSet::new();
        for entry in parsed.schedule {
            let Some(offset) = entry.offset() else {
                return Err(error(2, format!("invalid UTC time for schedule {}", entry.name)));
            };
            if entry.name.is_empty() || !names.insert(entry.name.clone()) || entry.argv.is_empty() {
                return Err(error(2, format!("invalid or duplicate schedule {}", entry.name)));
            }
            if entry.argv[0] == "build" {
                entries.push((entry, offset));
            }
        }
        Ok(entries)
    }

    pub(super) fn tick(&self, state: &State, now: SystemTime) {
        let config = self.build.config();
        let caller = Caller {
            role: Role::Coordinator,
            agent: "rounds".into(),
            card: None,
        };
        for (entry, offset) in &self.entries {
            let submitted =
                queue::submit_scheduled_build(state, &entry.name, now, Duration::from_secs(*offset), |id| {
                    let args: Vec<_> = entry.argv.iter().map(OsString::from).collect();
                    let request = scheduled_build_request(&args).map_err(|err| io::Error::other(err.reason))?;
                    rounds_core::build::prepare_scheduled(state, &caller, &config, &request, id)
                        .map_err(|err| io::Error::other(err.reason))
                });
            let audited =
                submitted.and_then(|id| id.map_or(Ok(()), |id| state.audit(&caller, Some(&id), &entry.argv, 7)));
            if let Err(err) = audited {
                eprintln!("schedule {}: {err}", entry.name);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn deployed_repro_schedule_supplies_utc_time_and_build_arguments() {
        let config = toml::from_str(include_str!("../../../../config/rounds.toml")).unwrap();
        let entries = Daily::build_entries(&config).unwrap();
        let [(entry, offset)] = entries.as_slice() else {
            panic!("expected one scheduled build");
        };
        assert_eq!(entry.name, "repro-main-default");
        assert_eq!(*offset, 3 * 3600);
        let args: Vec<OsString> = entry.argv.iter().map(OsString::from).collect();
        let request = scheduled_build_request(&args).unwrap();
        assert_eq!(request.tree, "main");
        assert_eq!(request.profile, "default");
        assert!(request.verify_repro);
    }
}
