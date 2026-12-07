use super::{Commands, SLOTS, checked_output, output};
use std::io;
use std::time::{Duration, Instant};

/// Stop a managed slot. The caller must hold custody and the slot lock.
pub fn stop_child(
    commands: &mut impl Commands,
    slot: &str,
    require_clean: bool,
    budget: Duration,
    mut wait: impl FnMut(Duration),
) -> io::Result<Option<String>> {
    if !SLOTS[1..].contains(&slot) {
        return Err(io::Error::other("unknown guest slot"));
    }
    let domain = format!("vgpu-round-{slot}");
    let state = |commands: &mut _| output(commands, &["virsh", "domstate", &domain]).map(|text| text.trim().to_owned());
    if require_clean {
        let began = Instant::now();
        let elapsed = || began.elapsed();
        return clean_shutdown(commands, &domain, budget, wait, elapsed).map(Some);
    }
    let initial = state(commands)?;
    let mut message = None;
    if initial != "shut off" {
        output(commands, &["virsh", "shutdown", &domain])?;
        let mut elapsed = Duration::ZERO;
        while elapsed < budget && state(commands)? != "shut off" {
            let delay = Duration::from_secs(5).min(budget - elapsed);
            wait(delay);
            elapsed += delay;
        }
        if state(commands)? == "shut off" {
            message = Some(format!("{domain}: clean shutdown in {}s", elapsed.as_secs()));
        } else {
            output(commands, &["virsh", "destroy", &domain])?;
            message = Some(format!(
                "{domain}: no clean shutdown after {}s, destroying",
                elapsed.as_secs()
            ));
        }
    }
    stop_tpm(commands, &domain)?;
    Ok(message)
}

pub(super) fn clean_shutdown(
    commands: &mut impl Commands,
    domain: &str,
    budget: Duration,
    wait: impl FnMut(Duration),
    elapsed: impl Fn() -> Duration,
) -> io::Result<String> {
    clean_shutdown_with(commands, domain, budget, true, wait, elapsed, |commands, remaining| {
        let argv = ["virsh", "shutdown", domain];
        checked_output(commands.run_with_timeout(&argv, remaining)?, &argv).map(|_| ())
    })
}

pub(super) fn clean_shutdown_with<C: Commands>(
    commands: &mut C,
    domain: &str,
    budget: Duration,
    allow_stopped: bool,
    mut wait: impl FnMut(Duration),
    elapsed: impl Fn() -> Duration,
    shutdown: impl FnOnce(&mut C, Duration) -> io::Result<()>,
) -> io::Result<String> {
    let remaining = || {
        budget
            .checked_sub(elapsed())
            .filter(|time| !time.is_zero())
            .ok_or_else(|| io::Error::new(io::ErrorKind::TimedOut, format!("{domain}: clean shutdown timed out")))
    };
    let run = |commands: &mut _, argv: &[&str]| -> io::Result<String> {
        let reply = Commands::run_with_timeout(commands, argv, remaining()?)?;
        remaining()?;
        checked_output(reply, argv)
    };
    let query = ["virsh", "domstate", domain];
    let initial = run(commands, &query)?;
    if matches!(initial.trim(), "running" | "idle") {
        shutdown(commands, remaining()?)?;
        remaining()?;
        while run(commands, &query)?.trim() != "shut off" {
            wait(Duration::from_secs(5).min(remaining()?));
        }
    } else if !allow_stopped || initial.trim() != "shut off" {
        return Err(io::Error::other(format!(
            "{domain}: expected running domain, got {}",
            initial.trim()
        )));
    }
    tpm_commands(domain, |argv| {
        let reply = commands.run_with_timeout(argv, remaining()?)?;
        remaining()?;
        Ok(reply)
    })?;
    Ok(format!("{domain}: clean shutdown confirmed"))
}

pub(super) fn stop_tpm(commands: &mut impl Commands, domain: &str) -> io::Result<()> {
    tpm_commands(domain, |argv| commands.run(argv))
}

pub(super) fn stop_tpm_after_failure(commands: &mut impl Commands, domain: &str) -> io::Result<()> {
    tpm_commands(domain, |argv| commands.cleanup(argv, Duration::from_secs(10)))
}

fn tpm_commands(domain: &str, mut run: impl FnMut(&[&str]) -> io::Result<crate::exchange::Exchange>) -> io::Result<()> {
    let unit = format!("{domain}-tpm");
    let stop = ["systemctl", "stop", &unit];
    let status = run(&stop)?;
    // An unloaded unit is already stopped.
    if !matches!(super::command_exit(&status, &stop)?, 0 | 5) {
        checked_output(status, &stop)?;
    }
    let reset = ["systemctl", "reset-failed", &unit];
    super::command_exit(&run(&reset)?, &reset)?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::exchange::Exchange;
    use std::cell::Cell;

    struct StopCommands<'a> {
        time: &'a Cell<Duration>,
        slow: &'static str,
        requested: bool,
        polls: usize,
    }

    impl Commands for StopCommands<'_> {
        fn run(&mut self, _: &[&str]) -> io::Result<Exchange> {
            panic!("clean shutdown command must receive the remaining budget")
        }

        fn run_with_timeout(&mut self, argv: &[&str], timeout: Duration) -> io::Result<Exchange> {
            let budget = Duration::from_secs(20);
            assert_eq!(timeout, budget - self.time.get(), "{argv:?}");
            let (step, stdout) = match argv[1] {
                "domstate" if self.requested => {
                    self.polls += 1;
                    ("poll", "shut off")
                }
                "domstate" => ("initial", "running"),
                "shutdown" => {
                    self.requested = true;
                    ("shutdown", "")
                }
                other => panic!("unexpected command {other}"),
            };
            let elapsed = if step == self.slow {
                budget
            } else {
                Duration::from_secs(1)
            };
            self.time.set(self.time.get() + elapsed);
            Ok(Exchange {
                exit: Some(0),
                stdout: Some(stdout.into()),
                ..Exchange::default()
            })
        }
    }

    #[test]
    fn test_child_stop_require_clean_uses_confirmed_shutdown() {
        use std::collections::VecDeque;

        struct Replay(VecDeque<Exchange>);

        impl Commands for Replay {
            fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
                let next = self.0.pop_front().expect("unexpected command after end of replay");
                assert_eq!(next.argv, argv);
                Ok(next)
            }
        }

        let domain = "vgpu-round-c01";
        let exchange = |argv: &[&str], stdout: &str| Exchange {
            argv: argv.iter().map(|arg| (*arg).into()).collect(),
            exit: Some(0),
            stdout: Some(stdout.into()),
            ..Exchange::default()
        };
        let query = ["virsh", "domstate", domain];
        let mut off = Replay(
            [
                exchange(&query, "shut off"),
                exchange(&["systemctl", "stop", "vgpu-round-c01-tpm"], ""),
                exchange(&["systemctl", "reset-failed", "vgpu-round-c01-tpm"], ""),
            ]
            .into(),
        );
        let outcome = stop_child(&mut off, "c01", true, Duration::from_secs(30), |_| {
            panic!("an already stopped domain must not wait for shutdown");
        })
        .unwrap();
        assert_eq!(outcome.as_deref(), Some("vgpu-round-c01: clean shutdown confirmed"));
        assert!(off.0.is_empty());

        let mut running = Replay(
            [
                exchange(&query, "running"),
                exchange(&["virsh", "shutdown", domain], ""),
                exchange(&query, "running"),
                exchange(&query, "shut off"),
                exchange(&["systemctl", "stop", "vgpu-round-c01-tpm"], ""),
                exchange(&["systemctl", "reset-failed", "vgpu-round-c01-tpm"], ""),
            ]
            .into(),
        );
        let mut waits = Vec::new();
        let outcome = stop_child(&mut running, "c01", true, Duration::from_secs(30), |delay| {
            waits.push(delay);
        })
        .unwrap();
        assert_eq!(outcome.as_deref(), Some("vgpu-round-c01: clean shutdown confirmed"));
        assert_eq!(waits, [Duration::from_secs(5)]);
        assert!(running.0.is_empty());
    }

    #[test]
    fn clean_stop_rejects_late_shutdown_and_late_shut_off_poll() {
        for slow in ["shutdown", "poll"] {
            let time = Cell::new(Duration::ZERO);
            let mut commands = StopCommands {
                time: &time,
                slow,
                requested: false,
                polls: 0,
            };
            let error = clean_shutdown(
                &mut commands,
                "vgpu-round-c04",
                Duration::from_secs(20),
                |_| panic!("unexpected sleep"),
                || time.get(),
            )
            .unwrap_err();
            assert_eq!(error.kind(), io::ErrorKind::TimedOut);
            assert_eq!(commands.polls, usize::from(slow == "poll"));
        }
    }
}
