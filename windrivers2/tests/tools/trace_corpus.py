#!/usr/bin/env python3
"""Import complete KMT sequences and run their nvumd-discover fixtures."""
import argparse
import gzip
import json
from pathlib import Path
import re
import shlex
import subprocess
import sys

from trace2replay import emit, read_calls


def add(evidence, corpus):
    trace = evidence / "trace.log"
    if not trace.exists():
        traces = list(evidence.glob("run-*/trace.log"))
        if len(traces) != 1:
            raise ValueError("specify an evidence directory containing exactly one trace.log")
        trace, = traces
    calls = read_calls(trace.parent)
    corpus.mkdir(parents=True, exist_ok=True)
    name = trace.parent.parent.name + "-" + trace.parent.name
    fixture = emit(trace.parent, calls)
    (corpus / (name + ".inc.gz")).write_bytes(gzip.compress(fixture.encode(), mtime=0))
    print(f"{name}: {len(calls)} calls")


def run(corpus, build, make, runner):
    cases = sorted(corpus.glob("*.inc.gz"))
    if not cases:
        raise ValueError(f"no fixtures in {corpus}")
    logs = build / "trace-corpus"
    logs.mkdir(parents=True, exist_ok=True)
    binary = build / "test_wddm_virtual_trace_replay.exe"
    failed = False
    for case in cases:
        name = case.name.removesuffix(".inc.gz")
        data = gzip.decompress(case.read_bytes())
        count = len(re.findall(rb'^    \{\d+, "', data, re.M))
        matched = mismatched = unavailable = 0
        override_file = corpus / (name + ".expected.json")
        overrides = json.loads(override_file.read_text()) if override_file.exists() else {}
        if count:
            fixture = logs / (name + ".inc")
            fixture.write_bytes(data)
            with (logs / (name + ".build.log")).open("w") as log:
                subprocess.run([*shlex.split(make), str(binary), f"BUILD={build}",
                                f"TRACE_FIXTURE={fixture}"], stdout=log,
                               stderr=subprocess.STDOUT, check=True)
            result = subprocess.run([*shlex.split(runner), str(binary)], stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, text=True, errors="replace")
            (logs / (name + ".log")).write_text(result.stdout)
            rows = re.findall(r"^#(\d+) (\w+) guest=(0x\w+) replay=(\S+)(?: source=(\S+))?", result.stdout, re.M)
            if len(rows) != count or "trace replay:" not in result.stdout or result.returncode not in (0, 1, 2):
                raise ValueError(f"{name}: incomplete replay, see {logs / (name + '.log')}")
            for number, _, guest, status, source in rows:
                if status == "unavailable" or source == "recorded-Windows":
                    unavailable += 1
                    continue
                expected = overrides.pop(number, guest)
                if int(expected, 0) == int(status, 0):
                    matched += 1
                else:
                    mismatched += 1
        if overrides:
            raise ValueError(f"{name}: unused expectations {sorted(overrides)}")
        print(f"{name} calls={count} matched={matched} mismatched={mismatched} unreplayable={unavailable}", flush=True)
        failed |= bool(mismatched)
    return int(failed)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    importer = commands.add_parser("add")
    importer.add_argument("evidence", type=Path)
    importer.add_argument("corpus", nargs="?", type=Path, default=Path(__file__).resolve().parents[1] / "trace-corpus")
    replay = commands.add_parser("run")
    replay.add_argument("corpus", type=Path)
    replay.add_argument("build", type=Path)
    replay.add_argument("make")
    replay.add_argument("runner")
    args = parser.parse_args()
    try:
        if args.action == "add":
            add(args.evidence, args.corpus)
        else:
            sys.exit(run(args.corpus, args.build, args.make, args.runner))
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        parser.exit(1, f"trace corpus: {error}\n")
