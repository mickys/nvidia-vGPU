#!/usr/bin/env python3
"""Run a staged desktop paint probe through the Windows interactive task and QGA."""

import argparse
import base64
from contextlib import contextmanager
import fcntl
import hashlib
import json
import os
from pathlib import Path, PureWindowsPath
import re
import shlex
import stat
import subprocess
import sys
import tempfile
import time
import uuid

from recover_desktop_paint import recover_frames
import w11_guest

POWERSHELL = r"C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe"
PROBE = "osvgpu-desktop-paint.exe"
WORKER = "run-desktop-paint-probe.ps1"
FILES = ("result.frames", "stdout.log", "stderr.log", "probe-status.json")
DISPATCH_MARKER = "cleanup-dispatched.json"
CONSOLE_CHECK = r"""
Add-Type -Name Console -Namespace Osvgpu -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("kernel32.dll")]
public static extern uint WTSGetActiveConsoleSessionId();
'@
$session = [Osvgpu.Console]::WTSGetActiveConsoleSessionId()
if ($session -eq [uint32]::MaxValue -or (Get-Process -Id $PID).SessionId -ne $session) {
    throw 'Task is outside the active console session'
}
"""


def quote(value):
    return "'" + str(value).replace("'", "''") + "'"


def encoded(script):
    return base64.b64encode(
        ("$ErrorActionPreference = 'Stop'\n" + script).encode("utf-16-le")
    ).decode("ascii")


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save_json(path, data):
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def dispatch_marker_mode(run):
    try:
        return (run / DISPATCH_MARKER).lstat().st_mode
    except FileNotFoundError:
        return None


def publish_dispatch_marker(run, task, remote):
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=run,
                                     prefix=f".{DISPATCH_MARKER}.") as pending:
        json.dump({"task": task, "remote": str(remote)}, pending, indent=2)
        pending.write("\n")
        pending.flush()
        os.fsync(pending.fileno())
        # Publish a complete file without replacing any earlier dispatch evidence.
        os.link(pending.name, run / DISPATCH_MARKER)
    # Persist both the marker entry and the run directory's entry.
    for directory in (run, run.parent):
        fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)


def powershell(domain, run, phase, script):
    rc, stdout, stderr = w11_guest.guest_exec(
        domain, POWERSHELL, ["-NoProfile", "-NonInteractive", "-EncodedCommand", encoded(script)]
    )
    save_json(run / f"{phase}.qga.json", {"exitcode": rc, "stdout": stdout, "stderr": stderr})
    if rc != 0:
        raise RuntimeError(f"{phase} failed (PowerShell exit {rc}): {stderr}")
    return stdout


def collect(domain, run, remote, inventory):
    for name in FILES:
        if name not in inventory:
            continue
        destination = run / name
        if destination.is_file() and digest(destination) == inventory[name].lower():
            continue
        pending = run / (name + ".part")
        if pending.is_file():
            if digest(pending) == inventory[name].lower():
                pending.replace(destination)
                continue
            # Keep the interrupted transfer until its replacement is verified.
            with tempfile.TemporaryDirectory(dir=run) as retry:
                collect_file(domain, remote, name, Path(retry) / name, destination, inventory)
            pending.unlink()
        else:
            collect_file(domain, remote, name, pending, destination, inventory)


def collect_file(domain, remote, name, pending, destination, inventory):
    w11_guest.pull_file(domain, str(remote / name), pending)
    if digest(pending) != inventory[name].lower():
        raise RuntimeError(f"QGA retrieval SHA-256 mismatch for {name}")
    pending.replace(destination)


def saved_stdout(run, phase):
    log = json.loads((run / f"{phase}.qga.json").read_text(encoding="utf-8"))
    if (not isinstance(log, dict) or type(log.get("exitcode")) is not int
            or log["exitcode"] != 0 or not isinstance(log.get("stdout"), str)):
        raise RuntimeError(f"No successful {phase} record for {run}")
    return log["stdout"]


def inventory_entries(pairs):
    inventory = {}
    for name, value in pairs:
        if (name in inventory or name not in FILES or not isinstance(value, str)
                or not re.fullmatch(r"[0-9a-fA-F]{64}", value)):
            raise ValueError(f"Malformed inventory entry for {name!r}")
        inventory[name] = value.lower()
    return inventory


def parse_inventory(stdout):
    inventory = json.loads(stdout, object_pairs_hook=inventory_entries)
    if not isinstance(inventory, dict):
        raise ValueError("Inventory must be a JSON object")
    return inventory


def parse_task_status(stdout):
    try:
        return json.loads(stdout)
    except ValueError as error:
        raise ValueError(f"Malformed scheduler status: {error}. Guest evidence retained.") from error


def is_terminal(status, baseline):
    if (not isinstance(status, dict)
            or not isinstance(status.get("state"), str) or not status["state"].strip()
            or not isinstance(status.get("last_run"), str) or not status["last_run"].strip()
            or type(status.get("result")) is not int or not baseline):
        raise ValueError("Malformed scheduler status or baseline. Guest evidence retained.")
    # SCHED_S_TASK_HAS_NOT_RUN and SCHED_S_TASK_RUNNING are scheduler statuses.
    return (status["state"] == "Ready" and status["last_run"] != baseline
            and status["result"] not in (0x41303, 0x41301))


def task_arguments(remote, expected, display, budget_ms, watchdog_ms):
    worker = Path(__file__).with_name(WORKER)
    # Keep console placement in Task Scheduler, as in the earlier interactive launcher.
    # Run the pinned script bytes as an encoded command without changing execution policy.
    invoke = CONSOLE_CHECK + f"""
$bytes = [IO.File]::ReadAllBytes({quote(remote / WORKER)})
$sha = [Security.Cryptography.SHA256]::Create()
try {{
    $hash = [BitConverter]::ToString($sha.ComputeHash($bytes)).Replace('-', '')
}} finally {{
    $sha.Dispose()
}}
if ($hash -ne '{digest(worker)}') {{ throw 'Staged watchdog script SHA-256 mismatch' }}
$worker = [scriptblock]::Create([Text.Encoding]::UTF8.GetString($bytes))
& $worker {quote(expected)} {quote(display)} {budget_ms} {watchdog_ms} {quote(remote)}
exit $LASTEXITCODE
"""
    return f"-NoProfile -NonInteractive -WindowStyle Hidden -EncodedCommand {encoded(invoke)}"


def run_probe(args):
    expected = args.sha256.lower()
    if digest(args.probe) != expected:
        raise ValueError("Local probe SHA-256 mismatch")

    args.evidence_dir.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix="desktop-paint-guest-", dir=args.evidence_dir.resolve()))
    with run_lock(run):
        return run_locked(args, run, expected)


def run_locked(args, run, expected):
    token = uuid.uuid4().hex
    remote = PureWindowsPath(w11_guest.REMOTE_DIR + "-paint-" + token)
    task = "OSVGPU-DesktopPaint-" + token
    setup = f"$d = {quote(remote)}\n$t = {quote(task)}\n"
    save_json(run / "run.json", {"domain": args.domain, "remote": str(remote), "task": task,
                                "user": args.user, "display": args.display,
                                "budget_ms": args.budget_ms, "watchdog_ms": args.watchdog_ms,
                                "expected_sha256": expected})
    print(run, flush=True)
    powershell(args.domain, run, "stage", setup + "New-Item -ItemType Directory -Path $d | Out-Null")
    w11_guest.push_file(args.domain, args.probe, str(remote / PROBE))
    worker = Path(__file__).with_name(WORKER)
    w11_guest.push_file(args.domain, worker, str(remote / WORKER))

    arguments = task_arguments(remote, expected, args.display, args.budget_ms, args.watchdog_ms)
    limit_seconds = (args.watchdog_ms + 999) // 1000 + 30
    baseline = powershell(args.domain, run, "start", setup + f"""
$exe = Join-Path $d '{PROBE}'
if ((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash -ne '{expected}') {{
    throw 'Staged probe SHA-256 mismatch'
}}
$principal = New-ScheduledTaskPrincipal -UserId {quote(args.user)} -LogonType Interactive -RunLevel Highest
$action = New-ScheduledTaskAction -Execute {quote(POWERSHELL)} `
    -Argument {quote(arguments)}
$settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit (New-TimeSpan -Seconds {limit_seconds}) `
    -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
Register-ScheduledTask -TaskName $t -Action $action -Principal $principal -Settings $settings | Out-Null
(Get-ScheduledTaskInfo -TaskName $t).LastRunTime.ToString('o')
Start-ScheduledTask -TaskName $t
""").strip()
    deadline = time.monotonic() + limit_seconds + 15
    while True:
        task_status = parse_task_status(powershell(args.domain, run, "task", setup + """
$info = Get-ScheduledTaskInfo -TaskName $t
$state = (Get-ScheduledTask -TaskName $t).State.ToString()
@{state=$state; last_run=$info.LastRunTime.ToString('o'); result=$info.LastTaskResult} |
    ConvertTo-Json -Compress
"""))
        if is_terminal(task_status, baseline):
            break
        if time.monotonic() >= deadline:
            raise RuntimeError("Task termination could not be confirmed. Guest evidence retained.")
        time.sleep(1)

    return retrieve(args.domain, run, remote, task, expected, task_status, arguments)


def resume_probe(run):
    run = run.resolve()
    with run_lock(run):
        return resume_locked(run)


@contextmanager
def run_lock(run):
    # Lock the run directory itself so there is no lock file to remove or replace.
    fd = os.open(run, os.O_RDONLY | os.O_DIRECTORY)
    try:
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise RuntimeError(f"Collection or resume already in progress for {run}") from None
        yield
    finally:
        os.close(fd)


def resume_locked(run):
    metadata = json.loads((run / "run.json").read_text(encoding="utf-8"))
    remote = PureWindowsPath(metadata["remote"])
    task = metadata["task"]
    match = re.fullmatch(r"OSVGPU-DesktopPaint-([a-f0-9]{32})", task)
    if not match or remote != PureWindowsPath(w11_guest.REMOTE_DIR + "-paint-" + match[1]):
        raise RuntimeError("Saved task and staging identities do not match")
    dispatched = dispatch_marker_mode(run) is not None
    if (run / "cleanup.qga.json").exists():
        try:
            saved_stdout(run, "cleanup")
        except (OSError, RuntimeError, ValueError) as error:
            if not dispatched:
                raise RuntimeError(f"Cleanup remains unconfirmed: {error}") from error
        else:
            raise RuntimeError("Cleanup was already attempted for this run")
    task_status = parse_task_status(saved_stdout(run, "task"))
    if not is_terminal(task_status, saved_stdout(run, "start").strip()):
        raise RuntimeError("Saved task status does not confirm termination")
    expected = metadata["expected_sha256"]
    domain = metadata["domain"]
    if dispatched:
        return resume_cleanup(domain, run, remote, task, expected, task_status)
    if (run / "report.json").exists():
        report = verified_report(run, remote, expected, task_status)
        if not cleanup_allowed(report):
            return retain_failed_diagnostic(report)
    arguments = task_arguments(remote, expected, metadata["display"], metadata["budget_ms"],
                               metadata["watchdog_ms"])
    return retrieve(domain, run, remote, task, expected, task_status, arguments, resuming=True)


def verified_report(run, remote, expected, task_status):
    inventory = parse_inventory(saved_stdout(run, "inventory"))
    for name, sha256 in inventory.items():
        if digest(run / name) != sha256:
            raise RuntimeError(f"Local evidence SHA-256 mismatch for {name}")
    report, retention_reason = qualification_report(run, remote, expected, task_status, inventory)
    if retention_reason is not None:
        raise RuntimeError(f"{retention_reason}. Guest evidence retained.")
    if report != json.loads((run / "report.json").read_text(encoding="utf-8")):
        raise RuntimeError("Recorded qualification does not match the verified evidence")
    return report


def cleanup_allowed(report):
    return report["probe"]["probe_pid"] is None or report["qualification_exit_code"] == 0


def retain_failed_diagnostic(report):
    outcome = report["qualification_exit_code"]
    print(f"Launched diagnostic failed (exit {outcome}). Guest evidence retained.", file=sys.stderr)
    return outcome


def resume_cleanup(domain, run, remote, task, expected, task_status):
    try:
        report = verified_report(run, remote, expected, task_status)
        if not cleanup_allowed(report):
            raise RuntimeError("Cleanup dispatch does not match an eligible run")
    except (OSError, RuntimeError, ValueError, KeyError) as error:
        raise RuntimeError(
            f"Cleanup remains unconfirmed: local evidence verification failed ({error}). "
            f"Inspect the saved evidence in {run}."
        ) from error

    marker = run / DISPATCH_MARKER
    try:
        if not stat.S_ISREG(dispatch_marker_mode(run) or 0):
            raise ValueError("Expected a regular file")
        dispatch = json.loads(marker.read_text(encoding="utf-8"))
        if not (isinstance(dispatch, dict) and dispatch.keys() == {"task", "remote"}
                and all(isinstance(value, str) for value in dispatch.values())):
            raise ValueError("Invalid dispatch marker fields")
    except (OSError, ValueError) as error:
        print(f"Cleanup dispatch is ambiguous: malformed or unreadable marker {marker} "
              f"({error}). Resume only checks presence.", file=sys.stderr)
    else:
        if dispatch != {"task": task, "remote": str(remote)}:
            raise RuntimeError(f"Cleanup remains unconfirmed: dispatch identity mismatch in {marker}")

    try:
        phase = "cleanup-verify"
        try:
            observed = json.loads(saved_stdout(run, phase))
        except (FileNotFoundError, RuntimeError, ValueError):
            observed = None
        if not cleanup_absent(observed):
            observed = json.loads(powershell(domain, run, phase, f"""
$d = {quote(remote)}
$t = {quote(task)}
$tasks = @(Get-ScheduledTask | Where-Object {{ $_.TaskPath -eq '\\' -and $_.TaskName -eq $t }})
@{{task_present=($tasks.Count -ne 0); staging_present=(Test-Path -LiteralPath $d)}} |
    ConvertTo-Json -Compress
"""))
        if not (isinstance(observed, dict) and observed.keys() == {"task_present", "staging_present"}
                and all(type(value) is bool for value in observed.values())):
            raise ValueError("Invalid cleanup presence response")
    except (OSError, RuntimeError, ValueError, KeyError, subprocess.TimeoutExpired,
            KeyboardInterrupt) as error:
        raise RuntimeError(
            f"Cleanup remains unconfirmed: task and staging presence are unknown "
            f"({error or type(error).__name__}). Local evidence: {run}. "
            f"Retry the read-only check with {resume_command(run)}"
        ) from error

    if not cleanup_absent(observed):
        task_state = "present" if observed["task_present"] else "absent"
        staging_state = "present" if observed["staging_present"] else "absent"
        raise RuntimeError(
            f"Cleanup remains unconfirmed: task {task} is {task_state}, "
            f"staging {remote} is {staging_state}. Local evidence: {run}. "
            "Inspect the remaining resources manually. Resume only checks presence."
        )

    outcome = report["qualification_exit_code"]
    print(f"Cleanup verified for {run}: task and staging are absent, "
          f"qualification exit code {outcome}", file=sys.stderr)
    return outcome


def cleanup_absent(observed):
    return (isinstance(observed, dict) and observed.keys() == {"task_present", "staging_present"}
            and observed["task_present"] is False and observed["staging_present"] is False)


def resume_command(run):
    return shlex.join([sys.executable, str(Path(__file__).resolve()), "--resume", str(run)])


def task_guard(arguments, status):
    return f"""
$task = Get-ScheduledTask -TaskName $t -TaskPath '\\'
$info = Get-ScheduledTaskInfo -InputObject $task
$actions = @($task.Actions)
if ($actions.Count -ne 1 -or $actions[0].Execute -ine {quote(POWERSHELL)} -or
    $actions[0].Arguments -cne {quote(arguments)}) {{
    throw 'Task action no longer matches the probe'
}}
if ($task.State -ne 'Ready' -or
    $info.LastRunTime.ToString('o') -ne {quote(status["last_run"])} -or
    $info.LastTaskResult -ne {int(status["result"])}) {{
    throw 'Task no longer matches the collected terminal run'
}}
"""


def archive_inventory(run, phase):
    path = run / f"{phase}.qga.json"
    if path.exists():
        attempts = len(list(run.glob(f"{phase}-failed-*.qga.json")))
        archived = run / f"{phase}-failed-{attempts + 1}.qga.json"
        while archived.exists():
            attempts += 1
            archived = run / f"{phase}-failed-{attempts + 1}.qga.json"
        path.rename(archived)


def retrieve(domain, run, remote, task, expected, task_status, arguments, resuming=False):
    setup = f"$d = {quote(remote)}\n$t = {quote(task)}\n"
    guard = task_guard(arguments, task_status)
    names = ", ".join(map(quote, FILES))
    scan = f"""
$files = @{{}}
foreach ($name in {names}) {{
    $path = Join-Path $d $name
    if (Test-Path -LiteralPath $path -PathType Leaf) {{
        $files[$name] = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
    }}
}}
"""
    read_inventory = scan + "ConvertTo-Json -InputObject $files -Compress"
    try:
        try:
            inventory = parse_inventory(saved_stdout(run, "inventory"))
        except (FileNotFoundError, RuntimeError, ValueError):
            inventory = None
        if inventory is None:
            archive_inventory(run, "inventory")
            inventory = parse_inventory(powershell(domain, run, "inventory",
                                                  setup + (guard if resuming else "") + read_inventory))
        elif resuming:
            try:
                previous = parse_inventory(saved_stdout(run, "resume-verify"))
            except (FileNotFoundError, RuntimeError, ValueError):
                previous = None
            if previous != inventory:
                archive_inventory(run, "resume-verify")
            current = parse_inventory(powershell(domain, run, "resume-verify",
                                                 setup + guard + read_inventory))
            if current != inventory:
                raise RuntimeError("Inventory no longer matches the saved run")
        collect(domain, run, remote, inventory)
    except (RuntimeError, OSError, ValueError, subprocess.TimeoutExpired) as error:
        resume = shlex.join([sys.executable, str(Path(__file__).resolve()), "--resume", str(run)])
        raise RuntimeError(f"Evidence retrieval failed: {error}\nResume with {resume}") from error

    report, retention_reason = qualification_report(run, remote, expected, task_status,
                                                     inventory)
    save_json(run / "report.json", report)
    if retention_reason is not None:
        raise RuntimeError(f"{retention_reason}. Guest evidence retained.")
    if not cleanup_allowed(report):
        return retain_failed_diagnostic(report)

    checks = [f"$files[{quote(name)}] -ne {quote(value)}"
              for name, value in inventory.items()]
    checks.append(f"$files.Count -ne {len(inventory)}")
    mismatch = " -or ".join(checks)
    script = setup + scan + f"""
if ({mismatch}) {{ throw 'Inventory no longer matches the saved run' }}
""" + guard + """
Unregister-ScheduledTask -InputObject $task -Confirm:$false
if (Get-ScheduledTask -TaskName $t -TaskPath '\\' -ErrorAction SilentlyContinue) { throw 'Task remains' }
Remove-Item -LiteralPath $d -Recurse
if (Test-Path -LiteralPath $d) { throw 'Staging directory remains' }
"""
    # An interruption after recording dispatch may happen before QGA accepts the
    # request. Resume can only observe the result, so it must never replay cleanup.
    published = False
    try:
        publish_dispatch_marker(run, task, remote)
        published = True
        powershell(domain, run, "cleanup", script)
    except (OSError, RuntimeError, subprocess.TimeoutExpired, KeyboardInterrupt) as error:
        detail = error or type(error).__name__
        if not published:
            if dispatch_marker_mode(run) is not None:
                message = (f"Cleanup marker publication did not finish ({detail}). "
                           f"Resume only checks presence with {resume_command(run)}")
            else:
                message = f"Cleanup dispatch was not sent ({detail}). Resume with {resume_command(run)}"
            raise RuntimeError(f"Local evidence: {run}. {message}") from error
        if not (run / "cleanup.qga.json").exists():
            detail = f"transport acknowledgement unavailable ({detail})"
        raise RuntimeError(
            f"Cleanup remains unconfirmed: {detail}. Local evidence: {run}. "
            f"Inspect with {resume_command(run)}"
        ) from error
    return report["qualification_exit_code"]


def read_probe_status(path):
    status = json.loads(path.read_text(encoding="utf-8-sig"))
    if not isinstance(status, dict):
        raise ValueError("Expected a JSON object")
    for name, types in (
        ("probe_pid", (int, type(None))),
        ("process_status", (int, type(None))),
        ("watchdog_expired", (bool,)),
        ("error", (str, type(None))),
        ("sha256", (str, type(None))),
        ("executable", (str,)),
    ):
        if name not in status or type(status[name]) not in types:
            raise ValueError(f"Invalid {name}")
    if status["probe_pid"] is None:
        if status["process_status"] is not None or status["watchdog_expired"] or not status["error"]:
            raise ValueError("Inconsistent prelaunch status")
    elif (status["probe_pid"] <= 0 or status["sha256"] is None
          or not re.fullmatch(r"[0-9a-fA-F]{64}", status["sha256"])):
        raise ValueError("Invalid launched probe identity")
    return status


def qualification_report(run, remote, expected, task_status, inventory):
    report = {"task": task_status, "probe": None, "frames": [], "tail": None,
              "read_error": None}
    retention_reason = None
    if "probe-status.json" in inventory:
        try:
            report["probe"] = read_probe_status(run / "probe-status.json")
        except ValueError as error:
            retention_reason = f"Malformed probe status: {error}"
            report["probe_status_error"] = str(error)
    if "result.frames" in inventory:
        with (run / "result.frames").open("rb") as stream:
            report["frames"], report["tail"] = recover_frames(stream)
    else:
        report["read_error"] = "result.frames absent"
    report["missing_files"] = [name for name in FILES if name not in inventory]
    probe = report["probe"]
    if probe is None or (probe["probe_pid"] is not None and probe["process_status"] is None):
        retention_reason = retention_reason or "Probe lifecycle could not be confirmed"
    elif probe["probe_pid"] is None and inventory.keys() != {"probe-status.json"}:
        retention_reason = "Probe lifecycle could not be confirmed: prelaunch status conflicts with probe output"
    elif probe["probe_pid"] is not None:
        if (probe["sha256"].lower() != expected or
                PureWindowsPath(probe["executable"]) != remote / PROBE):
            retention_reason = "Launched probe identity mismatch"
        elif report["missing_files"]:
            missing = ", ".join(report["missing_files"])
            retention_reason = f"Missing probe evidence: {missing}"

    outcome = 1
    if retention_reason is None:
        if probe["watchdog_expired"]:
            outcome = 124
        elif task_status["result"] == 0 and probe["error"] is None:
            rc = probe["process_status"]
            if rc == 0:
                outcome = int(report["tail"] != "clean" or len(report["frames"]) != 4)
            elif rc is not None and 0 < rc < 256:
                outcome = rc
    report["qualification_exit_code"] = outcome
    return report, retention_reason


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.epilog = "Resume terminal evidence retrieval or verify cleanup with --resume RUN_DIRECTORY."
    if sys.argv[1:2] == ["--resume"]:
        parser.add_argument("--resume", type=Path, required=True, metavar="RUN_DIRECTORY")
        args = parser.parse_args()
        try:
            return resume_probe(args.resume)
        except (OSError, RuntimeError, ValueError, KeyError, subprocess.TimeoutExpired) as error:
            parser.exit(1, f"{error}\n")

    parser.add_argument("domain")
    parser.add_argument("user", help=r"existing console account, e.g. COMPUTER\micky")
    parser.add_argument("probe", type=Path)
    parser.add_argument("sha256", help="approved probe SHA-256")
    parser.add_argument("evidence_dir", type=Path)
    parser.add_argument("--display", required=True)
    parser.add_argument("--budget-ms", type=int, default=5000)
    parser.add_argument("--watchdog-ms", type=int, default=15000)
    args = parser.parse_args()
    if not re.fullmatch(r"[0-9a-fA-F]{64}", args.sha256):
        parser.error("expected a 64-digit SHA-256")
    if not re.fullmatch(r"\\\\\.\\DISPLAY[1-9][0-9]*", args.display, re.IGNORECASE):
        parser.error(r"display must be a GDI name such as \\.\DISPLAY2")
    if not 1 <= args.budget_ms <= 60000 or not 1 <= args.watchdog_ms <= 120000:
        parser.error("invalid probe budget or watchdog duration")
    try:
        return run_probe(args)
    except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    raise SystemExit(main())
