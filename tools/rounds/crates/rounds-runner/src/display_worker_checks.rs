use std::io;
use std::time::{Duration, Instant};

pub(crate) fn worker_output_usable(exit_code: u32, truncated: bool, session_matches: bool) -> bool {
    exit_code == 0 && !truncated && session_matches
}

pub(crate) fn validate_console(expected: u32, session: u32, console: Option<u32>) -> io::Result<()> {
    if expected != session || console != Some(session) {
        return Err(io::Error::new(
            io::ErrorKind::PermissionDenied,
            "interactive console mismatch",
        ));
    }
    Ok(())
}

pub(crate) fn budget(deadline: Instant, required: Duration) -> io::Result<()> {
    if deadline.saturating_duration_since(Instant::now()) <= required {
        return Err(io::Error::new(io::ErrorKind::TimedOut, "display workload deadline"));
    }
    Ok(())
}

#[derive(PartialEq, serde::Deserialize, serde::Serialize)]
pub(crate) struct DisplayState<T, M> {
    pub(crate) topology: T,
    pub(crate) modes: M,
}

impl<T: PartialEq, M: PartialEq> DisplayState<T, M> {
    pub(crate) fn outstanding(self, original: &Self) -> Option<Self> {
        (self != *original).then_some(self)
    }
}

#[derive(serde::Deserialize, serde::Serialize)]
pub(crate) struct DisplayRecovery<T, M, S> {
    pub(crate) boot: String,
    pub(crate) session: u32,
    pub(crate) applied: Option<DisplayState<T, M>>,
    pub(crate) saved: S,
}

impl<T, M, S> DisplayRecovery<T, M, S>
where
    T: PartialEq + serde::de::DeserializeOwned,
    M: PartialEq + serde::de::DeserializeOwned,
    S: serde::de::DeserializeOwned,
{
    pub(crate) fn recover(
        path: &std::path::Path,
        boot: &str,
        session: u32,
        console: impl Fn() -> Option<u32>,
        snapshot: impl FnOnce() -> io::Result<DisplayState<T, M>>,
        restore: impl FnOnce(S) -> io::Result<()>,
    ) -> io::Result<()> {
        let bytes = match std::fs::read(path) {
            Ok(bytes) => bytes,
            Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(()),
            Err(error) => return Err(error),
        };
        // Consume even ambiguous records. A later worker must never retry a partial restore.
        std::fs::remove_file(path)?;
        let record: Self = serde_json::from_slice(&bytes)?;
        let mismatch = || io::Error::other("display recovery state mismatch");
        if record.boot != boot {
            return Err(mismatch());
        }
        let applied = record.applied.ok_or_else(mismatch)?;
        if session != record.session || console() != Some(session) {
            return Err(mismatch());
        }
        let current = snapshot()?;
        if console() != Some(session) {
            return Err(mismatch());
        }
        if current.topology != applied.topology {
            return Err(mismatch());
        }
        if current.modes != applied.modes {
            return Err(mismatch());
        }
        restore(record.saved)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn recovery_consumes_record_and_restores_only_exact_matches() {
        let path = std::env::temp_dir().join(format!("rounds-display-recovery-{}.json", std::process::id()));
        for (boot, session, target, width, applied, should_restore) in [
            ("boot", Some(1), "vGPU", 800, true, true),
            ("other boot", Some(1), "vGPU", 800, true, false),
            ("boot", Some(2), "vGPU", 800, true, false),
            ("boot", None, "vGPU", 800, true, false),
            ("boot", Some(1), "foreign target", 800, true, false),
            ("boot", Some(1), "vGPU", 1024, true, false),
            ("boot", Some(1), "vGPU", 800, false, false),
        ] {
            let state = DisplayState {
                topology: target.to_owned(),
                modes: width,
            };
            recovery_case(&path, boot, (session, state), applied, should_restore);
        }
        DisplayRecovery::<String, u32, u32>::recover(
            &path,
            "boot",
            1,
            || panic!("checked console without a recovery file"),
            || panic!("observed without a recovery file"),
            |_| panic!("restored without a recovery file"),
        )
        .unwrap();
    }

    #[test]
    fn console_switch_during_snapshot_consumes_record_without_restoring() {
        let path = std::env::temp_dir().join(format!("rounds-display-console-switch-{}.json", std::process::id()));
        let record = DisplayRecovery {
            boot: "boot".to_owned(),
            session: 1,
            applied: Some(DisplayState {
                topology: 1_u32,
                modes: 800_u32,
            }),
            saved: 1024_u32,
        };
        std::fs::write(&path, serde_json::to_vec(&record).unwrap()).unwrap();

        let active = std::cell::Cell::new(1);
        let mut mode_restores = 0;
        let mut topology_restores = 0;
        let result = DisplayRecovery::<u32, u32, u32>::recover(
            &path,
            "boot",
            1,
            || Some(active.get()),
            || {
                active.set(2);
                Ok(record.applied.unwrap())
            },
            |_| {
                mode_restores += 1;
                topology_restores += 1;
                Ok(())
            },
        );

        assert_eq!(active.get(), 2);
        assert!(!path.exists());
        // A recovery error fails the worker and is reported as qualification infra.
        assert_eq!(result.unwrap_err().to_string(), "display recovery state mismatch");
        assert_eq!((mode_restores, topology_restores), (0, 0));
    }

    #[test]
    fn original_state_does_not_arm_recovery() {
        let original = DisplayState {
            topology: "vGPU",
            modes: 1024,
        };
        assert!(
            DisplayState {
                topology: "vGPU",
                modes: 1024
            }
            .outstanding(&original)
            .is_none()
        );
        assert!(
            DisplayState {
                topology: "vGPU",
                modes: 800
            }
            .outstanding(&original)
            .is_some()
        );
    }

    fn recovery_case(
        path: &std::path::Path,
        boot: &str,
        observation: (Option<u32>, DisplayState<String, u32>),
        applied: bool,
        should_restore: bool,
    ) {
        let record = DisplayRecovery {
            boot: "boot".to_owned(),
            session: 1,
            applied: applied.then(|| DisplayState {
                topology: "vGPU".to_owned(),
                modes: 800_u32,
            }),
            saved: 1024_u32,
        };
        std::fs::write(path, serde_json::to_vec(&record).unwrap()).unwrap();
        let mut restored = None;
        let result = DisplayRecovery::<String, u32, u32>::recover(
            path,
            boot,
            1,
            || observation.0,
            || Ok(observation.1),
            |saved| {
                restored = Some(saved);
                Ok(())
            },
        );
        assert_eq!(result.is_ok(), should_restore);
        assert_eq!(restored, should_restore.then_some(1024));
        assert!(!path.exists());
    }

    #[test]
    fn requires_bound_console_after_worker_exit() {
        assert!(worker_output_usable(0, false, true));
        assert!(!worker_output_usable(0, false, false));
        assert!(!worker_output_usable(1, false, true));
        assert!(!worker_output_usable(0, true, true));
    }

    #[test]
    fn requires_worker_in_bound_active_console() {
        assert!(validate_console(1, 1, Some(1)).is_ok());
        for (session, console) in [(2, Some(2)), (1, Some(2)), (1, None)] {
            assert_eq!(
                validate_console(1, session, console).unwrap_err().kind(),
                io::ErrorKind::PermissionDenied
            );
        }
    }

    #[test]
    fn rejects_expired_or_insufficient_budget() {
        let now = Instant::now();
        let minute = Duration::from_secs(60);
        let deadline = now + minute;
        assert!(budget(deadline, Duration::ZERO).is_ok());
        assert_eq!(budget(now, Duration::ZERO).unwrap_err().kind(), io::ErrorKind::TimedOut);
        assert_eq!(budget(deadline, minute).unwrap_err().kind(), io::ErrorKind::TimedOut);
    }
}
