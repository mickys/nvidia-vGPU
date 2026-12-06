use crate::local::{error, json_output};
use rounds_core::handoff::{self, Verdict};
use rounds_core::result::Caller;
use rounds_core::state::State;
use rounds_core::work::{Error, valid_queue_ref};
use serde_json::json;
use std::ffi::{OsStr, OsString};

pub enum Command<'a> {
    #[cfg(target_os = "linux")]
    Submit {
        title: &'a str,
        card: Option<u32>,
        path: Option<&'a OsStr>,
    },
    Review {
        reference: &'a str,
        verdict: Verdict,
    },
    Show(&'a str),
    Override {
        tree: &'a str,
        reason: &'a str,
    },
    List {
        card: Option<u32>,
        all: bool,
    },
}

pub fn parse<'a>(command: &OsStr, sub: &'a OsStr, tail: &'a [OsString]) -> Result<Command<'a>, Error> {
    #[cfg(target_os = "linux")]
    if command == "submit" {
        return submit_args(sub, tail);
    }
    let bad = || error(64, "invalid queue or review arguments");
    match (command.to_str(), sub.to_str(), tail) {
        (Some("queue"), Some("refs"), flags) => {
            let mut card = None;
            let mut all = false;
            let mut flags = flags.iter();
            while let Some(flag) = flags.next() {
                match flag.to_str() {
                    Some("--all") if !all => all = true,
                    Some("--card") if card.is_none() => {
                        card = Some(
                            flags
                                .next()
                                .and_then(|value| value.to_str())
                                .and_then(rounds_core::work::parse_card)
                                .ok_or_else(bad)?,
                        );
                    }
                    _ => return Err(bad()),
                }
            }
            Ok(Command::List { card, all })
        }
        (Some("review"), Some("show"), [tree]) => Ok(Command::Show(tree.to_str().ok_or_else(bad)?)),
        (Some("review"), Some("override"), [tree, flag, reason]) if flag == "--reason" => Ok(Command::Override {
            tree: tree.to_str().ok_or_else(bad)?,
            reason: reason.to_str().ok_or_else(bad)?,
        }),
        (Some("review"), Some("override"), _) => Err(bad()),
        (Some("review"), Some(reference), [a, b, c, d]) => {
            if !valid_queue_ref(reference) {
                return Err(error(2, "unknown queue ref"));
            }
            let (verdict, _) = match (a.to_str(), c.to_str()) {
                (Some("--verdict"), Some("--findings")) => (b, d),
                (Some("--findings"), Some("--verdict")) => (d, b),
                _ => return Err(bad()),
            };
            let verdict = match verdict.to_str() {
                Some("accepted") => Verdict::Accepted,
                Some("changes") => Verdict::Changes,
                _ => return Err(bad()),
            };
            Ok(Command::Review { reference, verdict })
        }
        _ => Err(bad()),
    }
}

#[cfg(target_os = "linux")]
fn submit_args<'a>(first: &'a OsStr, rest: &'a [OsString]) -> Result<Command<'a>, Error> {
    let bad = || error(64, "invalid submit arguments");
    let mut args = std::iter::once(first).chain(rest.iter().map(OsString::as_os_str));
    let mut title = None;
    let mut card = None;
    let mut path = None;
    while let Some(flag) = args.next() {
        let value = args.next().ok_or_else(bad)?;
        match flag.to_str() {
            Some("--title") if title.is_none() => title = Some(value.to_str().ok_or_else(bad)?),
            Some("--card") if card.is_none() => {
                card = Some(value.to_str().and_then(rounds_core::work::parse_card).ok_or_else(bad)?);
            }
            Some("--path") if path.is_none() => path = Some(value),
            _ => return Err(bad()),
        }
    }
    Ok(Command::Submit {
        title: title.ok_or_else(bad)?,
        card,
        path,
    })
}

pub fn execute(
    state: &State,
    caller: &Caller,
    command: Command<'_>,
    json: bool,
    findings: Option<&str>,
    job_id: &mut Option<String>,
) -> Result<(String, u8), Error> {
    let output = match command {
        #[cfg(target_os = "linux")]
        Command::Submit { title, card, path } => {
            let path = match path {
                Some(path) => rounds_core::work::absolute(path)?,
                None => {
                    let cwd = std::env::current_dir()?;
                    let work = state.path("work")?;
                    cwd.ancestors()
                        .find(|path| path.parent() == Some(work.as_path()))
                        .ok_or_else(|| error(2, "submit must run in a work clone or name one with --path"))?
                        .to_path_buf()
                }
            };
            let result = handoff::submit(state, caller, &path, title, card, |tree, base, card| {
                let args = [
                    tree.into(),
                    "--base".into(),
                    base.into(),
                    "--card".into(),
                    card.to_string().into(),
                ];
                let doc = super::gate::run(state, caller, &args)?;
                *job_id = Some(doc.job_id.clone());
                if doc.status == rounds_core::result::Status::Pass && doc.exit_code == 0 {
                    if doc.inputs.tree != tree
                        || doc.inputs.base_tree.as_deref() != Some(base)
                        || doc.request["card"].as_u64() != Some(u64::from(card))
                    {
                        return Err(error(70, "gate result does not match submission"));
                    }
                    Ok(handoff::Gated::Passed(doc.job_id))
                } else {
                    let (output, code) = super::gate::output(&doc, json)?;
                    Ok(handoff::Gated::Failed(output, code))
                }
            })?;
            match result {
                Ok(result) if json => json_output(&result)?,
                Ok(result) => format!("{}\n", result.reference),
                Err(failure) => return Ok(failure),
            }
        }
        Command::Review { reference, verdict } => {
            if !matches!(
                caller.role,
                rounds_core::result::Role::Reviewer | rounds_core::result::Role::Owner
            ) {
                return Err(error(2, "role may not record a review"));
            }
            let findings = findings.ok_or_else(|| error(64, "missing review findings attachment"))?;
            let review_id = handoff::review_text(state, caller, reference, verdict, findings)?;
            if json {
                json_output(&json!({"schema":"rounds.review-ack/1", "review_id":review_id}))?
            } else {
                format!("{review_id}\n")
            }
        }
        Command::Override { tree, reason } => {
            rounds_core::risk::record_override(state, caller, tree, reason)?;
            String::new()
        }
        Command::Show(reference_or_tree) => {
            let reviews = handoff::show(state, reference_or_tree)?;
            if json {
                json_output(&json!({"schema":"rounds.review-list/1", "reviews":reviews}))?
            } else {
                reviews
                    .into_iter()
                    .map(|review| format!("{}\n", review.review_id))
                    .collect()
            }
        }
        Command::List { card, all } => {
            let listing = handoff::list(state, card, all)?;
            if json {
                json_output(&listing)?
            } else {
                use rounds_core::result::Status;
                let status = |status| match status {
                    Some(Status::Pass) => "pass",
                    Some(Status::Fail) => "fail",
                    Some(Status::Invalid) => "invalid",
                    Some(Status::Infra) => "infra",
                    Some(Status::Quarantined) => "quarantined",
                    None => "-",
                };
                listing
                    .refs
                    .into_iter()
                    .map(|entry| {
                        let lifecycle = format!("{:?}", entry.record.state).to_lowercase();
                        let verdict = match entry.latest_review.map(|review| review.verdict) {
                            Some(Verdict::Accepted) => "accepted",
                            Some(Verdict::Changes) => "changes",
                            None => "-",
                        };
                        let native = if entry.native.is_empty() {
                            "-".into()
                        } else {
                            entry
                                .native
                                .iter()
                                .map(|job| status(job.status))
                                .collect::<Vec<_>>()
                                .join(",")
                        };
                        format!(
                            "{} {} gate {} review {} native {} merge {}\n",
                            entry.record.reference,
                            lifecycle,
                            entry.record.gate_job,
                            verdict,
                            native,
                            status(entry.merge_status)
                        )
                    })
                    .collect()
            }
        }
    };
    Ok((output, 0))
}
