#!/usr/bin/env python3
"""Canonical G04 custody client for the constrained Edi broker."""
import argparse
import contextlib
import fcntl
import json
import os
from pathlib import Path
import select
import signal
import socket
import struct
import time
import stat
import subprocess
import sys
import tempfile

from vgpu_c04_broker import CAP, NONCE, record
from vgpu_admission_lock import AdmissionRefused

WORK = Path("/root/.t3/worktrees/vgpu-drivers/tmp")
LOCK = WORK / "runs/COORD/goal3/slot-c04.lock"
SSH = ["/usr/bin/ssh", "-F", "/dev/null", "-T", "-oBatchMode=yes",
       "-oIdentitiesOnly=yes", "-oIdentityAgent=none", "-oStrictHostKeyChecking=yes",
       "-oUserKnownHostsFile=/etc/vgpu-c04/known_hosts", "-oGlobalKnownHostsFile=/dev/null",
       "-oConnectTimeout=5", "-oServerAliveInterval=3", "-oServerAliveCountMax=2",
       "-i", "/etc/vgpu-c04/g04_key", "root@edi", "c04-broker"]


@contextlib.contextmanager
def custody(lock, pending, attempt):
    # This is the existing canonical lock inode, never a new lock or symlink.
    fd = os.open(lock, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    try:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o022:
            raise AdmissionRefused("untrusted canonical slot lock")
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        record(pending, {"attempt": attempt, "holder": os.getpid()})
        yield
    finally:
        os.close(fd)


@contextlib.contextmanager
def remote_connection(alive, keeper):
    """One SSH channel for one keeper identity. Never reopen on failure."""
    import resource

    def limit():
        resource.setrlimit(resource.RLIMIT_FSIZE, (CAP, CAP))

    with tempfile.TemporaryFile() as errors:
        with subprocess.Popen(SSH, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=errors, preexec_fn=limit, bufsize=0) as proc:
            incoming = bytearray()
            for stream in (proc.stdin, proc.stdout):
                os.set_blocking(stream.fileno(), False)

            def write(value, deadline):
                data = (json.dumps(value, separators=(",", ":")) + "\n").encode()
                if len(data) > CAP:
                    raise AdmissionRefused("oversize broker request")
                while data:
                    remaining = max(0, deadline - time.monotonic())
                    if not select.select([], [proc.stdin], [], remaining)[1]:
                        raise AdmissionRefused("broker send deadline; retain uncertainty")
                    data = data[os.write(proc.stdin.fileno(), data):]

            def read_result(deadline):
                while b"\n" not in incoming:
                    remaining = max(0, deadline - time.monotonic())
                    if not select.select([proc.stdout], [], [], remaining)[0]:
                        raise AdmissionRefused("broker result deadline; retain uncertainty")
                    chunk = os.read(proc.stdout.fileno(), 8192)
                    if not chunk or len(incoming) + len(chunk) > CAP:
                        raise AdmissionRefused("broker disconnected or output cap crossed")
                    incoming.extend(chunk)
                line, rest = incoming.split(b"\n", 1)
                incoming[:] = rest
                if time.monotonic() >= deadline or os.fstat(errors.fileno()).st_size >= CAP:
                    raise AdmissionRefused("broker result crossed deadline or diagnostic cap")
                return json.loads(line)

            def exchange(request):
                deadline = time.monotonic() + 115
                alive()
                write(request, deadline)
                response = read_result(deadline)
                if (type(response) is not dict or set(response) != {"result", "receipt"}
                        or not isinstance(response["receipt"], str) or not NONCE.fullmatch(response["receipt"])):
                    raise AdmissionRefused("unbound broker transport result")
                receipt = response["receipt"]
                alive()
                keeper.consume(response, deadline)
                alive()
                write({"received": receipt}, deadline)
                if read_result(deadline) != {"confirmed": receipt}:
                    raise AdmissionRefused("broker did not confirm exact result receipt")
                alive()
                keeper.reply({"confirmed": receipt})
                return response["result"]

            try:
                yield exchange
            finally:
                proc.stdin.close()
                if proc.poll() is None:
                    proc.kill()
                proc.wait()


class KeeperChannel:
    """Only accept requests from the expected live local keeper process."""

    def __init__(self, channel, keeper):
        self.channel = channel
        self.keeper = keeper
        self.creds = struct.Struct("3i")
        channel.setsockopt(socket.SOL_SOCKET, socket.SO_PASSCRED, 1)
        self.start = self.identity()

    def identity(self):
        stat = (Path("/proc") / str(self.keeper) / "stat").read_text().rsplit(")", 1)[1].split()
        if stat[0] in {"X", "Z"}:
            raise AdmissionRefused("parent keeper exited")
        return stat[19]

    def check(self):
        if self.identity() != self.start:
            raise AdmissionRefused("parent keeper identity changed")

    def idle(self):
        self.check()
        if select.select([self.channel], [], [], 0)[0]:
            raise AdmissionRefused("keeper disconnected or sent a second in-flight request")

    def readline(self, limit):
        data, ancillary, flags, _ = self.channel.recvmsg(limit, socket.CMSG_SPACE(self.creds.size))
        if (not data or flags & (socket.MSG_TRUNC | socket.MSG_CTRUNC)
                or ancillary != [(socket.SOL_SOCKET, socket.SCM_CREDENTIALS,
                                  self.creds.pack(self.keeper, os.getuid(), os.getgid()))]):
            raise AdmissionRefused("keeper channel disconnected or credentials mismatched")
        self.check()
        return data

    def consume(self, response, deadline):
        self.channel.settimeout(max(0.001, deadline - time.monotonic()))
        self.reply(response)
        raw = self.readline(CAP)
        if time.monotonic() >= deadline or json.loads(raw) != {"consumed": response["receipt"]}:
            raise AdmissionRefused("keeper did not consume the exact broker result")

    def reply(self, result):
        self.check()
        data = (json.dumps(result, sort_keys=True) + "\n").encode()
        if len(data) >= CAP:
            raise AdmissionRefused("oversize local keeper result")
        self.channel.sendall(data)


def serve(attempt, stream, transport, publish=print):
    """Use one session for the entire lease. No retries or local cancellation claims."""
    sequence = 0
    epoch = 1
    while True:
        line = stream.readline(CAP + 1)
        if not line or len(line) > CAP or not line.endswith(b"\n"):
            raise AdmissionRefused("keeper lost or malformed request; retain custody")
        command = json.loads(line)
        if (type(command) is not dict or set(command) != {"operation", "epoch", "args"}
                or type(command["operation"]) is not str
                or type(command["epoch"]) is not int or type(command["args"]) is not dict):
            raise AdmissionRefused("invalid local keeper request")
        operation = command["operation"]
        requested = command["epoch"]
        if requested != epoch and not (epoch == 1 and operation == "start" and requested == 2):
            raise AdmissionRefused("invalid local keeper epoch")
        epoch = requested
        if (sequence == 0) != (operation == "claim"):
            raise AdmissionRefused("keeper must claim exactly once before other requests")
        if operation != "inspect":
            sequence += 1
        result = transport(dict(command, attempt=attempt, sequence=sequence))
        if publish is not None:
            publish(result)
        if (operation == "qga" and command["args"].get("execute") == "guest-exec-status"
                and result.get("return", {}).get("exited") is False):
            sequence -= 1
        if operation == "close":
            return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("attempt")
    parser.add_argument("directory", type=Path)
    parser.add_argument("--keeper-fd", type=int, required=True)
    args = parser.parse_args()
    if not NONCE.fullmatch(args.attempt):
        raise AdmissionRefused("invalid attempt id")
    attempt, directory = args.attempt, args.directory.resolve(strict=True)
    info = directory.stat()
    if (not directory.is_dir() or info.st_uid != os.getuid() or info.st_mode & 0o077
            or WORK / "runs/G04" not in directory.parents):
        raise AdmissionRefused("expected an admitted private G04 run")
    if "/vgpuwork.slice/" not in Path("/proc/self/cgroup").read_text():
        raise AdmissionRefused("keeper is outside approved worker cgroup")
    limits = Path("/sys/fs/cgroup/vgpuwork.slice")
    if ((limits / "cpu.max").read_text().split() != ["1100000", "100000"]
            or (limits / "memory.max").read_text().strip() != "62277025792"):
        raise AdmissionRefused("worker budget differs from approved aggregate caps")
    disk = os.statvfs(directory)
    if disk.f_bavail * disk.f_frsize < 100 * 1024**3:
        raise AdmissionRefused("worker disk floor crossed")
    os.umask(0o077)
    os.environ.update(TMPDIR=str(directory), TMP=str(directory), TEMP=str(directory))
    pending = LOCK.with_name("slot-c04-custody.pending")
    def lease_expired(_signal, _frame):
        raise AdmissionRefused("keeper session deadline; retain custody")

    signal.signal(signal.SIGALRM, lease_expired)
    signal.alarm(2700)
    with socket.socket(fileno=args.keeper_fd) as sock:
        keeper = KeeperChannel(sock, os.getppid())
        with custody(LOCK, pending, attempt):
            identity = pending.stat()
            def alive():
                keeper.idle()
                current = pending.lstat()
                if ((current.st_dev, current.st_ino) != (identity.st_dev, identity.st_ino)
                        or json.loads(pending.read_text()) != {"attempt": attempt, "holder": os.getpid()}):
                    raise AdmissionRefused("canonical pending record changed")
            with remote_connection(alive, keeper) as remote:
                serve(attempt, keeper, remote, publish=None)
        # Keep the canonical pending marker until separately reviewed disposition;
        # broker success alone does not grant another owner access.


if __name__ == "__main__":
    try:
        main()
    except (AdmissionRefused, KeyError, ValueError, OSError, subprocess.SubprocessError) as err:
        print(f"c04 custody client: {err}", file=sys.stderr)
        sys.exit(2)
