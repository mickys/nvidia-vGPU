use super::{Deployment, job_id};
use crate::local::{error, json_output};
use rounds_core::base::{
    build::{BuildRequest, HostReply, SLOTS},
    recipe::Recipe,
};
use rounds_core::job::Job;
use rounds_core::queue::{self, LeasedSlot};
use rounds_core::result::{Caller, Evidence, InfraEvent, Inputs, Pending, Role, Status};
use rounds_core::state::{State, invalid, utc_now};
use rounds_core::work::Error;
use serde_json::json;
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
    Publish(&'a str),
    List,
}

pub(crate) fn parse(args: &[OsString]) -> Result<Action<'_>, Error> {
    let bad = || error(64, "invalid base or slot arguments");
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
) -> Result<(String, u8), Error> {
    if !matches!(action, Action::List) && !matches!(caller.role, Role::Coordinator | Role::Owner) {
        return Err(error(2, "base and slot mutations require a coordinator"));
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
    let text = if json_mode {
        json_output(&result)?
    } else {
        format!("{} {}\n", result.job_id, result.summary)
    };
    Ok((text, result.exit_code))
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
                "attempts":1,"host_exit":host_exit,"runner_check":null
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
