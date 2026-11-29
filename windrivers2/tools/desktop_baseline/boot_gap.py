#!/usr/bin/env python3
"""Time repeated cold boots of one vgpu-rounds child and split each into steps.

Run from the workstation:
  python3 -I boot_gap.py c04 --out <run dir> [--boots N]
    --disable-vgpu            control: our display adapter disabled in Windows
    --package ISO --stage DIR install a signed trial package first
                              (DIR is the directory the ISO was built from)

The child is reset and configured, shut down cleanly, and then cold booted
once to settle the change and N more times to measure. Every time is in seconds
after `vgpu-rounds child start` on the host clock. The miniport already records
its AddDevice and StartDevice times in the registry; the rest comes from Windows
process start times. The host journal lines of each boot are kept as they are.
The caller must hold the slot and reset it afterwards.
"""
import argparse
import json
import shlex
import statistics
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from measure import SSH, Guest, clock_offset_ms, disable_script, host, install_package, say  # noqa: E402

# Runs on the host. The journal is read back by time, so it includes the lines
# the vGPU manager logs while QEMU creates the device.
HOST_BOOT = r"""
set -u
slot=$1; dom=vgpu-round-$slot
since=$(date '+%Y-%m-%d %H:%M:%S')
echo "start $(date +%s.%N)"
vgpu-rounds child start $slot >/tmp/boot-gap-$slot.start 2>&1 &
starter=$!
until [ "$(virsh domstate $dom 2>/dev/null)" = running ]; do
  kill -0 $starter 2>/dev/null || { wait $starter || { cat /tmp/boot-gap-$slot.start; exit 1; }; }
  sleep 0.1
done
echo "running $(date +%s.%N)"
tries=0
until virsh qemu-agent-command $dom --timeout 1 '{"execute":"guest-ping"}' >/dev/null 2>&1; do
  tries=$((tries+1)); [ $tries -lt 600 ] || { echo "no agent"; exit 1; }
  sleep 0.2
done
echo "agent $(date +%s.%N)"
wait $starter; rm -f /tmp/boot-gap-$slot.start
sleep 25
journalctl --since "$since" -o short-unix --no-pager | grep -E -i 'vgpu|nvidia|vfio|mdev|xid' | sed 's/^/journal /' | tail -n 400
"""

GUEST_PS = r"""
$ErrorActionPreference='SilentlyContinue'
function ms($t) { [DateTimeOffset]::new($t).ToUnixTimeMilliseconds() }
$boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
$result = [ordered]@{ kernel_boot = ms $boot }
$key = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\osvgpu-wddm\Parameters'
foreach ($pair in @(@('driver_entry','DriverEntryTime100nsTrace'), @('add_device','AddDeviceTime100nsTrace'),
                    @('start_device_begin','StartAttemptTime100ns'), @('start_device_end','StartTraceTime100ns'))) {
  $value = $key.($pair[1])
  if ($value) {
    $when = [DateTime]::FromFileTimeUtc($value).ToLocalTime()
    # A disabled adapter leaves the values of an earlier boot behind.
    if ($when -ge $boot.AddSeconds(-5)) { $result[$pair[0]] = ms $when }
  }
}
if ($null -ne $key.StartTrace) { $result.start_trace = '{0:X16}' -f $key.StartTrace }
foreach ($name in 'smss','services','qemu-ga','winlogon','explorer') {
  $first = Get-Process -Name $name | Where-Object StartTime | Sort-Object StartTime | Select-Object -First 1
  if ($first) { $result["process_$name"] = ms $first.StartTime }
}
$result.pnp_events = @(Get-WinEvent -FilterHashtable @{LogName='Microsoft-Windows-Kernel-PnP/Configuration'; StartTime=$boot} |
  Where-Object Message -match 'VEN_10DE&DEV_26B1' | Sort-Object TimeCreated | ForEach-Object { @{ id = $_.Id; utc = ms $_.TimeCreated } })
$performance = Get-WinEvent -FilterHashtable @{LogName='Microsoft-Windows-Diagnostics-Performance/Operational'; Id=100; StartTime=$boot} -MaxEvents 1
if ($performance) { $x=[xml]$performance.ToXml(); foreach($d in $x.Event.EventData.Data){ if($d.Name -match '^(MainPathBootTime|BootDriverInitTime|BootDevicesInitTime|BootSmssInitTime|BootCriticalServicesInitTime|BootKernelInitTime|BootPostBootTime)$'){ $result["perf_$($d.Name)"]=[int]$d.'#text' } } }
$device = Get-CimInstance Win32_PnPEntity | Where-Object PNPDeviceID -like 'PCI\VEN_10DE&DEV_26B1*'
$result.adapter_error_code = $device.ConfigManagerErrorCode
$result.driver_version = (Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -like 'PCI\VEN_10DE&DEV_26B1*').DriverVersion
$result.bugchecks = @(Get-WinEvent -FilterHashtable @{LogName='System'; ProviderName='Microsoft-Windows-WER-SystemErrorReporting'; StartTime=$boot}).Count
$result | ConvertTo-Json -Compress -Depth 4
"""

STEPS = ("qemu_running", "kernel_boot", "driver_entry", "add_device", "start_device_begin",
         "start_device_end", "process_smss", "process_services", "process_qemu-ga", "agent")


def cold_boot(guest: Guest, out: Path, label: str):
    done = subprocess.run(SSH + [f"bash -s -- {shlex.quote(guest.slot)}"], input=HOST_BOOT,
                          capture_output=True, text=True, timeout=600)
    (out / f"{label}-host.log").write_text(done.stdout + done.stderr)
    if done.returncode:
        raise RuntimeError(f"cold boot failed; see {out / (label + '-host.log')}")
    marks = {}
    for line in done.stdout.splitlines():
        fields = line.split()
        if fields and fields[0] in ("start", "running", "agent"):
            marks[fields[0]] = float(fields[1])
    offset = clock_offset_ms(guest)
    seen = json.loads(guest.ps(GUEST_PS).strip().splitlines()[-1])
    (out / f"{label}-guest.json").write_text(json.dumps(seen, indent=1))

    def since(guest_ms):
        return round((guest_ms + offset) / 1000 - marks["start"], 2)

    row = {"boot": label, "qemu_running": round(marks["running"] - marks["start"], 2),
           "agent": round(marks["agent"] - marks["start"], 2)}
    for name, value in seen.items():
        if name == "kernel_boot" or name == "driver_entry" or name == "add_device" or \
                name.startswith("start_device_") or name.startswith("process_"):
            row[name] = since(value)
        elif name == "pnp_events":
            row[name] = [[e["id"], since(e["utc"])] for e in value or []]
        else:
            row[name] = value
    if "start_device_begin" in row and "start_device_end" in row:
        row["start_device_s"] = round(row["start_device_end"] - row["start_device_begin"], 2)
    say(label, " ".join(f"{step}={row[step]}" for step in STEPS if step in row),
        f"start_device_s={row.get('start_device_s')}")
    return row


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("slot", choices=["c01", "c02", "c03", "c04"])
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--boots", type=int, default=5)
    parser.add_argument("--disable-vgpu", action="store_true")
    parser.add_argument("--package", type=Path)
    parser.add_argument("--stage", type=Path)
    args = parser.parse_args()
    if bool(args.package) != bool(args.stage):
        parser.error("--package and --stage go together")
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    guest = Guest(args.slot)

    say("reset and configure")
    host(f"vgpu-rounds child reset {args.slot} --start")
    import time
    time.sleep(40)
    if args.package:
        install_package(guest, args.package.resolve(), args.stage.resolve())
    if args.disable_vgpu:
        (out / "disable-adapter.txt").write_text(guest.ps(disable_script("no-vgpu")))
    guest.ps("reg add 'HKLM\\SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power' /v HiberbootEnabled "
             "/t REG_DWORD /d 0 /f | Out-Null; Start-Sleep 5")

    rows = []
    for index in range(args.boots + 1):
        host(f"vgpu-rounds child stop {args.slot} --require-clean")
        row = cold_boot(guest, out, "settle" if index == 0 else f"boot{index}")
        rows.append(row)
    measured = rows[1:]
    summary = {"slot": args.slot, "disable_vgpu": args.disable_vgpu, "boots": rows, "median": {}, "range": {}}
    for step in STEPS + ("start_device_s",):
        values = [row[step] for row in measured if step in row]
        if values:
            summary["median"][step] = round(statistics.median(values), 2)
            summary["range"][step] = [min(values), max(values)]
    (out / "summary.json").write_text(json.dumps(summary, indent=1))
    say("median", json.dumps(summary["median"]))


if __name__ == "__main__":
    sys.exit(main())
