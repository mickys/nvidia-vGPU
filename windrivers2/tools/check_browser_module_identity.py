#!/usr/bin/env python3
"""Correlate bounded browser image-load evidence and raw Code Integrity XML."""

import argparse
from datetime import datetime
import hashlib
import json
from pathlib import Path, PureWindowsPath
import re
import uuid
import xml.etree.ElementTree as ET

NS = {"e": "http://schemas.microsoft.com/win/2004/08/events/event"}
PROVIDER = "Microsoft-Windows-CodeIntegrity"
MODULES = (
    "osvgpu-wddm-umd.dll", "osvgpu-shader-compiler.dll", "libvkd3d-shader-1.dll",
    "libgcc_s_seh-1.dll", "libwinpthread-1.dll",
)


def utc(value):
    stamp = datetime.fromisoformat(value)
    if stamp.utcoffset() is None:
        raise ValueError("timestamp requires an explicit UTC offset")
    return stamp


def tick(value):
    stamp = utc(value)
    fraction = re.search(r"\.(\d+)", value)
    return stamp, int(fraction[1][6:7] or "0") if fraction else 0


def export_digest(lines):
    return hashlib.sha256("\n".join(lines).encode("utf-8")).hexdigest()


def valid_hash(value):
    return isinstance(value, str) and re.fullmatch("[0-9a-fA-F]{64}", value)


def activity_key(value):
    try:
        activity = uuid.UUID(value)
        return activity if activity.int else None
    except (ValueError, AttributeError):
        return None


# Normalize the ASCII casing used in the expected NT paths. Preserve
# other code points to avoid merging distinct Windows filenames.
ASCII_PATH_CASE = str.maketrans("ABCDEFGHIJKLMNOPQRSTUVWXYZ", "abcdefghijklmnopqrstuvwxyz")


def path(value):
    # Keep NT volume identity. Any drive-letter translation belongs to the
    # capture, using a same-boot mapping, before the records are compared.
    if not isinstance(value, str) or not value.translate(ASCII_PATH_CASE).startswith("\\device\\"):
        raise ValueError("expected a full NT device path")
    parsed = PureWindowsPath(value)
    if ".." in parsed.parts or str(parsed).translate(ASCII_PATH_CASE) != value.translate(ASCII_PATH_CASE):
        raise ValueError(f"noncanonical NT device path: {value}")
    return value.translate(ASCII_PATH_CASE)


def ci_records(filename):
    if filename is None:
        return []
    return parse_ci(filename.read_text(encoding="utf-8-sig").splitlines())


def parse_ci(lines):
    records = []
    seen = set()
    for number, line in enumerate(lines, 1):
        if not line.strip():
            continue
        event = ET.fromstring(line)
        system = event.find("e:System", NS)
        if event.tag != "{" + NS["e"] + "}Event" or system is None:
            raise ValueError("expected Windows Event XML")
        if (system.findtext("e:Channel", namespaces=NS) != PROVIDER + "/Operational"
                or system.find("e:Provider", NS).get("Name") != PROVIDER):
            raise ValueError("unexpected Code Integrity provider or channel")
        stamp = system.find("e:TimeCreated", NS).attrib["SystemTime"]
        record = {
            "id": int(system.findtext("e:EventID", namespaces=NS)),
            "record": int(system.findtext("e:EventRecordID", namespaces=NS)),
            "computer": system.findtext("e:Computer", namespaces=NS),
            "time": utc(stamp), "utc": stamp, "source_line": number,
        }
        correlation = system.find("e:Correlation", NS)
        record["activity"] = "" if correlation is None else correlation.get("ActivityID", "").lower()
        key = record["computer"].casefold(), record["record"]
        if key in seen:
            raise ValueError(f"duplicate CI record: {key}")
        seen.add(key)
        if record["id"] in (3033, 3089):
            fields = {}
            for entry in event.findall("e:EventData/e:Data", NS):
                name = entry.attrib["Name"]
                if name in fields:
                    raise ValueError(f"duplicate CI field: {name}")
                fields[name] = entry.text
            record["fields"] = fields
            for key, tag in (("boot", "Boot"), ("boot_id", "BootId")):
                system_value = system.findtext(f"e:{tag}", namespaces=NS)
                event_value = fields.get(tag)
                normalize = tick if key == "boot" else str
                if system_value and event_value and normalize(system_value) != normalize(event_value):
                    raise ValueError(f"conflicting {key} on CI XML line {number}")
                value = system_value or event_value
                if value is not None:
                    record[key] = value
            if record["id"] == 3033:
                record["pid"] = int(system.find("e:Execution", NS).attrib["ProcessID"])
                for field in ("FileNameBuffer", "ProcessNameBuffer", "RequestedPolicy",
                              "ValidatedPolicy", "Status"):
                    if not fields.get(field):
                        raise ValueError(f"missing CI 3033 field: {field}")
            records.append(record)
    return records


def capture_identity(bundle, ci, raw_lines):
    """Validate explicit boot identifiers and the optional CI export envelope."""
    computer = bundle["computer"].casefold()
    rows = [bundle]
    for field in ("processes", "loads", "unloads", "disk", "process_exits",
                  "unattributed_kernel_records"):
        rows.extend(bundle.get(field, []))
    if "capture" in bundle:
        rows.append(bundle["capture"])
    export = bundle.get("ci_export")
    if export is not None:
        rows.append(export)
    rows.extend(row for row in ci if row["computer"].casefold() == computer)
    boots = {tick(row["boot"]) for row in rows if "boot" in row}
    boot_ids = {row["boot_id"] for row in rows if "boot_id" in row}
    if len(boots) > 1 or len(boot_ids) > 1:
        raise ValueError("explicitly mixed boot evidence")
    if any(not isinstance(item, str) or not item.strip() for item in boot_ids):
        raise ValueError("invalid boot identifier")
    if boots and next(iter(boots)) > tick(bundle["start"]):
        raise ValueError("capture predates its boot")
    if any("computer" in row and row["computer"].casefold() != computer
           for row in rows):
        raise ValueError("mixed computer in normalized evidence")
    if export is None or raw_lines is None:
        return False
    if (not valid_hash(export.get("sha256")) or
            export["sha256"].lower() != export_digest(raw_lines) or
            export["records"] != sum(bool(line.strip()) for line in raw_lines) or
            export["computer"].casefold() != computer or
            tick(export["start"]) != tick(bundle["start"]) or
            tick(export["end"]) != tick(bundle["end"]) or
            any(row["computer"].casefold() != computer or
                not tick(export["start"]) <= tick(row["utc"]) <= tick(export["end"])
                for row in ci)):
        raise ValueError("CI file disagrees with the capture export envelope")
    # A digest binds this XML to the recorder's claimed boot and scope. It
    # does not authenticate Windows events or prove the channel lost no data.
    return ("boot" in bundle and "boot" in export and
            export.get("query_complete") is True)


def parse_processes(bundle, start, end):
    processes, births, boundaries = {}, set(), set()
    lifetimes = {}
    capture = bundle.get("capture") or {}
    lost = (capture.get("size_limited") is True or
            any(capture.get(key) not in (None, 0) for key in ("events_lost", "buffers_lost")))
    for entry in bundle["processes"]:
        key, pid = entry["key"], entry["pid"]
        first, last = tick(entry["first"]), tick(entry["last"])
        if (not isinstance(key, str) or not key or key in processes or
                type(pid) is not int or pid <= 0 or not start <= first <= last <= end or
                entry["role"] not in ("gpu", "candidate") or
                entry["basis"] not in ("lifetime", "observations")):
            raise ValueError(f"invalid process observation: {key}")
        if entry["basis"] == "lifetime":
            if lost:
                raise ValueError("traced lifetime from a known incomplete kernel capture")
            birth = entry.get("create_time")
            if ("boot" not in bundle or not isinstance(birth, str) or not birth.strip() or
                    first >= last or not all(type(entry.get(field)) is int and entry[field] > 0
                                             for field in ("start_line", "stop_line")) or
                    entry["start_line"] == entry["stop_line"] or (pid, birth) in births):
                raise ValueError(f"missing or duplicate traced birth/stop identity: {key}")
            boundary = {entry["start_line"], entry["stop_line"]}
            if boundaries & boundary:
                raise ValueError(f"reused traced boundary record: {key}")
            boundaries.update(boundary)
            births.add((pid, birth))
            lifetimes.setdefault(pid, []).append((first, last))
        processes[key] = (entry, first, last, path(entry["image"]))
    for pid, intervals in lifetimes.items():
        ordered = sorted(intervals)
        if any(previous[1] >= following[0] for previous, following in zip(ordered, ordered[1:])):
            raise ValueError(f"overlapping traced lifetimes for PID {pid}")
    return processes


def same_ci_boot(bundle, events):
    return any(
        key in bundle and all(key in event and normalize(event[key]) == normalize(bundle[key])
                              for event in events)
        for key, normalize in (("boot", tick), ("boot_id", str))
    )


def observation_identity(load, expected_hash):
    identity = load.get("identity")
    if identity is None:
        return "unverified"
    if (identity["kind"] not in ("mapped-file", "mapped-bytes") or
            not valid_hash(identity["sha256"]) or not identity["source"]):
        raise ValueError("invalid mapped image identity evidence")
    if identity["kind"] == "mapped-bytes":
        return "mapped-bytes-measured"
    if expected_hash is None:
        return "alternate-mapped-file-hash-observed"
    return ("mapped-file-hash-matches" if identity["sha256"].lower() == expected_hash
            else "mapped-file-hash-mismatch")


def correlate(bundle, ci, raw_lines=None):
    start, end = (tick(bundle[key]) for key in ("start", "end"))
    if start >= end or not bundle["computer"]:
        raise ValueError("invalid capture window or computer")
    boot_bound_ci = capture_identity(bundle, ci, raw_lines)
    expected = {name: path(item["path"]) for name, item in bundle["expected"].items()}
    if set(expected) != set(MODULES) or any(
            PureWindowsPath(value).name != name for name, value in expected.items()):
        raise ValueError("expected exact UMD, compiler and all three dependency paths")
    if not all(valid_hash(item["sha256"]) for item in bundle["expected"].values()):
        raise ValueError("expected SHA-256 for every module")
    expected_hash = {name: item["sha256"].lower() for name, item in bundle["expected"].items()}
    processes = parse_processes(bundle, start, end)
    images = {key: [] for key in processes}
    orphans = []

    def match(pid, stamp, image, record):
        # Find PID owners before checking the executable. An overlapping
        # alternate executable makes a join ambiguous, even if paths differ.
        keys = [key for key, (entry, first, last, _) in processes.items()
                if entry["pid"] == pid and first <= stamp <= last]
        if len(keys) != 1:
            return None, keys
        key = keys[0]
        entry, _, _, exe = processes[key]
        if (exe != image or ("create_time" in record and
                            record["create_time"] != entry.get("create_time")) or
                ("process_key" in record and record["process_key"] != key)):
            return None, keys
        return key, keys

    disk_files = {}
    for item in bundle.get("disk", []):
        if not start <= tick(item["utc"]) <= end or not valid_hash(item["sha256"]) or not item["signature"]:
            raise ValueError("invalid disk observation")
        disk_files.setdefault(path(item["path"]), []).append(item)

    def disk_inventory(module, name):
        observations = disk_files.get(module, [])
        if len(observations) != 1:
            status = "ambiguous" if observations else "unobserved"
        else:
            status = ("matches" if observations[0]["sha256"].lower() == expected_hash[name]
                      else "mismatch")
        return {"path": module, "status": status, "observations": observations}

    for load in bundle.get("loads", []):
        if load["kind"] not in ("image-load", "live-module") or not load["source"]:
            raise ValueError("expected positive module observation with source")
        stamp = tick(load["utc"])
        image, module = path(load["image"]), path(load["path"])
        name = PureWindowsPath(module).name
        if name not in expected:
            continue
        identity = observation_identity(load, expected_hash[name] if module == expected[name] else None)
        key, candidates = match(load["pid"], stamp, image, load)
        if key is None:
            orphans.append({"load": load, "matches": candidates, "mapped_identity": identity})
            continue
        if (load["kind"] == "live-module" and processes[key][0]["basis"] == "lifetime"
                and not (load.get("create_time") or load.get("process_key"))):
            orphans.append({"load": load, "matches": candidates, "mapped_identity": identity,
                            "reason": "snapshot-process-birth-unverified"})
            continue
        images[key].append((name, module, load, identity))

    scoped_ci = [event for event in ci if
                 event["computer"].casefold() == bundle["computer"].casefold() and
                 start <= tick(event["utc"]) <= end]
    export = bundle.get("ci_export") or {}
    ci_loss = any(export.get(key) not in (None, 0) for key in ("events_lost", "buffers_lost"))
    groups = {}
    for event in scoped_ci:
        activity = activity_key(event["activity"])
        if activity is not None:
            groups.setdefault(activity, []).append(event)
    denials = {key: [] for key in processes}
    other_paths = {key: [] for key in processes}
    for event in scoped_ci:
        if event["id"] != 3033:
            continue
        fields = event["fields"]
        name = PureWindowsPath(fields["FileNameBuffer"]).name.lower()
        if name not in expected:
            continue
        module, image = path(fields["FileNameBuffer"]), path(fields["ProcessNameBuffer"])
        group = groups.get(activity_key(event["activity"]), [])
        peers = [other for other in group if other["id"] == 3089]
        if not peers:
            signature_join = "unobserved"
        elif sum(other["id"] == 3033 for other in group) != 1:
            signature_join = "ambiguous-activity"
        elif ci_loss:
            signature_join = "capture-loss"
        elif boot_bound_ci or same_ci_boot(bundle, [event, *peers]):
            signature_join = "joined"
        else:
            signature_join = "boot-unverified"
        key, candidates = match(event["pid"], tick(event["utc"]), image, event)
        association = processes[key][0]["basis"] if key is not None else "unattributed"
        if association == "lifetime" and not (boot_bound_ci or same_ci_boot(bundle, [event])):
            association = "lifetime-window-boot-unverified"
        rejection = {
            "record": event["record"], "pid": event["pid"], "utc": event["utc"],
            "module": fields["FileNameBuffer"], "image": fields["ProcessNameBuffer"],
            "path_matches_expected": module == expected[name],
            "activity_id": event["activity"], "requested_policy": fields["RequestedPolicy"],
            "validated_policy": fields["ValidatedPolicy"], "status": fields["Status"],
            "association": association,
            "signature_join": signature_join,
            "unjoined_signature_record_ids": [peer["record"] for peer in peers]
            if signature_join != "joined" else [],
            "signature_record_ids": [peer["record"] for peer in peers] if signature_join == "joined" else [],
            "signature_event_fields": [peer["fields"] for peer in peers] if signature_join == "joined" else [],
        }
        if key is None:
            orphans.append({"denial": rejection, "matches": candidates})
        else:
            (denials if rejection["path_matches_expected"] else other_paths)[key].append(rejection)

    result = []
    for key, (entry, _, _, _) in processes.items():
        modules = {}
        for name in MODULES:
            loads = [(module, load, identity) for loaded, module, load, identity in images[key]
                     if loaded == name]
            loaded_paths = sorted({module for module, _, _ in loads})
            disk = disk_inventory(expected[name], name) if expected[name] in loaded_paths else {
                "status": "unobserved", "observations": []}
            modules[name] = {
                "load": ("ambiguous-paths" if len(loaded_paths) > 1
                         else "expected-path" if expected[name] in loaded_paths
                         else "different-path" if loaded_paths else "unobserved"),
                "association": entry["basis"] if loads else "unobserved",
                "events": [load for _, load, _ in loads],
                "mapped_identity": [identity for _, _, identity in loads],
                "observed_path_inventory": [disk_inventory(module, name) for module in loaded_paths],
                "disk": disk["status"], "disk_observations": disk["observations"],
            }
        assessment = "no-correlated-expected-file-rejection-observed"
        if denials[key]:
            if entry["basis"] == "observations":
                assessment = "expected-file-rejection-in-observation-span"
            elif any(denial["association"] == "lifetime" for denial in denials[key]):
                assessment = "expected-file-rejection-in-traced-lifetime"
            else:
                assessment = "expected-file-rejection-in-lifetime-window-boot-unverified"
        result.append({"process": entry, "modules": modules, "ci_denials": denials[key],
                       "ci_other_path_denials": other_paths[key], "ci_assessment": assessment})
    return {"processes": result, "unattributed": orphans,
            "expected_disk_inventory": {name: {**disk_inventory(expected[name], name),
                                             "expected_media_sha256": expected_hash[name]}
                                        for name in MODULES},
            "disk_observations": bundle.get("disk", []),
            "capture": bundle.get("capture"), "boot": bundle.get("boot"),
            "ci_export": bundle.get("ci_export"), "ci_export_same_boot": boot_bound_ci,
            "ci_records": [{key: value for key, value in event.items() if key != "time"} for event in ci],
            "process_exits": bundle.get("process_exits", []),
            "unloads": bundle.get("unloads", []),
            "unattributed_kernel_records": bundle.get("unattributed_kernel_records", []),
            "ci_input": ("unavailable" if not bundle.get("ci_file")
                         else "supplied" if ci else "supplied-no-3033-or-3089")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bundle", type=Path, help="normalized same-boot capture JSON")
    parser.add_argument("--ci", type=Path, help="Code Integrity Operational, one Event XML per line")
    args = parser.parse_args()
    try:
        bundle = json.loads(args.bundle.read_text(encoding="utf-8-sig"))
        bundle["ci_file"] = args.ci is not None
        raw_lines = None if args.ci is None else args.ci.read_text(encoding="utf-8-sig").splitlines()
        print(json.dumps(correlate(bundle, parse_ci(raw_lines or []), raw_lines), indent=2))
    except (ValueError, KeyError, AttributeError, TypeError, OSError, ET.ParseError) as error:
        parser.exit(2, f"incomplete or invalid evidence: {error}\n")


if __name__ == "__main__":
    main()
