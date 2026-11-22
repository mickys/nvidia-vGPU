#!/usr/bin/env python3
"""Normalize Kernel-Process provider XML for the browser module checker."""

import argparse
from collections import defaultdict
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path, PureWindowsPath
import re
import xml.etree.ElementTree as ET

from browser_capture_artifacts import verified_text, verify_raw

EVENT = "{http://schemas.microsoft.com/win/2004/08/events/event}"
PROVIDER = "22fb2cd6-0e7b-422b-a0c7-2fad1fd0e716"
IDS = {1, 2, 5, 6}


def utc_filetime(text):
    """Parse the production Get-WinEvent UTC spelling at 100 ns precision."""
    match = re.fullmatch(r"(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d)(?:\.(\d{1,7}))?Z", text)
    if not match:
        raise ValueError(f"unsupported native header UTC timestamp: {text!r}")
    instant = datetime.fromisoformat(match[1]).replace(tzinfo=timezone.utc)
    delta = instant - datetime(1601, 1, 1, tzinfo=timezone.utc)
    ticks = (delta.days * 86400 + delta.seconds) * 10_000_000
    return ticks + int((match[2] or "").ljust(7, "0"))


def verify_header_identity(xml_lines, native_lines):
    """Bind scoped XML event headers to independent ProcessTrace headers only."""
    summary_fields = {"type", "events_lost", "buffers_lost", "buffers_written", "provider_records"}
    record_fields = {"type", "provider", "event_id", "version", "opcode", "time_filetime",
                     "header_pid", "header_tid", "payload_length", "payload_fnv1a64"}
    xml_keys = []
    for number, line in enumerate(xml_lines, 1):
        system = ET.fromstring(line).find(EVENT + "System")
        if system is None:
            raise ValueError(f"missing XML System on line {number}")
        provider = system.find(EVENT + "Provider")
        if provider is None:
            raise ValueError(f"missing XML Provider on line {number}")
        guid = provider.get("Guid", "").strip("{}").lower()
        event_id = int(system.findtext(EVENT + "EventID"))
        if guid != PROVIDER or event_id not in IDS:
            continue
        execution = system.find(EVENT + "Execution")
        created = system.find(EVENT + "TimeCreated")
        if execution is None or created is None:
            raise ValueError(f"missing scoped XML header on line {number}")
        xml_keys.append((guid, event_id, int(system.findtext(EVENT + "Version")),
                         int(system.findtext(EVENT + "Opcode")),
                         utc_filetime(created.attrib["SystemTime"]),
                         int(execution.attrib["ProcessID"]), int(execution.attrib["ThreadID"])))
    native_keys = []
    summary = None
    for number, line in enumerate(native_lines, 1):
        row = json.loads(line)
        if not isinstance(row, dict):
            raise ValueError(f"expected native object on line {number}")
        if row.get("type") == "etl_summary":
            if set(row) != summary_fields or any(
                    type(row[field]) is not int or row[field] < 0 for field in summary_fields - {"type"}):
                raise ValueError(f"invalid native summary schema on line {number}")
            if summary is not None or number != len(native_lines):
                raise ValueError("duplicate or nonterminal native summary")
            summary = row
            continue
        if row.get("type") != "kernel_process_record":
            raise ValueError(f"unexpected native record on line {number}")
        if (set(row) != record_fields or type(row["payload_length"]) is not int
                or not 0 <= row["payload_length"] <= 0xffff
                or not isinstance(row["payload_fnv1a64"], str)
                or not re.fullmatch(r"[0-9a-f]{16}", row["payload_fnv1a64"])):
            raise ValueError(f"invalid native record schema on line {number}")
        key = (row["provider"], row["event_id"], row["version"], row["opcode"],
               row["time_filetime"], row["header_pid"], row["header_tid"])
        if key[0] != PROVIDER or key[1] not in IDS or any(type(x) is not int for x in key[1:]):
            raise ValueError(f"foreign or invalid native header on line {number}")
        native_keys.append(key)
    if (not native_keys or summary is None or summary.get("provider_records") != len(native_keys)
            or summary.get("events_lost") != 0 or summary.get("buffers_lost") != 0
            or summary.get("buffers_written", 0) <= 0):
        raise ValueError("incomplete native header replay")
    if len(xml_keys) != len(set(xml_keys)) or len(native_keys) != len(set(native_keys)):
        raise ValueError("duplicate scoped header identity")
    if set(xml_keys) != set(native_keys):
        raise ValueError("XML and native header identities disagree")
    return len(native_keys)



def verify_payload_identity(xml_lines, native_lines):
    if not native_lines:
        raise ValueError("empty native payload replay")
    """Require a bijection of scoped XML headers and bounded TDH values."""
    header_fields = {"type", "provider", "event_id", "version", "opcode", "time_filetime",
                     "header_pid", "header_tid", "payload_length", "payload_fnv1a64"}
    summary_fields = {"type", "events_lost", "buffers_lost", "buffers_written", "provider_records"}
    common = {"tdh_status", "schema_size", "schema_version", "schema_status",
              "pid_status", "decoded_pid"}
    records = []
    for number, line in enumerate(native_lines, 1):
        row = json.loads(line)
        if row.get("type") == "etl_summary":
            if set(row) != summary_fields or number != len(native_lines):
                raise ValueError("invalid payload summary")
            continue
        event_id = row.get("event_id")
        extra = {"birth_status", "decoded_birth"} if event_id in (1, 2) else {
            "image_status", "image_bytes", "image_utf16le_hex"}
        if set(row) != header_fields | common | extra or any(
                type(row[field]) is not int or row[field] < 0 for field in
                ("tdh_status", "schema_size", "schema_version", "pid_status", "decoded_pid")):
            raise ValueError(f"invalid TDH payload schema on line {number}")
        if (row["tdh_status"] != 0 or row["schema_status"] != "ok" or
                row["schema_version"] != row["version"] or row["pid_status"] != 0 or
                row["schema_size"] > 65536 or row["decoded_pid"] > 0xffffffff or
                (event_id, row["version"]) not in {(1, 4), (2, 2), (5, 0), (6, 0)}):
            raise ValueError(f"unsupported TDH payload on line {number}")
        if event_id in (1, 2):
            if (row["birth_status"] != 0 or type(row["decoded_birth"]) is not int or
                    not 0 <= row["decoded_birth"] < 2**64):
                raise ValueError(f"invalid TDH birth on line {number}")
        else:
            raw = row["image_utf16le_hex"]
            if (row["image_status"] != 0 or type(row["image_bytes"]) is not int or
                    not isinstance(raw, str) or not re.fullmatch(r"(?:[0-9a-f]{4})*", raw) or
                    row["image_bytes"] != len(raw) // 2 + 2 or row["image_bytes"] > 4096):
                raise ValueError(f"invalid TDH image on line {number}")
            try:
                row["image_value"] = bytes.fromhex(raw).decode("utf-16le")
            except UnicodeError as error:
                raise ValueError(f"invalid TDH UTF-16 on line {number}") from error
            if not row["image_value"] or "\0" in row["image_value"]:
                raise ValueError(f"invalid TDH image on line {number}")
        records.append(row)
    projected = [json.dumps({k: v for k, v in row.items() if k in header_fields}) for row in records]
    projected.append(native_lines[-1])
    count = verify_header_identity(xml_lines, projected)
    by_key = {(r["provider"], r["event_id"], r["version"], r["opcode"],
               r["time_filetime"], r["header_pid"], r["header_tid"]): r for r in records}
    matched = 0
    for number, line in enumerate(xml_lines, 1):
        event = ET.fromstring(line)
        system = event.find(EVENT + "System")
        if system.find(EVENT + "Provider").get("Guid", "").strip("{}").lower() != PROVIDER:
            continue
        event_id = int(system.findtext(EVENT + "EventID"))
        if event_id not in IDS:
            continue
        execution = system.find(EVENT + "Execution")
        key = (PROVIDER, event_id, int(system.findtext(EVENT + "Version")),
               int(system.findtext(EVENT + "Opcode")),
               utc_filetime(system.find(EVENT + "TimeCreated").get("SystemTime")),
               int(execution.get("ProcessID")), int(execution.get("ThreadID")))
        row = by_key[key]
        fields = {}
        for entry in event.findall(f"{EVENT}EventData/{EVENT}Data"):
            name = entry.get("Name")
            if name in fields:
                raise ValueError(f"duplicate XML payload field on line {number}")
            fields[name] = entry.text
        if fields.get("ProcessID") != str(row["decoded_pid"]):
            raise ValueError(f"TDH PID mismatch on line {number}")
        if event_id in (1, 2):
            if not fields.get("CreateTime") or utc_filetime(fields["CreateTime"]) != row["decoded_birth"]:
                raise ValueError(f"TDH birth mismatch on line {number}")
        elif fields.get("ImageName") != row["image_value"]:
            raise ValueError(f"TDH image mismatch on line {number}")
        matched += 1
    if matched != count:
        raise ValueError("incomplete TDH payload replay")
    return count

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


def ingest(metadata, lines, ci_lines, expected, root_pid, browser_image, session,
           native_records=None, payload_records=False):
    if native_records is not None:
        if (verify_payload_identity(lines, native_records) if payload_records else
                verify_header_identity(lines, native_records)) != metadata["provider_records"]:
            raise ValueError("native header count disagrees with capture")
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
    parser.add_argument("--native-records", type=Path, help="opt-in ProcessTrace JSONL replay")
    parser.add_argument("--native-payload", action="store_true", help="require TDH payload equality")
    parser.add_argument("--native-sha256", help="required SHA-256 of the opt-in native JSONL")
    args = parser.parse_args()
    try:
        metadata = json.loads((args.capture / "capture.json").read_text(encoding="utf-8-sig"))
        verify_raw(args.capture, metadata)
        kernel = verified_text(args.capture, "kernel.xml.txt", metadata["kernel_sha256"])
        ci = verified_text(args.capture, "ci.xml.txt", metadata["ci_sha256"])
        expected = json.loads(args.expected.read_text(encoding="utf-8-sig"))
        if (args.native_records is None) != (args.native_sha256 is None):
            raise ValueError("native records and SHA-256 must be supplied together")
        if args.native_payload and args.native_records is None:
            raise ValueError("payload mode requires native records")
        native = None
        if args.native_records is not None:
            raw = args.native_records.read_bytes()
            if hashlib.sha256(raw).hexdigest() != args.native_sha256.lower():
                raise ValueError("native record digest mismatch")
            if args.native_payload and (args.native_records.resolve() !=
                                        (args.capture / "native-payload.jsonl").resolve() or
                                        metadata.get("native_payload_sha256") != args.native_sha256.lower()):
                raise ValueError("native payload is not bound to capture manifest")
            native = raw.decode("utf-8-sig").splitlines()
        print(json.dumps(ingest(metadata, kernel, ci, expected, args.root_pid,
                                args.image, args.session, native, args.native_payload), indent=2))
    except (OSError, ValueError, KeyError, TypeError, AttributeError, ET.ParseError) as error:
        parser.exit(2, f"incomplete trace evidence: {error}\n")


if __name__ == "__main__":
    main()
