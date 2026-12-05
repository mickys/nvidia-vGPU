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

#[cfg(test)]
mod tests {
    use super::*;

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
