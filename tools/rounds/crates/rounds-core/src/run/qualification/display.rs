use super::{Capture, Judgment, Outcome, Qualification, Request};
use crate::desktop_qualification::{self as display, Observations, Resolution, Topology, WorkerReceipt, Workload};
use crate::managed_browser::DesktopObservation;
use crate::run::{Child, binding_budget, invalid, response};
use crate::runner_client::Client;
use serde_json::Value;
use std::io::{self, Read, Write};
use std::time::Instant;

fn workload(plan: Qualification, args: &[String]) -> io::Result<Workload> {
    let bad = || invalid("invalid display workload arguments");
    match plan {
        Qualification::DesktopUpdates => {
            let display = match args {
                [] => display::DEFAULT_DISPLAY,
                [flag, device] if flag == "--display" => device,
                _ => return Err(bad()),
            };
            Ok(Workload::DesktopUpdates {
                display: display.into(),
            })
        }
        Qualification::DisplayChanges => {
            let mut topologies = display::DEFAULT_TOPOLOGIES.to_vec();
            let mut resolutions = display::DEFAULT_RESOLUTIONS.to_vec();
            let (pairs, remainder) = args.as_chunks::<2>();
            if !remainder.is_empty() {
                return Err(bad());
            }
            for [option, value] in pairs {
                match option.as_str() {
                    "--topologies" => {
                        topologies = value
                            .split(',')
                            .map(|item| match item {
                                "extend" => Ok(Topology::Extend),
                                "clone" => Ok(Topology::Clone),
                                "internal" => Ok(Topology::Internal),
                                "external" => Ok(Topology::External),
                                _ => Err(bad()),
                            })
                            .collect::<io::Result<_>>()?;
                    }
                    "--resolutions" => {
                        resolutions = value
                            .split(',')
                            .map(|item| {
                                let (width, height) = item.split_once('x').ok_or_else(bad)?;
                                Ok(Resolution(
                                    width.parse().map_err(|_| bad())?,
                                    height.parse().map_err(|_| bad())?,
                                ))
                            })
                            .collect::<io::Result<_>>()?;
                    }
                    _ => return Err(bad()),
                }
            }
            Ok(Workload::DisplayChanges {
                topologies,
                resolutions,
            })
        }
        _ => Err(bad()),
    }
}

pub(super) fn acquire<T: Read + Write>(
    runner: &mut Client<T>,
    request: &Request<'_>,
    child: &Child,
) -> io::Result<Capture> {
    let selector = DesktopObservation::DisplayWorkload {
        instance_id: child.instance_id.clone(),
        session_id: request.custody.console_session,
        workload: workload(request.plan, &request.manifest.args)?,
    };
    let reply = response(runner.call_until(
        "desktop",
        serde_json::to_value(selector)?,
        binding_budget(Instant::now(), request.deadline)?,
        request.deadline,
    ))?;
    let judgment = judge(request, reply)?;
    Ok(Capture {
        plan: request.plan,
        custody: request.custody.clone(),
        workload: Some(judgment),
        inputs: vec![],
        exec: None,
    })
}

fn judge(request: &Request<'_>, reply: Value) -> io::Result<Judgment> {
    if reply["boot_id"] != request.custody.boot {
        return Err(invalid("display workload boot differs from the binding"));
    }
    let receipt: WorkerReceipt = serde_json::from_value(reply)?;
    if receipt.session_id != request.custody.console_session {
        return Err(invalid("display workload session differs from the binding"));
    }
    let status = match (&receipt.observations, request.plan) {
        (Observations::DesktopUpdates(report), Qualification::DesktopUpdates) => report.status(),
        (Observations::DisplayChanges(report), Qualification::DisplayChanges) => report.status(),
        _ => return Err(invalid("wrong display workload receipt")),
    };
    Ok(Judgment {
        outcome: if status == crate::result::Status::Pass {
            Outcome::Pass
        } else {
            Outcome::Fail
        },
        reason: "composed desktop checks".into(),
        detail: serde_json::to_value(receipt.observations)?,
    })
}
