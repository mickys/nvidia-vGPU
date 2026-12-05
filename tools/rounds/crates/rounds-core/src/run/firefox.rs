//! Compose the managed Firefox workload and strict receipts under registry custody.

use super::qualification::{
    self, Capture, CollectorKind, Input, Judgment, Outcome, Qualification, Request, SealedInput,
};
use crate::{
    browser_checkpoint::{self, CheckpointCapture, CheckpointError},
    collectors::{
        ci_bookmark::filetime_utc,
        firefox_gpu_activity::utc,
        firefox_launch_boundary,
        strict_firefox::{self, Failure, Result},
        strict_firefox_adapter::{self, Acquisition, WorkloadCapture, WorkloadContext},
        visible_canvas,
    },
    managed_browser::ActivityObservation,
    result::Evidence,
    runner_client::Client,
    runner_session::ErrorCode,
};
use serde_json::{Value, json};
use std::io::{self, Read, Write};
use std::time::{Duration, Instant};

pub const WORKLOAD: &str = "windrivers2/tests/browser/angle.html";

const READBACK: [u8; 24] = [
    255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 0, 255, 255, 255, 255, 255, 0, 0, 0, 255,
];

fn verdict(error: Failure) -> Judgment {
    match error {
        Failure::Invalid(reason) => Judgment::new(Outcome::Invalid, reason),
        Failure::Infra(reason) => Judgment::new(Outcome::Infra, reason),
        Failure::Fail(reason) => Judgment::new(Outcome::Fail, reason),
    }
}

fn checkpoint_error(error: CheckpointError) -> Failure {
    match error {
        CheckpointError::Projection(error) => Failure::Invalid(error.message),
        CheckpointError::Acquisition(error) => match error.code {
            ErrorCode::DigestMismatch | ErrorCode::ProtocolMismatch => Failure::Invalid(error.message),
            _ => Failure::Infra(error.message),
        },
    }
}

fn with_detail(reason: &str, detail: Value) -> Judgment {
    Judgment {
        outcome: Outcome::Pass,
        reason: reason.into(),
        detail,
    }
}

fn readback(page: &Value, expected: &[u8]) -> Result<()> {
    let rgba = page["actualRGBA"]
        .as_str()
        .ok_or_else(|| Failure::Infra("UIA readback missing".into()))?;
    if crate::exchange::decode_qga_output(rgba).as_deref().ok() != Some(expected) {
        return Err(Failure::Fail("wrong RGBA readback".into()));
    }
    Ok(())
}

fn renderer(first: &Value, complete: &Value, pci_device: u16) -> Result<String> {
    let renderer = complete["renderer"].as_str().unwrap_or_default();
    if first["renderer"].as_str() != Some(renderer)
        || !renderer.starts_with("ANGLE (")
        || !renderer.contains("Direct3D11")
        || !(renderer.contains("Open Source vGPU WDDM Miniport") || renderer.contains(&format!("0x{pci_device:08X}")))
    {
        return Err(Failure::Fail("wrong or inconsistent Firefox renderer".into()));
    }
    Ok(renderer.to_owned())
}

pub(crate) fn attempt_marker(custody: &qualification::Custody) -> String {
    crate::sha256(serde_json::to_vec(custody).expect("serializable custody").as_slice()).expect("hashing memory")[..32]
        .to_owned()
}

fn check_owner(window: &Value, context: &WorkloadContext<'_>) -> Result<()> {
    if window["hwnd"] != context.hwnd
        || window["ownerPid"] != context.root_pid
        || window["birth_filetime"] != context.root_birth
    {
        return Err(Failure::Invalid(
            "checkpoint window or owner disagrees with managed launch".into(),
        ));
    }
    Ok(())
}

fn checkpoint<T: Read + Write>(
    client: &mut Client<T>,
    context: &WorkloadContext<'_>,
    deadline: Instant,
    run_id: &str,
    webgl: u8,
    phase: &str,
    samples: &mut Vec<ActivityObservation>,
) -> Result<CheckpointCapture> {
    while Instant::now() < deadline {
        let window =
            browser_checkpoint::observe_window(client, context.start_id, deadline).map_err(checkpoint_error)?;
        check_owner(&window, context)?;
        let page = &window["page"];
        if page.is_object() {
            if page["runId"] != run_id || page["webgl"] != webgl {
                return Err(Failure::Invalid(
                    "UIA checkpoint belongs to a different attempt or mode".into(),
                ));
            }
            if page["status"] == "failed" {
                return Err(Failure::Fail(
                    page["error"].as_str().unwrap_or("Firefox workload failed").into(),
                ));
            }
            if page["presentation"]["phase"] == phase {
                let capture = browser_checkpoint::capture_observed(client, context.start_id, deadline, window)
                    .map_err(checkpoint_error)?;
                check_owner(&capture.metadata["after"], context)?;
                return Ok(capture);
            }
        }
        samples.push(strict_firefox_adapter::sample_activity(
            client,
            context.start_id,
            deadline,
        )?);
        std::thread::sleep(
            deadline
                .saturating_duration_since(Instant::now())
                .min(Duration::from_millis(100)),
        );
    }
    Err(Failure::Infra(format!("missing {phase} checkpoint")))
}

fn timestamp(page: &Value, key: &str) -> Result<Duration> {
    page[key]
        .as_str()
        .and_then(|value| utc(value).ok())
        .ok_or_else(|| Failure::Invalid(format!("invalid Firefox {key} timestamp")))
}

fn input(request: &Request<'_>, name: &str, bytes: Vec<u8>, collectors: &[CollectorKind]) -> Input {
    Input {
        custody: request.custody.clone(),
        inventory: Evidence {
            path: format!(
                "evidence/tests/{}/qualification/{}/{}",
                request.custody.test, request.custody.attempt, name
            ),
            sha256: crate::sha256(bytes.as_slice()).expect("hashing memory"),
            bytes: bytes.len() as u64,
            kind: "capture".into(),
        },
        bytes,
        collectors: collectors.to_vec(),
    }
}

fn retain_checkpoint(
    inputs: &mut Vec<Input>,
    request: &Request<'_>,
    name: &str,
    capture: &CheckpointCapture,
    launch: &visible_canvas::Launch,
) -> Result<()> {
    for (extension, bytes) in [
        ("png", capture.png.clone()),
        (
            "json",
            serde_json::to_vec(&capture.metadata).expect("serializable checkpoint"),
        ),
    ] {
        inputs.push(input(
            request,
            &format!("{name}.{extension}"),
            bytes,
            &[CollectorKind::VisibleCanvas],
        ));
    }
    if !capture
        .checkpoint
        .matches_window_owner(launch)
        .map_err(|why| Failure::Invalid(why.into()))?
    {
        return Err(Failure::Invalid(
            "checkpoint PID or lifetime disagrees with independent launch".into(),
        ));
    }
    Ok(())
}

fn sealed_bytes<'a>(inputs: &[SealedInput<'a>], name: &str) -> Result<&'a [u8]> {
    inputs
        .iter()
        .find(|input| input.inventory.path.rsplit('/').next() == Some(name))
        .map(|input| input.bytes)
        .ok_or_else(|| Failure::Infra(format!("missing sealed Firefox input: {name}")))
}

fn sealed_text<'a>(inputs: &[SealedInput<'a>], name: &str) -> Result<&'a str> {
    std::str::from_utf8(sealed_bytes(inputs, name)?).map_err(|error| Failure::Invalid(error.to_string()))
}

fn launch_input<'a>(inputs: &[SealedInput<'a>]) -> Result<firefox_launch_boundary::Input<'a>> {
    Ok(firefox_launch_boundary::Input {
        capture: sealed_text(inputs, "capture.json")?,
        journal: sealed_text(inputs, "launch.json")?,
        kernel_etl: sealed_bytes(inputs, "kernel.etl")?,
        ci_evtx: sealed_bytes(inputs, "ci.evtx")?,
        kernel_xml: sealed_bytes(inputs, "kernel.xml.txt")?,
        ci_xml: sealed_bytes(inputs, "ci.xml.txt")?,
        receipt: Some(sealed_text(inputs, "launch-receipt.json")?),
        require_native_receipt: true,
    })
}

fn judge_activity(
    context: &strict_firefox::StrictContext,
    inputs: &[SealedInput<'_>],
) -> Result<Vec<crate::collectors::firefox_gpu_activity::Activity>> {
    let native_payload = inputs
        .iter()
        .find(|input| input.inventory.path.ends_with("/native-payload.jsonl"))
        .map(|input| input.bytes);
    strict_firefox::collect_activity(
        launch_input(inputs)?,
        sealed_text(inputs, "activity.json")?,
        sealed_bytes(inputs, "normalized.json")?,
        sealed_text(inputs, "package-pin.json")?,
        sealed_text(inputs, "module-receipt.json")?,
        native_payload,
        context,
    )
}

fn judge_canvas(inputs: &[SealedInput<'_>]) -> Result<Judgment> {
    let launch = serde_json::from_slice(sealed_bytes(inputs, "canvas-launch.json")?)
        .map_err(|error| Failure::Invalid(error.to_string()))?;
    let capture = |name| -> Result<_> {
        let metadata: Value = serde_json::from_slice(sealed_bytes(inputs, &format!("{name}.json"))?)
            .map_err(|error| Failure::Invalid(error.to_string()))?;
        browser_checkpoint::project(
            metadata["before"].clone(),
            metadata["screenshot"].clone(),
            metadata["after"].clone(),
            sealed_bytes(inputs, &format!("{name}.png"))?.to_vec(),
        )
        .map_err(|error| Failure::Invalid(error.message))
    };
    let first = capture("frame1")?;
    let complete = capture("complete")?;
    let [first, complete] = visible_canvas::collect(&launch, first.capture(), complete.capture())
        .map_err(|reason| Failure::Fail(reason.into()))?;
    Ok(with_detail(
        "both visible canvas checkpoints passed",
        json!({
            "frame1":{"quad":first.quad,"marker":first.marker},
            "complete":{"quad":complete.quad,"marker":complete.marker},
        }),
    ))
}

/// Run the accepted registry and collector publication against a leased client.
/// The caller provides a job-staged copy of WORKLOAD and the verified strict acquisition inputs.
pub fn execute<T: Read + Write>(
    client: &mut Client<T>,
    request: &Request<'_>,
    acquisition: Acquisition<'_>,
    staged_workload_url: &str,
    mut publish: impl FnMut(String, &[u8], &str) -> io::Result<()>,
) -> io::Result<(Judgment, Vec<crate::result::Collector>)> {
    let invalid = |reason| Ok((Judgment::new(Outcome::Invalid, reason), vec![]));
    if request.plan != Qualification::Firefox
        || request.manifest.qualification != Some(request.plan)
        || request.manifest.name != request.custody.test
        || request.manifest.validate_qualification().is_err()
        || request.program.is_some()
        || client.hello.boot_id != request.custody.boot
        || client.hello.session_ids.console != Some(request.custody.console_session)
    {
        return invalid("Firefox plan or runner disagrees with registry custody");
    }
    let webgl = if request.manifest.args.get(1).is_some_and(|mode| mode == "1") {
        1
    } else {
        2
    };
    let run_id = attempt_marker(request.custody);
    let args = [format!(
        "{staged_workload_url}?webgl={webgl}&capture=firefox&run={run_id}"
    )];
    let path = acquisition.state.path(acquisition.attempt.evidence_dir)?;
    let acquisition = Acquisition {
        binding: request.binding,
        attempt: strict_firefox_adapter::Attempt {
            browser_args: &args,
            ..acquisition.attempt
        },
        ..acquisition
    };
    let mut workload_report = None;
    let mut completed = None;
    let mut inputs = Vec::new();
    let mut inventory = strict_firefox_adapter::Inventory::new();
    let result = strict_firefox_adapter::acquire_plan(
        client,
        acquisition,
        request.deadline,
        &mut |client, context, deadline| {
            let mut samples = Vec::new();
            let first = checkpoint(client, &context, deadline, &run_id, webgl, "frame1", &mut samples)?;
            let mut launch = first
                .launch(&run_id, webgl, context.launch_utc, context.invoke_utc)
                .map_err(|error| Failure::Invalid(error.message))?;
            launch.owner_created_utc = filetime_utc(context.root_birth)
                .ok_or_else(|| Failure::Invalid("invalid independent Firefox birth time".into()))?;
            retain_checkpoint(&mut inputs, request, "frame1", &first, &launch)?;
            samples.push(strict_firefox_adapter::sample_activity(
                client,
                context.start_id,
                deadline,
            )?);
            let complete = checkpoint(client, &context, deadline, &run_id, webgl, "complete", &mut samples)?;
            retain_checkpoint(&mut inputs, request, "complete", &complete, &launch)?;
            let start = timestamp(&complete.page, "startUtc")?;
            let end = timestamp(&complete.page, "endUtc")?;
            if start != timestamp(&first.page, "startUtc")?
                || start >= end
                || utc(context.invoke_utc).map_or(true, |invoke| start < invoke)
            {
                return Err(Failure::Invalid("checkpoint workload intervals disagree".into()));
            }
            samples.retain(|sample| match utc(&sample.engine_utc) {
                Ok(stamp) => stamp >= start && stamp <= end,
                Err(_) => true,
            });
            inputs.push(input(
                request,
                "canvas-launch.json",
                serde_json::to_vec(&launch).expect("serializable canvas launch"),
                &[CollectorKind::VisibleCanvas],
            ));
            workload_report = Some(
                match readback(&first.page, &READBACK).and_then(|()| readback(&complete.page, &READBACK.repeat(2))) {
                    Ok(()) => with_detail("both workload readbacks passed", json!({"readback": [6, 12]})),
                    Err(error) => verdict(error),
                },
            );
            let start = complete.page["startUtc"].as_str().unwrap().to_owned();
            let end_utc = complete.page["endUtc"].as_str().unwrap().to_owned();
            completed = Some((first.page, complete.page));
            Ok((Some(start), WorkloadCapture { end_utc, samples }))
        },
        &mut inventory,
    );
    let (context, acquisition_failure) = match result {
        Ok(context) => (Some(context), None),
        Err(error) => (None, Some(verdict(error))),
    };
    let workload = workload_report.map_or_else(
        || {
            acquisition_failure.as_ref().map_or_else(
                || Judgment::new(Outcome::Infra, "missing Firefox workload verdict"),
                |failure| Judgment::new(failure.outcome, &failure.reason),
            )
        },
        |workload| {
            let Some(failure) = &acquisition_failure else {
                return workload;
            };
            let mut workload = workload;
            qualification::take_worse(&mut workload, Judgment::new(failure.outcome, &failure.reason));
            workload
        },
    );
    let report_bindings = [
        (
            "outcome.json",
            &[CollectorKind::FirefoxLaunchBoundary, CollectorKind::FirefoxGpuActivity][..],
        ),
        (
            "attempt.json",
            &[
                CollectorKind::VisibleCanvas,
                CollectorKind::FirefoxLaunchBoundary,
                CollectorKind::FirefoxGpuActivity,
            ][..],
        ),
        (
            "drive-mapping.json",
            &[CollectorKind::FirefoxLaunchBoundary, CollectorKind::FirefoxGpuActivity],
        ),
        (
            "launch-receipt.json",
            &[CollectorKind::FirefoxLaunchBoundary, CollectorKind::FirefoxGpuActivity],
        ),
        (
            "launch.json",
            &[CollectorKind::FirefoxLaunchBoundary, CollectorKind::FirefoxGpuActivity],
        ),
        ("module-receipt.json", &[CollectorKind::FirefoxGpuActivity]),
        ("activity.json", &[CollectorKind::FirefoxGpuActivity]),
        ("package-pin.json", &[CollectorKind::FirefoxGpuActivity]),
        ("osvgpu-wddm-umd.dll.trust.json", &[CollectorKind::FirefoxGpuActivity]),
        (
            "osvgpu-shader-compiler.dll.trust.json",
            &[CollectorKind::FirefoxGpuActivity],
        ),
        ("normalized.json", &[CollectorKind::FirefoxGpuActivity]),
        (
            "capture.json",
            &[CollectorKind::FirefoxLaunchBoundary, CollectorKind::FirefoxGpuActivity],
        ),
        (
            "kernel.etl",
            &[CollectorKind::FirefoxLaunchBoundary, CollectorKind::FirefoxGpuActivity],
        ),
        (
            "ci.evtx",
            &[CollectorKind::FirefoxLaunchBoundary, CollectorKind::FirefoxGpuActivity],
        ),
        (
            "kernel.xml.txt",
            &[CollectorKind::FirefoxLaunchBoundary, CollectorKind::FirefoxGpuActivity],
        ),
        (
            "ci.xml.txt",
            &[CollectorKind::FirefoxLaunchBoundary, CollectorKind::FirefoxGpuActivity],
        ),
        ("native-payload.jsonl", &[CollectorKind::FirefoxGpuActivity]),
    ];
    for (name, collectors) in report_bindings {
        let Some(seal) = inventory.get(name) else { continue };
        let mut captured = input(request, name, Vec::new(), collectors);
        captured.inventory.sha256.clone_from(&seal.sha256);
        captured.inventory.bytes = seal.bytes;
        match std::fs::File::open(path.join(name)) {
            Ok(file) => {
                file.take(seal.bytes + 1).read_to_end(&mut captured.bytes)?;
            }
            Err(error) if error.kind() == io::ErrorKind::NotFound => {}
            Err(error) => return Err(error),
        }
        inputs.push(captured);
    }
    let check_retained = || {
        for (name, seal) in &inventory {
            let file = std::fs::File::open(path.join(name));
            let matches = file.is_ok_and(|file| {
                file.metadata().is_ok_and(|meta| meta.len() == seal.bytes)
                    && crate::sha256(file.take(seal.bytes + 1)).is_ok_and(|digest| digest == seal.sha256)
            });
            if !matches {
                return Err(Judgment::new(
                    Outcome::Invalid,
                    format!("retained Firefox evidence changed: {name}"),
                ));
            }
        }
        Ok(())
    };
    let mut pci = None;
    let mut output = qualification::dispatch_checked(
        request,
        Capture {
            plan: request.plan,
            custody: request.custody.clone(),
            workload: Some(workload),
            inputs,
            exec: None,
        },
        |kind, sealed| {
            let judgment = match kind {
                CollectorKind::VisibleCanvas => judge_canvas(sealed),
                CollectorKind::FirefoxLaunchBoundary => {
                    if context.is_none() {
                        return Ok(acquisition_failure.as_ref().map_or_else(
                            || Judgment::new(Outcome::Infra, "missing launch acquisition"),
                            |failure| Judgment::new(failure.outcome, &failure.reason),
                        ));
                    }
                    launch_input(sealed).and_then(|input| {
                        firefox_launch_boundary::collect(&input)
                            .map(|report| with_detail("verified native launch boundary", json!(report)))
                            .map_err(|error| Failure::Invalid(error.0))
                    })
                }
                CollectorKind::FirefoxGpuActivity => match &context {
                    Some(context) => judge_activity(context, sealed).map(|activity| {
                        pci = activity
                            .first()
                            .and_then(|row| row.pci.strip_prefix("10de:"))
                            .and_then(|id| u16::from_str_radix(id, 16).ok());
                        with_detail(
                            "verified strict hardware activity",
                            json!(
                                activity
                                    .iter()
                                    .map(|row| json!({"luid":row.luid,"pci":row.pci,"samples":row.samples}))
                                    .collect::<Vec<_>>()
                            ),
                        )
                    }),
                    None => Err(Failure::Infra("missing strict Firefox acquisition".into())),
                },
                _ => Err(Failure::Infra("unknown Firefox collector".into())),
            };
            Ok(judgment.unwrap_or_else(verdict))
        },
        &mut publish,
        Some(&check_retained),
    )?;
    if let Some((first, complete)) = completed {
        match renderer(&first, &complete, pci.unwrap_or_default()) {
            Ok(name) if output.judgment.outcome == Outcome::Pass => output.judgment.detail["renderer"] = json!(name),
            Ok(_) => {}
            Err(error) => qualification::take_worse(&mut output.judgment, verdict(error)),
        }
    }
    publish(
        format!("evidence/tests/{}/qualification.json", request.custody.test),
        &qualification::plan_report(Some(request.custody), request.plan, &output.judgment)?,
        "report",
    )?;
    Ok((output.judgment, output.collectors))
}
