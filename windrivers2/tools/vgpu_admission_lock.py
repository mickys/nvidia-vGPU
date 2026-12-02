"""Common Edi mutation lock. Provisioning is a separate operator action."""
import contextlib
import fcntl
import json
import os
from pathlib import Path
import stat

# G04's proposed Edi-only partition. A separately reviewed deployment provisions it.
EDI_SLICE = "machine-vgpuwork.slice"
EDI_CGROUP = "/machine.slice/" + EDI_SLICE
LIBVIRT_PARTITION = "/machine/vgpuwork"
C04_TRANSFER = "c04-custody-transfer.json"
C04_TRANSFER_PREPARED = "c04-custody-transfer.prepared.json"
C04_ADMISSION = "c04-369-admission.json"
C04_ADMISSION_PREPARED = "c04-369-admission.prepared.json"
C04_CUSTODY_FENCES = (C04_TRANSFER, C04_TRANSFER_PREPARED, C04_ADMISSION, C04_ADMISSION_PREPARED)



class AdmissionRefused(RuntimeError):
    pass


def private(path, directory=False):
    info = path.lstat()
    kind = stat.S_ISDIR if directory else stat.S_ISREG
    if not kind(info.st_mode) or info.st_uid != 0 or info.st_mode & 0o022:
        raise AdmissionRefused(f"untrusted admission path: {path}")


@contextlib.contextmanager
def common_lock(root):
    directory = Path(root) / ".admission"
    private(directory, directory=True)
    path = directory / "project-admission.lock"
    descriptor = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    try:
        info = os.fstat(descriptor)
        if not stat.S_ISREG(info.st_mode) or info.st_uid != 0 or info.st_mode & 0o022:
            raise AdmissionRefused("untrusted common lock")
        try:
            fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as exc:
            raise AdmissionRefused("project admission is busy") from exc
        yield directory
    finally:
        os.close(descriptor)


@contextlib.contextmanager
def manager_mutation(root, operation=None):
    """Legacy CLI may run only outside an active broker custody epoch."""
    if Path(root).resolve() == Path("/mnt/vgpu"):
        raise AdmissionRefused("canonical direct mutations require the approved broker")
    directory = Path(root) / ".admission"
    if not os.path.lexists(directory):
        yield
        return
    with common_lock(root):
        if any(os.path.lexists(directory / name) for name in (
            "c04-custody.json", *C04_CUSTODY_FENCES, "project-start-uncertain.json", "mutation-uncertain.json", "transport-uncertain.json"
        )):
            raise AdmissionRefused("canonical custody or unresolved mutation blocks manager CLI")
        # Record before dispatch. Timeout, exception and owner loss leave
        # this fence visible to the next manager or broker.
        pending = directory / "mutation-uncertain.json"
        with pending.open("x") as stream:
            json.dump({"source": "canonical-manager", "operation": operation, "pid": os.getpid()}, stream)
            stream.flush()
            os.fsync(stream.fileno())
        fd = os.open(directory, os.O_DIRECTORY)
        try:
            os.fsync(fd)
            yield
            if operation not in {"child/stop", "child/start", "child/reset", "base/build",
                                 "round/open", "round/close", "child/release", "gc"}:
                pending.unlink()
                os.fsync(fd)
        finally:
            os.close(fd)
