#!/usr/bin/env python3
"""What processes asked a trace build of the user-mode driver to create.

usage: python3 -I umd_resource_asks.py <out.json> <log dir>...

The directories hold the per-process logs of an OSVGPU_DDI_TRACE=1 build
(<exe>-<pid>.log, see notes/logon-ddi-trace.md). ResAsk, SrvAsk, RtvAsk,
ResFailed and Opened are one line each, because threads of one process write the
same log and interleave: the older one-field-per-line resource records cannot be
put together reliably. Writes every distinct request with how often each process
made it, and prints the totals, refusals and failed calls."""
import collections
import json
import re
import sys
from pathlib import Path

KINDS = {
    "ResAsk": ["dimension", "format", "width", "height", "mips", "array", "samples", "usage",
               "bind", "map", "misc", "primary", "initial", "accepted"],
    "SrvAsk": ["resource format", "view format", "dimension", "first mip", "mip count", "accepted"],
    "RtvAsk": ["resource format", "view format", "dimension", "mip", "accepted"],
    "ResFailed": ["format", "width", "height", "status"],
    "Opened": ["typed format", "storage format", "width", "height", "pitch"],
}
FAILED_CALL = re.compile(
    r"(CreateResource AllocateCb|RenderCb|OpenResource rejected metadata|Resource callback failed|"
    r"(Draw|DrawIndexed|DrawInstanced|DrawIndexedInstanced) submit) 0x[89a-f]")


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    found = {kind: collections.defaultdict(collections.Counter) for kind in KINDS}
    malformed = collections.Counter()
    other = collections.Counter()
    logs = 0
    for directory in sys.argv[2:]:
        for path in sorted(Path(directory).glob("*.log")):
            logs += 1
            process = path.name.rsplit("-", 1)[0].lower()
            for line in path.read_text(errors="replace").splitlines():
                head = line.split(" ", 1)[0]
                if head in KINDS:
                    match = re.fullmatch(head + r"((?: [0-9a-f]{8}){%d}) PID=0x[0-9a-f]{8}"
                                         % len(KINDS[head]), line.strip())
                    if match:
                        key = tuple(int(word, 16) for word in match.group(1).split())
                        found[head][key][process] += 1
                    else:
                        malformed[head] += 1
                    continue
                text = line.split(" PID=")[0]
                # WASSTILLDRAWING answers a DONOTWAIT map and is not a failure.
                if (line.startswith(("Refused size ", "ResourceCalc rejected")) or
                        (line.startswith("SetErrorCb status") and "0x887b0001" not in line) or
                        FAILED_CALL.match(line)):
                    other[(process, text)] += 1
    out = {kind: [{**dict(zip(KINDS[kind], key)), "processes": dict(per)}
                  for key, per in sorted(found[kind].items())] for kind in KINDS}
    out["refusals_and_failures"] = [{"process": p, "line": text, "n": n}
                                    for (p, text), n in sorted(other.items())]
    out["malformed"] = dict(malformed)
    out["logs"] = logs
    Path(sys.argv[1]).write_text(json.dumps(out, indent=1) + "\n")
    for kind, fields in KINDS.items():
        records = sum(sum(per.values()) for per in found[kind].values())
        text = f"{kind}: records={records} distinct={len(found[kind])}"
        if "accepted" in fields:
            refused = sum(sum(per.values()) for key, per in found[kind].items() if not key[-1])
            text += f" refused={refused}"
        print(text)
    print(f"logs={logs} malformed={dict(malformed)}")
    for item in out["refusals_and_failures"]:
        print(f"  {item['process']}: {item['line']} x{item['n']}")


if __name__ == "__main__":
    main()
