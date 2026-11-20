#!/usr/bin/env python3
"""Run the desktop paint diagnostic on the current desktop and retain its evidence."""

import argparse
import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile

from recover_desktop_paint import recover_frames


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("evidence_dir", type=Path, help="parent for a fresh run directory")
    parser.add_argument("--display", default=r"\\.\DISPLAY1", help="GDI display name")
    parser.add_argument("--budget-ms", type=int, default=5000)
    parser.add_argument("--watchdog-seconds", type=float, default=15)
    parser.usage = "%(prog)s [options] evidence_dir -- probe_command [args ...]"
    argv = sys.argv[1:]
    separator = argv.index("--") if "--" in argv else len(argv)
    args = parser.parse_args(argv[:separator])
    probe_command = argv[separator + 1:]
    if not probe_command:
        parser.error("a probe command following -- is required")
    if not math.isfinite(args.watchdog_seconds) or args.watchdog_seconds <= 0:
        parser.error("watchdog duration must be finite and positive")

    args.evidence_dir.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix="desktop-paint-", dir=args.evidence_dir.resolve()))
    result = run / "result.frames"
    command = [*probe_command, args.display, str(args.budget_ms), str(result)]
    status = {
        "process_status": None,
        "watchdog_expired": False,
        "interrupted": False,
        "launch_error": None,
        "frames": [],
        "tail": None,
        "read_error": None,
    }
    with (run / "stdout.log").open("wb") as stdout, (run / "stderr.log").open("wb") as stderr:
        try:
            probe = subprocess.Popen(command, stdout=stdout, stderr=stderr)
        except OSError as exc:
            status["launch_error"] = str(exc)
        else:
            try:
                probe.wait(timeout=args.watchdog_seconds)
            except subprocess.TimeoutExpired:
                status["watchdog_expired"] = True
            except KeyboardInterrupt:
                status["interrupted"] = True
            finally:
                if probe.returncode is None:
                    probe.kill()
                status["process_status"] = probe.wait()

    # The probe creates this file exclusively. Leave its bytes as written, even
    # when empty or torn, and recover only after the writer has been reaped.
    try:
        with result.open("rb") as source:
            status["frames"], status["tail"] = recover_frames(source)
    except OSError as exc:
        status["read_error"] = str(exc)
    (run / "report.json").write_text(json.dumps(status, indent=2) + "\n", encoding="utf-8")
    print(run)

    if status["watchdog_expired"]:
        return 124
    if status["interrupted"]:
        return 130
    process_status = status["process_status"]
    if process_status:
        return process_status if process_status > 0 else 128 - process_status
    return int(process_status is None or status["read_error"] is not None
               or status["tail"] != "clean")


if __name__ == "__main__":
    raise SystemExit(main())
