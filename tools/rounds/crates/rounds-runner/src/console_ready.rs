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
    let mut no_console = false;
    while !remaining().is_zero() {
        let state = observe();
        no_console = matches!(state, Observation::NoConsole);
        last = match state {
            Observation::NoConsole => "no active console session".into(),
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
    let code = if no_console {
        ErrorCode::NoInteractiveSession
    } else {
        ErrorCode::Timeout
    };
    let mut failure = Failure::new(
        code,
        format!("interactive console readiness deadline expired or service stopped (last state: {last})"),
    );
    if no_console {
        failure.detail = serde_json::json!({"reason":"no-console-session"});
    }
    Err(failure)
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
    fn headless_timeout_preserves_no_interactive_session_refusal() {
        let time = Cell::new(Duration::from_millis(1));
        let failure = launch_when_ready(
            || time.get(),
            || Observation::NoConsole,
            |delay| time.set(time.get() - delay),
            |(): ()| -> Result<(), Failure> { panic!("launched without a console") },
        )
        .unwrap_err();
        assert_eq!(failure.code, ErrorCode::NoInteractiveSession);
        assert_eq!(failure.detail["reason"], "no-console-session");
        assert!(failure.message.contains("last state: no active console session"));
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
