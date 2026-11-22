#!/usr/bin/env python3
"""Normalize Kernel-Process provider XML for the browser module checker."""

import argparse
from collections import defaultdict
from datetime import datetime
import hashlib
import json
from pathlib import Path, PureWindowsPath
import re
import xml.etree.ElementTree as ET

from browser_capture_artifacts import verified_text, verify_raw

EVENT = "{http://schemas.microsoft.com/win/2004/08/events/event}"
PROVIDER = "22fb2cd6-0e7b-422b-a0c7-2fad1fd0e716"
IDS = {1, 2, 5, 6}


def timestamp(text):
    stamp = datetime.fromisoformat(text)
    if stamp.utcoffset() is None:
        raise ValueError("timestamp must have an explicit offset")
    fraction = re.search(r"\.(\d+)", text)
    # Windows event timestamps have seven fractional digits.
    remainder = int(fraction[1][6:7] or "0") if fraction else 0
    return stamp, remainder


# Normalize the ASCII casing used in the expected NT paths. Preserve
# other code points to avoid merging distinct Windows filenames.
ASCII_PATH_CASE = str.maketrans("ABCDEFGHIJKLMNOPQRSTUVWXYZ", "abcdefghijklmnopqrstuvwxyz")


def nt_path(text):
    if not text or not text.translate(ASCII_PATH_CASE).startswith("\\device\\"):
        raise ValueError(f"expected a full NT image path, got {text!r}")
    return text


def read_events(lines, computer, boot=None, boot_ids=None):
    events = []
    explicit_boots = {timestamp(boot)} if boot is not None else set()
    explicit_boot_ids = set() if boot_ids is None else boot_ids
    for number, line in enumerate(lines, 1):
        event = ET.fromstring(line)
        system = event.find(EVENT + "System")
        provider = system.find(EVENT + "Provider")
        if provider.get("Guid", "").strip("{}").lower() != PROVIDER:
            continue
        event_id = int(system.findtext(EVENT + "EventID"))
        if event_id not in IDS:
            continue
        if system.findtext(EVENT + "Computer", "").casefold() != computer.casefold():
            raise ValueError(f"wrong computer on kernel XML line {number}")
        fields = {}
        for entry in event.findall(f"{EVENT}EventData/{EVENT}Data"):
            name = entry.attrib["Name"]
            if name in fields:
                raise ValueError(f"duplicate {name} on kernel XML line {number}")
            fields[name] = entry.text
        for tag, identities, normalize in (
                ("Boot", explicit_boots, timestamp), ("BootId", explicit_boot_ids, str)):
            values = [system.findtext(EVENT + tag), fields.get(tag)]
            for value in values:
                if value is not None:
                    if not value.strip():
                        raise ValueError(f"empty {tag} on kernel XML line {number}")
                    identities.add(normalize(value))
            if len(identities) > 1:
                raise ValueError(f"mixed boot on kernel XML line {number}")
        fields["_version"] = system.findtext(EVENT + "Version")
        utc = system.find(EVENT + "TimeCreated").attrib["SystemTime"]
        events.append((timestamp(utc), number, utc, event_id, fields))
    return sorted(events)


def process_exit(stop):
    if stop is None:
        return {"status": "unknown", "reason": "missing-stop", "code": None}
    _, line, utc, fields = stop
    raw = fields.get("ExitCode")
    result = {"status": "unknown", "code": None, "raw_code": raw,
              "exit_time": fields.get("ExitTime"), "stop_event_utc": utc,
              "stop_line": line, "event_version": fields["_version"]}
    if raw is not None and re.fullmatch(r"[0-9]{1,10}|0[xX][0-9a-fA-F]{1,8}", raw):
        code = int(raw, 16 if raw.lower().startswith("0x") else 10)
        if code <= 0xffffffff:
            return {**result, "status": "observed", "code": code}
    result["reason"] = "missing-exit-code" if not raw else "invalid-uint32"
    return result


def ingest(metadata, lines, ci_lines, expected, root_pid, browser_image, session):
    start, end = timestamp(metadata["start"]), timestamp(metadata["end"])
    browser_image = nt_path(browser_image).translate(ASCII_PATH_CASE)
    if (start >= end or timestamp(metadata["boot"]) > start or
            len(lines) != metadata["kernel_records"] or len(ci_lines) != metadata["ci_records"]):
        raise ValueError("invalid capture bounds or export counts")
    if (metadata["events_lost"] != 0 or metadata["buffers_lost"] != 0
            or metadata["size_limited"] is not False or metadata["buffers_written"] <= 0):
        raise ValueError("ETL lost data or completeness is unknown")
    boot_ids = {metadata["boot_id"]} if "boot_id" in metadata else set()
    events = read_events(lines, metadata["computer"], metadata["boot"], boot_ids)
    if len(events) != metadata["provider_records"]:
        raise ValueError("provider replay and exported event counts disagree")
    births = {}
    stops = {}
    gaps = []
    uncertain_boundaries = defaultdict(list)
    for stamp, number, utc, event_id, fields in events:
        if not start <= stamp <= end or event_id not in (1, 2):
            continue
        pid = fields.get("ProcessID") or ""
        creation = fields.get("CreateTime")
        missing_start_fields = event_id == 1 and (
            not fields.get("ImageName") or any(
                not re.fullmatch(r"[0-9]{1,10}", fields.get(field) or "")
                for field in ("SessionID", "ParentProcessID")))
        if not re.fullmatch(r"[0-9]{1,10}", pid) or not creation or missing_start_fields:
            if not re.fullmatch(r"[0-9]{1,10}", pid):
                raise ValueError(f"unidentified process boundary on kernel XML line {number}")
            uncertain_boundaries[int(pid)].append(stamp)
            gaps.append({"kind": "partial-process-boundary", "line": number,
                         "event_id": event_id, "pid_raw": pid, "creation_raw": creation})
            continue
        key = int(pid), creation
        target = births if event_id == 1 else stops
        if key in target:
            raise ValueError(f"duplicate process boundary on kernel XML line {number}")
        target[key] = stamp, number, utc, fields

    for birth, row in stops.items():
        if birth not in births:
            uncertain_boundaries[birth[0]].append(row[0])

    roots = [key for key, row in births.items() if key[0] == root_pid
             and row[3]["ImageName"].translate(ASCII_PATH_CASE) == browser_image
             and int(row[3]["SessionID"]) == session]
    if len(roots) != 1:
        raise ValueError("expected one browser root start in the requested session")
    root = roots[0]
    root_start = births[root][0]
    root_stop = stops[root][0] if root in stops else min(
        (row[0] for key, row in births.items() if key[0] == root_pid and row[0] > root_start),
        default=end)
    if root_stop <= root_start:
        raise ValueError("inverted browser root lifetime")

    # An incomplete boundary can end the interval in which parent PID
    # alone identifies the traced browser root.
    parent_until = min((t for t in uncertain_boundaries[root_pid] if root_start <= t <= root_stop),
                       default=root_stop)
    processes = []
    intervals = defaultdict(list)
    exits = []
    for birth, (stamp, number, utc, fields) in births.items():
        if birth != root and (not root_start <= stamp < parent_until or
                int(fields["ParentProcessID"]) != root_pid or
                int(fields["SessionID"]) != session or fields["ImageName"].translate(ASCII_PATH_CASE) != browser_image):
            continue
        command = fields.get("CommandLine") or ""
        name = PureWindowsPath(browser_image).name
        gpu = birth != root and (
            (name == "brave.exe" and re.search(r'(?:^|\s)--type=gpu-process(?:\s|$)', command)) or
            (name == "firefox.exe" and re.search(r'(?:^|\s)-contentproc(?:\s|$)', command)
             and command.rstrip().endswith(" gpu")))
        exit_info = process_exit(stops.get(birth))
        key = f"{birth[0]}:{birth[1]}"
        if birth == root or gpu:
            exits.append({"role": "root" if birth == root else "gpu", "key": key,
                          "pid": birth[0], "create_time": birth[1], "start_utc": utc,
                          "image": fields["ImageName"], "start_line": number,
                          "exit": exit_info})
        if exit_info["status"] == "unknown":
            gaps.append({"kind": exit_info["reason"], "pid": birth[0], "start_line": number})
        if birth not in stops:
            continue
        stop_stamp, stop_line, stop_utc, _ = stops[birth]
        if stop_stamp < stamp:
            raise ValueError(f"inverted process lifetime for PID {birth[0]}")
        # Another start within this interval makes module attribution unsafe.
        if any(other[0] == birth[0] and other != birth and
               stamp <= row[0] <= stop_stamp for other, row in births.items()):
            raise ValueError(f"overlapping lifetime for PID {birth[0]}")
        if any(stamp <= t <= stop_stamp for t in uncertain_boundaries[birth[0]]):
            gaps.append({"kind": "ambiguous-process-lifetime", "pid": birth[0],
                         "start_line": number, "stop_line": stop_line})
            continue
        processes.append({
            "key": key, "pid": birth[0], "first": utc, "last": stop_utc,
            "role": "gpu" if gpu else "candidate", "basis": "lifetime",
            "image": nt_path(fields["ImageName"]), "session": session,
            "parent_pid": int(fields["ParentProcessID"]), "root": birth == root,
            "command_line": command, "start_line": number, "stop_line": stop_line,
            "create_time": birth[1], "exit": exit_info,
        })
        intervals[birth[0]].append((stamp, stop_stamp, processes[-1]))

    observed_pids = {row["pid"] for row in exits} | set(intervals)
    for birth, stop in stops.items():
        if birth[0] in observed_pids and birth not in births:
            gaps.append({"kind": "unmatched-stop", "pid": birth[0],
                         "create_time": birth[1], "exit": process_exit(stop)})

    loads = []
    unloads = []
    expected_names = set(expected)
    for stamp, number, utc, event_id, fields in events:
        if event_id not in (5, 6) or not start <= stamp <= end:
            continue
        module = fields["ImageName"]
        pid = int(fields["ProcessID"])
        if PureWindowsPath(module).name.lower() not in expected_names:
            continue
        matching = [process for first, last, process in intervals[pid] if first <= stamp <= last]
        supplied = {name: fields[name] for name in ("CreateTime", "ProcessSequenceNumber", "ProcessStartKey")
                    if name in fields}
        if len(matching) == 1:
            start_fields = births[(pid, matching[0]["create_time"])][3]
            if any(not value or value != start_fields.get(name) for name, value in supplied.items()):
                gaps.append({"kind": "conflicting-image-birth", "pid": pid, "line": number,
                             "path": module, "event_id": event_id, "image_identity": supplied})
                continue
        if len(matching) != 1:
            gaps.append({"kind": "unattributed-image", "pid": pid, "line": number,
                         "path": module, "event_id": event_id})
            continue
        entry = {"pid": pid, "utc": utc, "image": matching[0]["image"], "path": nt_path(module),
                 "source": f"kernel.xml.txt:{number}", "base": fields["ImageBase"],
                 "process_key": matching[0]["key"], "create_time": matching[0]["create_time"]}
        if supplied:
            entry["image_identity"] = supplied
        if event_id == 5:
            loads.append(dict(entry, kind="image-load"))
        else:
            unloads.append(dict(entry, kind="image-unload"))

    scope = {key: metadata[key] for key in ("computer", "start", "end", "boot")}
    if boot_ids:
        scope["boot_id"] = next(iter(boot_ids))
    ci_export = {
        **scope, "source": "ci.xml.txt", "records": metadata["ci_records"],
        "xpath": metadata.get("ci_xpath"), "query_complete": True,
        "events_lost": metadata.get("ci_events_lost"),
        "buffers_lost": metadata.get("ci_buffers_lost"),
        "sha256": hashlib.sha256("\n".join(ci_lines).encode("utf-8")).hexdigest(),
    }
    return {**scope, "capture": metadata, "ci_export": ci_export,
            "expected": expected, "processes": processes, "loads": loads, "unloads": unloads,
            "process_exits": exits, "unattributed_kernel_records": gaps}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("expected", type=Path, help="checker expected-module JSON object")
    parser.add_argument("--root-pid", type=int, required=True)
    parser.add_argument("--image", required=True, help="full NT device path to browser executable")
    parser.add_argument("--session", type=int, required=True)
    args = parser.parse_args()
    try:
        metadata = json.loads((args.capture / "capture.json").read_text(encoding="utf-8-sig"))
        verify_raw(args.capture, metadata)
        kernel = verified_text(args.capture, "kernel.xml.txt", metadata["kernel_sha256"])
        ci = verified_text(args.capture, "ci.xml.txt", metadata["ci_sha256"])
        expected = json.loads(args.expected.read_text(encoding="utf-8-sig"))
        print(json.dumps(ingest(metadata, kernel, ci, expected, args.root_pid,
                                args.image, args.session), indent=2))
    except (OSError, ValueError, KeyError, TypeError, AttributeError, ET.ParseError) as error:
        parser.exit(2, f"incomplete trace evidence: {error}\n")


if __name__ == "__main__":
    main()
