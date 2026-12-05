use super::recipe::Recipe;
use crate::result::{InfraEvent, Status};
use serde::Deserialize;
use serde_json::{Value, json};
use std::io;

pub const SLOTS: [&str; 4] = ["c01", "c02", "c03", "c04"];

pub struct BuildRequest<'a> {
    pub name: &'a str,
    pub recipe: &'a Recipe,
    pub runner: &'a [u8],
    pub publish: bool,
}

#[derive(Debug, Deserialize)]
pub struct HostReply {
    pub exit: u8,
    pub refused_reason: Option<String>,
    pub error: Option<String>,
    pub data: Value,
}

pub trait Host {
    fn put_runner(&mut self, path: &str, contents: &[u8]) -> io::Result<HostReply>;
    fn build(&mut self, operands: &[&str]) -> io::Result<HostReply>;
}

pub struct Completion {
    pub status: Status,
    pub block: Value,
    pub infra: Option<InfraEvent>,
    /// A refusal by host base build occurred before touching any domain.
    pub restore_admission_states: bool,
}

impl BuildRequest<'_> {
    /// Called only after the scheduler durably assigns the four slot leases.
    pub fn execute(&self, host: &mut impl Host, reply_utc: &str) -> io::Result<Completion> {
        let recipe = self.recipe.canonical()?;
        let digest = crate::sha256(&recipe[..])?;
        let runner_sha256 = crate::sha256(self.runner)?;
        let path = format!(
            "/mnt/vgpu/inputs/runner/{}/rounds-runner.exe",
            self.recipe.runner_tool_id()
        );
        let mut block = json!({
            "base_id": null, "recipe": self.name, "recipe_sha256": digest,
            "components": null, "gate": null,
        });
        let staged = host.put_runner(&path, self.runner);
        let (step, reply) = match staged {
            Ok(reply) if reply.exit == 0 => {
                let wire = String::from_utf8(recipe).map_err(io::Error::other)?;
                let mut operands = vec![
                    "base",
                    "build",
                    "--recipe-json",
                    &wire,
                    "--runner-sha256",
                    &runner_sha256,
                    "--recipe-name",
                    self.name,
                ];
                if self.publish {
                    operands.push("--publish");
                }
                ("host base build", host.build(&operands))
            }
            reply => ("host put", reply),
        };
        let mut completion = Completion {
            status: Status::Infra,
            block: Value::Null,
            infra: None,
            restore_admission_states: false,
        };
        let detail = match reply {
            Ok(reply) if reply.exit == 0 => {
                let build = &reply.data["build"];
                let mut candidate = block.clone();
                candidate["base_id"] = build["base_id"].clone();
                candidate["components"] = build["components"].clone();
                candidate["gate"] = build["gate"].clone();
                if let Some(gate) = candidate["gate"].as_object_mut() {
                    gate.insert("mismatches".into(), json!([]));
                }
                let validated = serde_json::from_value::<crate::result::BaseBlock>(candidate.clone());
                if !build["base_id"].as_str().is_some_and(super::base_id)
                    || build["gate"]["result"] != "pass"
                    || !validated
                        .ok()
                        .and_then(|block| block.components)
                        .is_some_and(|components| {
                            components.runner_tool_id == self.recipe.runner_tool_id()
                                && components.runner_sha256 == runner_sha256
                        })
                {
                    json!("invalid successful host build reply")
                } else {
                    block = candidate;
                    completion.status = Status::Pass;
                    Value::Null
                }
            }
            Ok(reply) if reply.exit == 64 => {
                return Err(io::Error::other(format!("{step}: host rejected argv (exit 64)")));
            }
            Ok(reply) if reply.exit == 2 => {
                completion.restore_admission_states = step == "host base build";
                serde_json::to_value(reply.refused_reason)?
            }
            Ok(reply) if step == "host put" => reply.error.map_or(reply.data, Value::String),
            Ok(reply) => {
                let build = &reply.data["build"];
                if reply.exit == 1 && !build["mismatches"].is_null() && !build["mismatches"].is_array() {
                    json!("invalid host build reply")
                } else if reply.exit == 1 && build["mismatches"].as_array().is_some_and(|pins| !pins.is_empty()) {
                    let mut candidate = block.clone();
                    let pins = if build["pins"].is_null() {
                        json!([])
                    } else {
                        build["pins"].clone()
                    };
                    candidate["gate"] = json!({
                        "result": "fail", "ts": reply_utc,
                        "detail": {"pins": pins},
                        "mismatches": build["mismatches"],
                    });
                    if serde_json::from_value::<crate::result::BaseBlock>(candidate.clone()).is_err() {
                        json!("invalid host build reply")
                    } else {
                        completion.status = Status::Fail;
                        block = candidate;
                        Value::Null
                    }
                } else if build.is_null() {
                    reply.error.map_or(reply.data, Value::String)
                } else {
                    build.clone()
                }
            }
            Err(error) => json!(error.to_string()),
        };
        if completion.status == Status::Infra {
            completion.infra = Some(InfraEvent {
                kind: "host-command-failed".into(),
                step: step.into(),
                at_utc: reply_utc.into(),
                detail,
                evidence: None,
            });
        }
        completion.block = block;
        Ok(completion)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    const RECIPE: &str = include_str!("../../../../tests/fixtures/base/fake-recipe.toml");

    struct FakeHost {
        refusal: bool,
        runner_staged: bool,
    }

    impl Host for FakeHost {
        fn put_runner(&mut self, path: &str, contents: &[u8]) -> io::Result<HostReply> {
            assert_eq!(
                path,
                "/mnt/vgpu/inputs/runner/0123456789abcdef0123456789abcdef01234567/rounds-runner.exe"
            );
            assert_eq!(contents, b"runner");
            self.runner_staged = true;
            Ok(HostReply {
                exit: 0,
                refused_reason: None,
                error: None,
                data: Value::Null,
            })
        }

        fn build(&mut self, operands: &[&str]) -> io::Result<HostReply> {
            assert!(self.runner_staged);
            assert_eq!(operands[..3], ["base", "build", "--recipe-json"]);
            let recipe = Recipe::parse_canonical("fake", operands[3].as_bytes())?;
            assert_eq!(recipe.parent(), "b0003");
            assert_eq!(
                operands[4..],
                [
                    "--runner-sha256",
                    &crate::sha256(&b"runner"[..])?,
                    "--recipe-name",
                    "fake",
                    "--publish"
                ]
            );
            if self.refusal {
                return Ok(HostReply {
                    exit: 2,
                    refused_reason: Some("slot c03 is not shut off".into()),
                    error: None,
                    data: Value::Null,
                });
            }
            Ok(HostReply {
                exit: 0,
                refused_reason: None,
                error: None,
                data: json!({"build":{
                    "base_id":"b0004",
                    "components":{
                        "windows_build":"10.0.26300.1",
                        "virtio_win":{"iso":"/mnt/support/virtio-win-0.1.302.iso","sha256":"303f7ae40dad495d6ae474fdc571df58958a4dbc5c37a522d80f9a203867949d"},
                        "balloon_driver":"100.103.104.30200",
                        "runner_tool_id":recipe.runner_tool_id(),
                        "runner_sha256":operands[5],
                        "testsigning":true,
                        "autologon_user":"micky",
                        "fast_startup":false,
                        "registry":[]
                    },
                    "gate":{"result":"pass","ts":"2026-12-04T16:15:00Z","detail":{"pins":[]}}
                }}),
            })
        }
    }

    const REPLY_UTC: &str = "2026-12-04T16:15:00Z";

    struct ScriptedHost {
        put: Option<io::Result<HostReply>>,
        build: Option<io::Result<HostReply>>,
    }

    impl Host for ScriptedHost {
        fn put_runner(&mut self, _: &str, _: &[u8]) -> io::Result<HostReply> {
            self.put.take().expect("unexpected host put")
        }

        fn build(&mut self, _: &[&str]) -> io::Result<HostReply> {
            self.build.take().expect("unexpected host base build")
        }
    }

    fn reply(exit: u8, data: Value) -> io::Result<HostReply> {
        Ok(HostReply {
            exit,
            data,
            refused_reason: None,
            error: None,
        })
    }

    fn complete(put: io::Result<HostReply>, build: Option<io::Result<HostReply>>) -> io::Result<Completion> {
        let recipe = Recipe::parse("fake", RECIPE).unwrap();
        let request = BuildRequest {
            name: "fake",
            recipe: &recipe,
            runner: b"runner",
            publish: true,
        };
        let mut host = ScriptedHost { put: Some(put), build };
        let result = request.execute(&mut host, REPLY_UTC);
        assert!(host.put.is_none() && host.build.is_none());
        if let Ok(result) = &result {
            let block: crate::result::BaseBlock = serde_json::from_value(result.block.clone()).unwrap();
            assert_eq!(serde_json::to_value(block).unwrap(), result.block);
        }
        result
    }

    fn assert_infra(result: Completion, step: &str, detail: Value) {
        assert_eq!(result.status, Status::Infra);
        assert!(!result.restore_admission_states);
        for key in ["base_id", "components", "gate"] {
            assert!(result.block[key].is_null(), "{key}");
        }
        let event = result.infra.unwrap();
        assert_eq!(event.kind, "host-command-failed");
        assert_eq!(event.step, step);
        assert_eq!(event.at_utc, REPLY_UTC);
        assert_eq!(event.detail, detail);
    }

    #[test]
    fn host_exit_one_with_mismatches_is_a_gate_failure() {
        let mismatches = json!([{"pin":"power.fast_startup","expected":false,"actual":true}]);
        for pins in [mismatches.clone(), Value::Null] {
            let build = json!({"pins":pins,"mismatches":mismatches});
            let result = complete(reply(0, Value::Null), Some(reply(1, json!({"build":build})))).unwrap();
            assert_eq!(result.status, Status::Fail);
            assert!(result.infra.is_none());
            assert!(!result.restore_admission_states);
            assert!(result.block["base_id"].is_null());
            assert!(result.block["components"].is_null());
            assert_eq!(
                result.block["gate"],
                json!({
                    "result":"fail", "ts":REPLY_UTC, "mismatches":mismatches,
                    "detail":{"pins":pins.as_array().cloned().unwrap_or_default()}
                })
            );
        }
    }

    #[test]
    fn host_exit_one_without_mismatches_is_infra() {
        for build in [json!({"error":"virsh failed"}), json!({"mismatches":[]})] {
            let result = complete(reply(0, Value::Null), Some(reply(1, json!({"build":build})))).unwrap();
            assert_infra(result, "host base build", build);
        }
    }

    #[test]
    fn malformed_gate_failure_reply_is_infra() {
        let valid = json!([{"pin":"power.fast_startup","expected":false,"actual":true}]);
        let invalid = json!([{"expected":false,"actual":true}]);
        for build in [
            json!({"pins": valid, "mismatches": invalid}),
            json!({"mismatches": {}}),
            json!({"pins": invalid, "mismatches": valid}),
            json!({"pins": {}, "mismatches": valid}),
        ] {
            let result = complete(reply(0, Value::Null), Some(reply(1, json!({"build":build})))).unwrap();
            assert_infra(result, "host base build", json!("invalid host build reply"));
        }
    }

    #[test]
    fn host_put_exit_one_keeps_reply_detail() {
        let put = serde_json::from_value(json!({
            "exit": 1, "refused_reason": null, "error": "runner staging failed", "data": null
        }))
        .unwrap();
        let result = complete(Ok(put), None).unwrap();
        assert_infra(result, "host put", json!("runner staging failed"));
    }

    #[test]
    fn malformed_success_reply_is_infra() {
        let mut components = crate::base::fixture_components();
        components.runner_sha256 = crate::sha256(&b"runner"[..]).unwrap();
        let valid = json!({
            "base_id":"b0004", "components":components,
            "gate":{"result":"pass","ts":REPLY_UTC,"detail":{"pins":[]}}
        });
        for (pointer, value) in [
            ("/base_id", json!("invalid")),
            ("/components", Value::Null),
            ("/components", json!({})),
            ("/components/runner_tool_id", json!("1".repeat(40))),
            ("/components/runner_sha256", json!("1".repeat(64))),
            ("/gate/result", json!("fail")),
            ("/gate/ts", Value::Null),
        ] {
            let mut build = valid.clone();
            *build.pointer_mut(pointer).unwrap() = value;
            let result = complete(reply(0, Value::Null), Some(reply(0, json!({"build":build})))).unwrap();
            assert_infra(result, "host base build", json!("invalid successful host build reply"));
        }
    }

    #[test]
    fn host_put_refusal_is_infra_without_admission_restoration() {
        let result = complete(
            Ok(HostReply {
                exit: 2,
                refused_reason: Some("runner digest differs".into()),
                error: None,
                data: Value::Null,
            }),
            None,
        )
        .unwrap();
        assert_infra(result, "host put", json!("runner digest differs"));
    }

    #[test]
    fn host_exit_64_returns_an_error_for_the_internal_status() {
        for (step, put, build) in [
            ("host put", reply(64, Value::Null), None),
            ("host base build", reply(0, Value::Null), Some(reply(64, Value::Null))),
        ] {
            assert_eq!(
                complete(put, build).err().unwrap().to_string(),
                format!("{step}: host rejected argv (exit 64)")
            );
        }
    }

    #[test]
    fn transport_errors_are_infra() {
        let broken = || Err(io::Error::other("transport failed"));
        for (step, put, build) in [
            ("host put", broken(), None),
            ("host base build", reply(0, Value::Null), Some(broken())),
        ] {
            assert_infra(complete(put, build).unwrap(), step, json!("transport failed"));
        }
    }

    #[test]
    fn fake_builds_from_same_recipe_report_identical_component_versions() {
        let root = std::env::temp_dir().join(format!("pt29-fake-build-{}", std::process::id()));
        let twice = ["one", "two"].map(|side| {
            let path = root.join(side).join("fake.toml");
            fs::create_dir_all(path.parent().unwrap()).unwrap();
            fs::write(&path, RECIPE).unwrap();
            let recipe = Recipe::parse("fake", &fs::read_to_string(path).unwrap()).unwrap();
            let request = BuildRequest {
                name: "fake",
                recipe: &recipe,
                runner: b"runner",
                publish: true,
            };
            let mut host = FakeHost {
                refusal: false,
                runner_staged: false,
            };
            let result = request.execute(&mut host, "2026-12-04T16:15:00Z").unwrap();
            assert_eq!(result.status, Status::Pass);
            assert_eq!(result.block["base_id"], "b0004");
            assert_eq!(result.block["components"]["windows_build"], "10.0.26300.1");
            assert_eq!(result.block["gate"]["mismatches"], json!([]));
            let typed: crate::result::BaseBlock = serde_json::from_value(result.block.clone()).unwrap();
            assert_eq!(typed.components.unwrap().runner_tool_id, recipe.runner_tool_id());
            serde_json::to_vec(&result.block).unwrap()
        });
        fs::remove_dir_all(root).unwrap();
        assert_eq!(twice[0], twice[1]);
    }

    #[test]
    fn fake_host_build_refusal_is_infra_and_preserves_admission_states() {
        let recipe = Recipe::parse("fake", RECIPE).unwrap();
        let request = BuildRequest {
            name: "fake",
            recipe: &recipe,
            runner: b"runner",
            publish: true,
        };
        let mut host = FakeHost {
            refusal: true,
            runner_staged: false,
        };
        let result = request.execute(&mut host, "2026-12-04T16:15:00Z").unwrap();
        assert_eq!(result.status, Status::Infra);
        assert!(result.restore_admission_states);
        let infra = result.infra.unwrap();
        assert_eq!(infra.kind, "host-command-failed");
        assert_eq!(infra.step, "host base build");
        assert_eq!(infra.detail, "slot c03 is not shut off");
        assert!(result.block["base_id"].is_null());
        assert!(result.block["gate"].is_null());
    }
}
