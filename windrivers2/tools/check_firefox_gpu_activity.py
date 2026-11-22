#!/usr/bin/env python3
"""Join retained Firefox process and GPU Engine records to same-boot DXGI identity."""

import argparse
import csv
from datetime import datetime, timedelta
import json
import math
from pathlib import Path
import re


ENGINE = re.compile(
    r"pid_([0-9]+)_luid_0x([0-9a-f]{8})_0x([0-9a-f]{8})"
    r"_phys_[0-9]+_eng_[0-9]+_engtype_.+", re.IGNORECASE
)
ADAPTER = re.compile(
    r'adapter\[(\d+)\] luid=([0-9a-f]{8}:[0-9a-f]{8}) pci=([0-9a-f]+:[0-9a-f]+)'
    r' subsys=[0-9a-f]+ rev=[0-9a-f]+ flags=0x([0-9a-f]+) description="(.*)"'
)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def utc(value):
    require(value.endswith("Z"), "expected an ISO UTC timestamp ending in Z")
    return datetime.fromisoformat(value[:-1] + "+00:00")


def rows(path):
    with path.open(encoding="utf-8-sig", newline="") as stream:
        yield from csv.DictReader(stream)


def desktop(path):
    raw = path.read_bytes()
    encoding = "utf-16" if raw.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig"
    lines = raw.decode(encoding).splitlines()
    require(lines and lines[-1] == "evidence=complete", "incomplete desktop capture")
    markers = [re.fullmatch(r'(begin|end) utc=(\S+) boot_status=0x00000000 boot="(.+)"', line)
               for line in lines if line.startswith(("begin ", "end "))]
    require(len(markers) == 2 and all(markers), "missing desktop boot markers")
    begin, end = markers
    require(begin[1] == "begin" and end[1] == "end" and begin[3] == end[3],
            "desktop boot changed")
    sessions = [line.removeprefix("session=") for line in lines if line.startswith("session=")]
    require(len(sessions) == 1 and sessions[0].isdigit(), "missing desktop session")

    # The collector enumerates DXGI twice. Check the full inventory in both passes.
    walks = [[]]
    for line in lines:
        if line.startswith(("adapter[", "gdi[")):
            walks[-1].append(line)
        elif line.startswith("factory_current="):
            walks.append([])
    require(len(walks) == 3 and walks[0] and walks[0] == walks[1] and not walks[2],
            "desktop adapter inventory changed within capture")
    adapters = {}
    for line in walks[0]:
        if match := ADAPTER.fullmatch(line):
            _, luid, pci, flags, description = match.groups()
            require(luid not in adapters, "duplicate adapter LUID")
            adapters[luid] = (pci, bool(int(flags, 16) & 2), description)
    require(adapters, "missing DXGI adapters")
    topology = tuple(line for line in lines if line.startswith(
        ("path[", "primary_path=", "capture paths=", "recheck paths=", "confirm paths=")))
    require(any(line.startswith("primary_path=") for line in topology)
            and any(line.startswith("path[") for line in topology), "missing desktop topology")
    started, finished = utc(begin[2]), utc(end[2])
    require(started <= finished, "invalid desktop capture interval")
    return started, finished, (begin[3], sessions[0], walks[0], topology), adapters


def process_snapshot(path, root, worker, role, session, profile, executable):
    selected = {}
    for row in rows(path):
        pid = row["ProcessId"]
        if pid in (root, worker):
            require(pid not in selected, "duplicate Firefox PID")
            selected[pid] = row
    require(set(selected) == {root, worker}, "Firefox process missing or restarted")
    parent, child = selected[root], selected[worker]
    for row in (parent, child):
        require(row["SessionId"] == session and row["ExecutablePath"].casefold() == executable
                and row["ExecutablePath"].casefold().endswith("\\firefox.exe"),
                "Firefox executable or session mismatch")
        require(utc(row["CreationUtc"]) < utc(row["ObservedUtc"]),
                "invalid Firefox process lifetime")
    require(parent["ObservedUtc"] == child["ObservedUtc"], "mixed process snapshot")
    profiles = re.findall(r'(?:^|\s)-profile\s+(?:"([^"]+)"|(\S+))',
                          parent["CommandLine"].casefold())
    require(len(profiles) == 1 and (profiles[0][0] or profiles[0][1]) == profile,
            "Firefox profile mismatch")
    require(child["ParentProcessId"] == root and "-contentproc" in child["CommandLine"].split()
            and child["CommandLine"].split()[-1] == role
            and utc(parent["CreationUtc"]) <= utc(child["CreationUtc"]),
            "Firefox worker role or parent mismatch")
    identity = tuple(tuple(row[key] for key in
                           ("CreationUtc", "ParentProcessId", "CommandLine", "ExecutablePath"))
                     for row in (parent, child))
    return utc(parent["ObservedUtc"]), identity


def check(args):
    require(args.root != args.worker, "Firefox worker must be distinct from the root process")
    start, end = utc(args.start), utc(args.end)
    _, desktop_before, identity, adapters = desktop(args.desktop_before)
    desktop_after, _, after_identity, _ = desktop(args.desktop_after)
    require(identity == after_identity, "desktop topology, boot, session or adapter inventory changed")
    snapshots = [
        process_snapshot(path, args.root, args.worker, args.role, identity[1],
                         args.profile.casefold(), args.executable.casefold())
        for path in (args.process_before, args.process_after)
    ]
    (before, prior), (after, later) = snapshots
    require(prior == later, "Firefox process identity changed (restart or PID reuse)")
    capture = json.loads(args.capture_run.read_text(encoding="utf-8-sig"))
    require(str(capture["ownerPid"]) == args.root, "capture owner PID mismatch")
    # CIM rounds creation to microseconds; Get-Process records finer ticks.
    require(abs(utc(capture["ownerCreatedUtc"]) - utc(prior[0][0]))
            < timedelta(microseconds=1), "capture owner birth mismatch")
    require(desktop_before <= before <= start < end <= after <= desktop_after,
            "process and desktop captures do not bracket the workload")

    # A cooked utilization value covers the previous-to-current sample interval.
    # Keep zero and invalid rows in the input so a gap cannot be bridged.
    previous = {}
    activity = {}
    for row in rows(args.engines):
        instance = row["InstanceName"].casefold()
        match = ENGINE.fullmatch(instance)
        if not match or match[1] != args.worker:
            continue
        stamp = utc(row["TimestampUtc"])
        earlier, valid_before = previous.get(instance, (stamp, False))
        value = float(row["CookedValue"])
        valid = row["Status"] in ("0", "1") and math.isfinite(value) and value >= 0
        require(instance not in previous or earlier < stamp, "unordered or duplicate engine samples")
        previous[instance] = stamp, valid
        if (valid_before and valid and value > 0 and start <= earlier < stamp <= end
                and stamp - earlier <= timedelta(seconds=2)):
            luid = f"{match[2]}:{match[3]}"
            require(luid in adapters, f"observed engine LUID {luid} absent from DXGI inventory")
            activity[luid] = activity.get(luid, 0) + 1
    return [(luid, adapters[luid], count) for luid, count in sorted(activity.items())]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("desktop-before", "desktop-after", "process-before", "process-after", "engines", "capture-run"):
        parser.add_argument("--" + name, type=Path, required=True)
    for name in ("start", "end", "root", "worker", "executable", "profile"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--role", required=True, choices=("gpu", "tab"))
    args = parser.parse_args()
    try:
        activity = check(args)
    except (ValueError, KeyError, OSError, AttributeError) as error:
        parser.exit(1, f"evidence=incomplete: {error}\n")
    for luid, (pci, software, description), count in activity:
        print(f"pid={args.worker} role={args.role} luid={luid} pci={pci} "
              f"dxgi_software={int(software)} samples={count} description={description}")
    print("evidence=process_engine_activity" if activity else "evidence=no_positive_observation")
    return 0 if activity else 1


if __name__ == "__main__":
    raise SystemExit(main())
