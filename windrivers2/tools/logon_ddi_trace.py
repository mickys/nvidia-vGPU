#!/usr/bin/env python3
"""Find what the user-mode driver refuses in LogonUI (or any process) at logon.

Run from the workstation, holding the slot:
  python3 -I logon_ddi_trace.py c04 --umd <trace osvgpu-wddm-umd.dll> --out <run dir>
      [--package <trial.iso> --stage <directory it was built from>] [--boots 5]

Build the trace DLL with `make ... OSVGPU_DDI_TRACE=1`. The child is reset, the
package (if any) is installed, the installed UMD is replaced by the trace DLL,
and each boot is a cold boot. Every process using the UMD writes its own
C:\\ProgramData\\osvgpu\\trace\\<exe>-<pid>.log. Results: summary.json and the raw
logs under --out. The child is reset (and left shut off) at the end.
No debugger is needed. See notes/logon-ddi-trace.md.
"""
import argparse
import collections
import json
import re
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE / "desktop_baseline"))
from measure import Guest, host, install_package, say  # noqa: E402

TRACE_DIR = r"C:\ProgramData\osvgpu\trace"
# Not failures: the replies to a DONOTWAIT map (DXGI and D3D forms) and E_PENDING
# from MakeResidentCb, which means "wait for the paging fence".
EXPECTED = {0x887B0001, 0x8876021C, 0x8000000A}
STATUS = re.compile(r"^(.*?) 0x([0-9a-f]{8}) PID=0x[0-9a-f]{8}$")
# Status lines whose value is an HRESULT, so a set high bit means failure.
RESULTS = ("SetErrorCb status", "RenderCb", "MakeResidentCb", "WaitPagingFenceCb", "EvictCb",
           "CreateResource AllocateCb", "ResourceMap LockCb", "ResourceUnmap UnlockCb",
           "DXGI PresentCb", "DXGI Blt", "DXGI SetDisplayModeCb", "DXGI QueryResidencyCb HRESULT",
           "Draw submit", "DrawIndexed submit", "DrawInstanced submit",
           "DrawIndexedInstanced submit", "ResourceCopy immediate", "OpenResource rejected metadata",
           "Resource callback failed", "DXGI Present prepare failed")


def summarise(text):
    """Refusals and failures in one process's trace log."""
    refused = collections.Counter()
    failures = collections.Counter()
    srv_formats = collections.Counter()
    lines = text.splitlines()
    for line in lines:
        match = STATUS.match(line)
        if not match:
            if " rejected " in line or "Rejected " in line:
                refused[line.strip()] += 1
            continue
        label, value = match.group(1), int(match.group(2), 16)
        if label.startswith("Refused size ") or label == "Draw validation source line":
            refused[f"{label} {value}"] += 1
        elif label == "Rejected SRV format":
            srv_formats[value] += 1
        elif label in RESULTS and value & 0x80000000 and value not in EXPECTED:
            failures[f"{label} 0x{value:08x}"] += 1
    return {"lines": len(lines), "refused": dict(refused), "failures": dict(failures),
            "rejected_srv_formats": dict(srv_formats)}


def read_log(guest, path, attempts=20):
    """A busy writer makes the agent's open fail with a sharing violation."""
    for attempt in range(attempts):
        try:
            return guest.read(path)
        except RuntimeError:
            if attempt == attempts - 1:
                raise
            time.sleep(1)


def stop_child(slot):
    """Clean shutdown if possible: two tries, then a forced stop. Returns which."""
    for _ in range(2):
        try:
            host(f"vgpu-rounds child stop {slot} --require-clean")
            return "clean"
        except RuntimeError as error:
            say(f"clean stop failed: {str(error).strip().splitlines()[-1]}")
    host(f"vgpu-rounds child stop {slot}")
    return "forced"


def process_of(log_name):
    """('LogonUI.exe', 1234) from 'LogonUI.exe-1234.log'."""
    name, _, pid = log_name[:-len(".log")].rpartition("-")
    return name, int(pid)


SETUP = rf"""
$ErrorActionPreference='Stop'
$old=(Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{{4d36e968-e325-11ce-bfc1-08002be10318}}' -ErrorAction SilentlyContinue | ForEach-Object {{ Get-ItemProperty $_.PSPath -ErrorAction SilentlyContinue }} | Where-Object {{ $_.UserModeDriverName -match 'osvgpu' }} | Select-Object -First 1).UserModeDriverName[0]
& takeown.exe /f $old /a | Out-Null
& icacls.exe $old /grant '*S-1-5-18:F' '*S-1-5-32-544:F' | Out-Null
Rename-Item $old ((Split-Path -Leaf $old) + ".orig-$(Get-Random)")
Copy-Item C:\ProgramData\osvgpu\trace-umd.dll $old
& icacls.exe $old /grant '*S-1-1-0:RX' '*S-1-15-2-1:RX' | Out-Null
New-Item -ItemType Directory -Force '{TRACE_DIR}' | Out-Null
& icacls.exe '{TRACE_DIR}' /grant '*S-1-1-0:(OI)(CI)M' '*S-1-15-2-1:(OI)(CI)M' | Out-Null
reg add 'HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Power' /v HiberbootEnabled /t REG_DWORD /d 0 /f | Out-Null
"swapped $old $((Get-FileHash $old).Hash)"
"""

COLLECT = rf"""
$ErrorActionPreference='SilentlyContinue'
$boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
Get-WinEvent -FilterHashtable @{{LogName='Application'; ProviderName='Application Error'; Id=1000; StartTime=$boot}} | ForEach-Object {{
  $p = $_.Properties; "fault $($p[0].Value) $($p[3].Value) $($p[6].Value) $($p[7].Value) $($p[8].Value) $([int]($_.TimeCreated - $boot).TotalSeconds)" }}
$d = Get-CimInstance Win32_PnPEntity | Where-Object PNPDeviceID -like 'PCI\VEN_10DE&DEV_26B1*'
"adapter_code $($d.ConfigManagerErrorCode)"
"driver $((Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -like 'PCI\VEN_10DE&DEV_26B1*').DriverVersion)"
Get-ChildItem '{TRACE_DIR}\*.log' | ForEach-Object {{ "log $($_.Name)" }}
exit 0
"""


def parse_collect(text):
    result = {"faults": [], "logs": []}
    for line in text.splitlines():
        kind, _, rest = line.strip().partition(" ")
        if kind == "fault":
            app, module, code, offset, pid, seconds = rest.split()
            result["faults"].append({"app": app, "module": module, "code": code, "offset": offset,
                                     "pid": int(pid, 0), "at_s": int(seconds)})
        elif kind == "log":
            result["logs"].append(rest)
        elif kind in ("adapter_code", "driver"):
            result[kind] = rest
    return result


def wait_agent(guest, limit=240):
    deadline = time.monotonic() + limit
    while time.monotonic() < deadline:
        try:
            guest.agent("guest-ping", timeout=5)
            return
        except Exception:
            time.sleep(3)
    raise RuntimeError("guest agent did not answer")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("slot", choices=["c01", "c02", "c03", "c04"])
    parser.add_argument("--umd", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--package", type=Path)
    parser.add_argument("--stage", type=Path)
    parser.add_argument("--boots", type=int, default=5)
    parser.add_argument("--seconds", type=int, default=100, help="wait after the agent answers")
    args = parser.parse_args()
    if bool(args.package) != bool(args.stage):
        parser.error("--package and --stage go together")
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    guest = Guest(args.slot)
    summary = {"slot": args.slot, "boots": []}
    try:
        host(f"vgpu-rounds child reset {args.slot} --start")
        wait_agent(guest)
        time.sleep(40)
        if args.package:
            install_package(guest, args.package.resolve(), args.stage.resolve())
        guest.ps(r"New-Item -ItemType Directory -Force C:\ProgramData\osvgpu | Out-Null")
        guest.write(r"C:\ProgramData\osvgpu\trace-umd.dll", args.umd.read_bytes())
        say(guest.ps(SETUP).strip())
        for boot in range(1, args.boots + 1):
            guest.ps(rf"Remove-Item '{TRACE_DIR}\*.log' -Force -ErrorAction SilentlyContinue; exit 0")
            stopped = stop_child(args.slot)
            host(f"vgpu-rounds child start {args.slot}")
            wait_agent(guest)
            time.sleep(args.seconds)
            found = parse_collect(guest.ps(COLLECT))
            found["previous_stop"] = stopped
            folder = out / f"boot{boot}"
            folder.mkdir(exist_ok=True)
            found["processes"] = {}
            for name in found.pop("logs"):
                data = read_log(guest, rf"{TRACE_DIR}\{name}")
                (folder / name).write_bytes(data)
                found["processes"][name] = summarise(data.decode(errors="replace"))
            summary["boots"].append(found)
            (out / "summary.json").write_text(json.dumps(summary, indent=1))
            logon = [f for f in found["faults"] if f["app"].lower() == "logonui.exe"]
            say(f"boot {boot}: driver {found.get('driver')} code {found.get('adapter_code')} "
                f"LogonUI faults {len(logon)}")
            for name, item in sorted(found["processes"].items()):
                if item["refused"] or item["failures"] or process_of(name)[0].lower() == "logonui.exe":
                    say(f"  {name}: refused {item['refused']} srv_formats {item['rejected_srv_formats']} "
                        f"failures {item['failures']}")
    finally:
        host(f"vgpu-rounds child reset {args.slot}", check=False)
    say(f"done: {out / 'summary.json'}")


if __name__ == "__main__":
    sys.exit(main())
