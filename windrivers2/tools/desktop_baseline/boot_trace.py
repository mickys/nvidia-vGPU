#!/usr/bin/env python3
"""Record one cold boot of a vgpu-rounds child with ETW and summarise what
Windows does while it loads the display driver.

  python3 -I boot_trace.py record c04 --out <run dir>
  python3 -I boot_trace.py summary <run dir>/events.zip --boot-filetime N

`record` takes a running child as it is (install the driver first). It adds an
autologger, shuts the child down cleanly, cold boots it, exports the events with
tracerpt in the guest, fetches them and prints the summary. The autologger is
removed again. The caller must hold the slot and reset it afterwards.
`summary` repeats the last step on a saved recording; `record` prints the
boot_filetime it needs, and writes it to export.txt.
"""
import argparse
import collections
import csv
import io
import re
import sys
import time
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from measure import Guest, host, say  # noqa: E402

SETUP = r"""
$ErrorActionPreference='Stop'
New-Item -ItemType Directory -Force C:\vgpu-test | Out-Null
Remove-AutologgerConfig -Name OsvgpuBoot -ErrorAction SilentlyContinue
New-AutologgerConfig -Name OsvgpuBoot -LogFileMode 0x1 -LocalFilePath C:\vgpu-test\boot.etl -MaximumFileSize 300 -BufferSize 512 -MinimumBuffers 64 -MaximumBuffers 256 -Start Enabled | Out-Null
$all = [uint64]::MaxValue -shr 1
# provider, level, keywords
$providers = @(
 @('{9C205A39-1250-487D-ABD7-E831C6290539}', 5, $all),    # Kernel-PnP
 @('{22FB2CD6-0E7B-422B-A0C7-2FAD1FD0E716}', 5, $all),    # Kernel-Process (image loads)
 @('{15CA44FF-4D7A-4BAA-BBA5-0998955E531E}', 5, $all),    # Kernel-Boot
 @('{A68CA8B7-004F-D7B6-A698-07E2DE0F1F5D}', 5, $all),    # Kernel-General
 @('{331C3B3A-2005-44C2-AC5E-77220C37D6B4}', 5, $all),    # Kernel-Power
 @('{96F4A050-7E31-453C-88BE-9634F4E02139}', 5, $all),    # UserPnp
 @('{43E63DA5-41D1-4FBF-ADED-1BBED98FDD1D}', 5, $all),    # Subsys-SMSS
 @('{802EC45A-1E99-4B83-9920-87C98277BA9D}', 4, 0x1),     # DxgKrnl, base only
 @('{4EE76BD8-3CF4-44A0-A0AC-3937643E37A3}', 5, $all),    # CodeIntegrity
 @('{EDD08927-9CC4-4E65-B970-C2560FB5C289}', 5, 0x190)    # Kernel-File: names, create, read
)
foreach ($p in $providers) { Add-EtwTraceProvider -AutologgerName OsvgpuBoot -Guid $p[0] -Level $p[1] -MatchAnyKeyword $p[2] | Out-Null }
'configured'
"""

# Get-WinEvent needs minutes for a boot trace; tracerpt keeps the raw time
# stamps and thread ids and takes about one.
EXPORT = r"""
$ErrorActionPreference='SilentlyContinue'
logman stop OsvgpuBoot -ets | Out-Null
Remove-AutologgerConfig -Name OsvgpuBoot
$boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
"boot_filetime $($boot.ToFileTimeUtc())"
$p = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\CI\Policy'
"smart_app_control_state $($p.VerifiedAndReputablePolicyState) (0 off, 1 enforce, 2 evaluation)"
bcdedit /enum '{current}' | Select-String -Pattern 'testsigning' | ForEach-Object { "bcd $_" }
Remove-Item C:\vgpu-test\events.csv, C:\vgpu-test\events.zip
tracerpt C:\vgpu-test\boot.etl -o C:\vgpu-test\events.csv -of CSV -y -summary C:\vgpu-test\summary.txt | Out-Null
Compress-Archive -Force -Path C:\vgpu-test\events.csv -DestinationPath C:\vgpu-test\events.zip
"csv_bytes $((Get-Item C:\vgpu-test\events.csv).Length) zip_bytes $((Get-Item C:\vgpu-test\events.zip).Length)"
"""

Event = collections.namedtuple("Event", "ms provider id tid data")


def read_events(archive: Path, boot_filetime: int):
    """tracerpt's CSV: provider in column 0, id 2, thread 10, FILETIME 16,
    payload from 19. Times become milliseconds after the kernel's boot time."""
    rows = []
    with zipfile.ZipFile(archive) as packed, packed.open(packed.namelist()[0]) as member:
        reader = csv.reader(io.TextIOWrapper(member, encoding="utf-8", errors="replace"),
                            skipinitialspace=True)
        next(reader)
        for fields in reader:
            if len(fields) < 19 or not fields[16].strip().isdigit():
                continue
            rows.append(Event((int(fields[16]) - boot_filetime) / 10000.0,
                              fields[0].strip().replace("Microsoft-Windows-", ""),
                              fields[2].strip(), fields[10].strip(),
                              [value.strip().strip('"') for value in fields[19:]]))
    rows.sort(key=lambda event: event.ms)
    return rows


def summary(archive: Path, boot_filetime: int, service: str):
    rows = read_events(archive, boot_filetime)

    def find(provider, number, text, after=float("-inf")):
        return next((e for e in rows if e.ms >= after and e.provider == provider
                     and e.id == number and text in " | ".join(e.data)), None)

    begin = find("Kernel-PnP", "212", service)
    end = find("Kernel-PnP", "213", service, begin.ms) if begin else None
    if not end:
        print(f"no load of service {service} in the trace")
        return 1
    image = find("Kernel-Process", "5", f"{service}.sys", begin.ms)
    print(f"{len(rows)} events; PnP load of {service}: {begin.ms:.0f} -> {end.ms:.0f} ms "
          f"({end.ms - begin.ms:.0f} ms); image mapped at {image.ms:.0f} ms" if image else
          f"{len(rows)} events; PnP load of {service}: {end.ms - begin.ms:.0f} ms")
    thread = [e for e in rows if begin.ms <= e.ms <= end.ms and e.tid == begin.tid]
    started, names, spent = None, [], 0.0
    for event in thread:
        if event.provider != "CodeIntegrity":
            continue
        if event.id == "3012":
            started = event.ms
            names.append(event.data[1] if len(event.data) > 1 else "")
        elif event.id == "3011" and started is not None:
            spent += event.ms - started
            started = None
    print(f"catalogs checked by the loading thread: {len(names)} ({len(set(names))} distinct), "
          f"{spent:.0f} ms in those checks" + (f"; first: {names[0]}" if names else ""))
    seen = collections.Counter()
    first = {}
    for event in thread:
        if event.provider == "CodeIntegrity" and event.id in ("3016", "3075", "3088", "3091"):
            line = f"CodeIntegrity {event.id}: {' | '.join(event.data)[:300]}"
            seen[line] += 1
            first.setdefault(line, event.ms)
    for line, count in seen.items():
        print(f"  {first[line]:8.1f} x{count} {line}")
    loads = {}
    for event in rows:
        if event.provider == "Kernel-PnP" and event.id in ("212", "213") and event.data:
            name = re.sub(r"\s", "", event.data[1] if len(event.data) > 1 else "")
            if event.id == "212":
                loads[name] = event.ms
            elif name in loads:
                loads[name] = (loads[name], event.ms - loads[name])
    slow = sorted(((value[1], name) for name, value in loads.items() if isinstance(value, tuple)),
                  reverse=True)[:4]
    print("longest driver loads (ms):", ", ".join(f"{name} {length:.0f}" for length, name in slow))
    return 0


def record(slot: str, out: Path, service: str):
    out.mkdir(parents=True, exist_ok=True)
    guest = Guest(slot)
    say(guest.ps(SETUP).strip())
    time.sleep(5)
    host(f"vgpu-rounds child stop {slot} --require-clean")
    host(f"vgpu-rounds child start {slot}")
    time.sleep(30)
    text = guest.ps(EXPORT, limit=900)
    (out / "export.txt").write_text(text)
    say(text.strip())
    (out / "events.zip").write_bytes(guest.read(r"C:\vgpu-test\events.zip"))
    boot = int(re.search(r"^boot_filetime (\d+)", text, re.M)[1])
    return summary(out / "events.zip", boot, service)


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--service", default="osvgpu-wddm")
    commands = parser.add_subparsers(dest="command", required=True)
    one = commands.add_parser("record")
    one.add_argument("slot", choices=["c01", "c02", "c03", "c04"])
    one.add_argument("--out", required=True, type=Path)
    two = commands.add_parser("summary")
    two.add_argument("events", type=Path)
    two.add_argument("--boot-filetime", required=True, type=int)
    args = parser.parse_args()
    if args.command == "record":
        return record(args.slot, args.out.resolve(), args.service)
    return summary(args.events, args.boot_filetime, args.service)


if __name__ == "__main__":
    sys.exit(main())
