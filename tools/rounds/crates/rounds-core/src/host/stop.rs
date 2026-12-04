use super::{Commands, SLOTS, output};
use std::io;
use std::time::Duration;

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
    let initial = state(commands)?;
    if require_clean && !matches!(initial.as_str(), "running" | "idle") {
        return Err(io::Error::other(format!(
            "{domain}: expected running domain, got {initial}"
        )));
    }
    let mut message = None;
    if initial != "shut off" {
        output(commands, &["virsh", "shutdown", &domain])?;
        let mut elapsed = Duration::ZERO;
        let mut stopped = false;
        while elapsed < budget {
            if state(commands)? == "shut off" {
                stopped = true;
                break;
            }
            let delay = Duration::from_secs(5).min(budget - elapsed);
            wait(delay);
            elapsed += delay;
        }
        if require_clean {
            if !stopped {
                return Err(io::Error::new(
                    io::ErrorKind::TimedOut,
                    format!("{domain}: clean shutdown timed out"),
                ));
            }
            message = Some(format!("{domain}: clean shutdown confirmed"));
        } else if state(commands)? == "shut off" {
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

pub(super) fn stop_tpm(commands: &mut impl Commands, domain: &str) -> io::Result<()> {
    let tpm = format!("{domain}-tpm");
    for action in ["stop", "reset-failed"] {
        let argv = ["systemctl", action, &tpm];
        // An absent or already inactive unit is normal on these paths.
        super::command_exit(&commands.run(&argv)?, &argv)?;
    }
    Ok(())
}
