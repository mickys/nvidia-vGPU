#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Cold boot a vgpu-rounds child repeatedly and check that DWM stays put.

Each boot: `vgpu-rounds child stop` + `child start` (never a reboot inside
Windows), wait for the automatic logon, use the shell for a while as the
logged-on user (Start, Search, Settings, window drag on every screen), then
judge the boot. A boot passes when DWM is one unchanged process from logon to
the end, renders on the vGPU adapter, nothing logged a DWM fault, a display
timeout, a bugcheck or a live kernel report, every shell step had its effect and
the taskbar answered within a second after each one. Other application faults
are reported with the boot but do not decide it.

The caller owns the slot (and its lock). Nothing else on the host is touched.
"""

from __future__ import annotations

import argparse
import base64
import json
from pathlib import Path
import shlex
import subprocess
import sys
import time

HERE = Path(__file__).resolve().parent
GUEST_DIR = r"C:\Users\Public\dwm-soak"
POWERSHELL = r"C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe"
ADAPTER = "Open Source vGPU"
UMD = "osvgpu-wddm-umd.dll"
STEPS = ("start", "search", "settings", "drag")


class GuestError(RuntimeError):
    pass


class Guest:
    def __init__(self, host: str, slot: str):
        self.host, self.slot, self.domain = host, slot, f"vgpu-round-{slot}"

    def ssh(self, argv, timeout=900, check=True):
        p = subprocess.run(["ssh", "-oBatchMode=yes", "-oLogLevel=ERROR", self.host, shlex.join(argv)],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=timeout)
        if check and p.returncode:
            raise GuestError(f"{argv[0]} failed ({p.returncode}): {p.stderr.strip()[-600:]}")
        return p

    def agent(self, command, arguments=None):
        request = {"execute": command}
        if arguments is not None:
            request["arguments"] = arguments
        p = self.ssh(["virsh", "qemu-agent-command", self.domain, "--timeout", "30", json.dumps(request)],
                     timeout=90)
        return json.loads(p.stdout)["return"]

    def run(self, args, limit=300):
        """Run PowerShell as SYSTEM and return its standard output."""
        argv = ["-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass"] + args
        pid = self.agent("guest-exec", {"path": POWERSHELL, "arg": argv, "capture-output": True})["pid"]
        deadline = time.monotonic() + limit
        while time.monotonic() < deadline:
            status = self.agent("guest-exec-status", {"pid": pid})
            if status["exited"]:
                out = base64.b64decode(status.get("out-data", "")).decode(errors="replace")
                if status.get("exitcode"):
                    err = base64.b64decode(status.get("err-data", "")).decode(errors="replace")
                    raise GuestError(f"guest {args[-2] if args[-2] == '-File' else 'command'} exit "
                                     f"{status['exitcode']}: {out[-400:]} {err[-800:]}")
                return out
            time.sleep(2)
        raise GuestError(f"guest script did not finish in {limit}s")

    def command(self, script, limit=300):
        script = "$ProgressPreference='SilentlyContinue'\n" + script
        encoded = base64.b64encode(script.encode("utf-16le")).decode()
        return self.run(["-EncodedCommand", encoded], limit)

    def write(self, path, data: bytes):
        handle = self.agent("guest-file-open", {"path": path, "mode": "wb"})
        try:
            for at in range(0, len(data), 16384):
                chunk = base64.b64encode(data[at:at + 16384]).decode()
                self.agent("guest-file-write", {"handle": handle, "buf-b64": chunk})
        finally:
            self.agent("guest-file-close", {"handle": handle})

    def cold_boot(self):
        # A child that is already off makes `stop` a no-op.
        self.ssh(["vgpu-rounds", "child", "stop", self.slot])
        self.ssh(["vgpu-rounds", "child", "start", self.slot], timeout=1000)


def wait_for_logon(guest: Guest, limit=600):
    script = ("$u=@(Get-Process explorer -IncludeUserName -ErrorAction SilentlyContinue | "
              "ForEach-Object UserName); if($u){$u[0]}")
    deadline = time.monotonic() + limit
    while time.monotonic() < deadline:
        try:
            user = guest.command(script, 120).strip()
        except (GuestError, subprocess.TimeoutExpired):
            user = ""
        if user:
            return user
        time.sleep(5)
    raise GuestError(f"no desktop session after {limit}s")


def collect(guest: Guest):
    out = guest.run(["-File", GUEST_DIR + r"\collect.ps1"], 300)
    return json.loads(out.strip().splitlines()[-1])


def exercise(guest: Guest, user: str, seconds: int):
    log = GUEST_DIR + r"\shell.jsonl"
    arguments = (f"-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File {GUEST_DIR}\\shell.ps1 "
                 f"-Seconds {seconds} -Log {log}")
    guest.command(f"""$ErrorActionPreference='Stop'
Remove-Item -LiteralPath '{log}' -ErrorAction SilentlyContinue
$a=New-ScheduledTaskAction -Execute '{POWERSHELL}' -Argument '{arguments}'
$p=New-ScheduledTaskPrincipal -UserId '{user}' -LogonType Interactive -RunLevel Limited
Register-ScheduledTask -TaskName vgpu-dwm-soak -Action $a -Principal $p -Force | Out-Null
Start-ScheduledTask -TaskName vgpu-dwm-soak""")
    # One cycle takes about a minute, so the last one can run well past the limit.
    deadline = time.monotonic() + seconds + 300
    text = ""
    try:
        while time.monotonic() < deadline:
            time.sleep(15)
            text = guest.command(f"if(Test-Path -LiteralPath '{log}')"
                                 f"{{Get-Content -LiteralPath '{log}' -Encoding UTF8}}")
            steps = parse_steps(text)
            if steps and steps[-1]["step"] == "end":
                return steps
        return parse_steps(text)
    finally:
        guest.command("Unregister-ScheduledTask -TaskName vgpu-dwm-soak -Confirm:$false")


def parse_steps(text: str):
    return [json.loads(line.lstrip("\ufeff")) for line in text.splitlines() if line.strip()]


def as_list(value):
    """PowerShell serialises a one-element array as the element."""
    if value is None:
        return []
    return value if isinstance(value, list) else [value]


def judge(record: dict, expect_version: str | None = None):
    """Return (problems, other_faults) for one boot record."""
    problems = []
    driver = record["end"].get("driver") or {}
    if driver.get("code") != 0:
        problems.append(f"driver problem code {driver.get('code')}")
    if expect_version and driver.get("version") != expect_version:
        problems.append(f"driver version {driver.get('version')} != {expect_version}")

    samples = [("logon", record["logon"]), ("end", record["end"])]
    samples += [(f"{s['step']}@{s['time']}", s) for s in record["steps"]]
    identities = {}
    for label, sample in samples:
        found = as_list(sample.get("dwm"))
        if len(found) != 1:
            problems.append(f"{len(found)} dwm processes at {label}")
        for p in found:
            identities.setdefault((p["pid"], p["start"]), label)
    if len(identities) != 1:
        seen = ", ".join(f"pid {pid} (first at {label})" for (pid, _), label in identities.items())
        problems.append(f"dwm did not stay one process: {seen or 'none seen'}")

    for p in as_list(record["end"].get("dwm")):
        if UMD not in [m.lower() for m in as_list(p.get("modules"))]:
            problems.append(f"dwm pid {p['pid']} has not loaded {UMD}")
        used = [v for name, v in (p.get("adapters") or {}).items() if name.startswith(ADAPTER)]
        if not any(v["committed"] > 0 and v["engine_time"] > 0 for v in used):
            problems.append(f"dwm pid {p['pid']} has no GPU memory and engine time on the {ADAPTER} adapter")

    faults = as_list(record["end"].get("faults"))
    dwm_faults = [f for f in faults if str(f.get("app", "")).lower() == "dwm.exe"]
    if dwm_faults:
        problems.append(f"{len(dwm_faults)} DWM fault events, first: {json.dumps(dwm_faults[0], sort_keys=True)}")
    for event in as_list(record["end"].get("system")):
        problems.append(f"system event {event['source']} {event['id']} at {event['time']}")
    for report in as_list(record["end"].get("live_kernel_reports")):
        problems.append(f"live kernel report {report}")

    silent = [s for s in record["steps"] if s.get("taskbar_ms", -1) < 0]
    if silent:
        why = "no taskbar window" if silent[0].get("taskbar_ms") == -2 else "no answer in 1 s"
        problems.append(f"taskbar did not answer after {len(silent)}/{len(record['steps'])} steps, "
                        f"first after {silent[0]['step']} at {silent[0]['time']} ({why})")

    names = [s["step"] for s in record["steps"]]
    if "end" not in names:
        problems.append("shell use did not finish")
    for step in STEPS:
        runs = [s for s in record["steps"] if s["step"] == step]
        if not runs:
            problems.append(f"shell step {step} never ran")
        failed = [s for s in runs if not s["ok"]]
        if failed:
            problems.append(f"shell step {step} failed {len(failed)}/{len(runs)}: {failed[0]['detail']}")
    return problems, [f for f in faults if f not in dwm_faults]


def one_boot(guest: Guest, seconds: int):
    guest.cold_boot()
    user = wait_for_logon(guest)
    guest.command(f"New-Item -ItemType Directory -Force '{GUEST_DIR}' | Out-Null\n"
                  f"& icacls.exe '{GUEST_DIR}' /grant '*S-1-5-32-545:(OI)(CI)M' | Out-Null")
    guest.write(GUEST_DIR + r"\collect.ps1", (HERE / "dwm_soak_collect.ps1").read_bytes())
    guest.write(GUEST_DIR + r"\shell.ps1", (HERE / "dwm_soak_shell.ps1").read_bytes())
    first = collect(guest)
    steps = exercise(guest, user, seconds)
    last = collect(guest)
    guest.command(f"Remove-Item -LiteralPath '{GUEST_DIR}' -Recurse -Force")
    return {"user": user, "logon": first, "steps": steps, "end": last}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--host", default="edi")
    parser.add_argument("--slot", required=True, choices=["c01", "c02", "c03", "c04"])
    parser.add_argument("--boots", type=int, default=3)
    parser.add_argument("--seconds", type=int, default=180, help="shell use per boot")
    parser.add_argument("--expect-version", help="driver version every boot must report")
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args(argv)
    args.out.mkdir(parents=True, exist_ok=True)
    guest = Guest(args.host, args.slot)
    results = []
    for boot in range(1, args.boots + 1):
        try:
            record = one_boot(guest, args.seconds)
            problems, other = judge(record, args.expect_version)
        except (GuestError, subprocess.TimeoutExpired, ValueError) as error:
            record, problems, other = {}, [f"boot could not be checked: {error}"], []
        record.update(boot_number=boot, problems=problems, other_faults=other)
        (args.out / f"boot-{boot}.json").write_text(json.dumps(record, indent=1) + "\n")
        end = record.get("end") or {}
        dwm = as_list(end.get("dwm"))
        line = {"boot": boot, "result": "FAIL" if problems else "PASS",
                "driver": (end.get("driver") or {}).get("version"),
                "dwm_pid": dwm[0]["pid"] if len(dwm) == 1 else None,
                "dwm_faults": sum(str(f.get("app", "")).lower() == "dwm.exe" for f in as_list(end.get("faults"))),
                "steps": len(record.get("steps", [])),
                "taskbar_max_ms": max((s.get("taskbar_ms", -1) for s in record.get("steps", [])), default=None),
                "other_faults": sorted({f"{f.get('app')}:{f.get('code', f.get('kind'))}" for f in other}),
                "problems": problems}
        results.append(line)
        print(json.dumps(line), flush=True)
    passed = sum(r["result"] == "PASS" for r in results)
    (args.out / "summary.json").write_text(json.dumps({"boots": results, "passed": passed}, indent=1) + "\n")
    print(f"DWM soak: {passed}/{len(results)} cold boots passed")
    return 0 if passed == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
