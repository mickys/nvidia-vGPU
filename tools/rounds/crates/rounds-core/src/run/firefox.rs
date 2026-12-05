//! Compose the managed Firefox workload and strict receipts under registry custody.

use super::qualification::{self, Capture, CollectorKind, Input, Judgment, Outcome, Qualification, Request};
use crate::{
    browser_checkpoint::{self, CheckpointCapture, CheckpointError},
    collectors::{
        ci_bookmark::filetime_utc,
        firefox_gpu_activity::utc,
        strict_firefox::{Failure, Result},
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
    let mut launch_report = None;
    let mut canvas_report = None;
    let mut workload_report = None;
    let mut completed = None;
    let mut inputs = Vec::new();
    let mut attempt_started = false;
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
            canvas_report = Some(
                match visible_canvas::collect(&launch, first.capture(), complete.capture()) {
                    Ok([first, complete]) => with_detail(
                        "both visible canvas checkpoints passed",
                        json!({
                            "frame1":{"quad":first.quad,"marker":first.marker},
                            "complete":{"quad":complete.quad,"marker":complete.marker},
                        }),
                    ),
                    Err(reason) => Judgment::new(Outcome::Fail, reason),
                },
            );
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
        |launch| launch_report = Some(with_detail("verified native launch boundary", json!(launch))),
        &mut attempt_started,
    );
    let (strict, pci) = match result {
        Ok(activity) => {
            let pci = activity
                .first()
                .and_then(|row| row.pci.strip_prefix("10de:"))
                .and_then(|id| u16::from_str_radix(id, 16).ok());
            (
                with_detail(
                    "verified strict hardware activity",
                    json!(
                        activity
                            .iter()
                            .map(|row| json!({"luid":row.luid,"pci":row.pci,"samples":row.samples}))
                            .collect::<Vec<_>>()
                    ),
                ),
                pci,
            )
        }
        Err(error) => (verdict(error), None),
    };
    let mut workload = workload_report.unwrap_or_else(|| Judgment::new(strict.outcome, &strict.reason));
    if let Some((first, complete)) = completed {
        match renderer(&first, &complete, pci.unwrap_or_default()) {
            Ok(name) if workload.outcome == Outcome::Pass => workload.detail["renderer"] = json!(name),
            Ok(_) => {}
            Err(error) => qualification::take_worse(&mut workload, verdict(error)),
        }
    }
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
    // Publish only files from this exclusive acquisition. An early refusal
    // can leave an older attempt directory at the requested path.
    if attempt_started {
        for (name, collectors) in report_bindings {
            match std::fs::read(path.join(name)) {
                Ok(bytes) => inputs.push(input(request, name, bytes, collectors)),
                Err(error) if error.kind() == io::ErrorKind::NotFound => {}
                Err(error) => return Err(error),
            }
        }
    }
    let missing = || match strict.outcome {
        Outcome::Pass => Judgment::new(Outcome::Infra, "required Firefox collector verdict missing"),
        outcome => Judgment::new(outcome, &strict.reason),
    };
    let mut canvas_report = Some(canvas_report.unwrap_or_else(missing));
    let mut launch_report = Some(launch_report.unwrap_or_else(missing));
    let mut strict_report = Some(strict);
    let output = qualification::dispatch(
        request,
        Capture {
            plan: request.plan,
            custody: request.custody.clone(),
            workload: Some(workload),
            inputs,
            exec: None,
        },
        |kind, _sealed| {
            let judgment = match kind {
                CollectorKind::VisibleCanvas => canvas_report.take(),
                CollectorKind::FirefoxLaunchBoundary => launch_report.take(),
                CollectorKind::FirefoxGpuActivity => strict_report.take(),
                _ => None,
            };
            judgment.ok_or_else(|| io::Error::other("missing Firefox collector judgment"))
        },
        &mut publish,
    )?;
    publish(
        format!("evidence/tests/{}/qualification.json", request.custody.test),
        &qualification::plan_report(Some(request.custody), request.plan, &output.judgment)?,
        "report",
    )?;
    Ok((output.judgment, output.collectors))
}
