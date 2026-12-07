use super::{Deployment, host::Edi, job_id};
use crate::local::{error, json_output};
use rounds_core::base::{
    build::{BuildRequest, HostReply, SLOTS},
    recipe::Recipe,
};
use rounds_core::job::Job;
use rounds_core::queue::{self, LeasedSlot};
use rounds_core::result::{Caller, Evidence, InfraEvent, Inputs, Pending, Role, Status};
use rounds_core::state::{State, invalid, utc_now};
use rounds_core::work::{Error, ErrorDetail};
use serde_json::{Value, json};
use std::ffi::OsString;
use std::fs;
use std::io;
use std::time::Duration;

pub(crate) enum Action<'a> {
    Build {
        name: &'a str,
        publish: bool,
        no_wait: bool,
    },
    Define(&'a str),
    Start(&'a str),
    Reset(&'a str),
    Stop(&'a str, Option<&'a str>),
    ChildStatus(&'a str),
    SlotStatus(Option<&'a str>),
    CustodyTake(&'a str),
    CustodyShow,
    Publish(&'a str),
    List,
}

pub(crate) fn parse(args: &[OsString]) -> Result<Action<'_>, Error> {
    let bad = || error(64, "invalid base, child, custody or slot arguments");
    let args = args
        .iter()
        .map(|arg| arg.to_str().ok_or_else(bad))
        .collect::<Result<Vec<_>, _>>()?;
    match args.as_slice() {
        ["base", "build", "--recipe", name, options @ ..]
            if matches!(
                options,
                [] | ["--publish"] | ["--no-wait"] | ["--publish", "--no-wait"] | ["--no-wait", "--publish"]
            ) =>
        {
            Ok(Action::Build {
                name,
                publish: options.contains(&"--publish"),
                no_wait: options.contains(&"--no-wait"),
            })
        }
        ["slot", "define", slot] if SLOTS.contains(slot) => Ok(Action::Define(slot)),
        ["child", "start", slot] if SLOTS.contains(slot) => Ok(Action::Start(slot)),
        ["child", "reset", slot] if SLOTS.contains(slot) => Ok(Action::Reset(slot)),
        ["child", "stop", slot, opts @ ..]
            if SLOTS.contains(slot) && matches!(opts, [] | ["--hard"] | ["--require-clean"]) =>
        {
            Ok(Action::Stop(slot, opts.first().copied()))
        }
        ["child", "status", slot] if SLOTS.contains(slot) => Ok(Action::ChildStatus(slot)),
        ["slot", "status", slot] if SLOTS.contains(slot) => Ok(Action::SlotStatus(Some(slot))),
        ["slot", "status"] => Ok(Action::SlotStatus(None)),
        ["custody", "take", "--reason", reason] if !reason.trim().is_empty() => Ok(Action::CustodyTake(reason)),
        ["custody", "show"] => Ok(Action::CustodyShow),
        ["base", "publish", id] => Ok(Action::Publish(id)),
        ["base", "list"] => Ok(Action::List),
        _ => Err(bad()),
    }
}

fn job_error(err: io::Error) -> Error {
    error(
        if err.kind() == io::ErrorKind::PermissionDenied {
            2
        } else {
            4
        },
        err.to_string(),
    )
}

pub(crate) fn execute(
    state: &State,
    caller: &Caller,
    action: Action<'_>,
    json_mode: bool,
    completed_job: &mut Option<String>,
) -> Result<(String, u8), Error> {
    if !matches!(action, Action::List | Action::CustodyShow | Action::SlotStatus(_))
        && !matches!(caller.role, Role::Coordinator | Role::Owner)
    {
        let reason = match action {
            Action::Build { .. } | Action::Publish(_) | Action::Define(_) | Action::Start(_) => {
                "base and slot mutations require a coordinator"
            }
            _ => "command requires a coordinator",
        };
        return Err(error(2, reason));
    }
    match action {
        Action::CustodyShow => {
            let custody = custody_record(state)?;
            if !json_mode {
                let summary = match &custody {
                    Some(record) => format!(
                        "Custody taken by {} (Edi seq {})\n",
                        record["agent"].as_str().unwrap_or("unknown"),
                        record["edi_seq"]
                    ),
                    None => "Custody not taken\n".into(),
                };
                return Ok((summary, 0));
            }
            return Ok((
                json_output(&json!({
                    "schema":"rounds.custody-show/1","taken":custody.is_some(),"custody":custody,"exit_code":0
                }))?,
                0,
            ));
        }
        Action::Reset(_) | Action::Stop(..) => {
            if !state.path("state/custody.json")?.try_exists()? {
                return Err(error(2, "custody not taken (10.2)"));
            }
        }
        Action::CustodyTake(_) | Action::ChildStatus(_) | Action::SlotStatus(_) => {
            return coordinator_host(state, caller, action, &Deployment::load_edi(state)?, json_mode);
        }
        _ => {}
    }
    let deployment = Deployment::load(state)?;
    let (kind, request, no_wait) = match action {
        Action::Build { name, publish, no_wait } => {
            let (recipe, runner) = deployment
                .recipe_and_runner(name)
                .map_err(|err| error(2, err.to_string()))?;
            (
                "base",
                json!({
                    "recipe":name,"publish":publish,"no_wait":no_wait,
                    "recipe_sha256":rounds_core::sha256(recipe.canonical()?.as_slice())?,
                    "runner_sha256":rounds_core::sha256(runner.as_slice())?
                }),
                no_wait,
            )
        }
        Action::Define(slot) => ("child", json!({"slot":slot,"action":"define"}), false),
        Action::Start(slot) => ("child", json!({"slot":slot,"action":"start"}), false),
        Action::Reset(slot) => ("child", json!({"slot":slot,"action":"reset"}), false),
        Action::Stop(slot, option) => ("child", json!({"slot":slot,"action":"stop","option":option}), false),
        Action::CustodyTake(_) | Action::CustodyShow | Action::ChildStatus(_) | Action::SlotStatus(_) => {
            unreachable!("handled before job creation")
        }
        Action::Publish(id) => {
            let reply = deployment
                .settings
                .edi
                .request(&["base", "publish", id], &[], Duration::from_secs(1800))
                .map_err(job_error)?;
            return host_output(reply, json_mode);
        }
        Action::List => {
            let reply = deployment
                .settings
                .edi
                .request(&["base", "list"], &[], Duration::from_secs(120))
                .map_err(job_error)?;
            return host_output(reply, true);
        }
    };
    let repo = state.path("mirror/vgpu-drivers.git")?;
    let tree = crate::migration::resolve(&repo, &deployment.tool.commit)?;
    let spec = Pending {
        schema: "rounds.result/1".into(),
        kind: kind.into(),
        job_id: job_id(kind)?,
        created_utc: utc_now(),
        caller: caller.clone(),
        tool: deployment.tool.clone(),
        request,
        inputs: Inputs {
            tree,
            commit: Some(deployment.tool.commit.clone()),
            base_tree: None,
            profile: None,
            toolchain: deployment.settings.toolchain.driver.clone(),
        },
        admission: None,
    };
    if no_wait {
        return Ok((
            json_output(&queue::submit_background(state, spec, None).map_err(job_error)?)?,
            7,
        ));
    }
    let result = queue::run_local(state, &deployment, spec, None).map_err(job_error)?;
    if matches!(action, Action::Reset(_) | Action::Stop(..)) {
        *completed_job = Some(result.job_id.clone());
    }
    let text = if json_mode {
        json_output(&result)?
    } else {
        format!("{} {}\n", result.job_id, result.summary)
    };
    Ok((text, result.exit_code))
}

fn custody_record(state: &State) -> Result<Option<Value>, Error> {
    match fs::read(state.path("state/custody.json")?) {
        Ok(bytes) => serde_json::from_slice(&bytes)
            .map(Some)
            .map_err(|err| error(70, format!("invalid custody record: {err}"))),
        Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(None),
        Err(err) => Err(err.into()),
    }
}

fn coordinator_host(
    state: &State,
    caller: &Caller,
    action: Action<'_>,
    edi: &Edi,
    json_mode: bool,
) -> Result<(String, u8), Error> {
    let request = |args: &[&str]| edi.request(args, &[], Duration::from_secs(120)).map_err(job_error);
    match action {
        Action::CustodyTake(reason) => take_custody(state, caller, reason, json_mode, request),
        Action::ChildStatus(slot) | Action::SlotStatus(Some(slot)) => {
            let reply = request(&["child", "status", slot])?;
            if !json_mode && reply.exit == 0 {
                return Ok((slot_summary(&reply.data), 0));
            }
            host_output(reply, json_mode)
        }
        Action::SlotStatus(None) => {
            let mut reply = request(&["status"])?;
            if reply.exit == 0 {
                let slots = reply.data["slots"]
                    .as_array_mut()
                    .ok_or_else(|| error(4, "missing host slots"))?;
                slots.retain(|entry| entry["slot"] != "c00");
                if !json_mode {
                    return Ok((slots.iter().map(slot_summary).collect(), 0));
                }
            }
            host_output(reply, json_mode)
        }
        _ => unreachable!("not a coordinator host command"),
    }
}

pub(crate) fn slot_summary(data: &Value) -> String {
    let slot = data["slot"].as_str().unwrap_or("unknown");
    let domain_state = data["domain_state"].as_str().unwrap_or("unknown");
    let child = data["child"]["id"].as_str().unwrap_or("no child");
    format!("{slot}: {domain_state} ({child})\n")
}

fn take_custody(
    state: &State,
    caller: &Caller,
    reason: &str,
    json_mode: bool,
    request: impl FnOnce(&[&str]) -> Result<HostReply, Error>,
) -> Result<(String, u8), Error> {
    let _lock = state.lock("custody", Duration::from_secs(120)).map_err(job_error)?;
    let reply = request(&["custody", "take", "--reason", reason, "--agent", &caller.agent])?;
    if reply.exit == 2 && reply.data["findings"].is_array() {
        let findings: Vec<String> = serde_json::from_value(reply.data["findings"].clone())
            .map_err(|err| error(4, format!("invalid host custody findings: {err}")))?;
        let mut refused = error(2, format!("custody check failed\n{}", findings.join("\n")));
        refused.detail = Some(ErrorDetail::Custody { findings });
        return Err(refused);
    }
    if reply.exit != 0 {
        return host_output(reply, json_mode);
    }
    let seq = reply.data["seq"]
        .as_u64()
        .filter(|seq| *seq > 0)
        .ok_or_else(|| error(4, "missing host custody event sequence"))?;
    let custody = match custody_record(state)? {
        Some(record) if reply.data["already"] == true && record["edi_seq"] == seq => record,
        Some(_) => return Err(error(70, "local custody record differs from the host event")),
        None => {
            let record = json!({
                "schema":"rounds.custody/1","taken_utc":utc_now(),"agent":caller.agent,"reason":reason,
                "edi_seq":seq,"slots":SLOTS,"builder":"c00"
            });
            state.json("state/custody.json", &record)?;
            record
        }
    };
    Ok((
        if json_mode {
            json_output(&custody)?
        } else {
            format!("custody taken (Edi seq {seq})\n")
        },
        0,
    ))
}

fn host_output(reply: HostReply, json_mode: bool) -> Result<(String, u8), Error> {
    if reply.exit != 0 {
        return Err(error(
            match reply.exit {
                2 => 2,
                64 => 70,
                _ => 4,
            },
            reply
                .refused_reason
                .or(reply.error)
                .unwrap_or_else(|| reply.data.to_string()),
        ));
    }
    let text = if json_mode {
        json_output(&reply.data)?
    } else {
        format!("{}\n", reply.data["message"].as_str().unwrap_or_default())
    };
    Ok((text, 0))
}

impl Deployment<'_> {
    fn recipe_and_runner(&self, name: &str) -> io::Result<(Recipe, Vec<u8>)> {
        Recipe::validate_name(name)?;
        let path = self
            .binary
            .parent()
            .unwrap()
            .join("config/bases")
            .join(format!("{name}.toml"));
        let source = fs::read_to_string(path).map_err(|err| io::Error::other(format!("recipe {name}: {err}")))?;
        let recipe = Recipe::parse(name, &source)?;
        let runner = self
            .state
            .path(format!("tool/{}/rounds-runner.exe", recipe.runner_tool_id()))?;
        let bytes =
            fs::read(runner).map_err(|err| io::Error::other(format!("recipe {name}: runner.tool_id: {err}")))?;
        Ok((recipe, bytes))
    }

    pub(super) fn execute_base(&self, slots: &[LeasedSlot], job: &mut Job<'_>) -> io::Result<(Status, String)> {
        if slots.iter().map(|slot| slot.slot.as_str()).ne(SLOTS) {
            return Err(invalid("base build requires all four slot leases"));
        }
        let request = &job.result_mut().request;
        let name = request["recipe"].as_str().ok_or_else(|| invalid("missing recipe"))?;
        let (recipe, runner) = self.recipe_and_runner(name)?;
        if request["recipe_sha256"] != rounds_core::sha256(recipe.canonical()?.as_slice())?
            || request["runner_sha256"] != rounds_core::sha256(runner.as_slice())?
        {
            return Err(invalid("admitted recipe or runner changed"));
        }
        let complete = BuildRequest {
            name,
            recipe: &recipe,
            runner: &runner,
            publish: request["publish"] == true,
        }
        .execute(&mut &self.settings.edi, &utc_now())?;
        if complete.restore_admission_states {
            job.record_base_host_refusal("host refused before touching any domain");
        }
        let result = job.result_mut();
        result.block.insert("base".into(), complete.block);
        if let Some(infra) = complete.infra {
            if complete.restore_admission_states {
                result.infra_events.pop();
            }
            result.infra_events.push(infra);
        }
        Ok((
            complete.status,
            format!(
                "base build {}",
                match complete.status {
                    Status::Pass => "passed",
                    Status::Fail => "failed gate",
                    _ => "failed",
                }
            ),
        ))
    }

    pub(super) fn execute_define(&self, slots: &[LeasedSlot], job: &mut Job<'_>) -> io::Result<(Status, String)> {
        let [slot] = slots else {
            return Err(invalid("slot define requires one lease"));
        };
        let result = job.result_mut();
        if result.request["action"] != "define" || result.request["slot"] != slot.slot {
            return Err(invalid("invalid slot define request"));
        }
        let slot = &slot.slot;
        let id = &result.job_id;
        let args = rounds_core::host::slot_define_argv(slot, id)?;
        let reply = self
            .settings
            .edi
            .child_request(self.state, slot, &args, Duration::from_secs(120));
        let host_exit = reply.as_ref().map_or_else(
            |error| if queue::foreign_change(error).is_some() { 2 } else { 1 },
            |reply| reply.exit,
        );
        if host_exit == 64 {
            return Err(invalid("host rejected slot define operands"));
        }
        result.block.insert(
            "child".into(),
            json!({
                "slot":slot,"action":"define","domain_state_before":if host_exit == 0 {"shut off"} else {"unknown"},
                "domain_state_after":if host_exit == 0 {"shut off"} else {"unknown"},
                "attempts":1,"host_exit":host_exit,"runner_check":null,
                "child_released":reply.as_ref().ok().and_then(|reply| reply.data["child_released"].as_str())
            }),
        );
        if let Some(detail) = reply.as_ref().err().and_then(queue::foreign_change) {
            result.infra_events.push(InfraEvent {
                kind: "foreign-change".into(),
                step: "host slot define".into(),
                at_utc: utc_now(),
                detail: detail.clone(),
                evidence: None,
            });
            return Ok((Status::Quarantined, "foreign-change".into()));
        }
        let evidence = (|| {
            let reply = reply?;
            if reply.exit != 0 {
                return Err(io::Error::other(
                    reply
                        .refused_reason
                        .or(reply.error)
                        .unwrap_or_else(|| reply.data.to_string()),
                ));
            }
            for side in ["before", "after"] {
                let remote = format!("/mnt/vgpu/evidence/jobs/{id}/{slot}/define/{side}.xml");
                let obtained = self
                    .settings
                    .edi
                    .request(&["get", &remote], &[], Duration::from_secs(120))?;
                let data = obtained.data["contents"]
                    .as_str()
                    .filter(|_| obtained.exit == 0)
                    .ok_or_else(|| invalid("missing slot XML evidence"))?
                    .as_bytes();
                let digest = rounds_core::sha256(data)?;
                if reply.data[format!("xml_sha256_{side}")] != digest || obtained.data["sha256"] != digest {
                    return Err(invalid("slot XML evidence digest differs"));
                }
                let path = format!("evidence/host/define/{side}.xml");
                self.state.write(format!("runs/{id}/{path}"), data)?;
                result.evidence.push(Evidence {
                    path,
                    sha256: digest,
                    bytes: data.len() as u64,
                    kind: "log".into(),
                });
            }
            Ok(())
        })();
        if let Err(error) = evidence {
            result.infra_events.push(InfraEvent {
                kind: "host-command-failed".into(),
                step: "host slot define".into(),
                at_utc: utc_now(),
                detail: json!(error.to_string()),
                evidence: None,
            });
            return Ok((Status::Infra, format!("{slot} define failed")));
        }
        Ok((Status::Pass, format!("{slot} defined")))
    }
}
