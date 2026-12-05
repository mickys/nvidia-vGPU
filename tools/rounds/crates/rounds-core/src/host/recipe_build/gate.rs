use super::{Commands, DOMAIN, output};
use crate::base::{
    BrowserPin, Browsers, Components, RegistryObservation, SupportIso,
    recipe::{Recipe, RegistryType},
};
use crate::runner_client::{Client, Transfers};

use serde_json::{Value, json};
use std::io::{self, Read, Write};
use std::os::unix::net::UnixStream;
use std::time::{Duration, Instant};

pub(super) struct Gate {
    pub components: Components,
    pub pins: Vec<Value>,
    pub mismatches: Vec<Value>,
}

struct Channel(UnixStream, Instant);

impl Channel {
    fn remaining(&self) -> io::Result<Duration> {
        let duration = self.1.saturating_duration_since(Instant::now());
        if duration.is_zero() {
            return Err(io::Error::new(io::ErrorKind::TimedOut, "base gate runner deadline"));
        }
        Ok(duration)
    }
}

impl Read for Channel {
    fn read(&mut self, bytes: &mut [u8]) -> io::Result<usize> {
        self.0.set_read_timeout(Some(self.remaining()?))?;
        self.0.read(bytes)
    }
}

impl Write for Channel {
    fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
        self.0.set_write_timeout(Some(self.remaining()?))?;
        self.0.write(bytes)
    }

    fn flush(&mut self) -> io::Result<()> {
        self.0.flush()
    }
}

pub(super) fn evaluate(
    commands: &mut impl Commands,
    recipe: &Recipe,
    digest: &str,
    parent: &Value,
) -> io::Result<Gate> {
    let xml = output(commands, &["virsh", "dumpxml", DOMAIN])?;
    let socket = super::super::runner_socket_path(&xml)?;
    let stream = UnixStream::connect(socket)?;
    let mut client = Client::connect_with_deadlines(
        Channel(stream, Instant::now()),
        "rounds",
        |channel, timeout| {
            channel.1 = Instant::now() + timeout;
            Ok(())
        },
        |_| Ok(()),
    )?;
    check(&mut client, recipe, digest, parent)
}

fn registry<T: Read + Write>(client: &mut Client<T>, key: &str, names: &[&str]) -> io::Result<Vec<Value>> {
    let reply = client.call(
        "registry_get",
        json!({"key":key,"values":names}),
        30_000,
        Transfers::default(),
        |_| Ok(()),
    )?;
    let values = match reply {
        Ok(value) => value["values"]
            .as_array()
            .cloned()
            .ok_or_else(|| io::Error::other("registry_get returned no values"))?,
        Err(refusal) if refusal.code == crate::runner_session::ErrorCode::NotFound => Vec::new(),
        Err(refusal) => return Err(io::Error::other(refusal.message)),
    };
    Ok(names
        .iter()
        .map(|name| {
            values
                .iter()
                .find(|row| row["name"] == *name)
                .cloned()
                .unwrap_or_default()
        })
        .collect())
}

fn exec<T: Read + Write>(client: &mut Client<T>, program: &str, args: &[&str]) -> io::Result<String> {
    let mut stdout = Vec::new();
    let reply = client
        .call(
            "exec",
            json!({
                "path":format!(r"C:\Windows\System32\{program}"),"args":args,"env":{},
                "cwd":r"C:\Windows\System32","session":"system","stdin":null
            }),
            60_000,
            Transfers {
                stdout: Some(&mut stdout),
                ..Default::default()
            },
            |_| Ok(()),
        )?
        .map_err(|error| io::Error::other(error.message))?;
    if reply["exit_code"] != 0 {
        return Err(io::Error::other(format!("{program} failed: {reply}")));
    }
    String::from_utf8(stdout).map_err(io::Error::other)
}

fn typed(row: &Value, kind: &str) -> Value {
    if row["type"] == kind {
        row["value"].clone()
    } else {
        Value::Null
    }
}

fn measure_browsers<T: Read + Write>(
    client: &mut Client<T>,
    recipe: &Recipe,
    mut pin: impl FnMut(&str, Value, Value),
) -> io::Result<Browsers> {
    let expected = recipe.browsers();
    if expected.is_empty() {
        return Ok(Browsers::default());
    }
    let mut measure = |browser: &str, expected: &Option<BrowserPin>| -> io::Result<Option<BrowserPin>> {
        let Some(expected) = expected else { return Ok(None) };
        let reply = client.call(
            "base_browser_pin",
            json!({"browser":browser,"path":expected.path}),
            60_000,
            Transfers::default(),
            |_| Ok(()),
        )?;
        let reply = match reply {
            Ok(reply) => reply,
            Err(error) if error.code == crate::runner_session::ErrorCode::AccessDenied => Value::Null,
            Err(error) => return Err(io::Error::other(error.message)),
        };
        let actual = (|| {
            let file = &reply["file"];
            (file["bytes"].as_u64()? > 0).then_some(BrowserPin {
                path: file["path"].as_str()?.into(),
                sha256: file["sha256"].as_str()?.into(),
            })
        })();
        pin(&format!("browsers.{browser}"), json!(expected), json!(actual));
        Ok(actual)
    };
    Ok(Browsers {
        firefox: measure("firefox", &expected.firefox)?,
        edge: measure("edge", &expected.edge)?,
    })
}

fn check<T: Read + Write>(client: &mut Client<T>, recipe: &Recipe, digest: &str, parent: &Value) -> io::Result<Gate> {
    let mut pins = Vec::new();
    let mut pin = |name: &str, expected: Value, actual: Value| {
        pins.push(json!({"pin":name,"expected":expected,"actual":actual}));
    };
    let hello = &client.hello;
    pin("runner_sha256", json!(digest), json!(hello.runner_sha256));
    pin(
        "runner_tool_id",
        json!(recipe.runner_tool_id()),
        json!(hello.runner_tool_id),
    );
    pin("work_volume", json!("W"), json!(hello.work_volume));
    let tool_id = hello.runner_tool_id.clone();
    let runner_sha256 = hello.runner_sha256.clone();
    let windows = registry(
        client,
        r"HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion",
        &["CurrentBuild", "UBR"],
    )?;
    let build = typed(&windows[0], "REG_SZ");
    let build_number = build.as_str().and_then(|value| value.parse::<u32>().ok());
    pin(
        "windows.build",
        json!(recipe.windows.build),
        build_number.map_or(build, |build| json!(build)),
    );
    let ubr_value = typed(&windows[1], "REG_DWORD");
    let ubr = ubr_value.as_u64().and_then(|value| u32::try_from(value).ok());
    if let Some(expected) = recipe.windows.ubr {
        pin("windows.ubr", json!(expected), json!(ubr));
    } else if ubr.is_none() {
        pin("windows.ubr", json!("REG_DWORD"), windows[1].clone());
    }
    let bcd = exec(client, "bcdedit.exe", &["/enum", "{current}"])?;
    let testsigning = bcd.lines().any(|line| {
        let mut words = line.split_whitespace();
        words
            .next()
            .is_some_and(|word| word.eq_ignore_ascii_case("testsigning"))
            && words.next().is_some_and(|word| word.eq_ignore_ascii_case("yes"))
    });
    pin(
        "signing.testsigning",
        json!(recipe.signing.testsigning),
        json!(testsigning),
    );
    let logon = registry(
        client,
        r"HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Winlogon",
        &["AutoAdminLogon", "DefaultUserName"],
    )?;
    pin("autologon.enabled", json!("1"), typed(&logon[0], "REG_SZ"));
    let user = typed(&logon[1], "REG_SZ");
    pin("autologon.user", json!(recipe.autologon.user), user.clone());
    let power = registry(
        client,
        r"HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Power",
        &["HiberbootEnabled"],
    )?;
    let hiberboot = typed(&power[0], "REG_DWORD");
    pin("power.HiberbootEnabled", json!(0), hiberboot.clone());
    let runner = registry(
        client,
        r"HKLM\SYSTEM\CurrentControlSet\Services\RoundsRunner",
        &["Start", "ImagePath"],
    )?;
    pin("RoundsRunner.Start", json!(2), typed(&runner[0], "REG_DWORD"));
    let image = runner[1]["value"].as_str().unwrap_or_default();
    let expected_image = r"C:\ProgramData\rounds\bin\rounds-runner.exe";
    pin(
        "RoundsRunner.ImagePath",
        json!(expected_image),
        if image.trim_matches('"').eq_ignore_ascii_case(expected_image) {
            json!(expected_image)
        } else {
            json!(image)
        },
    );
    let balloon = registry(
        client,
        r"HKLM\SYSTEM\CurrentControlSet\Services\BalloonService",
        &["Start"],
    )?;
    pin("BalloonService.Start", json!(2), typed(&balloon[0], "REG_DWORD"));

    let devices = exec(client, "pnputil.exe", &["/enum-devices"])?;
    let instances: Vec<_> = devices
        .lines()
        .filter_map(|line| line.split_once(':'))
        .filter(|(label, _)| label.trim().eq_ignore_ascii_case("Instance ID"))
        .map(|(_, id)| id.trim())
        .filter(|id| {
            let id = id.to_ascii_uppercase();
            id.starts_with(r"PCI\VEN_1AF4&DEV_1002") || id.starts_with(r"PCI\VEN_1AF4&DEV_1045")
        })
        .collect();
    pin("balloon.device_count", json!(1), json!(instances.len()));
    let mut version = Value::Null;
    if let [instance] = instances.as_slice() {
        let driver = registry(
            client,
            &format!(r"HKLM\SYSTEM\CurrentControlSet\Enum\{instance}"),
            &["Driver"],
        )?;
        if let Some(driver) = driver[0]["value"].as_str() {
            let data = registry(
                client,
                &format!(r"HKLM\SYSTEM\CurrentControlSet\Control\Class\{driver}"),
                &["DriverVersion"],
            )?;
            version = typed(&data[0], "REG_SZ");
        }
    }
    pin(
        "virtio_win.balloon_driver_version",
        json!(recipe.virtio_win.balloon_driver_version),
        version.clone(),
    );
    let mut observations = Vec::new();
    for extra in &recipe.registry {
        let path = format!("{}\\{}", extra.hive, extra.key);
        let rows = registry(client, &path, &[&extra.name])?;
        let row = &rows[0];
        let kind = row["type"].as_str().map(str::to_owned);
        let value = row["value"].clone();
        let actual = json!({"type":kind,"value":value});
        let expected = if let Some(value) = &extra.value {
            let kind = match extra.kind {
                RegistryType::Dword => "REG_DWORD",
                RegistryType::Sz => "REG_SZ",
            };
            Some(json!({"type":kind,"value":value}))
        } else if extra.absent == Some(true) {
            Some(json!({"type":null,"value":null}))
        } else {
            parent["components"]["registry"]
                .as_array()
                .into_iter()
                .flatten()
                .find(|entry| {
                    entry["hive"]
                        .as_str()
                        .is_some_and(|hive| hive.eq_ignore_ascii_case(&extra.hive))
                        && entry["key"]
                            .as_str()
                            .is_some_and(|key| key.eq_ignore_ascii_case(&extra.key))
                        && entry["name"]
                            .as_str()
                            .is_some_and(|name| name.eq_ignore_ascii_case(&extra.name))
                })
                .map(|entry| json!({"type":entry["type"],"value":entry["value"]}))
        };
        if let Some(expected) = expected {
            pin(&format!("{path} {}", extra.name), expected, actual);
        }
        observations.push(RegistryObservation {
            hive: extra.hive.clone(),
            key: extra.key.clone(),
            name: extra.name.clone(),
            kind,
            value,
        });
    }
    let browsers = measure_browsers(client, recipe, &mut pin)?;
    let mismatches = pins
        .iter()
        .filter(|pin| pin["expected"] != pin["actual"])
        .cloned()
        .collect();
    Ok(Gate {
        pins,
        mismatches,
        components: Components {
            windows_build: format!("10.0.{}.{}", build_number.unwrap_or_default(), ubr.unwrap_or_default()),
            virtio_win: SupportIso {
                iso: recipe.virtio_win.iso.clone(),
                sha256: recipe.virtio_win.sha256.clone(),
            },
            balloon_driver: version.as_str().unwrap_or_default().into(),
            runner_tool_id: tool_id,
            runner_sha256,
            testsigning,
            autologon_user: user.as_str().unwrap_or_default().into(),
            fast_startup: hiberboot != 0,
            registry: observations,
            browsers,
        },
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::runner_session::response;
    use crate::runner_wire::Frame;

    #[test]
    fn browser_gate_compares_measured_path_and_digest() {
        let path = r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe";
        let edge = BrowserPin {
            path: path.into(),
            sha256: "a".repeat(64),
        };
        let hello = json!({
            "protocol":1, "runner_tool_id":"a".repeat(12), "runner_sha256":"b".repeat(64),
            "windows_build":"26100.1", "boot_id":"a".repeat(32), "session_ids":{"console":2}, "work_volume":"W"
        });
        for (requested, measured, matches) in [
            (false, Value::Null, true),
            (true, json!({"path": path,"sha256":edge.sha256,"bytes":123}), true),
            (true, json!({"path": path,"sha256":"b".repeat(64),"bytes":123}), false),
            (
                true,
                json!({"path": r"C:\other\msedge.exe","sha256":edge.sha256,"bytes":123}),
                false,
            ),
            (true, json!({"path": path,"error":"not-found"}), false),
            (true, json!("access-denied"), false),
        ] {
            let (wire, mut worker) = UnixStream::pair().unwrap();
            response(0, hello.clone()).write(&mut worker).unwrap();
            if requested {
                let reply = if measured == "access-denied" {
                    crate::runner_session::refusal(
                        1,
                        crate::runner_session::ErrorCode::AccessDenied,
                        "path outside fixed browser installations",
                        Value::Null,
                    )
                } else {
                    response(1, json!({"file":measured}))
                };
                reply.write(&mut worker).unwrap();
            }
            let mut client = Client::connect(wire, "c00000000000", |_| Ok(())).unwrap();
            let fixture = include_str!("../../../../../tests/fixtures/base/fake-recipe.toml");
            let mut recipe_text = fixture.to_owned();
            if requested {
                recipe_text.push_str(&format!(
                    "\n[browsers.edge]\npath = '{path}'\nsha256 = '{}'\n",
                    edge.sha256
                ));
            }
            let recipe = Recipe::parse("test", &recipe_text).unwrap();
            let mut pins = Vec::new();
            let observed = measure_browsers(&mut client, &recipe, |name, expected, actual| {
                pins.push((name.to_owned(), expected, actual));
            })
            .unwrap();
            drop(client);
            Frame::read(&mut worker).unwrap().unwrap(); // hello
            if requested {
                let Some(Frame::Request(frame)) = Frame::read(&mut worker).unwrap() else {
                    panic!("expected browser hash request");
                };
                assert_eq!(frame["op"], "base_browser_pin");
                assert_eq!(frame["args"], json!({"browser":"edge","path":path}));
                assert_eq!(pins.len(), 1);
                assert_eq!(pins[0].0, "browsers.edge");
                assert_eq!(pins[0].1 == pins[0].2, matches);
                assert_eq!(json!(observed.edge), pins[0].2);
            } else {
                assert!(pins.is_empty());
                assert!(observed.is_empty());
            }
            assert!(Frame::read(&mut worker).unwrap().is_none());
        }
    }
}
