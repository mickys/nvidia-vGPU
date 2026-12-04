use crate::local::{error, json_output};
use rounds_core::handoff::merge::{self, Settings};
use rounds_core::result::Caller;
use rounds_core::state::State;
use rounds_core::work::{Error, valid_queue_ref};
use std::ffi::OsString;

pub fn execute(
    state: &State,
    caller: &Caller,
    args: &[OsString],
    json: bool,
    job_id: &mut Option<String>,
) -> Result<(String, u8), Error> {
    merge::require_coordinator(caller)?;
    let references = match args {
        [flag] if flag == "--push" => vec![],
        [] => return Err(error(64, "expected a queue ref or --push")),
        refs => refs
            .iter()
            .map(|arg| {
                let reference = arg.to_str().ok_or_else(|| error(64, "invalid merge argument"))?;
                if reference.starts_with('-') {
                    return Err(error(64, "invalid merge option"));
                }
                if !valid_queue_ref(reference) {
                    return Err(error(2, "unknown queue ref"));
                }
                Ok(reference.to_owned())
            })
            .collect::<Result<Vec<_>, _>>()?,
    };
    let executable = std::env::current_exe()?;
    let settings = Settings::installed(&executable, state)?;
    let tool = super::gate::installed_tool(&executable)?;
    let result = merge::execute(state, caller, &references, &settings, tool, |tree, base, card| {
        super::gate::run(
            state,
            caller,
            &[
                tree.into(),
                "--base".into(),
                base.into(),
                "--card".into(),
                card.to_string().into(),
            ],
        )
    })?;
    *job_id = Some(result.job_id.clone());
    let output = if json {
        json_output(&result)?
    } else {
        format!("{} {}\n", result.job_id, result.summary)
    };
    Ok((output, result.exit_code))
}
