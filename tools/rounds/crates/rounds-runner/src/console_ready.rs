use rounds_core::runner_session::ErrorCode;
use rounds_runner::Failure;
use std::time::Duration;

pub(crate) enum Observation<T> {
    NoConsole,
    NoUser,
    Desktop(T, String),
    Error(String),
}

pub(crate) fn launch_when_ready<T, R>(
    mut remaining: impl FnMut() -> Duration,
    mut observe: impl FnMut() -> Observation<T>,
    mut pause: impl FnMut(Duration),
    launch: impl FnOnce(T) -> Result<R, Failure>,
) -> Result<R, Failure> {
    let mut last = String::from("console state not yet observed");
    while !remaining().is_zero() {
        last = match observe() {
            Observation::NoConsole => {
                let mut failure = Failure::new(ErrorCode::NoInteractiveSession, "no active console session");
                failure.detail = serde_json::json!({"reason":"no-console-session"});
                return Err(failure);
            }
            Observation::NoUser => "no logged-on console user".into(),
            Observation::Desktop(token, name) if name.eq_ignore_ascii_case("Default") => {
                if !remaining().is_zero() {
                    return launch(token);
                }
                format!("input desktop {name:?}")
            }
            Observation::Desktop(_, name) => format!("input desktop {name:?}"),
            Observation::Error(error) => error,
        };
        let delay = remaining().min(Duration::from_millis(250));
        if !delay.is_zero() {
            pause(delay);
        }
    }
    Err(Failure::new(
        ErrorCode::Timeout,
        format!("interactive console readiness deadline expired or service stopped (last state: {last})"),
    ))
}

pub(crate) fn pipe_poll_delay(remaining: Duration) -> Duration {
    remaining.min(Duration::from_millis(20))
}

pub(crate) fn check_managed_session(ready_session: u32, active_session: Option<u32>) -> Result<(), Failure> {
    if active_session != Some(ready_session) {
        return Err(Failure::new(
            ErrorCode::NoInteractiveSession,
            "active console session changed before managed worker launch",
        ));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;

    #[test]
    fn waits_for_user_and_default_before_launching() {
        let probes = Cell::new(0);
        let mut states = [
            Observation::NoUser,
            Observation::Desktop(2, "Winlogon".into()),
            Observation::Desktop(3, "Default".into()),
        ]
        .into_iter();
        let launched = launch_when_ready(
            || Duration::from_secs(2),
            || {
                probes.set(probes.get() + 1);
                states.next().unwrap()
            },
            |_| {},
            |token| {
                assert_eq!(probes.get(), 3);
                Ok(token)
            },
        )
        .unwrap();
        assert_eq!(launched, 3);
    }

    #[test]
    fn timeout_names_last_observed_state_and_does_not_launch() {
        for (state, expected) in [
            (Observation::NoUser, "no logged-on console user"),
            (
                Observation::Desktop((), "Winlogon".into()),
                "input desktop \"Winlogon\"",
            ),
            (
                Observation::Error("OpenInputDesktop: Access is denied. (os error 5)".into()),
                "OpenInputDesktop: Access is denied. (os error 5)",
            ),
        ] {
            let time = Cell::new(Duration::from_millis(300));
            let mut states = [Observation::NoUser, state].into_iter();
            let failure = launch_when_ready(
                || time.get(),
                || states.next().unwrap(),
                |delay| time.set(time.get() - delay),
                |()| -> Result<(), Failure> { panic!("launched before readiness") },
            )
            .unwrap_err();
            assert_eq!(failure.code, ErrorCode::Timeout);
            assert!(failure.message.ends_with(&format!("last state: {expected})")));
        }
    }

    #[test]
    fn headless_returns_without_waiting() {
        let failure = launch_when_ready(
            || Duration::from_secs(30),
            || Observation::NoConsole,
            |_| panic!("headless request waited"),
            |(): ()| -> Result<(), Failure> { panic!("launched without a console") },
        )
        .unwrap_err();
        assert_eq!(failure.code, ErrorCode::NoInteractiveSession);
        assert_eq!(failure.detail["reason"], "no-console-session");
        assert_eq!(failure.message, "no active console session");
    }

    #[test]
    fn pipe_attempt_with_less_than_one_poll_remaining() {
        let budget = Duration::from_millis(3);
        assert_eq!(pipe_poll_delay(budget), budget);
        assert_eq!(pipe_poll_delay(Duration::ZERO), Duration::ZERO);
        assert_eq!(pipe_poll_delay(Duration::from_secs(2)), Duration::from_millis(20));
    }

    #[test]
    fn managed_launch_requires_the_probed_session_after_preparation() {
        assert!(check_managed_session(7, Some(7)).is_ok());
        for active in [Some(8), None] {
            let failure = check_managed_session(7, active).unwrap_err();
            assert_eq!(failure.code, ErrorCode::NoInteractiveSession);
        }
    }

    #[test]
    fn ready_after_deadline_does_not_launch() {
        let time = Cell::new(Duration::from_millis(1));
        let failure = launch_when_ready(
            || time.get(),
            || {
                time.set(Duration::ZERO);
                Observation::Desktop((), "Default".into())
            },
            |_| unreachable!(),
            |()| -> Result<(), Failure> { panic!("launched after deadline") },
        )
        .unwrap_err();
        assert_eq!(failure.code, ErrorCode::Timeout);
        assert!(failure.message.contains("input desktop \"Default\""));
    }
}
