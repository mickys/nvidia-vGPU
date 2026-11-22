#!/usr/bin/env python3
"""Correlate probe CPU phase windows with observed DxgKrnl scheduler records."""
import argparse
from collections import defaultdict
from hashlib import file_digest, sha256
from itertools import chain
import json
from pathlib import Path
from struct import Struct
from struct import error as StructError
from uuid import UUID

# 64-bit layouts from the DxgKrnl manifest, restricted to the observed versions.
# (version, packed prefix or full payload, total size, field names)
DXG = UUID("802ec45a-1e99-4b83-9920-87c98277ba9d")
DXGI = UUID("ca11c036-0102-4a2d-a6ad-f03cfed5d3c9")
DEVICE = (2, "<QQIQ", 60, "owner adapter client device")
CONTEXT = (0, "<QI32xQQ", 64, "device node context thunk")
SCHEMA = {
    DXG: {
        27: DEVICE, 28: DEVICE, 30: CONTEXT, 31: CONTEXT,
        166: (0, "<QQ", 88, "hwnd dma"),
        175: (1, "<QQIQIQI", 44, "context queue_context packet_type submission_id sequence dma quantum"),
        177: (1, "<QIQIIIQIQ", 52,
              "context packet_type completion_id sequence interrupt quantum fault_va fault_flags fault_process"),
        178: (1, "<QIIQIIIQQQ", 60,
              "context packet_type sequence bytes allocations patches present dma queue_packet progress_fence"),
        184: (1, "<IQIIIIQQ", 44, "thunk hwnd source interval flags status src_alloc dst_alloc"),
    },
    DXGI: {
        42: (0, "<Q", 24, "swapchain"),
        43: (0, "<I", 4, "status"),
    },
}


def decode(path):
    from dissect.etl import ETL
    from dissect.etl.c_etl import BufferFlag
    from dissect.etl.exceptions import Error as EtlError
    from dissect.etl.headers.event import EventHeader

    size_on_disk = path.stat().st_size
    if size_on_disk > 128 * 1024 * 1024:
        raise ValueError("ETL exceeds 128 MiB")
    with path.open("rb") as stream:
        digest = file_digest(stream, "sha256").hexdigest()
        stream.seek(0)
        try:
            etl = ETL(stream)
        except EtlError as error:
            raise ValueError(f"invalid ETL header: {error}") from error
        header = etl.logfile_header.header
        if etl.pointer_size != 8 or header.ReservedFlags != 1 or not header.PerfFreq:
            raise ValueError("expected a 64-bit QPC-clock ETL")
        gaps = []
        if not header.EndTime:
            gaps.append("ETL header has no end time")
        if header.LogFileMode & 2:
            gaps.append("circular capture can omit earlier records")
        if header.EventsLost or header.BufferLost:
            gaps.append("ETL header reports event or buffer loss")
        events = defaultdict(list)
        unsupported = set()
        first = last = etl.logfile_header.system_header.time_delta

        def buffers():
            if not header.BuffersWritten:
                raise ValueError("ETL header has no written buffers")
            bad_flags = BufferFlag.EVENTS_LOST | BufferFlag.BUFFER_LOST | BufferFlag.RTBACKUP_CORRUPT
            try:
                for buffer in etl.buffers():
                    if buffer.next_buffer > size_on_disk:
                        raise ValueError("ETL buffer inventory exceeds the file")
                    if buffer.header.BufferFlag & bad_flags and "ETL buffer flags report loss" not in gaps:
                        gaps.append("ETL buffer flags report loss")
                    yield buffer
            except EtlError as error:
                raise ValueError(f"invalid ETL buffer: {error}") from error

        for index, record in enumerate(chain.from_iterable(buffers()), 1):
            event = record.header
            qpc = event.time_delta
            first, last = min(first, qpc), max(last, qpc)
            if not isinstance(event, EventHeader):
                continue
            h = event.header
            provider = UUID(bytes_le=h.ProviderId)
            schema = SCHEMA.get(provider, {}).get(h.Id)
            if schema is None:
                continue
            version, layout, size, names = schema
            if (h.Version, len(event.payload)) != (version, size):
                unsupported.add((str(provider), h.Id, h.Version, len(event.payload)))
                continue
            fields = dict(zip(names.split(), Struct(layout).unpack_from(event.payload), strict=True))
            events[provider, h.Id].append(dict(qpc=qpc, record=index, pid=h.ProcessId,
                                               tid=h.ThreadId, **fields))
        if unsupported:
            gaps.append("unsupported scheduler or DXGI event layouts")
        return events, dict(trace_sha256=digest, qpc_hz=header.PerfFreq, first_qpc=first,
                            last_qpc=last, boot_filetime=header.BootTime,
                            events_lost=header.EventsLost, buffers_lost=header.BufferLost,
                            unsupported=sorted(unsupported), gaps=gaps)


def phase(path, frame, name, trace):
    if path.stat().st_size > 4 * 1024 * 1024:
        raise ValueError("phase journal exceeds 4 MiB")
    raw = path.read_bytes()
    if not raw.endswith(b"\n"):
        trace["gaps"].append("phase journal ends in a partial record; using complete prefix")
        complete, _, _ = raw.rpartition(b"\n")
    else:
        complete = raw
    trace["journal_sha256"] = sha256(raw).hexdigest()
    rows = []
    for line in complete.decode("ascii").splitlines():
        fields = line.split()
        row = dict(field.split("=", 1) for field in fields)
        if len(fields) != 8 or set(row) != {"qpc", "qpc_hz", "pid", "tid", "frame", "phase", "edge", "hr"}:
            raise ValueError("invalid phase record")
        rows.append(row)
    if not rows or rows[0]["phase"] != "run" or rows[0]["edge"] != "begin":
        raise ValueError("missing run begin")
    ticks = [int(row["qpc"]) for row in rows]
    if ticks != sorted(ticks) or len({(r["pid"], r["tid"], r["qpc_hz"]) for r in rows}) != 1:
        raise ValueError("inconsistent journal clock or process/thread")
    if int(rows[0]["qpc_hz"]) != trace["qpc_hz"] or not trace["first_qpc"] <= ticks[0] <= trace["last_qpc"]:
        raise ValueError("journal clock or run start is outside the trace")
    edges = [row for row in rows if int(row["frame"]) == frame and row["phase"] == name]
    if [row["edge"] for row in edges] not in (["begin"], ["begin", "end"]):
        raise ValueError("missing or ambiguous phase edges")
    begin = int(edges[0]["qpc"])
    end = int(edges[-1]["qpc"]) if len(edges) == 2 else trace["last_qpc"]
    if not begin < end <= trace["last_qpc"]:
        raise ValueError("phase window is empty or outside the trace")
    if len(edges) == 1:
        if edges[0] != rows[-1]:
            raise ValueError("journal continues after an unpaired phase begin")
        trace["gaps"].append("phase has no return marker; window extends to last trace record")
    return begin, end, int(edges[0]["pid"]), int(edges[0]["tid"]), edges


def live_start(starts, stops, tick, field, value):
    changes = [(r["qpc"], kind, r) for kind, rows in enumerate((starts, stops))
               for r in rows if r[field] == value and r["qpc"] <= tick]
    if not changes or any(qpc == tick for qpc, _, _ in changes):
        return None
    changes.sort(key=lambda entry: entry[0])
    live = None
    previous_tick = None
    for qpc, kind, row in changes:
        if qpc == previous_tick:
            return None
        if kind == 0:
            # A handle-only stop cannot identify which overlapping lifetime ended.
            if live is not None:
                return None
            live = row
        else:
            live = None
        previous_tick = qpc
    return live


def correlate(events, trace, begin, end, pid, tid, present):
    def kernel(event):
        return events[DXG, event]

    def inside(row):
        return begin <= row["qpc"] <= end and (row["pid"], row["tid"]) == (pid, tid)

    cpu_end = end
    result = {"cpu_window": dict(begin_qpc=begin, end_qpc=end, pid=pid, tid=tid),
              "packets": []}
    gaps = trace["gaps"]
    if present:
        starts = list(filter(inside, events[DXGI, 42]))
        stops = list(filter(inside, events[DXGI, 43]))
        calls = list(filter(inside, kernel(184)))
        result.update(dxgi_begin=starts, dxgi_end=stops, kernel_present=calls)
        if len(starts) != 1 or len(stops) != 1 or starts[0]["qpc"] >= stops[0]["qpc"]:
            gaps.append("missing or ambiguous DXGI Present span")
            # Keep the journal window for an interrupted call.
        else:
            begin, end = starts[0]["qpc"], stops[0]["qpc"]
        result["blits"] = list(filter(inside, kernel(166)))
    queues_by_key = defaultdict(list)
    for row in kernel(178):
        queues_by_key[row["context"], row["sequence"]].append(row)
    queues = sorted((row for row in kernel(178) if inside(row)), key=lambda row: row["qpc"])
    if not queues:
        gaps.append("no same-thread QueuePacket start in the CPU window")
    for queue in queues:
        tick, handle, seq = (queue[key] for key in ("qpc", "context", "sequence"))
        if tick in (begin, end):
            gaps.append(f"queue record {queue['record']} shares a CPU boundary QPC")
        context = live_start(kernel(30), kernel(31), tick, "context", handle)
        device = (live_start(kernel(27), kernel(28), tick, "device", context["device"])
                  if context else None)
        if (not context or not device or device["owner"] != pid or context["pid"] != pid
                or device["qpc"] >= context["qpc"]):
            gaps.append(f"queue record {queue['record']} lacks a live owned context/device pair")
        thunk_calls = [row for row in result.get("kernel_present", []) if inside(row)
                       and context and context["thunk"] and row["thunk"] == context["thunk"]]
        blit_links = [row for row in result.get("blits", []) if queue["dma"]
                      and queue["dma"] == row["dma"] and row["qpc"] < tick]
        thunk_link = False
        if (len(thunk_calls) == 1 and device and device["owner"] == pid
                and context["pid"] == pid and device["qpc"] < context["qpc"]):
            call_tick = thunk_calls[0]["qpc"]
            call_context = live_start(kernel(30), kernel(31), call_tick, "context", handle)
            call_device = live_start(kernel(27), kernel(28), call_tick, "device", context["device"])
            # A thunk is process-local and may be shared by successive handle lifetimes.
            # Any competing start needs an observed retirement before the call.
            competing = (r for r in kernel(30) if r is not context and r["pid"] == pid
                         and r["thunk"] == context["thunk"] and r["qpc"] <= call_tick)
            thunk_link = (call_context is context and call_device is device and
                          all(any(stop["context"] == other["context"] and
                                  other["qpc"] < stop["qpc"] < call_tick for stop in kernel(31))
                              for other in competing))
        boundary = min((row["qpc"] for rows, field, value in (
            (kernel(30) + kernel(31), "context", handle),
            (kernel(27) + kernel(28), "device", context["device"] if context else 0))
                        for row in rows if row[field] == value and row["qpc"] > tick),
                       default=trace["last_qpc"] + 1)
        def packet_rows(rows):
            return [r for r in rows if tick < r["qpc"] < boundary and
                    (r["context"], r["sequence"]) == (handle, seq)]
        submits = packet_rows(kernel(175)) if handle and seq else []
        interrupts = packet_rows(kernel(177)) if handle and seq else []
        same_key = [r for r in queues_by_key[handle, seq] if r["qpc"] < boundary
                    and (context is None or r["qpc"] >= context["qpc"])]
        completion = None
        if len(submits) == len(interrupts) == len(same_key) == 1:
            submit, irq = submits[0], interrupts[0]
            if (submit["qpc"] < irq["qpc"] and submit["submission_id"] != 0 and
                    submit["submission_id"] == irq["completion_id"] and
                    (not queue["dma"] or not submit["dma"] or queue["dma"] == submit["dma"]) and
                    submit["packet_type"] == irq["packet_type"] == 0 and
                    irq["interrupt"] == 1 and not any(
                        irq[key] for key in ("fault_va", "fault_flags", "fault_process"))):
                completion = irq
        if completion is None:
            gaps.append(f"queue record {queue['record']} has no unique client DMA completion")
        result["packets"].append(dict(queue=queue, context_start=context, device_start=device,
                                      present_thunk_link=thunk_link, blit_dma_links=blit_links, dma_submits=submits,
                                      dma_interrupts=interrupts, completion=completion))
    if present:
        linked = [p for p in result["packets"] if p["queue"]["present"] == 1
                  and p["completion"] and p["present_thunk_link"] and (
                      not result["blits"] or len(p["blit_dma_links"]) == 1)]
        if len(linked) != 1:
            gaps.append("no unique Present-marked completed DMA packet with a Present context link")
        else:
            result["present_packet_record"] = linked[0]["queue"]["record"]
    completions = [p["completion"] for p in result["packets"] if p["completion"]]
    latest = max((irq["qpc"] for irq in completions), default=None)
    result["last_observed_phase_packet_completions"] = [
        irq for irq in completions if irq["qpc"] == latest]
    latest_by_return = max((irq["qpc"] for irq in completions if irq["qpc"] <= cpu_end),
                           default=None)
    result["last_observed_phase_packet_completions_by_cpu_end"] = [
        irq for irq in completions if irq["qpc"] == latest_by_return]
    if len(result["last_observed_phase_packet_completions"]) > 1:
        gaps.append("multiple completions share the final QPC")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("etl", type=Path)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--phases", type=Path, help="journal from the same run and boot as the ETL")
    mode.add_argument("--dxgi-begin", type=int, help="exact raw DXGI start QPC for trace-only replay")
    parser.add_argument("--frame", type=int, default=1)
    parser.add_argument("--phase", default="present")
    args = parser.parse_args()
    report = {}
    try:
        events, trace = decode(args.etl)
        report["trace"] = trace
        if args.phases:
            begin, end, pid, tid, edges = phase(args.phases, args.frame, args.phase, trace)
            report["journal_edges"] = edges
        else:
            start, = [r for r in events[DXGI, 42] if r["qpc"] == args.dxgi_begin]
            begin, pid, tid = (start[key] for key in ("qpc", "pid", "tid"))
            bounds = sorted((r["qpc"], event) for event in (42, 43)
                            for r in events[DXGI, event]
                            if (r["pid"], r["tid"]) == (pid, tid) and r["qpc"] > begin)
            if not bounds or bounds[0][1] != 43 or sum(t == bounds[0][0] for t, _ in bounds) != 1:
                raise ValueError("DXGI start has no unique following stop on the same thread")
            end = bounds[0][0]
            report["trace_only"] = True
        report.update(correlate(events, trace, begin, end, pid, tid,
                                not args.phases or args.phase == "present"))
        if (args.phases and args.phase == "present" and len(edges) == 2
                and len(report["dxgi_end"]) == 1
                and int(edges[-1]["hr"], 16) != report["dxgi_end"][0]["status"]):
            trace["gaps"].append("journal and DXGI return statuses differ")
        report["status"] = "incomplete" if trace["gaps"] else "observed"
    except (ImportError, OSError, ValueError, KeyError, EOFError, StructError) as error:
        report.update(status="incomplete", error=str(error))
    print(json.dumps(report, indent=2))
    return 0 if report["status"] == "observed" else 2


if __name__ == "__main__":
    raise SystemExit(main())
