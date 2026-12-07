//! Shared acquisition and collector boundary for interactive qualification.
use crate::manifests::TestManifest;
pub use crate::manifests::{CollectorKind, Qualification, VerdictOwner};
use crate::result::{Binding, Collector, Evidence, TestStatus};
use std::collections::BTreeSet;
use std::io;
use std::time::Instant;

mod display;
mod drag_flip;
mod dwm;
mod edge;

#[derive(Clone, Debug, Eq, PartialEq, serde::Serialize)]
pub struct Custody {
    pub job: String,
    pub test: String,
    pub attempt: u32,
    pub manifest_sha256: String,
    pub child: String,
    pub boot: String,
    pub console_session: u32,
}

pub struct Request<'a> {
    pub plan: Qualification,
    pub slot: &'a str,
    pub manifest: &'a TestManifest,
    pub custody: &'a Custody,
    pub binding: &'a Binding,
    pub deadline: Instant,
    pub program: Option<ApprovedProgram<'a>>,
}

#[derive(Clone, Copy)]
pub struct ApprovedProgram<'a> {
    pub guest_path: &'a str,
    pub sha256: &'a str,
}

/// Receipt metadata comes from acquisition, independently of the payload.
pub struct Input {
    pub custody: Custody,
    pub inventory: Evidence,
    pub bytes: Vec<u8>,
    pub collectors: Vec<CollectorKind>,
}

pub struct Capture {
    pub plan: Qualification,
    pub custody: Custody,
    pub workload: Option<Judgment>,
    pub inputs: Vec<Input>,
    pub exec: Option<Execution>,
}

pub enum Execution {
    Exited {
        exit_code: i32,
        stdout: Vec<u8>,
        stderr: Vec<u8>,
    },
    Deadline,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq, serde::Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Outcome {
    Pass,
    Fail,
    Infra,
    Invalid,
}

impl Outcome {
    pub(crate) fn test_status(self) -> TestStatus {
        match self {
            Self::Pass => TestStatus::Pass,
            Self::Fail => TestStatus::Fail,
            Self::Infra => TestStatus::Infra,
            Self::Invalid => TestStatus::Invalid,
        }
    }

    fn name(self) -> &'static str {
        match self {
            Self::Pass => "pass",
            Self::Fail => "fail",
            Self::Infra => "infra",
            Self::Invalid => "invalid",
        }
    }
}

#[derive(serde::Serialize)]
pub struct Judgment {
    pub outcome: Outcome,
    pub reason: String,
    pub detail: serde_json::Value,
}

impl Judgment {
    pub fn new(outcome: Outcome, reason: impl Into<String>) -> Self {
        Self {
            outcome,
            reason: reason.into(),
            detail: serde_json::Value::Null,
        }
    }
}

/// A collector can only see inputs whose custody, length and digest have passed
/// verification. The original bytes reach the decoder unchanged.
pub struct SealedInput<'a> {
    pub inventory: &'a Evidence,
    pub bytes: &'a [u8],
}

#[derive(serde::Serialize)]
struct Report<'a> {
    custody: &'a Custody,
    collector: CollectorKind,
    inputs: Vec<&'a Evidence>,
    judgment: &'a Judgment,
}

impl Capture {
    fn verify(&self, request: &Request<'_>) -> Result<(), Judgment> {
        let invalid = |reason| Judgment::new(Outcome::Invalid, reason);
        if self.plan != request.plan || &self.custody != request.custody {
            return Err(invalid("qualification plan or capture custody mismatch"));
        }
        if request.program.is_none() && self.exec.is_some() {
            return Err(invalid("no-program qualification reported a probe exit"));
        }
        let prefix = format!("evidence/tests/{}/", request.custody.test);
        let mut paths = BTreeSet::new();
        for input in &self.inputs {
            if &input.custody != request.custody {
                return Err(invalid("qualification input custody mismatch"));
            }
            if !input
                .inventory
                .path
                .strip_prefix(&prefix)
                .is_some_and(|tail| tail.starts_with("qualification/"))
                || crate::result::evidence_path(&input.inventory.path).is_err()
                || !paths.insert(&input.inventory.path)
            {
                return Err(invalid("invalid or duplicate qualification input path"));
            }
            let mut collectors = BTreeSet::new();
            if input
                .collectors
                .iter()
                .any(|kind| !request.plan.collectors().contains(kind) || !collectors.insert(kind))
            {
                return Err(invalid("wrong or duplicate input collector binding"));
            }
            if input.inventory.bytes != input.bytes.len() as u64
                || crate::sha256(input.bytes.as_slice()).ok().as_deref() != Some(&input.inventory.sha256)
            {
                return Err(invalid("qualification input size or digest mismatch"));
            }
        }
        Ok(())
    }
}

pub(super) struct Dispatch {
    pub judgment: Judgment,
    pub collectors: Vec<Collector>,
    pub exec: Option<Execution>,
}

pub(super) fn dispatch(
    request: &Request<'_>,
    capture: Capture,
    judge: impl FnMut(CollectorKind, &[SealedInput<'_>]) -> io::Result<Judgment>,
    publish: impl FnMut(String, &[u8], &str) -> io::Result<()>,
) -> io::Result<Dispatch> {
    dispatch_checked(request, capture, judge, publish, None)
}

type RetainedCheck<'a> = &'a dyn Fn() -> Result<(), Judgment>;

/// For acquisitions with retained files, hold reports until the retained files
/// have been checked again at the publication boundary.
pub(super) fn dispatch_checked(
    request: &Request<'_>,
    capture: Capture,
    mut judge: impl FnMut(CollectorKind, &[SealedInput<'_>]) -> io::Result<Judgment>,
    mut publish: impl FnMut(String, &[u8], &str) -> io::Result<()>,
    check_retained: Option<RetainedCheck<'_>>,
) -> io::Result<Dispatch> {
    if let Err(judgment) = capture.verify(request) {
        return Ok(Dispatch {
            judgment,
            collectors: vec![],
            exec: None,
        });
    }
    let Capture {
        workload, inputs, exec, ..
    } = capture;
    let mut judgment = workload.unwrap_or_else(|| match request.plan.verdict_owner() {
        VerdictOwner::Plan => Judgment::new(Outcome::Infra, "missing qualification workload verdict"),
        VerdictOwner::Collector => Judgment::new(Outcome::Pass, "verified acquisition"),
    });
    let confirmed_deadline = matches!(exec, Some(Execution::Deadline));
    if confirmed_deadline {
        take_worse(
            &mut judgment,
            Judgment::new(Outcome::Fail, "confirmed qualification program deadline"),
        );
    }
    let mut collectors = Vec::new();
    let mut launch = None;
    let mut reports = Vec::new();
    if check_retained.is_none() {
        for input in &inputs {
            publish(input.inventory.path.clone(), &input.bytes, &input.inventory.kind)?;
        }
    }
    for &kind in request.plan.collectors() {
        let sealed: Vec<_> = inputs
            .iter()
            .filter(|input| input.collectors.contains(&kind))
            .map(|input| SealedInput {
                inventory: &input.inventory,
                bytes: &input.bytes,
            })
            .collect();
        let expired = Instant::now() >= request.deadline;
        let collected = if sealed.is_empty() {
            Judgment::new(Outcome::Infra, format!("missing {} acquisition", kind.name()))
        } else if kind == CollectorKind::FirefoxGpuActivity
            && let Some(outcome) = launch.filter(|outcome| *outcome != Outcome::Pass)
        {
            Judgment::new(outcome, "strict Firefox activity requires a verified launch boundary")
        } else if expired {
            Judgment::new(
                Outcome::Infra,
                "qualification deadline elapsed before collector dispatch",
            )
        } else {
            match judge(kind, &sealed) {
                Ok(verdict) if Instant::now() < request.deadline => verdict,
                Ok(_) => Judgment::new(Outcome::Infra, "collector exceeded qualification deadline"),
                Err(error) => Judgment::new(Outcome::Infra, error.to_string()),
            }
        };
        if kind == CollectorKind::FirefoxLaunchBoundary {
            launch = Some(collected.outcome);
        }
        let report_path = format!("evidence/collectors/{}/{}.json", kind.name(), request.custody.test);
        let report = Report {
            custody: request.custody,
            collector: kind,
            inputs: sealed.iter().map(|input| input.inventory).collect(),
            judgment: &collected,
        };
        let report = serde_json::to_vec_pretty(&report)?;
        if check_retained.is_some() {
            reports.push((report_path.clone(), report));
        } else {
            publish(report_path.clone(), &report, "collector")?;
        }
        collectors.push(Collector {
            name: kind.name().into(),
            version: "1".into(),
            status: collected.outcome.name().into(),
            outputs: std::iter::once(report_path)
                .chain(sealed.iter().map(|input| input.inventory.path.clone()))
                .collect(),
        });
        // A confirmed workload timeout can leave no time or frames for the collector.
        if !(confirmed_deadline && (sealed.is_empty() || expired)) {
            take_worse(&mut judgment, collected);
        }
    }
    if Instant::now() >= request.deadline && judgment.outcome == Outcome::Pass {
        take_worse(
            &mut judgment,
            Judgment::new(Outcome::Infra, "qualification deadline elapsed"),
        );
    }
    if let Some(check) = check_retained {
        let rejected = |judgment| Dispatch {
            judgment,
            collectors: vec![],
            exec: None,
        };
        if let Err(judgment) = check() {
            return Ok(rejected(judgment));
        }
        for input in &inputs {
            publish(input.inventory.path.clone(), &input.bytes, &input.inventory.kind)?;
        }
        if let Err(judgment) = check() {
            return Ok(rejected(judgment));
        }
        for (path, report) in reports {
            publish(path, &report, "collector")?;
        }
    }
    Ok(Dispatch {
        judgment,
        collectors,
        exec,
    })
}

pub(super) fn plan_report(custody: Option<&Custody>, plan: Qualification, judgment: &Judgment) -> io::Result<Vec<u8>> {
    Ok(serde_json::to_vec_pretty(
        &serde_json::json!({"custody": custody, "plan": plan, "judgment": judgment}),
    )?)
}

pub(super) fn take_worse(current: &mut Judgment, candidate: Judgment) {
    let rank = |outcome| match outcome {
        Outcome::Pass => 0,
        Outcome::Fail => 1,
        Outcome::Infra => 2,
        Outcome::Invalid => 3,
    };
    if rank(candidate.outcome) > rank(current.outcome) {
        *current = candidate;
    }
}

impl<B: super::Backend> super::Run<'_, '_, '_, B> {
    pub(super) fn qualification_test(
        &mut self,
        index: usize,
        package: &super::Package,
        child: &super::Child,
        plan: Qualification,
        start: Instant,
    ) -> super::StepResult<()> {
        let name = self.block.tests[index].name.clone();
        let (manifest, digest) = &self.dispatch.plan.manifests[&name];
        let attempt = self.block.tests[index].attempt + 1;
        let deadline = start + std::time::Duration::from_secs(u64::from(manifest.timeout_s));
        let backend = self.dispatch.backend;
        let slot = self.slot;
        let mut evidence = Vec::new();
        let mut execution = None;
        let mut identity = None;
        let judged = (|| {
            manifest.validate_qualification().map_err(super::StepError::infra)?;
            if plan == Qualification::DesktopPaint
                && !self.plan_steps(manifest, package, &mut evidence, Some(deadline))?
            {
                return Ok(Judgment::new(Outcome::Fail, "desktop paint prerequisite failed"));
            }
            self.precondition(manifest, package, child, Some(deadline), &mut evidence)?;
            let document = self.job.result_mut();
            let binding = document.binding_block()?;
            let job = document.job_id.clone();
            let runner = self
                .runner
                .as_mut()
                .ok_or_else(|| super::StepError::infra("runner session unavailable"))?;
            let custody = Custody {
                job,
                test: name.clone(),
                attempt,
                manifest_sha256: digest.clone(),
                child: child.id.clone(),
                boot: runner.hello.boot_id.clone(),
                console_session: runner
                    .hello
                    .session_ids
                    .console
                    .ok_or_else(|| super::StepError::infra("qualification has no observed console session"))?,
            };
            identity = Some(custody.clone());
            let program = manifest
                .program
                .as_ref()
                .map(|program| {
                    let guest_path = package
                        .test_paths
                        .get(&format!("tests/{program}"))
                        .ok_or_else(|| super::StepError::infra("missing staged qualification program"))?;
                    let bound = binding
                        .binaries
                        .iter()
                        .find(|binary| {
                            binary.role == crate::result::BinaryRole::Exe
                                && binary.r#match
                                && binary.guest_path.as_ref() == Some(guest_path)
                        })
                        .ok_or_else(|| super::StepError::infra("missing qualification executable binding"))?;
                    Ok::<_, super::StepError>(ApprovedProgram {
                        guest_path,
                        sha256: &bound.expected_sha256,
                    })
                })
                .transpose()?;
            let request = Request {
                plan,
                slot,
                manifest,
                custody: &custody,
                binding: &binding,
                deadline,
                program,
            };
            super::binding_budget(Instant::now(), deadline)?;
            if plan == Qualification::DesktopPaint {
                let attempt = crate::paint::bind(&request, runner)?;
                let tool = runner.hello.runner_tool_id.clone();
                let mut wire = crate::paint::WireRunner::execution(runner)
                    .with_reopen(Box::new(|remaining| backend.connect(slot, &tool, remaining)));
                let result = self.job.dispatch_paint(attempt, &mut wire);
                drop(wire);
                let journal = crate::job::paint_journal(self.dispatch.state, &custody.job)?;
                let prefix = format!("evidence/tests/{name}/paint/");
                let mut outputs = Vec::new();
                for item in crate::paint::evidence(&journal)? {
                    if item.path.starts_with(&prefix) {
                        outputs.push(item.path.clone());
                        evidence.push(item.path.clone());
                        self.job.result_mut().evidence.push(item);
                    }
                }
                let judgment = match result {
                    Ok(outcome) if !outcome.launched => {
                        Judgment::new(Outcome::Infra, "desktop paint refused before launch")
                    }
                    Ok(outcome) if outcome.qualification_exit_code == 0 => {
                        Judgment::new(Outcome::Pass, "verified desktop paint")
                    }
                    Ok(outcome) => Judgment::new(
                        Outcome::Fail,
                        format!("desktop paint exited {}", outcome.qualification_exit_code),
                    ),
                    Err(error) => Judgment::new(Outcome::Infra, error.to_string()),
                };
                if outputs.iter().any(|path| path.ends_with("/judgment.json")) {
                    self.block.collectors.push(Collector {
                        name: CollectorKind::DesktopPaintRecovery.name().into(),
                        version: "1".into(),
                        status: judgment.outcome.name().into(),
                        outputs,
                    });
                }
                return Ok(judgment);
            }
            let capture = if plan == Qualification::WindowDrag {
                drag_flip::drag(runner, &request)
            } else if plan == Qualification::FlipLogon {
                self.acquire_flip(&request, child, package)?
            } else if plan == Qualification::DwmSoak {
                dwm::acquire(runner, &request, child)?
            } else if matches!(plan, Qualification::DesktopUpdates | Qualification::DisplayChanges) {
                display::acquire(runner, &request, child)?
            } else if plan == Qualification::EdgeDesktop {
                let page = self
                    .dispatch
                    .plan
                    .edge_page
                    .as_deref()
                    .ok_or_else(|| super::StepError::infra("missing Edge page from job tree"))?;
                let browsers = backend.verified_browsers(child, deadline.saturating_duration_since(Instant::now()))?;
                edge::acquire(runner, &request, child, page, &browsers)?
            } else {
                match backend.acquire_qualification(runner, &request) {
                    Err(error) if plan == Qualification::Firefox && error.kind() == io::ErrorKind::Unsupported => {
                        let page = self
                            .dispatch
                            .plan
                            .firefox_page
                            .as_deref()
                            .ok_or_else(|| super::StepError::infra("missing Firefox workload from job tree"))?;
                        let browsers =
                            backend.verified_browsers(child, deadline.saturating_duration_since(Instant::now()))?;
                        let state = self.dispatch.state;
                        self.boundary("qualification-collectors")?;
                        let directory = self.run_dir();
                        let document = self.job.result_mut();
                        let runner = self.runner.as_mut().expect("checked runner session");
                        let (judgment, collectors) = super::firefox::execute_managed(
                            runner,
                            &request,
                            state,
                            package,
                            child,
                            (page, &browsers),
                            |path, data, kind| {
                                evidence.push(super::publish_evidence(state, &directory, document, path, data, kind)?);
                                Ok(())
                            },
                        )?;
                        self.block.collectors.extend(collectors);
                        return Ok(judgment);
                    }
                    capture => capture?,
                }
            };
            if plan != Qualification::FlipLogon {
                self.boundary("qualification-collectors")?;
            }
            let Dispatch {
                mut judgment,
                collectors,
                exec,
            } = dispatch(
                &request,
                capture,
                |kind, inputs| match kind {
                    CollectorKind::DwmSoak => dwm::judge(&request, child, package, inputs),
                    _ => backend.judge_qualification(&request, kind, inputs),
                },
                |path, data, kind| {
                    evidence.push(self.evidence(path, data, kind)?);
                    Ok(())
                },
            )?;
            self.block.collectors.extend(collectors);
            match (program, exec) {
                (
                    Some(_),
                    Some(Execution::Exited {
                        exit_code,
                        stdout,
                        stderr,
                    }),
                ) => {
                    let prefix = format!("evidence/tests/{name}");
                    evidence.push(self.evidence(format!("{prefix}/stdout.txt"), &stdout, "log")?);
                    evidence.push(self.evidence(format!("{prefix}/stderr.txt"), &stderr, "log")?);
                    let verdict = crate::verdict::judge(manifest, &stdout, Some(exit_code), None);
                    let outcome = match verdict.status {
                        crate::verdict::Status::Pass => Outcome::Pass,
                        crate::verdict::Status::Fail => Outcome::Fail,
                        crate::verdict::Status::Infra => Outcome::Infra,
                    };
                    take_worse(&mut judgment, Judgment::new(outcome, "qualification program verdict"));
                    execution = Some(verdict);
                }
                (Some(_), None) => {
                    take_worse(
                        &mut judgment,
                        Judgment::new(Outcome::Infra, "qualification program exit unconfirmed"),
                    );
                }
                _ => {}
            }
            Ok::<_, super::StepError>(judgment)
        })();
        if self.job.cancellation_requested()? || self.job.host_interruption_requested()? {
            return Err(super::StepError::infra("qualification interrupted"));
        }
        let judgment = judged.unwrap_or_else(|error| Judgment::new(Outcome::Infra, error.summary));
        let status = match judgment.outcome {
            Outcome::Pass => crate::result::Status::Pass,
            Outcome::Fail => crate::result::Status::Fail,
            Outcome::Infra => crate::result::Status::Infra,
            Outcome::Invalid => crate::result::Status::Invalid,
        };
        let report_path = format!("evidence/tests/{name}/qualification.json");
        if !evidence.contains(&report_path) {
            let report = plan_report(identity.as_ref(), plan, &judgment)?;
            evidence.push(self.evidence(report_path, &report, "report")?);
        }
        let test = &mut self.block.tests[index];
        test.attempt = attempt;
        test.status = judgment.outcome.test_status();
        test.duration_ms = start.elapsed().as_millis() as u64;
        test.evidence = evidence;
        if let Some(verdict) = execution {
            super::record_execution(test, verdict);
        }
        self.timing(&format!("test:{name}"), start, status);
        if plan == Qualification::DesktopPaint {
            let id = self.job.result_mut().job_id.clone();
            if crate::job::paint_disposition(self.dispatch.state, &id)? == crate::paint::Disposition::Unresolved {
                return Err(super::StepError::infra("paint disposition is unresolved"));
            }
        }
        Ok(())
    }
}
