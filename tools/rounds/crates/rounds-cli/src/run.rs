use crate::local::error;
use rounds_core::result::{Caller, Role};
use rounds_core::state::State;
use rounds_core::work::{Error, parse_card};
use std::collections::BTreeSet;
use std::ffi::OsString;

/// Validate command syntax even on an offline installation. The deployment
/// adapter is required before we can resolve a tree or submit a slot job.
pub(super) fn execute(state: &State, caller: &Caller, args: &[OsString]) -> Result<String, Error> {
    let bad = || error(64, "invalid run arguments");
    let args: Vec<_> = args
        .iter()
        .map(|arg| arg.to_str().ok_or_else(bad))
        .collect::<Result<_, _>>()?;
    let (batch, mut options) = match args.as_slice() {
        ["--batch", refs @ ..] => {
            let count = refs
                .iter()
                .take_while(|arg| !arg.starts_with('-') && !arg.is_empty())
                .count();
            if count < 2 {
                return Err(bad());
            }
            (true, &refs[count..])
        }
        [tree, tail @ ..] if !tree.starts_with('-') && !tree.is_empty() => (false, tail),
        _ => return Err(bad()),
    };
    let mut seen = BTreeSet::new();
    while let [flag, tail @ ..] = options {
        if !seen.insert(*flag) {
            return Err(bad());
        }
        options = match (*flag, tail) {
            ("--no-wait", _) => tail,
            ("--priority", [value, rest @ ..]) if value.parse::<u8>().is_ok_and(|value| value <= 9) => rest,
            ("--cold" | "--no-post", _) if !batch => tail,
            ("--tests", [value, rest @ ..])
                if !batch && value.split(',').all(|name| !name.is_empty() && !name.starts_with('-')) =>
            {
                rest
            }
            ("--card", [value, rest @ ..]) if !batch && parse_card(value).is_some() => rest,
            ("--slot", ["c01" | "c02" | "c03" | "c04", rest @ ..]) if !batch => rest,
            ("--profile", [value, rest @ ..]) if !batch && !value.is_empty() && !value.starts_with('-') => rest,
            _ => return Err(bad()),
        };
    }
    if !batch && seen.contains("--card") == seen.contains("--tests") {
        return Err(bad());
    }
    if caller.role == Role::Publisher {
        return Err(error(2, "role publisher may not call run"));
    }
    if !matches!(caller.role, Role::Coordinator | Role::Owner)
        && (seen.contains("--slot") || seen.contains("--no-post"))
    {
        return Err(error(2, "--slot and --no-post require the coordinator role"));
    }
    if !state.path("state/custody.json")?.try_exists()? {
        return Err(error(2, "custody not taken (10.2)"));
    }
    Err(error(2, "run backend unavailable in this offline build"))
}
