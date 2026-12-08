use crate::local::error;
use rounds_core::result::{Caller, Role};
use rounds_core::state::State;
use rounds_core::work::{Error, parse_card};
use std::collections::BTreeSet;
use std::ffi::OsString;

#[cfg(target_os = "linux")]
pub(crate) mod deployed;
#[cfg(target_os = "linux")]
pub(super) use deployed::Edi;
#[cfg(target_os = "linux")]
pub(crate) use deployed::runner_check_journal;
#[cfg(all(test, target_os = "linux"))]
pub(crate) use deployed::{mutate_child_with, release_child_with, request_input, stop_fault};

#[cfg(target_os = "linux")]
pub(super) use deployed::{boot, managed, register_paint_recovery};

#[cfg(not(target_os = "linux"))]
pub(crate) fn quarantine_release_child(_: &State, _: &Caller, _: &str, _: &str) -> Result<(), Error> {
    Err(error(2, "scheduler release requires Linux"))
}
#[cfg(target_os = "linux")]
pub(crate) use deployed::quarantine_release_child;

pub(super) fn execute(
    state: &State,
    caller: &Caller,
    args: &[OsString],
    json: bool,
    context: &mut super::serve::DispatchContext<'_>,
) -> Result<(String, u8), Error> {
    let bad = || error(64, "invalid run arguments");
    let args: Vec<_> = args
        .iter()
        .map(|arg| arg.to_str().ok_or_else(bad))
        .collect::<Result<_, _>>()?;
    let (tree, refs, mut options) = match args.as_slice() {
        ["--batch", refs @ ..] => {
            let count = refs
                .iter()
                .take_while(|arg| !arg.starts_with('-') && !arg.is_empty())
                .count();
            if count < 2 {
                return Err(bad());
            }
            ("", &refs[..count], &refs[count..])
        }
        [tree, tail @ ..] if !tree.starts_with('-') && !tree.is_empty() => (*tree, &[][..], tail),
        _ => return Err(bad()),
    };
    let batch = !refs.is_empty();
    let mut seen = BTreeSet::new();
    let mut values = std::collections::BTreeMap::new();
    while let [flag, tail @ ..] = options {
        if !seen.insert(*flag) {
            return Err(bad());
        }
        let rest = match (*flag, tail) {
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
        if rest.len() != tail.len() {
            values.insert(*flag, tail[0]);
        }
        options = rest;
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
    #[cfg(target_os = "linux")]
    if batch && seen.contains("--no-wait") && !rounds_core::queue::serve_running(state)? {
        return Err(error(2, "no scheduler (rounds serve is not running)"));
    }
    if !state.path("state/custody.json")?.try_exists()? {
        return Err(error(2, "custody not taken (10.2)"));
    }
    #[cfg(target_os = "linux")]
    if batch {
        return deployed::batch::execute(state, caller, refs, &values, &seen, json, &mut context.job_ids);
    }
    #[cfg(target_os = "linux")]
    return deployed::execute(state, caller, tree, &values, &seen, json, context);
    #[cfg(not(target_os = "linux"))]
    {
        let _ = (tree, json, context);
        Err(error(2, "run execution requires Linux"))
    }
}

#[cfg(target_os = "linux")]
pub(super) use deployed::DaemonBackend;
