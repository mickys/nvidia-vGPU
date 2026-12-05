//! PT-36 qualification workloads. The dispatcher supplies validated registry
//! arguments, the bound driver version and an absolute test deadline.
use crate::result::TestStatus;
use serde::{Deserialize, Serialize};
use std::num::NonZeroU32;
use std::time::{Duration, Instant};

#[derive(Clone, Copy, Debug, Deserialize, Eq, PartialEq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum DragMethod {
    SetCursor,
    SendInput,
}

#[derive(Clone, Copy, Debug)]
pub struct DragOptions {
    pub attempts: NonZeroU32,
    pub method: DragMethod,
    pub settle_ms: NonZeroU32,
}

impl Default for DragOptions {
    fn default() -> Self {
        Self {
            attempts: NonZeroU32::new(20).unwrap(),
            method: DragMethod::SetCursor,
            settle_ms: NonZeroU32::new(800).unwrap(),
        }
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq, Serialize, Deserialize)]
pub struct Point {
    pub x: i32,
    pub y: i32,
}

#[derive(Clone, Copy, Debug, Serialize, Deserialize)]
pub struct MoveLoop {
    pub moving: bool,
    pub capture: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct DragObservation {
    pub origin: Point,
    pub end: Point,
    pub hit: i32,
    pub covered: bool,
    pub foreground: bool,
    pub hung: bool,
    pub answer_ms: Option<u32>,
    pub press_target: Point,
    pub press_cursor: Point,
    pub button_down: bool,
    pub press_loop: Option<MoveLoop>,
    pub mid_loop: Option<MoveLoop>,
    pub mid_answer_ms: Option<u32>,
    pub cursor_off: u16,
    pub accepted: u16,
}

impl DragObservation {
    pub fn moved(&self) -> bool {
        i64::from(self.end.x) - i64::from(self.origin.x) >= 45 && i64::from(self.end.y) - i64::from(self.origin.y) >= 25
    }
}

/// Missing window is a completed attempt and a legacy failure.
#[derive(Clone, Debug, Serialize, Deserialize)]
pub enum DragAttempt {
    NoWindow,
    Observed(DragObservation),
}

/// One legacy title-bar gesture interpreted by the managed console worker.
/// All coordinates are offsets, so the worker can use the live window rect.
#[derive(Clone, Copy, Debug)]
pub struct CharmapDrag {
    pub method: DragMethod,
    pub settle: Duration,
}

impl CharmapDrag {
    pub const PRESS_OFFSET: Point = Point { x: 120, y: 12 };
    pub const RAISE_OFFSET: Point = Point { x: 20, y: 20 };
    pub const POINTER_SETTLE: Duration = Duration::from_millis(200);
    pub const BUTTON_SETTLE: Duration = Duration::from_millis(100);
    pub const STEP_DELAY: Duration = Duration::from_millis(16);
    pub const RELEASE_SETTLE: Duration = Duration::from_millis(500);
    pub const MID_SAMPLE: usize = 40;
    pub const CURSOR_TOLERANCE_PX: u32 = 2;

    pub fn path() -> impl ExactSizeIterator<Item = Point> {
        (1_u16..=160).map(|step| {
            let progress = f64::from(step) / 160.0;
            let angle = progress * 4.0 * std::f64::consts::PI;
            Point {
                x: (90.0 * progress + 60.0 * angle.sin()).round_ties_even() as i32,
                y: (60.0 * progress + 40.0 * (1.0 - angle.cos())).round_ties_even() as i32,
            }
        })
    }
}

/// Each call owns one fresh charmap instance, including release of injected
/// input and process cleanup, under the managed console session.
pub trait DragConsole {
    fn drag_charmap(&mut self, gesture: CharmapDrag, deadline: Instant) -> Result<DragAttempt, PlanError>;
}

#[derive(Debug, Eq, PartialEq)]
pub struct PlanError {
    pub status: TestStatus,
    pub reason: String,
}

impl PlanError {
    fn invalid(reason: &str) -> Self {
        Self {
            status: TestStatus::Invalid,
            reason: reason.into(),
        }
    }

    fn fail(reason: &str) -> Self {
        Self {
            status: TestStatus::Fail,
            reason: reason.into(),
        }
    }
}

fn check_deadline(deadline: Instant) -> Result<(), PlanError> {
    if Instant::now() >= deadline {
        return Err(PlanError::fail("qualification deadline reached"));
    }
    Ok(())
}

pub fn window_drag(
    console: &mut impl DragConsole,
    options: DragOptions,
    deadline: Instant,
    mut retain: impl FnMut(&DragAttempt) -> Result<(), PlanError>,
) -> Result<(), PlanError> {
    let mut failed = false;
    for _ in 0..options.attempts.get() {
        check_deadline(deadline)?;
        let attempt = console.drag_charmap(
            CharmapDrag {
                method: options.method,
                settle: Duration::from_millis(u64::from(options.settle_ms.get())),
            },
            deadline,
        )?;
        retain(&attempt)?;
        failed |= !matches!(attempt, DragAttempt::Observed(ref observation) if observation.moved());
    }
    check_deadline(deadline)?;
    if failed {
        return Err(PlanError::fail("charmap window did not move"));
    }
    Ok(())
}

#[derive(Clone, Copy, Debug, Eq, PartialEq, Serialize, Deserialize)]
pub enum FlipArm {
    On,
    Off,
}

#[derive(Clone, Copy, Debug)]
pub struct FlipOptions {
    pub per_arm: NonZeroU32,
    pub block: NonZeroU32,
    pub logon_limit_s: NonZeroU32,
}

impl Default for FlipOptions {
    fn default() -> Self {
        Self {
            per_arm: NonZeroU32::new(50).unwrap(),
            block: NonZeroU32::new(10).unwrap(),
            logon_limit_s: NonZeroU32::new(600).unwrap(),
        }
    }
}

/// Identity supplied by the lease-backed cold start and repeated by each
/// observation. A boot marker alone is insufficient to identify a child.
#[derive(Clone, Debug, Eq, PartialEq, Serialize, Deserialize)]
pub struct BootIdentity {
    pub child: String,
    pub booted: String,
}

#[derive(Debug, Serialize, Deserialize)]
pub struct Logon {
    pub boot: BootIdentity,
    pub user: String,
    pub elapsed: Duration,
}

#[derive(Debug, Serialize, Deserialize)]
pub struct FlipDiagnostics {
    pub booted: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub boot_utc: Option<String>,
    pub driver: String,
    pub displays: Vec<String>,
    pub flip_env: String,
    pub hiberboot: String,
    pub dwm_count: u32,
    pub dwm_umd: bool,
    #[serde(rename = "Mpo3CallCountTrace")]
    pub mpo3_calls: Option<u64>,
    #[serde(rename = "Mpo3DisableCountTrace")]
    pub mpo3_disables: Option<u64>,
    #[serde(rename = "Mpo3EnabledRejectionCountTrace")]
    pub mpo3_rejections: Option<u64>,
    pub minidumps: u32,
    pub memory_dmp: String,
    pub live_kernel_reports: Vec<String>,
    pub bugcheck_events: u32,
    pub kernel_power_41: Vec<String>,
    pub app_faults: Vec<String>,
    pub dwm_exits: u32,
    pub display_timeouts: u32,
}

#[derive(Debug, Serialize, Deserialize)]
pub struct FlipReceipt {
    pub boot: BootIdentity,
    pub number: u64,
    pub arm: FlipArm,
    pub arm_boot: u32,
    pub logon: Logon,
    pub stop_before_clean: bool,
    pub host_xid_lines: u64,
    pub start_to_agent: Duration,
    pub diagnostics: FlipDiagnostics,
}

pub trait FlipHost {
    fn set_arm(&mut self, arm: FlipArm, deadline: Instant) -> Result<(), PlanError>;
    fn host_health(&mut self, deadline: Instant) -> Result<u64, PlanError>;
    fn stop_require_clean(&mut self, deadline: Instant) -> Result<bool, PlanError>;
    fn start_cold(&mut self, deadline: Instant) -> Result<(BootIdentity, Duration), PlanError>;
    /// None means the deadline expired without a user-owned Explorer process.
    fn wait_for_logon(&mut self, boot: &BootIdentity, deadline: Instant) -> Result<Option<Logon>, PlanError>;
    /// Acquire post-logon diagnostics after the settle interval and clear the
    /// three legacy MPO3 counters for the next boot.
    fn record(
        &mut self,
        boot: &BootIdentity,
        settle: Duration,
        deadline: Instant,
    ) -> Result<(BootIdentity, FlipDiagnostics), PlanError>;
    fn retain_stuck(&mut self, boot: &BootIdentity, deadline: Instant) -> Result<(), PlanError>;
}

pub fn flip_logon(
    host: &mut impl FlipHost,
    options: FlipOptions,
    expected_child: &str,
    expected_driver: &str,
    deadline: Instant,
    mut retain: impl FnMut(&FlipReceipt) -> Result<(), PlanError>,
) -> Result<(), PlanError> {
    use std::collections::BTreeSet;

    let mut number = 0;
    let mut boots = BTreeSet::new();
    for block_start in (0..options.per_arm.get()).step_by(options.block.get() as usize) {
        let block_end = block_start
            .saturating_add(options.block.get())
            .min(options.per_arm.get());
        for arm in [FlipArm::On, FlipArm::Off] {
            check_deadline(deadline)?;
            host.set_arm(arm, deadline)?;
            for index in block_start..block_end {
                check_deadline(deadline)?;
                number += 1;
                let host_xid_lines = host.host_health(deadline)?;
                // Do not change guest state after a host Xid.
                if host_xid_lines != 0 {
                    return Err(PlanError::fail("host reported an NVIDIA Xid"));
                }
                let stop_before_clean = host.stop_require_clean(deadline)?;
                let (boot, start_to_agent) = host.start_cold(deadline)?;
                if boot.child != expected_child || boot.booted.is_empty() || !boots.insert(boot.booted.clone()) {
                    return Err(PlanError::invalid(
                        "cold start did not identify a fresh boot of the same child",
                    ));
                }
                let logon_deadline =
                    deadline.min(Instant::now() + Duration::from_secs(u64::from(options.logon_limit_s.get())));
                let Some(logon) = host.wait_for_logon(&boot, logon_deadline)? else {
                    host.retain_stuck(&boot, deadline)?;
                    return Err(PlanError::fail("boot did not reach user logon"));
                };
                if logon.boot != boot {
                    return Err(PlanError::invalid("logon belongs to another boot"));
                }
                if logon.user.trim().is_empty() {
                    return Err(PlanError::invalid("logon observation has no user"));
                }
                let (recorded_boot, diagnostics) = host.record(&boot, Duration::from_secs(20), deadline)?;
                if recorded_boot != boot || diagnostics.booted != boot.booted {
                    return Err(PlanError::invalid("flip diagnostics belong to another boot"));
                }
                let receipt = FlipReceipt {
                    boot,
                    number,
                    arm,
                    arm_boot: index + 1,
                    logon,
                    stop_before_clean,
                    host_xid_lines,
                    start_to_agent,
                    diagnostics,
                };
                retain(&receipt)?;
                if receipt.diagnostics.driver != expected_driver {
                    return Err(PlanError::fail("unexpected installed driver"));
                }
            }
        }
    }
    check_deadline(deadline)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::VecDeque;

    const LEGACY_BOOTS: &str = include_str!("../../../tests/fixtures/drag-flip/boots.jsonl");
    const LEGACY_STDOUT: &str = include_str!("../../../tests/fixtures/drag-flip/flip-stdout.txt");
    const FAILED_DRAG: &str = include_str!("../../../tests/fixtures/drag-flip/drag-failed.txt");

    struct Console(VecDeque<DragAttempt>);

    impl DragConsole for Console {
        fn drag_charmap(&mut self, gesture: CharmapDrag, _: Instant) -> Result<DragAttempt, PlanError> {
            assert_eq!(gesture.method, DragMethod::SetCursor);
            assert_eq!(gesture.settle, Duration::from_millis(800));
            assert_eq!(CharmapDrag::path().len(), 160);
            assert_eq!(CharmapDrag::path().nth(39), Some(Point { x: 23, y: 95 }));
            assert_eq!(CharmapDrag::path().last(), Some(Point { x: 90, y: 60 }));
            Ok(self.0.pop_front().unwrap())
        }
    }

    fn deadline() -> Instant {
        Instant::now() + Duration::from_secs(900)
    }

    #[test]
    fn failed_drag_with_delivered_input_is_retained_and_fails() {
        let start = Point { x: 20, y: 20 };
        let press = Point { x: 140, y: 32 };
        assert!(FAILED_DRAG.contains("moved=0 origin=20,20 end=20,20 hit=2"));
        assert!(FAILED_DRAG.contains("movesize=0 capture=1] mid[movesize=0 capture=0"));
        let failed = DragObservation {
            origin: start,
            end: start,
            hit: 2,
            covered: false,
            foreground: true,
            hung: false,
            answer_ms: Some(0),
            press_target: press,
            press_cursor: press,
            button_down: true,
            press_loop: Some(MoveLoop {
                moving: false,
                capture: true,
            }),
            mid_loop: Some(MoveLoop {
                moving: false,
                capture: false,
            }),
            mid_answer_ms: Some(0),
            cursor_off: 0,
            accepted: 161,
        };
        let passed = DragObservation {
            end: Point { x: 65, y: 45 },
            ..failed.clone()
        };
        assert!(passed.moved());
        let mut console = Console([DragAttempt::Observed(failed), DragAttempt::Observed(passed)].into());
        let mut retained = Vec::new();
        let result = window_drag(
            &mut console,
            DragOptions {
                attempts: NonZeroU32::new(2).unwrap(),
                ..DragOptions::default()
            },
            deadline(),
            |attempt| {
                retained.push(attempt.clone());
                Ok(())
            },
        );
        assert_eq!(result.unwrap_err().status, TestStatus::Fail);
        assert_eq!(retained.len(), 2);
    }

    struct Host {
        records: VecDeque<FlipDiagnostics>,
        calls: Vec<&'static str>,
        wrong_boot: bool,
        wrong_envelope: bool,
        wrong_logon_boot: bool,
        logon_user: &'static str,
        child: &'static str,
        wrong_driver: bool,
        xid: u64,
        stuck: bool,
    }

    impl Host {
        fn new() -> Self {
            Self {
                records: LEGACY_BOOTS
                    .lines()
                    .map(|line| serde_json::from_str(line).unwrap())
                    .collect(),
                calls: Vec::new(),
                wrong_boot: false,
                wrong_envelope: false,
                wrong_logon_boot: false,
                logon_user: "fixture-user",
                child: "fake-child",
                wrong_driver: false,
                xid: 0,
                stuck: false,
            }
        }
    }

    impl FlipHost for Host {
        fn set_arm(&mut self, arm: FlipArm, _: Instant) -> Result<(), PlanError> {
            self.calls.push(match arm {
                FlipArm::On => "on",
                FlipArm::Off => "off",
            });
            Ok(())
        }

        fn host_health(&mut self, _: Instant) -> Result<u64, PlanError> {
            self.calls.push("health");
            Ok(self.xid)
        }

        fn stop_require_clean(&mut self, _: Instant) -> Result<bool, PlanError> {
            self.calls.push("stop");
            Ok(true)
        }

        fn start_cold(&mut self, _: Instant) -> Result<(BootIdentity, Duration), PlanError> {
            self.calls.push("start");
            Ok((
                BootIdentity {
                    child: self.child.into(),
                    booted: self.records.front().unwrap().booted.clone(),
                },
                Duration::from_secs(17),
            ))
        }

        fn wait_for_logon(&mut self, boot: &BootIdentity, limit: Instant) -> Result<Option<Logon>, PlanError> {
            self.calls.push("logon");
            assert!(limit.saturating_duration_since(Instant::now()) <= Duration::from_secs(600));
            Ok((!self.stuck).then(|| Logon {
                boot: BootIdentity {
                    booted: if self.wrong_logon_boot {
                        "foreign boot".into()
                    } else {
                        boot.booted.clone()
                    },
                    child: boot.child.clone(),
                },
                user: self.logon_user.into(),
                elapsed: Duration::from_secs(22),
            }))
        }

        fn record(
            &mut self,
            boot: &BootIdentity,
            settle: Duration,
            _: Instant,
        ) -> Result<(BootIdentity, FlipDiagnostics), PlanError> {
            self.calls.push("record");
            assert_eq!(settle, Duration::from_secs(20));
            let mut record = self.records.pop_front().unwrap();
            if self.wrong_boot {
                record.booted = "different boot".into();
            }
            if self.wrong_driver {
                record.driver = "different driver".into();
            }
            let mut receipt_boot = boot.clone();
            if self.wrong_envelope {
                receipt_boot.child = "foreign child".into();
            }
            Ok((receipt_boot, record))
        }

        fn retain_stuck(&mut self, _: &BootIdentity, _: Instant) -> Result<(), PlanError> {
            self.calls.push("stuck");
            Ok(())
        }
    }

    fn play(host: &mut Host, receipts: &mut Vec<serde_json::Value>) -> Result<(), PlanError> {
        play_until(host, receipts, deadline())
    }

    fn play_until(host: &mut Host, receipts: &mut Vec<serde_json::Value>, deadline: Instant) -> Result<(), PlanError> {
        flip_logon(
            host,
            FlipOptions {
                per_arm: NonZeroU32::MIN,
                block: NonZeroU32::MIN,
                ..FlipOptions::default()
            },
            "fake-child",
            "2026.11.29.5214",
            deadline,
            |receipt| {
                receipts.push(serde_json::to_value(receipt).unwrap());
                Ok(())
            },
        )
    }

    #[test]
    fn flip_replays_both_arms_with_legacy_diagnostics() {
        let mut host = Host::new();
        let mut receipts = Vec::new();
        play(&mut host, &mut receipts).unwrap();
        assert_eq!(
            host.calls,
            [
                "on", "health", "stop", "start", "logon", "record", "off", "health", "stop", "start", "logon", "record"
            ]
        );
        assert!(LEGACY_STDOUT.ends_with("every boot logged on: flips on 1, off 1\n"));
        assert_eq!(receipts.len(), 2);
        for (index, line) in LEGACY_BOOTS.lines().enumerate() {
            let legacy: serde_json::Value = serde_json::from_str(line).unwrap();
            let receipt = &receipts[index];
            for (field, value) in receipt["diagnostics"].as_object().unwrap() {
                assert_eq!(*value, legacy[field], "{field}");
            }
            assert_eq!(receipt["number"], legacy["boot"]);
            assert_eq!(receipt["arm_boot"], legacy["arm_boot"]);
            assert_eq!(receipt["stop_before_clean"], legacy["stop_before_clean"]);
            assert_eq!(receipt["logon"]["user"], legacy["user"]);
            assert_eq!(receipt["logon"]["elapsed"]["secs"], legacy["start_to_logon_s"]);
        }
    }

    #[test]
    fn flip_rejects_wrong_boot_before_retaining() {
        let mut host = Host {
            wrong_boot: true,
            ..Host::new()
        };
        let mut receipts = Vec::new();
        assert_eq!(play(&mut host, &mut receipts).unwrap_err().status, TestStatus::Invalid);
        assert!(receipts.is_empty());
        assert_eq!(host.calls.last(), Some(&"record"));
    }

    #[test]
    fn refuses_expired_plans_before_guest_work() {
        let mut console = Console(VecDeque::new());
        assert_eq!(
            window_drag(&mut console, DragOptions::default(), Instant::now(), |_| Ok(()))
                .unwrap_err()
                .status,
            TestStatus::Fail
        );
        let mut host = Host::new();
        assert_eq!(
            play_until(&mut host, &mut Vec::new(), Instant::now())
                .unwrap_err()
                .status,
            TestStatus::Fail
        );
        assert!(host.calls.is_empty());
    }

    #[test]
    fn flip_rejects_unbound_observations() {
        let mut repeated = Host::new();
        repeated.records[1].booted = repeated.records[0].booted.clone();
        let mut missing = Host::new();
        missing.records[0].booted.clear();
        for (mut host, retained, last_call) in [
            (
                Host {
                    child: "foreign child",
                    ..Host::new()
                },
                0,
                "start",
            ),
            (missing, 0, "start"),
            (repeated, 1, "start"),
            (
                Host {
                    wrong_logon_boot: true,
                    ..Host::new()
                },
                0,
                "logon",
            ),
            (
                Host {
                    logon_user: " ",
                    ..Host::new()
                },
                0,
                "logon",
            ),
            (
                Host {
                    wrong_envelope: true,
                    ..Host::new()
                },
                0,
                "record",
            ),
        ] {
            let mut receipts = Vec::new();
            assert_eq!(play(&mut host, &mut receipts).unwrap_err().status, TestStatus::Invalid);
            assert_eq!(receipts.len(), retained);
            assert_eq!(host.calls.last(), Some(&last_call));
        }
    }

    #[test]
    fn flip_retains_driver_mismatch_and_stops() {
        let mut host = Host {
            wrong_driver: true,
            ..Host::new()
        };
        let mut receipts = Vec::new();
        assert_eq!(play(&mut host, &mut receipts).unwrap_err().status, TestStatus::Fail);
        assert_eq!(receipts.len(), 1);
        assert_eq!(host.calls.last(), Some(&"record"));
    }

    #[test]
    fn flip_xid_prevents_another_cold_boot() {
        let mut host = Host { xid: 1, ..Host::new() };
        assert_eq!(play(&mut host, &mut Vec::new()).unwrap_err().status, TestStatus::Fail);
        assert_eq!(host.calls, ["on", "health"]);
    }

    #[test]
    fn flip_stuck_keeps_child_running_and_retains_state() {
        let mut host = Host {
            stuck: true,
            ..Host::new()
        };
        assert_eq!(play(&mut host, &mut Vec::new()).unwrap_err().status, TestStatus::Fail);
        assert_eq!(host.calls, ["on", "health", "stop", "start", "logon", "stuck"]);
    }
}
