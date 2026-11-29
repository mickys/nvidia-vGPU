#!/usr/bin/env python3
"""Measure desktop load and composition on one vgpu-rounds child.

Run from the workstation:  python3 -I measure.py c01 --out <run dir>
  --config stock     the base as shipped (default)
  --config no-vgpu   control: our display adapter disabled (no GPU in the guest)
  --config no-vga    our adapter is the only display (emulated VGA disabled)
  --package ISO --stage DIR
                     install a signed trial package before the measured boot
                     (DIR is the directory the ISO was built from)

The child is reset, booted once to install the samplers (the "first boot" of a
fresh overlay), shut down cleanly and cold booted again. That second boot is the
measured one: the samplers are already registered, so they see the whole logon.
The caller must hold the slot and reset it afterwards.
"""
import argparse
import ast
import base64
import hashlib
import json
import shlex
import statistics
import subprocess
import sys
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
GUEST = r"C:\ProgramData\desktop-baseline"
SSH = ["ssh", "-oBatchMode=yes", "-oLogLevel=ERROR", "edi"]
DXGKRNL = "{802ec45a-1e99-4b83-9920-87c98277ba9d}"


def say(*parts):
    print(time.strftime("%H:%M:%S"), *parts, flush=True)


def host(command, timeout=900, check=True):
    done = subprocess.run(SSH + [command], capture_output=True, text=True, timeout=timeout)
    if check and done.returncode:
        raise RuntimeError(f"host command failed ({done.returncode}): {command}\n{done.stderr[-2000:]}")
    return done.stdout


class Guest:
    def __init__(self, slot):
        self.slot = slot
        self.domain = f"vgpu-round-{slot}"

    def agent(self, command, arguments=None, timeout=30):
        request = {"execute": command}
        if arguments is not None:
            request["arguments"] = arguments
        out = host(shlex.join(["virsh", "qemu-agent-command", self.domain, "--timeout", str(timeout),
                               json.dumps(request)]), timeout=timeout + 60)
        return json.loads(out)["return"]

    def ps(self, script, limit=300):
        script = "$ProgressPreference='SilentlyContinue'\n" + script
        encoded = base64.b64encode(script.encode("utf-16le")).decode()
        pid = self.agent("guest-exec", {
            "path": r"C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe",
            "arg": ["-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-EncodedCommand", encoded],
            "capture-output": True})["pid"]
        deadline = time.monotonic() + limit
        while time.monotonic() < deadline:
            state = self.agent("guest-exec-status", {"pid": pid})
            if state["exited"]:
                out = base64.b64decode(state.get("out-data", "")).decode(errors="replace")
                if state.get("exitcode"):
                    err = base64.b64decode(state.get("err-data", "")).decode(errors="replace")
                    raise RuntimeError(f"guest script exit {state['exitcode']}: {err[-2000:]}\n{out[-2000:]}")
                return out
            time.sleep(1)
        raise RuntimeError(f"guest script did not finish in {limit}s")

    def write(self, path, data: bytes):
        handle = self.agent("guest-file-open", {"path": path, "mode": "wb"})
        try:
            for offset in range(0, len(data), 48 * 1024):
                self.agent("guest-file-write", {"handle": handle, "buf-b64": base64.b64encode(
                    data[offset:offset + 48 * 1024]).decode()})
        finally:
            self.agent("guest-file-close", {"handle": handle})

    def read(self, path) -> bytes:
        handle = self.agent("guest-file-open", {"path": path, "mode": "rb"})
        chunks = []
        try:
            while True:
                part = self.agent("guest-file-read", {"handle": handle, "count": 256 * 1024})
                chunks.append(base64.b64decode(part.get("buf-b64", "")))
                if part.get("eof"):
                    return b"".join(chunks)
        finally:
            self.agent("guest-file-close", {"handle": handle})


# Runs on the host: cold start, time until the agent answers, then sample the vGPU
# engine utilisation and the QEMU process once per second.
HOST_MONITOR = r"""
set -u
slot=$1; dom=vgpu-round-$slot; seconds=$2
echo "start $(date +%s.%N)"
vgpu-rounds child start $slot >/tmp/desktop-baseline-$slot.start 2>&1 &
starter=$!
until virsh qemu-agent-command $dom --timeout 2 '{"execute":"guest-ping"}' >/dev/null 2>&1; do
  kill -0 $starter 2>/dev/null || { wait $starter || { cat /tmp/desktop-baseline-$slot.start; exit 1; }; }
  sleep 0.5
done
echo "agent $(date +%s.%N)"
wait $starter; rm -f /tmp/desktop-baseline-$slot.start
end=$(( $(date +%s) + seconds ))
while [ $(date +%s) -lt $end ]; do
  echo "sample $(date +%s.%N) load=$(cut -d' ' -f1 /proc/loadavg) running=$(virsh list --name | grep -c vgpu-round)"
  nvidia-smi vgpu -q | awk -v dom=$dom '/VM Name/ {name=$NF} /^ *Gpu *:/ && name==dom {print "vgpu_gpu " $(NF-1); exit}'
  virsh domstats $dom --cpu-total --block 2>/dev/null | awk -F= '/cpu.time=|block.0.rd.bytes=|block.0.wr.bytes=/ {gsub(/^ +/,"",$1); print "stat " $1 " " $2}'
  sleep 1
done
echo "done $(date +%s.%N)"
"""


def monitored_start(slot, seconds, log: Path, on_agent):
    """Cold boot through the host monitor; returns host timings and samples."""
    proc = subprocess.Popen(SSH + [f"bash -s -- {slot} {int(seconds)}"], stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    proc.stdin.write(HOST_MONITOR)
    proc.stdin.close()
    result = {"samples": []}
    worker, failure = None, []

    def run_hook():
        try:
            on_agent()
        except Exception as error:  # reported after the monitor ends
            failure.append(error)

    with log.open("w") as sink:
        for line in proc.stdout:
            sink.write(line)
            sink.flush()
            fields = line.split()
            if not fields:
                continue
            if fields[0] == "start":
                result["start"] = float(fields[1])
            elif fields[0] == "agent":
                result["agent"] = float(fields[1])
                result["start_to_agent_s"] = round(result["agent"] - result["start"], 1)
                say(f"{slot}: agent answered {result['start_to_agent_s']} s after child start")
                worker = threading.Thread(target=run_hook)
                worker.start()
            elif fields[0] == "sample":
                sample = {"t": float(fields[1])}
                sample.update(dict(item.split("=") for item in fields[2:]))
                result["samples"].append(sample)
            elif fields[0] == "vgpu_gpu" and result["samples"]:
                result["samples"][-1]["vgpu_gpu_percent"] = float(fields[1])
            elif fields[0] == "stat" and result["samples"]:
                result["samples"][-1][fields[1]] = int(fields[2])
    if worker:
        worker.join()
    if proc.wait() or "agent" not in result:
        raise RuntimeError(f"host monitor failed; see {log}")
    if failure:
        raise failure[0]
    return result


def install_samplers(guest: Guest):
    guest.ps(f"New-Item -ItemType Directory -Force '{GUEST}' | Out-Null\n"
             f"icacls '{GUEST}' /grant 'Users:(OI)(CI)M' | Out-Null")
    for name in ("system-sampler.ps1", "desktop-probe.ps1"):
        guest.write(f"{GUEST}\\{name}", (HERE / name).read_bytes())
    guest.ps(rf"""
$ErrorActionPreference='Stop'
$shell='powershell.exe'
$base='-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File {GUEST}'
$system = New-ScheduledTaskAction -Execute $shell -Argument "$base\system-sampler.ps1 -Out {GUEST}\system.jsonl -Seconds 200"
$settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -Priority 4
Register-ScheduledTask -TaskName BaselineSystem -Action $system -Trigger (New-ScheduledTaskTrigger -AtStartup) -Settings $settings -User SYSTEM -RunLevel Highest -Force | Out-Null
$user = "$env:COMPUTERNAME\micky"
$desk = New-ScheduledTaskAction -Execute $shell -Argument "$base\desktop-probe.ps1 -Mode watch -Out {GUEST}\desktop.jsonl -Seconds 150"
$principal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Highest
Register-ScheduledTask -TaskName BaselineWatch -Action $desk -Trigger (New-ScheduledTaskTrigger -AtLogOn -User $user) -Principal $principal -Settings $settings -Force | Out-Null
""")


EVENTS_PS = r"""
$ErrorActionPreference='SilentlyContinue'
$boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
function ms($t) { [DateTimeOffset]::new($t).ToUnixTimeMilliseconds() }
$result = [ordered]@{ boot_utc = ms $boot }
$result.logon_utc = @(Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-Winlogon'; Id=7001; StartTime=$boot} | ForEach-Object { ms $_.TimeCreated } | Sort-Object)
$result.dwm_exits = @(Get-WinEvent -FilterHashtable @{LogName='Application'; ProviderName='Dwminit'; StartTime=$boot} | Where-Object { $_.Message -match 'has exited' } | Sort-Object TimeCreated | ForEach-Object { @{ utc = ms $_.TimeCreated; message = $_.Message } })
$result.app_faults = @(Get-WinEvent -FilterHashtable @{LogName='Application'; ProviderName='Application Error'; Id=1000; StartTime=$boot} | Sort-Object TimeCreated | ForEach-Object { @{ utc = ms $_.TimeCreated; app = $_.Properties[0].Value; module = $_.Properties[3].Value; code = $_.Properties[6].Value; offset = $_.Properties[7].Value } })
$result.process_start = @(Get-Process dwm, explorer, StartMenuExperienceHost, SearchHost, winlogon, LogonUI | ForEach-Object { @{ name = $_.ProcessName; id = $_.Id; utc = ms $_.StartTime; cpu_s = [math]::Round($_.TotalProcessorTime.TotalSeconds, 2) } })
$result.display_modules = @(Get-Process dwm | ForEach-Object { $_.Modules | Where-Object { $_.ModuleName -match 'osvgpu|d3d10warp|d3d11\.dll|BasicRender' } | ForEach-Object { $_.ModuleName } } | Sort-Object -Unique)
$result.video = @(Get-CimInstance Win32_VideoController | ForEach-Object { @{ name = $_.Name; driver = $_.DriverVersion; status = $_.Status; width = $_.CurrentHorizontalResolution; height = $_.CurrentVerticalResolution; refresh = $_.CurrentRefreshRate; pnp = $_.PNPDeviceID; error = $_.ConfigManagerErrorCode } })
$result.boot_performance = @(Get-WinEvent -FilterHashtable @{LogName='Microsoft-Windows-Diagnostics-Performance/Operational'; Id=100; StartTime=$boot} -MaxEvents 1 | ForEach-Object { $x=[xml]$_.ToXml(); $h=@{}; foreach($d in $x.Event.EventData.Data){ if($d.Name -match 'BootTime|MainPathBootTime|BootPostBootTime|BootUserProfileProcessingTime|BootExplorerInitTime'){ $h[$d.Name]=$d.'#text' } }; $h })
$result.umd_processes = @(Get-Process | Where-Object { $_.Modules.ModuleName -contains 'osvgpu-wddm-umd.dll' } | ForEach-Object { $_.ProcessName } | Sort-Object -Unique)
$shell = Get-Process explorer | Sort-Object StartTime | Select-Object -First 1
$result.explorer_wait = @($shell.Threads | Group-Object { "$($_.ThreadState)/$(if ($_.ThreadState -eq 'Wait') { $_.WaitReason })" } | ForEach-Object { "$($_.Name)=$($_.Count)" })
$result.bugchecks = @(Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-WER-SystemErrorReporting'; StartTime=$boot}).Count
$result | ConvertTo-Json -Compress -Depth 5
"""


def jsonl(data: bytes):
    rows = []
    for line in data.decode("ascii", errors="replace").splitlines():
        try:
            rows.append(json.loads(line))
        except ValueError:
            pass
    return rows


def percentile(values, fraction):
    ordered = sorted(values)
    return round(ordered[min(len(ordered) - 1, int(len(ordered) * fraction))], 1) if ordered else None


def load_phases(guest: Guest, out: Path, slot):
    """Idle, drag and Start phases with a DxgKrnl present trace and host vGPU samples."""
    guest.ps(rf"""
$ErrorActionPreference='Stop'
$user = "$env:COMPUTERNAME\micky"
$action = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File {GUEST}\desktop-probe.ps1 -Mode load -Out {GUEST}\load.jsonl"
$principal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Highest
Register-ScheduledTask -TaskName BaselineLoad -Action $action -Principal $principal -Force | Out-Null
Remove-Item '{GUEST}\load.jsonl','{GUEST}\present.etl' -Force -ErrorAction SilentlyContinue
logman.exe start desktopbaseline -ets -o '{GUEST}\present.etl' -p '{DXGKRNL}' 0x8000001 5 -bs 1024 -nb 64 256 -max 512 | Out-Null
if ($LASTEXITCODE) {{ throw 'logman start failed' }}
Start-Process powershell.exe -ArgumentList '-NoProfile -ExecutionPolicy Bypass -File {GUEST}\system-sampler.ps1 -Out {GUEST}\load-system.jsonl -Seconds 90' -WindowStyle Hidden
Start-ScheduledTask -TaskName BaselineLoad
""")
    gpu = []
    deadline = time.monotonic() + 180
    while time.monotonic() < deadline:
        text = host(f"nvidia-smi vgpu -q | awk -v dom={guest.domain} "
                    "'/VM Name/ {name=$NF} /^ *Gpu *:/ && name==dom {print $(NF-1); exit}'", check=False).strip()
        if text:
            gpu.append([time.time(), float(text)])
        probe = guest.ps(f"if (Test-Path '{GUEST}\\load.jsonl') {{ (Select-String -Path '{GUEST}\\load.jsonl' -Pattern 'probe_end').Count }}")
        if probe.strip() == "1":
            break
        time.sleep(2)
    else:
        say("load probe did not finish in 180 s")
    guest.ps("logman.exe stop desktopbaseline -ets | Out-Null")
    rows = jsonl(guest.read(f"{GUEST}\\load.jsonl"))
    (out / "load.jsonl").write_text("".join(json.dumps(r) + "\n" for r in rows))
    (out / "load-system.jsonl").write_bytes(guest.read(f"{GUEST}\\load-system.jsonl"))
    # Present::Info (id 184) is logged in the presenting process.
    presents = guest.ps(rf"""
$names = @{{}}
Get-Process | ForEach-Object {{ $names[$_.Id] = $_.ProcessName }}
Get-WinEvent -Path '{GUEST}\present.etl' -Oldest -FilterXPath '*[System[(EventID=184)]]' -ErrorAction SilentlyContinue | ForEach-Object {{
  $n = $names[$_.ProcessId]; if (-not $n) {{ $n = "pid$($_.ProcessId)" }}
  "$n $($_.ProcessId) $([DateTimeOffset]::new($_.TimeCreated).ToUnixTimeMilliseconds()) $($_.TimeCreated.Ticks)"
}}
# A trace with no matching event makes Get-WinEvent report failure.
exit 0
""", limit=600)
    (out / "presents.txt").write_text(presents)
    return rows, gpu


def summarise_load(rows, gpu, presents_text, system_rows):
    dwm_pids = {pid for r in system_rows for pid in r.get("dwm_pids") or []}
    dwm_pids |= {pid for r in rows for pid in r.get("dwm_pid") or []}
    phases, begin = {}, {}
    for row in rows:
        if row.get("event") == "phase":
            if row["edge"] == "begin":
                begin[row["name"]] = row
            elif row["name"] in begin:
                phases[row["name"]] = (begin[row["name"]], row)
    presents = {}
    for line in presents_text.split("\n"):
        fields = line.split()
        if len(fields) == 4:
            name = "dwm" if int(fields[1]) in dwm_pids else fields[0]
            presents.setdefault(name, []).append((int(fields[2]), int(fields[3])))
    result = {}
    for name, (first, last) in phases.items():
        seconds = (last["utc"] - first["utc"]) / 1000
        entry = {"seconds": round(seconds, 1), "dwm_pid_begin": first.get("dwm_pid"),
                 "dwm_pid_end": last.get("dwm_pid"), "frames_begin": first.get("frames"),
                 "frames_end": last.get("frames"), "presents": {}}
        for process, stamps in presents.items():
            ticks = [t for utc, t in stamps if first["utc"] <= utc <= last["utc"]]
            if ticks:
                ticks.sort()
                gaps = [(b - a) / 10000 for a, b in zip(ticks, ticks[1:])]
                entry["presents"][process] = {
                    "count": len(ticks), "per_s": round(len(ticks) / seconds, 1),
                    "frame_ms_p50": percentile(gaps, .5), "frame_ms_p95": percentile(gaps, .95),
                    "frame_ms_max": round(max(gaps), 1) if gaps else None}
        window = [r for r in system_rows if first["utc"] <= r["utc"] <= last["utc"]]
        if window:
            wall = sum(r["interval_ms"] for r in window)
            names = {}
            for r in window:
                for process, ms in (r.get("top_ms") or {}).items():
                    names[process] = names.get(process, 0) + ms
            entry["cpu_percent_of_guest_mean"] = round(statistics.mean(r["cpu_percent"] for r in window), 1)
            entry["dwm_percent_of_one_cpu"] = round(100 * sum(r["dwm_ms"] for r in window) / wall, 1)
            entry["explorer_percent_of_one_cpu"] = round(100 * sum(r["explorer_ms"] for r in window) / wall, 1)
            entry["top_cpu_s"] = {k: round(v / 1000, 1) for k, v in sorted(names.items(), key=lambda i: -i[1])[:8]}
        used = [v for t, v in gpu if first["utc"] / 1000 <= t <= last["utc"] / 1000]
        entry["vgpu_gpu_percent_samples"] = used
        result[name] = entry
    for row in rows:
        if row.get("event") == "drag":
            result.setdefault("drag", {})["window_moves"] = row
    latencies = [r["latency_ms"] for r in rows if r.get("event") == "start_open"]
    if latencies:
        opened = [v for v in latencies if v >= 0]
        result.setdefault("start", {})["open_latency_ms"] = {
            "cycles": len(latencies), "opened": len(opened), "p50": percentile(opened, .5),
            "max": max(opened) if opened else None, "all": latencies}
    return result


def summarise_boot(timing, events, desktop, system, offset_ms):
    """All times in seconds after `child start` on the host clock."""
    start = timing["start"] * 1000

    def since(guest_ms):
        return None if guest_ms is None else round((guest_ms + offset_ms - start) / 1000, 1)

    usable = None
    streak = []
    for row in desktop:
        good = (row.get("event") == "sample" and 0 <= row["tray_ms"] < 250 and 0 <= row["progman_ms"] < 250
                and row["start_host"])
        streak = streak + [row] if good else []
        if len(streak) >= 6:  # three seconds of answers
            usable = streak[0]["utc"]
            break
    explorer = [p["utc"] for p in events["process_start"] if p["name"] == "explorer"]
    dwm_pids = []
    for row in system:
        for pid in row.get("dwm_pids") or []:
            if pid not in dwm_pids:
                dwm_pids.append(pid)
    totals = {}
    wall = 0
    for row in system:
        wall += row["interval_ms"]
        for name, ms in (row.get("top_ms") or {}).items():
            totals[name] = totals.get(name, 0) + ms
    def window(rows):
        cpu = [r["cpu_percent"] for r in rows if r["cpu_percent"] is not None]
        disk = [r["disk_busy_percent"] for r in rows if r["disk_busy_percent"] is not None]
        names = {}
        for r in rows:
            for name, ms in (r.get("top_ms") or {}).items():
                names[name] = names.get(name, 0) + ms
        return {
            "from_start_s": [since(rows[0]["utc"]), since(rows[-1]["utc"])] if rows else None,
            "guest_cpu_percent_mean": round(statistics.mean(cpu), 1) if cpu else None,
            "guest_cpu_percent_p95": percentile(cpu, .95),
            "disk_busy_percent_mean": round(statistics.mean(disk), 1) if disk else None,
            "disk_busy_percent_p95": percentile(disk, .95),
            "top_cpu_s": {k: round(v / 1000, 1) for k, v in sorted(names.items(), key=lambda i: -i[1])[:6]}}

    vgpu = [s["vgpu_gpu_percent"] for s in timing["samples"] if "vgpu_gpu_percent" in s]
    return {
        "start_to_agent_s": timing["start_to_agent_s"],
        "start_to_kernel_boot_s": since(events["boot_utc"]),
        "start_to_logon_s": since(events["logon_utc"][0]) if events["logon_utc"] else None,
        "start_to_explorer_s": since(min(explorer)) if explorer else None,
        "start_to_first_probe_s": since(desktop[0]["utc"]) if desktop else None,
        "start_to_usable_desktop_s": since(usable),
        "probe_tray_ms_p95": percentile([r["tray_ms"] for r in desktop if r.get("event") == "sample" and r["tray_ms"] >= 0], .95),
        "probe_tray_unanswered": sum(1 for r in desktop if r.get("event") == "sample" and r["tray_ms"] == -2),
        "dwm_exits": len(events["dwm_exits"]),
        "dwm_exit_codes": sorted({f["code"] for f in events["app_faults"] if f["app"].lower() == "dwm.exe"}),
        "dwm_fault_modules": sorted({f["module"] for f in events["app_faults"] if f["app"].lower() == "dwm.exe"}),
        "first_dwm_exit_s": since(events["dwm_exits"][0]["utc"]) if events["dwm_exits"] else None,
        "last_dwm_exit_s": since(events["dwm_exits"][-1]["utc"]) if events["dwm_exits"] else None,
        "dwm_exit_message": events["dwm_exits"][-1]["message"] if events["dwm_exits"] else None,
        "dwm_distinct_pids_sampled": len(dwm_pids),
        "dwm_modules": events["display_modules"],
        "processes_with_our_umd": events["umd_processes"],
        "video": events["video"],
        "boot_performance": events["boot_performance"],
        "bugchecks": events["bugchecks"],
        "sampled_seconds": round(wall / 1000),
        "cpu_s_by_process": {k: round(v / 1000, 1) for k, v in sorted(totals.items(), key=lambda i: -i[1])[:12]},
        "logon_window": window(system[:30]),
        "settled_window": window(system[-60:]),
        "vgpu_gpu_percent": {"samples": len(vgpu), "mean": round(statistics.mean(vgpu), 1) if vgpu else None,
                             "max": max(vgpu) if vgpu else None},
        "host_load_first_last": [timing["samples"][0]["load"], timing["samples"][-1]["load"]] if timing["samples"] else None,
        "host_running_round_domains": timing["samples"][-1]["running"] if timing["samples"] else None,
    }


def clock_offset_ms(guest: Guest):
    """Host epoch minus guest epoch, from a round trip through the agent."""
    out = host("a=$(date +%s%N); g=$(virsh qemu-agent-command " + guest.domain +
               " '{\"execute\":\"guest-get-time\"}'); b=$(date +%s%N); echo $a $b $g")
    first, second, payload = out.split(" ", 2)
    return ((int(first) + int(second)) / 2 - json.loads(payload)["return"]) / 1e6


def disable_script(config):
    if config == "stock":
        return None
    pattern = "PCI\\\\VEN_10DE" if config == "no-vgpu" else "PCI\\\\VEN_1234"
    return rf"""
$ErrorActionPreference='Stop'
$device = @(Get-PnpDevice -Class Display -PresentOnly | Where-Object {{ $_.InstanceId -match '^{pattern}' }})
if ($device.Count -ne 1) {{ throw "expected one adapter, found $($device.Count)" }}
pnputil.exe /disable-device $device[0].InstanceId /force
Get-PnpDevice -Class Display -PresentOnly | Format-Table Status, FriendlyName, InstanceId -AutoSize | Out-String -Width 200
"""


def install_package(guest: Guest, iso: Path, stage: Path):
    """Install a trial package the way `vgpu-rounds base build` does."""
    tool = ast.parse((HERE.parent / "vgpu_rounds.py").read_text())
    script = next(ast.literal_eval(node.value) for node in tool.body if isinstance(node, ast.Assign)
                  and any(getattr(t, "id", None) == "INSTALL_PS" for t in node.targets))

    def digest(path):
        return hashlib.sha256(path.read_bytes()).hexdigest()

    hashes = "\n".join(f" '{p.name}'='{digest(p)}'" for p in sorted((stage / "wddm").iterdir()))
    script = script.replace("@MANIFEST@", digest(stage / "SHA256SUMS")).replace("@HASHES@", hashes)
    folder = f"/var/tmp/vgpu-goal5/desktop-baseline-{guest.slot}"
    host(f"mkdir -p {folder}")
    subprocess.run(["scp", "-q", "-oBatchMode=yes", str(iso), f"edi:{folder}/package.iso"], check=True, timeout=900)
    try:
        host(f"virsh change-media {guest.domain} sdb {folder}/package.iso --live")
        time.sleep(15)
        out = guest.ps(script, limit=420)
        if "INSTALLED oem" not in out:
            raise RuntimeError(f"install did not report success: {out[-500:]}")
        say(out.strip().splitlines()[-1])
        host(f"virsh change-media {guest.domain} sdb --eject --live --force", check=False)
    finally:
        host(f"rm -f {folder}/package.iso && rmdir {folder}", check=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("slot", choices=["c01", "c02", "c03", "c04"])
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--config", default="stock", choices=["stock", "no-vgpu", "no-vga"])
    parser.add_argument("--boot-seconds", type=int, default=190)
    parser.add_argument("--package", type=Path)
    parser.add_argument("--stage", type=Path)
    args = parser.parse_args()
    if bool(args.package) != bool(args.stage):
        parser.error("--package and --stage go together")
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    say(f"evidence directory {out}")
    guest = Guest(args.slot)

    say("reset and first boot of a fresh overlay")
    host(f"vgpu-rounds child reset {args.slot}")

    def first_hook():
        install_samplers(guest)
        guest.ps("Start-ScheduledTask -TaskName BaselineSystem; "
                 "if ((quser 2>$null) -match 'micky') { Start-ScheduledTask -TaskName BaselineWatch }; exit 0")

    first = monitored_start(args.slot, 120, out / "first-boot-host.log", first_hook)
    first_offset = clock_offset_ms(guest)
    first_events = json.loads(guest.ps(EVENTS_PS).strip().splitlines()[-1])
    (out / "first-boot-events.json").write_text(json.dumps(first_events, indent=1))

    if args.package:
        install_package(guest, args.package.resolve(), args.stage.resolve())
    change = disable_script(args.config)
    if change:
        say(f"config {args.config}: disabling one display adapter")
        (out / "disable-adapter.txt").write_text(guest.ps(change))
    guest.ps(f"Stop-ScheduledTask BaselineSystem, BaselineWatch -ErrorAction SilentlyContinue; "
             f"Remove-Item '{GUEST}\\*.jsonl' -Force -ErrorAction SilentlyContinue; "
             "reg add 'HKLM\\SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power' /v HiberbootEnabled "
             "/t REG_DWORD /d 0 /f | Out-Null; Start-Sleep 5")
    say("clean shutdown, then the measured cold boot")
    host(f"vgpu-rounds child stop {args.slot} --require-clean")

    timing = monitored_start(args.slot, args.boot_seconds, out / "boot-host.log", lambda: None)
    offset = clock_offset_ms(guest)
    events = json.loads(guest.ps(EVENTS_PS).strip().splitlines()[-1])
    desktop = jsonl(guest.read(f"{GUEST}\\desktop.jsonl"))
    system = jsonl(guest.read(f"{GUEST}\\system.jsonl"))
    (out / "boot-events.json").write_text(json.dumps(events, indent=1))
    (out / "boot-desktop.jsonl").write_text("".join(json.dumps(r) + "\n" for r in desktop))
    (out / "boot-system.jsonl").write_text("".join(json.dumps(r) + "\n" for r in system))
    (out / "boot-timing.json").write_text(json.dumps(timing))
    (out / "clock-offset-ms.txt").write_text(f"{offset}\n")

    summary = {"slot": args.slot, "config": args.config,
               "package_sha256": hashlib.sha256(args.package.read_bytes()).hexdigest() if args.package else None,
               "first_boot": {"start_to_agent_s": first["start_to_agent_s"],
                              "start_to_kernel_boot_s": round((first_events["boot_utc"] + first_offset - first["start"] * 1000) / 1000, 1),
                              "start_to_logon_s": round((first_events["logon_utc"][0] + first_offset - first["start"] * 1000) / 1000, 1) if first_events["logon_utc"] else None,
                              "dwm_exits_by_collection": len(first_events["dwm_exits"])},
               "boot": summarise_boot(timing, events, desktop, system, offset),
               "displays": next((r["attached"] for r in desktop if r.get("event") == "displays"), None)}
    (out / "summary.json").write_text(json.dumps(summary, indent=1))
    say("boot summary written; starting the load phases")

    rows, gpu = load_phases(guest, out, args.slot)
    system_load = jsonl((out / "load-system.jsonl").read_bytes())
    summary["load"] = summarise_load(rows, gpu, (out / "presents.txt").read_text(), system_load)
    summary["load_displays"] = next((r["attached"] for r in rows if r.get("event") == "displays"), None)
    after = json.loads(guest.ps(EVENTS_PS).strip().splitlines()[-1])
    summary["dwm_exits_after_load"] = len(after["dwm_exits"])
    summary["dwm_modules_after_load"] = after["display_modules"]
    summary["bugchecks_after_load"] = after["bugchecks"]
    (out / "summary.json").write_text(json.dumps(summary, indent=1))
    say(f"done: {out / 'summary.json'}")


if __name__ == "__main__":
    sys.exit(main())
