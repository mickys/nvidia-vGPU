#!/usr/bin/env python3
"""Join retained Firefox process and GPU Engine records to same-boot DXGI identity."""

import argparse
import csv
from datetime import datetime, timedelta
import json
import hashlib
import math
from pathlib import Path
import re

from check_firefox_launch_boundary import birth_filetime
from check_firefox_launch_boundary import verify_launch_files
from importlib import util as importlib_util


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


def joined_modules(bundle_path, receipt_path, receipt_digest, args, prior, session, start, end, luid, adapters):
    """Join ETW loads to independently observed modules and installed files."""
    bundle = json.loads(bundle_path.read_text(encoding="utf-8-sig"))
    require(args.trace_capture is not None and args.package_pin is not None,
            "raw trace and external package pin required")
    trace = args.trace_capture
    metadata, journal, boundary = verify_launch_files(
        trace / "capture.json", trace / "launch.json", trace / "kernel.xml.txt",
        trace / "ci.xml.txt", require_native_receipt=True)
    require(boundary["root"]["pid"] == int(args.root) and
            boundary["worker"]["pid"] == int(args.worker) and
            abs(birth_filetime(boundary["worker"]["create_time"]) -
                birth_filetime(prior[1][0])) < 10 and
            journal["session"] == int(session), "launch worker identity mismatch")
    spec = importlib_util.spec_from_file_location(
        "ingest_browser_etw", Path(__file__).with_name("ingest-browser-etw.py"))
    ingest_module = importlib_util.module_from_spec(spec)
    spec.loader.exec_module(ingest_module)
    from browser_capture_artifacts import verified_text
    pins = json.loads(args.package_pin.read_text(encoding="utf-8-sig"))
    require(pins.get("source") == "trusted-package-pin-v1" and
            set(pins.get("modules", {})) == {"osvgpu-wddm-umd.dll", "osvgpu-shader-compiler.dll"},
            "invalid external package pin")
    expected = pins["modules"]
    native = None
    if "native_payload_sha256" in metadata:
        from browser_capture_artifacts import verified_text as verified_native
        native = verified_native(trace, "native-payload.jsonl", metadata["native_payload_sha256"])
    for name, pin in expected.items():
        require(isinstance(pin.get("path"), str) and
                re.fullmatch(r"[0-9a-f]{64}", pin.get("sha256", "")) and
                pin["path"].casefold().endswith("\\" + name), "invalid package module pin")
    regenerated = ingest_module.ingest(
        metadata, verified_text(trace, "kernel.xml.txt", metadata["kernel_sha256"]),
        verified_text(trace, "ci.xml.txt", metadata["ci_sha256"]), expected,
        int(args.root), journal["root"]["image"], int(session), native,
        payload_records=native is not None)
    for field in ("computer", "boot", "start", "end", "processes", "loads", "unloads"):
        require(bundle.get(field) == regenerated.get(field),
                f"normalized module {field} disagrees with verified trace")
    require(bundle.get("capture") == metadata and bundle.get("ci_export") == regenerated["ci_export"]
            and bundle.get("expected") == expected,
            "normalized module metadata or pins disagree with verified trace")
    require(bundle["boot"] == journal["boot"] and bundle["computer"] == journal["computer"]
            and bundle["capture"]["logger"] == journal["logger"] and
            utc(bundle["start"]) <= start < end <= utc(bundle["end"]),
            "module logger, boot or workload window mismatch")
    raw_receipt = receipt_path.read_bytes()
    require(re.fullmatch(r"[0-9a-f]{64}", receipt_digest or "") and
            hashlib.sha256(raw_receipt).hexdigest() == receipt_digest,
            "independent module receipt digest mismatch")
    receipt = json.loads(raw_receipt.decode("utf-8-sig"))
    require(receipt.get("source") == "GetProcessTimes/QueryFullProcessImageName/EnumProcessModulesEx/GetModuleInformation/GetModuleFileNameEx"
            and str(receipt.get("pid")) == args.worker
            and abs(birth_filetime(receipt.get("create_time")) - birth_filetime(prior[1][0])) < 10
            and receipt.get("image", "").casefold().endswith(r"\firefox.exe")
            and utc(receipt["observed_utc"]) <= start,
            "independent worker process identity mismatch")
    modules = receipt.get("modules", [])
    require(len(modules) == 2 and len({item["name"] for item in modules}) == 2,
            "independent module observation incomplete or ambiguous")
    require(bundle["capture"]["events_lost"] == bundle["capture"]["buffers_lost"] == 0
            and bundle["capture"]["size_limited"] is False, "incomplete module ETW")
    require(utc(bundle["boot"]) <= start and utc(bundle["start"]) <= start
            and end <= utc(bundle["end"]), "module capture interval mismatch")
    require(bundle["computer"] == bundle["capture"]["computer"]
            and bundle["boot"] == bundle["capture"]["boot"], "module capture identity mismatch")
    require(luid in adapters and adapters[luid][0].casefold().startswith("10de:")
            and not adapters[luid][1], "wrong or software adapter")
    workers = [item for item in bundle["processes"] if str(item["pid"]) == args.worker
               and item["basis"] == "lifetime" and item["role"] == "gpu"
               and item.get("session") == int(session)]
    require(len(workers) == 1, "ambiguous worker module lifetime")
    worker = workers[0]
    require(str(worker.get("parent_pid")) == args.root
            and abs(birth_filetime(worker["create_time"]) - birth_filetime(prior[1][0])) < 10
            and utc(worker["first"]) <= start < end <= utc(worker["last"]),
            "worker module birth or interval mismatch")
    require(worker["image"].casefold() == receipt["image"].casefold() and
            abs(birth_filetime(worker["create_time"]) - birth_filetime(receipt["create_time"])) < 10,
            "independent worker birth or image mismatch")
    require(worker["image"].casefold().endswith("\\firefox.exe"),
            "worker module executable mismatch")
    required = ("osvgpu-wddm-umd.dll", "osvgpu-shader-compiler.dll")
    for name in required:
        expected_module = expected[name]
        observed = next((item for item in modules if item["name"] == name), None)
        require(observed is not None and observed["path"].casefold() == expected_module["path"].casefold()
                and observed["signature_status"] == "Valid"
                and re.fullmatch(r"[0-9a-f]{64}", observed["installed_sha256"])
                and observed["installed_sha256"] == expected_module["sha256"]
                and observed["size"] > 0 and observed["base"].startswith("0x"),
                f"{name} independent installed-file identity mismatch")
        related = [load for load in bundle["loads"] if load["path"].casefold().endswith("\\" + name)
                   and load["kind"] == "image-load" and load["pid"] == int(args.worker)
                   and utc(worker["first"]) <= utc(load["utc"]) <= start]
        require(len(related) == 1, f"{name} mapped path missing or ambiguous")
        matches = [load for load in bundle["loads"] if load["path"].casefold() == expected_module["path"].casefold()
                   and load["kind"] == "image-load" and load["pid"] == int(args.worker)
                   and load.get("process_key") == worker["key"]
                   and load.get("create_time") == worker["create_time"]
                   and load.get("image", "").casefold() == worker["image"].casefold()
                   and int(load["base"], 0) == int(observed["base"], 0)
                   and utc(worker["first"]) <= utc(load["utc"]) <= utc(receipt["observed_utc"]) <= start]
        require(len(matches) == 1, f"{name} mapped load missing or ambiguous")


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
    if args.module_bundle is not None:
        require(args.expected_luid is not None, "expected hardware LUID required for module join")
        luid = args.expected_luid.casefold()
        require(set(activity) == {luid}, "wrong adapter or fallback engine activity")
        require(args.module_receipt is not None, "independent module receipt required")
        require(capture.get("moduleReceiptStatus") == "captured", "module collection incomplete")
        joined_modules(args.module_bundle, args.module_receipt,
                       capture.get("moduleReceiptSha256"), args, prior, identity[1],
                       start, end, luid, adapters)
    return [(luid, adapters[luid], count) for luid, count in sorted(activity.items())]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("desktop-before", "desktop-after", "process-before", "process-after", "engines", "capture-run"):
        parser.add_argument("--" + name, type=Path, required=True)
    for name in ("start", "end", "root", "worker", "executable", "profile"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--role", required=True, choices=("gpu", "tab"))
    parser.add_argument("--module-bundle", type=Path,
                        help="normalized retained ETW module bundle for strict hardware join")
    parser.add_argument("--expected-luid", help="hardware adapter LUID for strict module join")
    parser.add_argument("--module-receipt", type=Path, help="independent Windows process/module receipt")
    parser.add_argument("--trace-capture", type=Path, help="directory containing raw ETL, CI EVTX, XML, and launch journal")
    parser.add_argument("--package-pin", type=Path, help="separately authenticated trusted package pin JSON")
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
