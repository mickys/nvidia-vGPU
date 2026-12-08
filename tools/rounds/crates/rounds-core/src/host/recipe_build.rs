mod gate;
mod proof;
mod retention;

use super::define::write_new;
use super::lifecycle::{self, Journal, RecipeBuild, SupportBuild, refuse};
use super::{Commands, StartConfig, StartOutcome, builder_exec, checked_output, output};
use crate::base::{
    Record,
    recipe::{FirefoxInstaller, Recipe},
};
use crate::exchange::decode_qga_output;
use crate::state::utc_now;
use serde_json::{Value, json};
use std::fs::{self, File, OpenOptions};
use std::io::{self, Write};
use std::os::unix::fs::PermissionsExt;
use std::path::Path;
use std::time::{Duration, Instant};

const DOMAIN: &str = "vgpu-round-c00";

pub fn publish_base(root: &Path, commands: &mut impl Commands, journal: &mut Journal, id: &str) -> io::Result<()> {
    lifecycle::no_open_round(&journal.state, "a round is open; close it before publishing")?;
    proof::publishable(root, &journal.state, id)?;
    journal.append("base", &format!("base/{id}"), "published", json!({}))?;
    retention::retire(root, commands, journal)
}

pub fn build_recipe(
    root: &Path,
    commands: &mut impl Commands,
    journal: &mut Journal,
    name: &str,
    recipe: &Recipe,
    runner_digest: &str,
    publish: bool,
) -> io::Result<(u8, Value)> {
    if !super::custody_taken(&journal.state) {
        return Err(refuse("custody not taken (10.2)"));
    }
    lifecycle::builder_preflight(&journal.state)?;
    let input_id = format!("input/runner/{}", recipe.runner_tool_id());
    let runner_path = root
        .join("inputs/runner")
        .join(recipe.runner_tool_id())
        .join("rounds-runner.exe");
    if !journal
        .state
        .get(&input_id)
        .is_some_and(|entry| entry["op"] == "created")
        || runner_path.canonicalize().ok().as_deref()
            != Some(&root.canonicalize()?.join(runner_path.strip_prefix(root).unwrap()))
        || !runner_path.is_file()
    {
        return Err(refuse("staged runner is missing or is outside its input directory"));
    }
    let runner = fs::read(&runner_path).map_err(|error| {
        if error.kind() == io::ErrorKind::NotFound {
            refuse("staged runner is missing")
        } else {
            error
        }
    })?;
    if crate::sha256(runner.as_slice())? != runner_digest {
        return Err(refuse("staged runner digest differs"));
    }
    let iso = Path::new(&recipe.virtio_win.iso);
    let config: Value = serde_json::from_slice(&fs::read(root.join("config.json"))?)?;
    let required = |value: &Value| {
        value
            .as_str()
            .map(str::to_owned)
            .ok_or_else(|| io::Error::other("missing builder configuration"))
    };
    // Verify the pinned installer on the host before any host or guest step.
    let firefox = firefox_installer(root, &config, recipe)?;
    let mdev = required(&config["slots"]["c01"]["mdev"])?;
    if !output(commands, &["mdevctl", "list", "-d"])?
        .lines()
        .any(|line| line.split_whitespace().next() == Some(&mdev))
    {
        return Err(refuse("builder mdev is not defined"));
    }
    let swtpm = required(&config["swtpm_root"])?;
    let parent = crate::base::read_record(root, recipe.parent())?.unwrap_or_default();
    let media = parent["components"]["balloon_driver"] != recipe.virtio_win.balloon_driver_version;
    let inactive = output(commands, &["virsh", "dumpxml", "--inactive", DOMAIN])?;
    let dir = lifecycle::slot_dir(root, "c00")?;
    let xml = builder_media_xml(&inactive, &dir, media)?;
    let start = StartConfig {
        slot: "c00",
        root,
        mdev: &mdev,
        swtpm_root: Path::new(&swtpm),
        agent_timeout: Duration::from_secs(config["agent_timeout_s"].as_u64().unwrap_or(900).min(900)),
    };
    let shutdown = Duration::from_secs(config["shutdown_timeout_s"].as_u64().unwrap_or(300).min(300));
    let build = lifecycle::prepare_build(
        commands,
        journal,
        &SupportBuild {
            start,
            iso,
            domain_xml: &xml,
        },
        Some(RecipeBuild {
            parent: recipe.parent(),
            media,
            iso_digest: &recipe.virtio_win.sha256,
            fields: json!({
                "tool":"rounds","recipe":name,"recipe_sha256":crate::sha256(recipe.canonical()?.as_slice())?,
                "runner_input":input_id,
            }),
        }),
        Path::exists,
        std::thread::sleep,
    )?;
    let id = build.strip_prefix("build/").unwrap();
    let evidence = root.join("evidence").join(&build);
    let clean = |commands: &mut _| {
        let began = Instant::now();
        super::stop::clean_shutdown(commands, DOMAIN, shutdown, std::thread::sleep, || began.elapsed()).map(|_| ())
    };
    let restart = |commands: &mut _| {
        clean(commands)?;
        match super::start::start_domain(
            commands,
            &StartConfig {
                slot: "c00",
                root,
                mdev: &mdev,
                swtpm_root: Path::new(&swtpm),
                agent_timeout: Duration::from_secs(config["agent_timeout_s"].as_u64().unwrap_or(900).min(900)),
            },
            Path::exists,
            std::thread::sleep,
        )? {
            StartOutcome::Ready => Ok(()),
            StartOutcome::EndedBeforeAgent => Err(io::Error::other("builder stopped before QGA was ready")),
        }
    };
    let mut step = "guest-configuration";
    let mut tidy = Vec::new();
    let mut verified_boot = 0;
    let mut proof = proof::Proof::prepared(id);

    let evidence_id = format!("evidence/{build}");
    let result: io::Result<(u8, Value)> = (|| {
        journal.append("evidence", &evidence_id, "intent", json!({"path":evidence}))?;
        fs::create_dir_all(&evidence)?;
        write_new(&evidence.join("recipe.json"), &recipe.canonical()?)?;
        let mut guest = GuestEvidence::new(commands, &evidence, id)?;
        let notifications = super::configure_base_guest(
            &mut guest,
            &runner,
            recipe,
            |sddl| write_new(&evidence.join("wuauserv-original.sddl"), sddl.as_bytes()),
            media.then_some(|guest: &mut GuestEvidence<'_, _>| {
                install_balloon(guest)?;
                guest.restart(restart)
            }),
            |guest| {
                if let Some((installer, msi)) = &firefox {
                    let exit = super::base_guest::install_firefox(guest, msi, installer.path)?;
                    let row = json!([{
                        "browser":"firefox","installer":installer.installer,"sha256":installer.sha256,
                        "bytes":msi.len(),"exit_code":exit,
                    }]);
                    write_new(
                        &evidence.join("browser-installers.json"),
                        &serde_json::to_vec_pretty(&row)?,
                    )?;
                }
                tidy = tidy_guest(guest);
                guest.restart(restart)?;
                verified_boot = guest.start_final_verification(&evidence)?;
                Ok(())
            },
        )?;
        proof.guest_configured(media, &tidy, guest.boot);
        journal.append("evidence", &evidence_id, "created", json!({}))?;
        step = "runner-lost";
        let mut gate = gate::evaluate(commands, recipe, runner_digest, &parent)?;
        gate.components.registry.extend(notifications);
        let checked = json!({"pins":gate.pins,"mismatches":gate.mismatches});
        write_new(
            &evidence.join("runner-gate.json"),
            &serde_json::to_vec_pretty(&checked)?,
        )?;
        if !gate.mismatches.is_empty() {
            return Ok((1, json!({"build":checked})));
        }
        proof.passed(proof::Step::RunnerGate);
        let record = Record::new(
            id.into(),
            name.into(),
            recipe,
            gate.components,
            json!({"result":"pass","ts":utc_now(),"detail":{"pins":gate.pins}}),
        )?;
        step = "clean-shutdown";
        let began = Instant::now();
        super::stop::clean_shutdown_with(
            commands,
            DOMAIN,
            shutdown,
            std::thread::sleep,
            || began.elapsed(),
            |commands, remaining| shutdown_verified_boot(commands, verified_boot, remaining),
        )?;
        proof.passed(proof::Step::CleanShutdown);
        step = "convert";
        finish(root, commands, journal, &dir, &record)?;
        proof.passed(proof::Step::BaseCopy);
        cleanup_builder(journal, &build, &dir)?;
        proof.passed(proof::Step::Cleanup);
        journal.append("build", &build, "removed", proof.seal(root)?)?;
        step = "publish";
        if publish {
            publish_base(root, commands, journal, id)?;
        }
        let mut block = record.result_block();
        block["tidy"] = json!(tidy);
        Ok((0, json!({"build":block})))
    })();
    let mut result = result;
    let failed = !matches!(&result, Ok((0, _)));
    if failed && super::pending_build(&journal.state[&build]) {
        if journal.state[&build]["op"] != "removing" {
            journal.append("build", &build, "failed", json!({"keep":true}))?;
        }
        if let Err(cleanup) = stop_failed_builder(commands) {
            let cause = match &result {
                Ok((_, data)) => data.to_string(),
                Err(error) => error.to_string(),
            };
            result = Err(io::Error::other(format!(
                "{cause}; builder cleanup failed: {cleanup}; files retained"
            )));
        }
    }
    if journal
        .state
        .get(&format!("evidence/{build}"))
        .is_some_and(|entry| entry["op"] == "intent")
        && evidence.is_dir()
    {
        journal.append("evidence", &format!("evidence/{build}"), "created", json!({}))?;
    }
    Ok(result.unwrap_or_else(|error: io::Error| {
        (
            1,
            json!({"build":{
                "step":step,"exit_code":null,"stderr_tail":[],"detail":error.to_string(),"tidy":tidy
            }}),
        )
    }))
}

/// Read the recipe's Firefox MSI from an input root and require its pinned digest.
fn firefox_installer<'a>(
    root: &Path,
    config: &Value,
    recipe: &'a Recipe,
) -> io::Result<Option<(FirefoxInstaller<'a>, Vec<u8>)>> {
    let Some(installer) = recipe.firefox_installer() else {
        return Ok(None);
    };
    let path = lifecycle::input_file(root, config, Path::new(installer.installer), "Firefox installer")?;
    let msi = fs::read(path)?;
    if crate::sha256(msi.as_slice())? != installer.sha256 {
        return Err(refuse("Firefox installer digest differs"));
    }
    Ok(Some((installer, msi)))
}

// Windows reports the current boot's last boot time via Win32_OperatingSystem.
const BOOT_TIME: &str = "$ErrorActionPreference = 'Stop'; \
    $boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToUniversalTime().Ticks;";

fn builder_powershell(commands: &mut impl Commands, script: &str, timeout: Duration) -> io::Result<(i64, Value)> {
    builder_exec(
        commands,
        r"C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe",
        &["-NoProfile", "-NonInteractive", "-Command", script],
        timeout,
    )
}

fn read_boot_time(commands: &mut impl Commands) -> io::Result<u64> {
    let (exit, reply) = builder_powershell(commands, &format!("{BOOT_TIME} $boot"), Duration::from_secs(30))?;
    let bytes = decode_qga_output(reply["out-data"].as_str().unwrap_or_default())?;
    std::str::from_utf8(&bytes)
        .ok()
        .and_then(|text| text.trim().parse::<u64>().ok())
        .filter(|&ticks| exit == 0 && ticks > 0 && reply["out-truncated"] != true)
        .ok_or_else(|| io::Error::other("could not read Windows last boot time"))
}

fn shutdown_verified_boot(commands: &mut impl Commands, verified: u64, remaining: Duration) -> io::Result<()> {
    // Check and request shutdown in the same guest process. A separate host
    // shutdown request could reach a new boot after a successful check.
    let script =
        format!("{BOOT_TIME} if ($boot -ne {verified}) {{ exit 42 }}; shutdown.exe /s /t 0; exit $LASTEXITCODE");
    let (exit, _) = builder_powershell(commands, &script, remaining.min(Duration::from_secs(30)))?;
    match exit {
        0 => Ok(()),
        42 => Err(io::Error::other(
            "Windows rebooted after final Update verification began",
        )),
        _ => Err(io::Error::other(format!("verified Windows shutdown exited {exit}"))),
    }
}

fn stop_failed_builder(commands: &mut impl Commands) -> io::Result<()> {
    let run = |cmd: &mut _, argv: &[&str]| checked_output(Commands::cleanup(cmd, argv, Duration::from_secs(30))?, argv);
    let query = ["virsh", "domstate", DOMAIN];
    if run(commands, &query)?.trim() != "shut off" {
        run(commands, &["virsh", "destroy", DOMAIN])?;
        if run(commands, &query)?.trim() != "shut off" {
            return Err(io::Error::other("builder remains active"));
        }
    }
    super::stop::stop_tpm_after_failure(commands, DOMAIN)
}

struct GuestEvidence<'a, C> {
    commands: &'a mut C,
    log: File,
    build_id: &'a str,
    boot: u32,
}

impl<'a, C: Commands> GuestEvidence<'a, C> {
    fn new(commands: &'a mut C, evidence: &Path, build_id: &'a str) -> io::Result<Self> {
        Ok(Self {
            commands,
            build_id,
            boot: 1,
            log: Self::open_log(evidence, "qga.jsonl")?,
        })
    }

    fn restart(&mut self, restart: impl FnOnce(&mut C) -> io::Result<()>) -> io::Result<()> {
        restart(self.commands)?;
        self.boot += 1;
        Ok(())
    }

    fn start_final_verification(&mut self, evidence: &Path) -> io::Result<u64> {
        let log = Self::open_log(evidence, "final-update.jsonl")?;
        let boot_time = read_boot_time(self)?;
        self.log = log;
        Ok(boot_time)
    }

    fn open_log(evidence: &Path, name: &str) -> io::Result<File> {
        let log = OpenOptions::new()
            .create_new(true)
            .write(true)
            .open(evidence.join(name))?;
        File::open(evidence)?.sync_all()?;
        Ok(log)
    }
}

impl<C: Commands> Commands for GuestEvidence<'_, C> {
    fn run(&mut self, argv: &[&str]) -> io::Result<crate::exchange::Exchange> {
        self.run_with_timeout(argv, Duration::from_secs(30))
    }

    fn run_with_timeout(&mut self, argv: &[&str], timeout: Duration) -> io::Result<crate::exchange::Exchange> {
        let reply = self.commands.run_with_timeout(argv, timeout);
        let request: Value = serde_json::from_str(argv.last().copied().unwrap_or_default())?;
        // Never duplicate the runner executable in the evidence log.
        if !matches!(
            request["execute"].as_str(),
            Some("guest-file-write" | "guest-file-read")
        ) {
            let mut row = match &reply {
                Ok(reply) => json!({"request":request,"exit":reply.exit,"stdout":reply.stdout,"stderr":reply.stderr}),
                Err(error) => json!({"request":request,"error":error.to_string()}),
            };
            row["build_id"] = json!(self.build_id);
            row["boot"] = json!(self.boot);
            serde_json::to_writer(&mut self.log, &row)?;
            self.log.write_all(b"\n")?;
            self.log.sync_data()?;
        }
        reply
    }
}

fn builder_media_xml(xml: &str, dir: &Path, media: bool) -> io::Result<String> {
    let doc = roxmltree::Document::parse(xml).map_err(io::Error::other)?;
    let devices = doc
        .root_element()
        .children()
        .find(|node| node.has_tag_name("devices"))
        .ok_or_else(|| io::Error::other("builder XML lacks devices"))?;
    let mut xml = xml.to_owned();
    for cdrom in devices
        .children()
        .filter(|node| node.has_tag_name("disk") && node.attribute("device") == Some("cdrom"))
        .collect::<Vec<_>>()
        .into_iter()
        .rev()
    {
        xml.replace_range(cdrom.range(), "");
    }
    if media {
        let position = xml
            .find("</devices>")
            .ok_or_else(|| io::Error::other("builder XML lacks device end"))?;
        let source = dir
            .join("media/support.iso")
            .to_str()
            .ok_or_else(|| io::Error::other("invalid media path"))?
            .replace('&', "&amp;")
            .replace('\'', "&apos;")
            .replace('<', "&lt;");
        xml.insert_str(position, &format!(
            "<disk type='file' device='cdrom'><driver name='qemu' type='raw'/><source file='{source}'/><target dev='sdb' bus='sata'/><readonly/><address type='drive' controller='0' bus='0' target='0' unit='1'/></disk>"
        ));
    }
    Ok(xml)
}

fn install_balloon(commands: &mut impl Commands) -> io::Result<()> {
    let source = super::balloon_locate(&mut super::BuilderBalloonProbe(commands))?;
    let inf = format!(r"{}\balloon.inf", source.trim_end_matches('\\'));
    fn exec(
        commands: &mut impl Commands,
        program: &str,
        args: &[&str],
        seconds: u64,
        accepted: &[i64],
    ) -> io::Result<i64> {
        let (exit, _) = builder_exec(commands, program, args, Duration::from_secs(seconds))?;
        if accepted.contains(&exit) {
            Ok(exit)
        } else {
            Err(io::Error::other(format!("{program} exited {exit}")))
        }
    }

    const DIR: &str = r"C:\Program Files\VirtioBalloon";
    const BIN: &str = r"C:\Program Files\VirtioBalloon\blnsvr.exe";
    // 259 (ERROR_NO_MORE_ITEMS) can mean the installed driver needed no update.
    // The runner gate still verifies the bound driver version and BalloonService.
    exec(
        commands,
        "pnputil.exe",
        &["/add-driver", &inf, "/install"],
        300,
        &[0, 259, 3010],
    )?;
    if exec(commands, "sc.exe", &["query", "BalloonService"], 60, &[0, 1060])? == 0 {
        exec(commands, BIN, &["-u"], 60, &[0])?;
    }
    let source = source.trim_end_matches('\\');
    let copy = format!(
        r"$ErrorActionPreference = 'Stop'; [void][IO.Directory]::CreateDirectory('{DIR}'); Copy-Item -LiteralPath '{source}\blnsvr.exe' -Destination '{BIN}' -Force"
    );
    let (exit, reply) = builder_powershell(commands, &copy, Duration::from_secs(120))?;
    if exit != 0 {
        let stdout = decode_qga_output(reply["out-data"].as_str().unwrap_or_default())?;
        let stderr = decode_qga_output(reply["err-data"].as_str().unwrap_or_default())?;
        return Err(io::Error::other(format!(
            "balloon copy exited {exit}\nstdout: {}\nstderr: {}",
            String::from_utf8_lossy(&stdout),
            String::from_utf8_lossy(&stderr),
        )));
    }
    exec(commands, BIN, &["-i"], 60, &[0])?;
    exec(
        commands,
        "sc.exe",
        &["config", "BalloonService", "start=", "auto"],
        60,
        &[0],
    )?;
    Ok(())
}

const TIDY: [(&str, &[&str], u64); 6] = [
    ("wevtutil.exe", &["cl", "System"], 60),
    ("wevtutil.exe", &["cl", "Application"], 60),
    ("wevtutil.exe", &["cl", "Setup"], 60),
    ("wevtutil.exe", &["cl", "Security"], 60),
    (
        "wevtutil.exe",
        &["cl", "Microsoft-Windows-Kernel-PnP/Configuration"],
        60,
    ),
    ("defrag.exe", &["C:", "/L"], 600),
];

fn tidy_guest(commands: &mut impl Commands) -> Vec<Value> {
    TIDY.iter()
        .map(
            |&(program, args, seconds)| match builder_exec(commands, program, args, Duration::from_secs(seconds)) {
                Ok((exit, _)) => json!({"program":program,"args":args,"exit_code":exit}),
                Err(error) => json!({"program":program,"args":args,"error":error.to_string()}),
            },
        )
        .collect()
}

fn finish(
    root: &Path,
    commands: &mut impl Commands,
    journal: &mut Journal,
    dir: &Path,
    record: &Record,
) -> io::Result<()> {
    let bases = lifecycle::fixed_dir(root, &root.join("bases"))?;
    let dest = bases.join(&record.id);
    let id = format!("base/{}", record.id);
    journal.append(
        "base",
        &id,
        "intent",
        json!({"path":dest,"parent":format!("base/{}",record.parent)}),
    )?;
    fs::create_dir(&dest)?;
    for disk in ["disk.qcow2", "work.qcow2"] {
        let source = dir.join(disk);
        let target = dest.join(disk);
        let argv = [
            "nice",
            "-n",
            "19",
            "ionice",
            "-c2",
            "-n7",
            "qemu-img",
            "convert",
            "-O",
            "qcow2",
            source.to_str().unwrap(),
            target.to_str().unwrap(),
        ];
        checked_output(commands.run_with_timeout(&argv, Duration::from_secs(7200))?, &argv)?;
        fs::set_permissions(&target, fs::Permissions::from_mode(0o444))?;
        File::open(target)?.sync_all()?;
    }
    fs::copy(dir.join("nvram.fd"), dest.join("nvram.fd"))?;
    File::open(dest.join("nvram.fd"))?.sync_all()?;
    lifecycle::copy_tpm(&dir.join("tpm-state"), &dest.join("tpm-state"))?;
    output(
        commands,
        &["chown", "-R", "libvirt-qemu:libvirt-qemu", dest.to_str().unwrap()],
    )?;
    let temp = dest.join("base.json.tmp");
    write_new(&temp, &serde_json::to_vec_pretty(record)?)?;
    fs::rename(temp, dest.join("base.json"))?;
    File::open(&dest)?.sync_all()?;
    File::open(&bases)?.sync_all()?;
    journal.append("base", &id, "created", json!({}))?;
    Ok(())
}

fn cleanup_builder(journal: &mut Journal, build: &str, dir: &Path) -> io::Result<()> {
    let paths = journal.state[build]["paths"]
        .as_array()
        .cloned()
        .ok_or_else(|| io::Error::other("build lacks cleanup paths"))?;
    journal.append("build", build, "removing", json!({}))?;
    for path in paths {
        let path = Path::new(path.as_str().ok_or_else(|| io::Error::other("invalid build path"))?);
        if path.parent() != Some(dir) {
            return Err(io::Error::other("invalid build cleanup path"));
        }
        lifecycle::remove(path)?;
    }
    File::open(dir)?.sync_all()
}
