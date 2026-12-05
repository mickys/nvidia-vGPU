use super::{Precondition, Reference, Session, TestManifest};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;

#[derive(Clone, Copy, Debug, Deserialize, Eq, Ord, PartialEq, PartialOrd, Serialize)]
#[serde(rename_all = "kebab-case")]
pub enum Qualification {
    Firefox,
    EdgeDesktop,
    DesktopUpdates,
    DisplayChanges,
    WindowDrag,
    FlipLogon,
    DwmSoak,
    DesktopPaint,
}

#[derive(Clone, Copy, Debug, Eq, Ord, PartialEq, PartialOrd, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum CollectorKind {
    VisibleCanvas,
    FirefoxLaunchBoundary,
    FirefoxGpuActivity,
    DwmSoak,
    DesktopPaintRecovery,
}

impl CollectorKind {
    pub fn name(self) -> &'static str {
        match self {
            Self::VisibleCanvas => "visible_canvas",
            Self::FirefoxLaunchBoundary => "firefox_launch_boundary",
            Self::FirefoxGpuActivity => "firefox_gpu_activity",
            Self::DwmSoak => "dwm_soak",
            Self::DesktopPaintRecovery => "desktop_paint_recovery",
        }
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum VerdictOwner {
    Plan,
    Collector,
}

#[derive(Clone, Copy)]
enum Argument {
    Choice(&'static [&'static str]),
    Positive,
    Seconds,
    Milliseconds,
    Display,
    Topologies,
    Resolutions,
}

impl Argument {
    fn accepts(self, value: &str, timeout_s: u32) -> bool {
        match self {
            Self::Choice(choices) => choices.contains(&value),
            Self::Positive => positive(value).is_some(),
            Self::Seconds => positive(value).is_some_and(|n| n <= timeout_s),
            Self::Milliseconds => positive(value).is_some_and(|n| n <= timeout_s * 1_000),
            Self::Display => value.strip_prefix(r"\\.\DISPLAY").and_then(positive).is_some(),
            Self::Topologies => value
                .split(',')
                .all(|item| matches!(item, "extend" | "clone" | "external" | "internal")),
            Self::Resolutions => value.split(',').all(|item| {
                item.split_once('x')
                    .is_some_and(|(x, y)| positive(x).is_some() && positive(y).is_some())
            }),
        }
    }
}

fn positive(value: &str) -> Option<u32> {
    value.parse().ok().filter(|n| *n > 0)
}

struct Registration {
    program: Option<&'static str>,
    cold: bool,
    arguments: &'static [(&'static str, Argument)],
    collectors: &'static [CollectorKind],
    verdict: VerdictOwner,
}

const DESKTOP: Registration = Registration {
    program: None,
    cold: false,
    arguments: &[],
    collectors: &[],
    verdict: VerdictOwner::Plan,
};

// Ordered by Qualification discriminant, following DESIGN §6.9.
const REGISTRY: [Registration; 8] = {
    use Argument::*;
    [
        // Firefox
        Registration {
            arguments: &[("--webgl", Choice(&["1", "2"]))],
            collectors: &[
                CollectorKind::VisibleCanvas,
                CollectorKind::FirefoxLaunchBoundary,
                CollectorKind::FirefoxGpuActivity,
            ],
            ..DESKTOP
        },
        // EdgeDesktop
        Registration {
            arguments: &[("--display", Display), ("--seconds", Seconds)],
            ..DESKTOP
        },
        // DesktopUpdates
        Registration {
            arguments: &[("--display", Display)],
            ..DESKTOP
        },
        // DisplayChanges
        Registration {
            arguments: &[("--topologies", Topologies), ("--resolutions", Resolutions)],
            ..DESKTOP
        },
        // WindowDrag
        Registration {
            arguments: &[
                ("--attempts", Positive),
                ("--method", Choice(&["setcursor", "sendinput"])),
                ("--settle-ms", Milliseconds),
            ],
            ..DESKTOP
        },
        // FlipLogon
        Registration {
            cold: true,
            arguments: &[
                ("--per-arm", Positive),
                ("--block", Positive),
                ("--logon-limit-s", Seconds),
            ],
            ..DESKTOP
        },
        // DwmSoak
        Registration {
            cold: true,
            arguments: &[("--seconds", Seconds)],
            collectors: &[CollectorKind::DwmSoak],
            verdict: VerdictOwner::Collector,
            ..DESKTOP
        },
        // DesktopPaint
        Registration {
            program: Some("osvgpu-desktop-paint.exe"),
            arguments: &[
                ("--display", Display),
                ("--budget-ms", Milliseconds),
                ("--watchdog-ms", Milliseconds),
            ],
            collectors: &[CollectorKind::DesktopPaintRecovery],
            verdict: VerdictOwner::Collector,
            ..DESKTOP
        },
    ]
};

impl Qualification {
    fn registration(self) -> &'static Registration {
        &REGISTRY[self as usize]
    }

    pub fn has_program(self) -> bool {
        self.registration().program.is_some()
    }

    /// The order here is execution order, independent of manifest spelling.
    pub fn collectors(self) -> &'static [CollectorKind] {
        self.registration().collectors
    }

    pub fn verdict_owner(self) -> VerdictOwner {
        self.registration().verdict
    }

    fn validate_args(self, args: &[String], timeout_s: u32) -> Result<(), String> {
        let (pairs, remainder) = args.as_chunks::<2>();
        let mut seen = BTreeSet::new();
        if !remainder.is_empty() {
            return Err("qualification arguments must be option/value pairs".into());
        }
        for [option, value] in pairs {
            let option = option.as_str();
            let valid = self
                .registration()
                .arguments
                .iter()
                .any(|(name, check)| *name == option && check.accepts(value, timeout_s));
            if !valid || !seen.insert(option) {
                return Err(format!("disallowed or duplicate qualification argument {option:?}"));
            }
        }
        Ok(())
    }
}

impl TestManifest {
    pub(crate) fn validate_qualification(&self) -> Result<(), String> {
        let plan = self.qualification;
        let requires_program = plan.is_none_or(Qualification::has_program);
        if requires_program {
            if self.program.is_none() || self.expected_exit.is_none() || self.legacy_exit_line.is_none() {
                return Err("artifact tests require program, expected_exit and legacy_exit_line".into());
            }
        } else if self.program.is_some()
            || self.expected_exit.is_some()
            || self.legacy_exit_line.is_some()
            || !self.judged.is_empty()
        {
            return Err("no-program qualification forbids program, exit fields and judged patterns".into());
        }
        let required = plan.map_or(&[][..], Qualification::collectors);
        let declared: BTreeSet<_> = self.collectors.iter().map(String::as_str).collect();
        if declared.len() != self.collectors.len() || declared != required.iter().map(|kind| kind.name()).collect() {
            return Err("missing, duplicate or unbound qualification collectors".into());
        }
        let Some(plan) = plan else { return Ok(()) };
        if self.session != Session::Interactive
            || self.precondition != Precondition::Desktop
            || self.reference != Reference::None
            || !self.compare.is_empty()
            || !self.reference_args.is_empty()
        {
            return Err("qualification requires interactive desktop without a reference".into());
        }
        if plan.registration().cold && !self.cold {
            return Err("qualification requires a cold boot".into());
        }
        if plan.has_program() && self.program.as_deref() != plan.registration().program {
            return Err("desktop-paint requires its built probe".into());
        }
        plan.validate_args(&self.args, self.timeout_s)
    }
}
