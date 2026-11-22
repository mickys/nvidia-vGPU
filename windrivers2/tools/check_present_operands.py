#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Decode retained Present operand payloads and identify synchronous candidates."""
import argparse
import json
import re
import struct
from pathlib import Path

MARKER = re.compile(
    r"Tutorial07 Present phase=(\d+) pid=(\d+) tid=(\d+) qpc=(\d+),(\d+) valid=([01])"
)
KMD = struct.Struct("<qq8I12iQ6IQ6I")
ROUTE_V1 = struct.Struct("<QQ6I2HI")
SOURCE_ADDRESS_V1 = struct.Struct("<qqQ12I")
ALLOCATION_V2 = struct.Struct("<3Q12I")
OPERAND = "width height pitch format layout".split()


def integers(value, count):
    result = [int(part, 16 if part.startswith("0x") else 10) for part in value.split(",")]
    if len(result) != count:
        raise ValueError(f"expected {count} fields in {value}")
    return result


def decode_umd(payload):
    version, *columns = payload.split()
    fields = dict(column.split("=", 1) for column in columns)
    expected = set(("callback qpc hr flags sub src dst runtime_called dst_rect_present "
                    "dst_rect dst_requested alloc bytes gpu_va").split())
    if version != "osvgpu-present-v2" or fields.keys() != expected or len(columns) != len(expected):
        raise ValueError("unsupported UMD payload")
    callback = fields["callback"]
    if callback not in ("Blt", "Present"):
        raise ValueError("unsupported UMD callback")
    result = dict(callback=callback, qpc=integers(fields["qpc"], 2), hr=int(fields["hr"], 16),
                  flags=int(fields["flags"], 16), subresource=integers(fields["sub"], 2))
    for field in ("runtime_called", "dst_rect_present", "dst_requested"):
        if fields[field] not in ("0", "1"):
            raise ValueError(f"invalid {field}")
        result[field] = fields[field] == "1"
    dst_rect = integers(fields["dst_rect"], 4)
    result["dst_rect"] = dst_rect if result["dst_rect_present"] else None
    for index, side in enumerate(("src", "dst")):
        values = integers(fields[side].replace("x", ","), 6)
        result[side] = dict(zip(OPERAND + ["pitch_origin"], values, strict=True))
        for field in ("alloc", "bytes", "gpu_va"):
            result[side][field] = integers(fields[field], 2)[index]
    if callback == "Blt" and result["subresource"][0] == 0 and result["src"]["width"]:
        result["implied_src_rect"] = [0, 0, result["src"]["width"], result["src"]["height"]]
    return result


def decode_kmd(payload):
    data = KMD.unpack(bytes.fromhex(payload))
    result = dict(zip("sequence flags status src_count dst_count subrect_count first emitted".split(),
                      data[2:10], strict=True))
    result.update(qpc=list(data[:2]), src_rect=list(data[10:14]), dst_rect=list(data[14:18]),
                  first_emitted_rect=list(data[18:22]) if result["emitted"] else None)
    for index, side in zip((22, 29), ("src", "dst"), strict=True):
        result[side] = dict(zip(["gpu_va", *OPERAND[:3], "bytes", *OPERAND[3:]],
                                data[index:index + 7], strict=True))
    flags = result["flags"]
    if flags & 0x3ff4 or not flags & 3:
        result["operation"] = "unsupported flags"
    else:
        result["operation"] = "2D fill" if flags & 2 else "2D blit"
    return result


def decode_route_v1(payload):
    begin, end, seq, flags, status, pid, tid, guard, version, size, path = ROUTE_V1.unpack(bytes.fromhex(payload))
    if version != 1 or size != ROUTE_V1.size or not flags & 0x3004 or guard & ~15:
        raise ValueError("unsupported Present route schema or flags")
    if path == 1 and guard and status == 0xc000000d:
        route = "entry guard"
    elif path == 2 and not guard and status == 0xc00000bb:
        route = "unsupported flip flags"
    else:
        raise ValueError("inconsistent Present route path, guard or status")
    return dict(qpc=[begin, end], sequence=seq, flags=flags, status=status, pid=pid, tid=tid,
                guard_mask=guard, dma_null=bool(guard & 1), path=route, version=version)


def decode_source_address_v1(payload):
    begin, end, address, *fields = SOURCE_ADDRESS_V1.unpack(bytes.fromhex(payload))
    result = dict(zip(("sequence adapter_id source_id segment flags status pid tid "
                       "context_count presence version bytes").split(), fields, strict=True))
    presence, status = result["presence"], result["status"]
    if (result["version"] != 1 or result["bytes"] != SOURCE_ADDRESS_V1.size
            or presence not in (0, 1, 3)
            or status not in (0, 0xc000000d, 0xc00000bb)
            or (not presence and (address or result["source_id"] or result["segment"]
                                  or result["flags"] or result["context_count"] or status != 0xc000000d))
            or (status == 0 and (result["source_id"] or result["context_count"]))):
        raise ValueError("invalid source-address record")
    result.update(qpc=[begin, end], requested_address=address if presence else None,
                  outcome="primary bookkeeping accepted" if status == 0 else "request rejected")
    return result


def decode_source_identity_v1(payload, tick):
    begin, start_id, sequence, adapter_id, source_id, chars, raw = struct.unpack(
        "<qQ4I400s", bytes.fromhex(payload))
    if not (0 < begin <= tick and start_id and adapter_id and 5 <= chars < 200
            and not any(raw[chars * 2:])):
        raise ValueError("invalid source identity record")
    instance = raw[:chars * 2].decode("utf-16-le")
    if (not instance.startswith("PCI" + chr(92)) or
            any(not 0x21 <= ord(char) <= 0x7e for char in instance)):
        raise ValueError("invalid PCI instance")
    return dict(kind="SOURCE_IDENTITY", event_qpc=tick, begin_qpc=begin, start_id=start_id,
                sequence=sequence, adapter_id=adapter_id, source_id=source_id, instance=instance)


def decode_allocation_v2(payload, tick):
    values = ALLOCATION_V2.unpack(bytes.fromhex(payload))
    fields = ("call_id device_id allocation_id version operation pid tid status count index "
              "input_flags allocation_flags backing_class private_bytes adapter_id").split()
    event = dict(zip(fields, values, strict=True))
    if (event["version"] != 2 or event["operation"] not in range(1, 6)
            or not event["call_id"] or not event["adapter_id"] or tick <= 0
            or event["backing_class"] not in (0, 1, 2)
            or (event["allocation_id"] == 0) != (event["backing_class"] == 0)
            or (event["count"] and event["index"] > event["count"])):
        raise ValueError("invalid allocation v2 record")
    return dict(kind="ALLOCATION", event_qpc=tick, **event)


def decode_allocation_v1(payload, tick):
    values = ALLOCATION_V2.unpack(bytes.fromhex(payload))
    fields = ("call_id device_id allocation_id version operation pid tid status count index "
              "input_flags allocation_flags backing_class private_bytes reserved").split()
    event = dict(zip(fields, values, strict=True))
    if (event["version"] != 1 or event["reserved"] != 0 or not event["call_id"]
            or event["operation"] not in range(1, 6) or tick <= 0
            or event["backing_class"] not in (0, 1, 2)
            or (event["allocation_id"] == 0) != (event["backing_class"] == 0)
            or (event["count"] and event["index"] > event["count"])):
        raise ValueError("invalid allocation v1 record")
    return dict(kind="ALLOCATION_V1", event_qpc=tick, scope="unscoped",
                outcome="inconclusive: allocation v1 has no adapter identity", **event)


def allocation_lifetimes(events):
    """Admit only unambiguous successful opens; no VA or consumer identity is inferred."""
    groups = {}
    for event in events:
        if event["kind"] == "ALLOCATION":
            groups.setdefault((event["adapter_id"], event["call_id"]), []).append(event)
    live, seen = {}, set()
    evidence = []
    for key, rows in sorted(groups.items(), key=lambda item: item[1][0]["line"]):
        operations = {row["operation"] for row in rows}
        result_op = 3 if 2 in operations else 5 if 4 in operations else 1
        results = [row for row in rows if row["operation"] == result_op]
        entries = [row for row in rows if row["operation"] in (2, 4)]
        valid = (len(results) == 1 and rows[-1] is results[0]
                 and (result_op != 1 or len(rows) == 1)
                 and (result_op == 1 or bool(entries))
                 and all(row["pid"] == rows[0]["pid"] and row["tid"] == rows[0]["tid"]
                         and row["device_id"] == rows[0]["device_id"] for row in rows)
                 and (result_op == 1 or len(entries) == results[0]["count"]
                      and {row["index"] for row in entries} == set(range(len(entries)))))
        identities = [(key[0], row["allocation_id"], row["device_id"]) for row in entries]
        valid = (valid and operations == ({1} if result_op == 1 else {result_op - 1, result_op})
                 and len(set(identities)) == len(identities)
                 and all(all(identity) for identity in identities))
        if result_op == 3 and any(identity in seen for identity in identities):
            valid = False
        if result_op == 5 and any(identity not in live for identity in identities):
            valid = False
        if valid and results[0]["status"] == 0:
            for row, identity in zip(entries, identities):
                if result_op == 3:
                    live[identity] = row["line"]
                    seen.add(identity)
                elif result_op == 5:
                    del live[identity]
        evidence.append(dict(adapter_id=key[0], call_id=key[1], operation=result_op,
                             accepted=valid and results[0]["status"] == 0 if results else False,
                             lines=[row["line"] for row in rows]))
    return dict(calls=evidence, live_open_identities=[
        dict(adapter_id=a, allocation_id=b, device_id=c, open_line=line)
        for (a, b, c), line in sorted(live.items())],
        present_join="inconclusive: allocation v2 has no Present GPU VA or UMD allocation-handle identity")


def read_events(lines):
    events = []
    for number, line in enumerate(lines, 1):
        if line.startswith("ALLOCATION-V1 "):
            _, tick, payload = line.split(maxsplit=2)
            events.append(dict(line=number, **decode_allocation_v1(payload, int(tick))))
        elif line.startswith("ALLOCATION-V2 "):
            _, tick, payload = line.split(maxsplit=2)
            events.append(dict(line=number, **decode_allocation_v2(payload, int(tick))))
        elif line.startswith("ALLOCATION-V"):
            raise ValueError(f"unsupported allocation version at line {number}")
        elif line.startswith("SOURCE-IDENTITY-V1 "):
            _, tick, payload = line.split(maxsplit=2)
            events.append(dict(line=number, **decode_source_identity_v1(payload, int(tick))))
        elif line.startswith("SOURCE-ADDRESS-V1 "):
            _, tick, payload = line.split(maxsplit=2)
            event = decode_source_address_v1(payload)
            if not 0 < event["qpc"][0] <= event["qpc"][1] <= int(tick):
                raise ValueError(f"invalid source-address clock at line {number}")
            events.append(dict(kind="SOURCE_ADDRESS", event_qpc=int(tick), line=number, **event))
        elif line.startswith("PRESENT-ROUTE-V1 "):
            _, tick, payload = line.split(maxsplit=2)
            event = decode_route_v1(payload)
            if not 0 < event["qpc"][0] <= event["qpc"][1] <= int(tick):
                raise ValueError(f"invalid route clock at line {number}")
            events.append(dict(kind="ROUTE", event_qpc=int(tick), line=number, **event))
        elif line.startswith(("PRESENT-UMD ", "PRESENT-KMD ")):
            kind, pid, tid, tick, payload = line.split(maxsplit=4)
            kind = kind.removeprefix("PRESENT-")
            event = (decode_umd if kind == "UMD" else decode_kmd)(payload)
            if not 0 < event["qpc"][0] <= event["qpc"][1] <= int(tick):
                raise ValueError(f"invalid callback clock at line {number}")
            events.append(dict(kind=kind, pid=int(pid), tid=int(tid), event_qpc=int(tick),
                               line=number, **event))
    return events


def source_identity_pairs(events):
    """Pair only exact callback occurrences within a single verified export."""
    requests, identities, instances = {}, {}, {}
    for event in events:
        if event["kind"] not in {"SOURCE_ADDRESS", "SOURCE_IDENTITY"}:
            continue
        identity = event["kind"] == "SOURCE_IDENTITY"
        begin = event["begin_qpc"] if identity else event["qpc"][0]
        key = (event["adapter_id"], event["source_id"], event["sequence"], begin)
        (identities if identity else requests).setdefault(key, []).append(event)
        if identity:
            instances.setdefault((event["adapter_id"], event["start_id"]), set()).add(
                event["instance"].casefold())
    pairs = []
    for key, hits in identities.items():
        candidates = requests.get(key, ())
        if len(hits) != 1 or len(candidates) != 1:
            continue
        identity, request = hits[0], candidates[0]
        generation = (identity["adapter_id"], identity["start_id"])
        if (request["presence"] & 1 and request["line"] < identity["line"]
                and request["event_qpc"] <= identity["event_qpc"]
                and len(instances[generation]) == 1):
            pairs.append(dict(request_line=request["line"], identity_line=identity["line"],
                              instance=identity["instance"], start_id=identity["start_id"]))
    return pairs


def match(markers, events):
    results = []
    for phase, pid, tid, begin, end, valid in markers:
        if valid != 1 or not 0 < begin < end:
            raise ValueError(f"invalid Present marker for PID {pid}, phase {phase}")
        if any((r["pid"], r["tid"]) == (pid, tid) and
               begin <= r["qpc"][1] and r["qpc"][0] <= end for r in results):
            raise ValueError(f"overlapping Present markers on PID/TID {pid}/{tid}")

        def inside(event, span):
            if event["kind"] in ("SOURCE_IDENTITY", "ALLOCATION", "ALLOCATION_V1"):
                return False
            return ((event["pid"], event["tid"]) == (pid, tid)
                    and span[0] <= event["qpc"][0] <= event["qpc"][1] <= span[1])

        local = sorted((event for event in events if inside(event, (begin, end))),
                       key=lambda event: event["qpc"])
        calls = [event for event in local if event["kind"] == "UMD"]
        first = calls[0] if calls else None
        if first and (not first["src"]["alloc"] or
                      any(event["qpc"][0] <= first["qpc"][1] for event in calls[1:])):
            first = None
        linked = []
        if first and first["runtime_called"] and first["dst_requested"]:
            linked = [event["line"] for event in local if event["kind"] == "KMD"
                      and inside(event, first["qpc"])
                      and all(event[side]["gpu_va"] and
                              event[side]["gpu_va"] == first[side]["gpu_va"]
                              for side in ("src", "dst"))]
        results.append(dict(phase=phase, pid=pid, tid=tid, qpc=[begin, end], records=local,
                            first_umd_candidate=first["line"] if first else None,
                            synchronous_kmd_candidate=linked[0] if len(linked) == 1 else None))
    return results


def fixture(umd_lines, kmd_lines, requests, events):
    if any(not lines or lines[-1] != "exit=0" for lines in (umd_lines, kmd_lines)):
        raise ValueError("callback fixture failed")
    if len(requests) != 8 or any(len(r["records"]) != 1 or not r["first_umd_candidate"]
                                 for r in requests):
        raise ValueError("expected eight uniquely matched fixture UMD calls")
    for width in (184, 192):
        tight = width * 4
        umd = [r["records"][0] for r in requests if r["records"][0]["src"]["width"] == width]
        if [(e["callback"], e["hr"], e["runtime_called"], e["dst"]["pitch"]) for e in umd] != [
                ("Blt", 0, False, tight), ("Blt", 0x887a0004, False, tight),
                ("Present", 0x80070057, True, tight),
                ("Present", 0, True, 0)]:
            raise ValueError(f"unexpected UMD operations for width {width}")
        if (any(e["src"]["pitch"] != 768 for e in umd) or
                [e["dst_rect"] for e in umd[:2]] != [[0, 0, width, 192], [0, 0, width - 1, 192]]):
            raise ValueError(f"unexpected UMD geometry for width {width}")
        kernel = [e for e in events if e["kind"] == "KMD" and e["src"]["width"] == width
                  and e["src"]["height"] == 192 and e["flags"] == 1]
        observed = {(e["src"]["pitch"], e["dst"]["pitch"], e["status"], e["emitted"])
                    for e in kernel if e["src_rect"] == [0, 0, width, 192]
                    and e["dst_rect"] == [0, 0, width, 192]}
        required = {(768, 768, 0, 1), (768, 0, 0xc0000008, 0)}
        if width == 184:
            required.add((768, 736, 0xc000000d, 0))
        if not required <= observed:
            raise ValueError(f"missing KMD width controls for {width}: {required - observed}")
    return dict(status="fixture checks passed", requests=requests, independent_kmd_records=events)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture", action="store_true", help="inputs are callback harness logs")
    parser.add_argument("markers", type=Path)
    parser.add_argument("records", type=Path)
    args = parser.parse_args()
    try:
        if any(path.stat().st_size > 32 * 1024 * 1024 for path in (args.markers, args.records)):
            raise ValueError("input exceeds 32 MiB")
        def input_lines(path):
            raw = path.read_bytes()
            if len(raw) > 32 * 1024 * 1024:
                raise ValueError("input exceeds 32 MiB")
            encoding = "utf-16" if raw.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig"
            return raw.decode(encoding, errors="strict").splitlines()

        marker_lines = input_lines(args.markers)
        lines = input_lines(args.records)
        markers = [list(map(int, MARKER.fullmatch(line).groups())) for line in marker_lines
                   if line.startswith("Tutorial07 Present phase=")]
        if not markers:
            raise ValueError("no Present markers")
        if args.fixture:
            report = fixture(marker_lines, lines, match(markers, read_events(marker_lines)),
                             read_events(lines))
        else:
            if not lines or not re.fullmatch(
                    r"ETL complete=1 qpc_hz=[1-9]\d* events_lost=0 buffers_lost=0", lines[-1]):
                raise ValueError("missing complete loss-free QPC ETL footer")
            events = read_events(lines)
            requests = match(markers, events)
            windowed = {event["line"] for request in requests for event in request["records"]}
            report = dict(status="candidates only; allocation lifetime and request identity require evidence",
                          requests=requests, source_identity_pairs=source_identity_pairs(events),
                          allocation_lifetimes=allocation_lifetimes(events),
                          legacy_allocations=[event for event in events
                                              if event["kind"] == "ALLOCATION_V1"],
                          outside_request_windows=[
                              event for event in events if event["line"] not in windowed])
    except (OSError, ValueError, AttributeError, struct.error) as error:
        parser.exit(2, f"{error}\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
