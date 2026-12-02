#!/usr/bin/env python3
"""Fixed SSH forced commands for the c04 production authority candidate."""
import os
import re
import sys
import uuid

INSTALL = "/usr/local/libexec/vgpu-c04"
PYTHON = "/usr/bin/python3"
JOURNAL = ["/usr/bin/journalctl", "-k", "-b", "--no-pager", "-o", "json"]
CURSOR = r"[a-z]=[0-9a-f]+(?:;[a-z]=[0-9a-f]+)+"
UUID = "e404aad2-0efe-42e8-ad0b-60e78f5ed3b8"


def command(role, request, scope=None):
    if not isinstance(request, str) or len(request) > 1024:
        raise ValueError("invalid SSH request")
    if role == "mutate" and request == "c04-broker":
        if not isinstance(scope, str) or not re.fullmatch(r"[a-f0-9]{32}", scope):
            raise ValueError("invalid broker scope nonce")
        return ["/usr/bin/systemd-run", "--quiet", "--scope", "--slice=machine-vgpuwork.slice",
                "--unit=vgpu-c04-broker-" + scope, PYTHON, "-IB",
                INSTALL + "/run_broker.py", "G04"]
    if role == "proof" and request == "c04-proof":
        if not isinstance(scope, str) or not re.fullmatch(r"[a-f0-9]{32}", scope):
            raise ValueError("invalid proof scope nonce")
        return ["/usr/bin/systemd-run", "--quiet", "--scope", "--slice=machine-vgpuwork.slice",
                "--unit=vgpu-c04-broker-" + scope, PYTHON, "-IB",
                INSTALL + "/run_broker.py", "G04-proof"]
    if role == "observe":
        if request == "c04 fence":
            return JOURNAL + ["-n", "1"]
        if request == "c04 state":
            return ["/usr/bin/virsh", "-c", "qemu:///system", "domstate", UUID]
        if request == "c04 tpm":
            return ["/usr/bin/systemctl", "show", "--property=LoadState,ActiveState,SubState",
                    "vgpu-round-c04-tpm.service"]
        if request == "c04 resources":
            return ["/usr/bin/awk",
                    '/^MemAvailable:/{a=$2} /^MemTotal:/{t=$2} END{if (!a || !t) exit 1; print a "," t}',
                    "/proc/meminfo"]
        follow = re.fullmatch(r"c04 follow (" + CURSOR + ")", request)
        if follow:
            return ["/usr/bin/timeout", "3600", *JOURNAL, "-f", "-n", "all", "--cursor=" + follow[1]]
        replay = re.fullmatch(r"c04 replay (" + CURSOR + r") (@[0-9]{1,14}\.[0-9]{6})", request)
        if replay:
            return JOURNAL + ["--cursor=" + replay[1], "--until=" + replay[2]]
    raise ValueError("SSH command not allowed for c04 role")


def main():
    if len(sys.argv) != 2 or os.geteuid() != 0:
        raise ValueError("fixed root forced-command role required")
    argv = command(sys.argv[1], os.environ.get("SSH_ORIGINAL_COMMAND", ""), uuid.uuid4().hex)
    os.umask(0o077)
    os.execve(argv[0], argv, {"PATH": "/usr/bin:/bin", "LC_ALL": "C", "HOME": "/root"})


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError) as exc:
        print(f"c04 forced command refused: {exc}", file=sys.stderr)
        sys.exit(2)
