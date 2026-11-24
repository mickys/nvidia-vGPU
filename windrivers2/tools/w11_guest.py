#!/usr/bin/env python3
r"""QGA helper for the windrivers Windows pool guests on host `edi`.

Subcommands:
  identity <domain> <domain-uuid> <mdev-uuid>  verify live attachment and print disk chain
  push <domain> <local-dir>              copy staged media or flat files to C:\ProgramData\osvgpu
  pull <domain> <remote-file> <local-file> copy one file from the guest via QGA
  install <domain> [matched-dir]         verify matched media, then run the installer
  device-id <domain>                     print the vGPU PnP instance ID
  restart-device <domain>                pnputil /restart-device on the vGPU
  exec <domain> <path> [args...]         run a guest command, print exit code + output
  exec-status <domain> <pid>              resume waiting for a guest command
  console-ready <domain>                 check that Explorer and DWM are in the active console session
  traces <domain>                        reg query the osvgpu-wddm Parameters trace values

Commands that run a guest process propagate its exit status. Install status 3
means the PnP update succeeded and Windows requires a restart.
A guest process can outlive the local wait. Use exec-status with its QGA PID
to collect the result on the same guest boot without launching it again.

Every host round trip goes through `ssh edi virsh qemu-agent-command` with a
timeout; all JSON is built with json.dumps (never hand-escaped).
"""
import base64
import json
from pathlib import Path
import shlex
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

from check_wddm_media import MANIFEST, check_media, required_files, verify_manifest

HOST = "edi"
POWERSHELL = r"C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe"
REMOTE_DIR = r"C:\ProgramData\osvgpu"
TRACE_KEY = r"HKLM\SYSTEM\CurrentControlSet\Services\osvgpu-wddm\Parameters"
VGPU_INSTANCE_PREFIX = "PCI\\VEN_10DE&DEV_26B1&SUBSYS_170E10DE&"


def virsh(args, timeout=45):
    remote_command = shlex.join(["timeout", str(timeout), "virsh", *args])
    cmd = ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10", HOST, remote_command]
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout + 20)
    if proc.returncode != 0:
        raise RuntimeError(f"virsh {args[0]} failed: {proc.stderr.strip()[:400]}")
    return proc.stdout


def qga(domain, name, args, timeout=45):
    payload = json.dumps({"execute": name, "arguments": args})
    reply = virsh(["qemu-agent-command", "--domain", domain,
                   "--timeout", str(max(1, timeout - 5)), "--cmd", payload], timeout)
    try:
        resp = json.loads(reply)
    except json.JSONDecodeError:
        raise RuntimeError(f"non-JSON QGA reply: {reply[:400]}")
    if "error" in resp:
        raise RuntimeError(f"QGA error: {resp['error']}")
    return resp.get("return", {})


def guest_exec(domain, path, arg, timeout=120):
    ret = qga(domain, "guest-exec",
              {"path": path, "arg": arg, "capture-output": True})
    return wait_guest_exec(domain, ret["pid"], timeout)


def wait_guest_exec(domain, pid, timeout=180):
    deadline = time.monotonic() + timeout
    resume = shlex.join([sys.executable, str(Path(__file__).resolve()),
                         "exec-status", domain, str(pid)])
    while time.monotonic() < deadline:
        try:
            st = qga(domain, "guest-exec-status", {"pid": pid})
        except (RuntimeError, subprocess.TimeoutExpired) as error:
            raise RuntimeError(
                f"Could not read guest-exec pid {pid}: {error}. "
                f"To resume on the same guest boot, run {resume}."
            ) from error
        if st.get("exited"):
            out = base64.b64decode(st.get("out-data", "")).decode("utf-8", "replace")
            err = base64.b64decode(st.get("err-data", "")).decode("utf-8", "replace")
            for key, stream in (("out-truncated", "stdout"),
                                ("err-truncated", "stderr")):
                if st.get(key):
                    print(f"QGA truncated guest-exec pid {pid} {stream}",
                          file=sys.stderr)
            return st.get("exitcode"), out, err
        time.sleep(2)
    raise RuntimeError(
        f"guest-exec pid {pid} did not exit within {timeout}s. "
        f"To resume on the same guest boot, run {resume}."
    )


def push_file(domain, local_path, remote_path):
    data = open(local_path, "rb").read()
    handle = qga(domain, "guest-file-open", {"path": remote_path, "mode": "wb"})
    if isinstance(handle, dict):
        handle = handle["handle"]
    try:
        for off in range(0, len(data), 32768):
            source = data[off:off + 32768]
            chunk = base64.b64encode(source).decode()
            result = qga(domain, "guest-file-write", {"handle": handle, "buf-b64": chunk})
            if result.get("count") != len(source):
                raise RuntimeError(f"short guest file write at offset {off}: {remote_path}")
    finally:
        qga(domain, "guest-file-close", {"handle": handle})
    return len(data)


def pull_file(domain, remote_path, local_path):
    import os
    parent = os.path.dirname(os.path.abspath(local_path))
    os.makedirs(parent, exist_ok=True)
    handle = qga(domain, "guest-file-open", {"path": remote_path, "mode": "rb"})
    if isinstance(handle, dict):
        handle = handle["handle"]
    total = 0
    try:
        with open(local_path, "wb") as output:
            while True:
                result = qga(domain, "guest-file-read",
                             {"handle": handle, "count": 32768})
                chunk = base64.b64decode(result.get("buf-b64", ""))
                output.write(chunk)
                total += len(chunk)
                if result.get("eof"):
                    break
                if not chunk:
                    raise RuntimeError("guest-file-read made no progress before EOF")
    finally:
        qga(domain, "guest-file-close", {"handle": handle})
    return total


def cmd_push(domain, local_dir):
    directory = Path(local_dir)
    inf = directory / "osvgpu-wddm.inf"
    hashes = {}
    matched = any(path.name.lower() in (MANIFEST.lower(), "wow64")
                  for path in directory.iterdir())
    if matched and (not inf.is_file() or inf.is_symlink()):
        raise RuntimeError(f"{inf}: matched media requires a regular osvgpu-wddm.inf")
    if inf.is_file():
        try:
            required = required_files(inf)
            if matched or any("/" in name for name in required):
                hashes = verify_manifest(inf, required)
            else:
                check_media(inf)
        except (OSError, ValueError) as error:
            raise RuntimeError(f"{inf}: {error}") from error
    files = sorted(hashes) if hashes else sorted(
        path.name for path in directory.iterdir() if path.is_file()
    )

    folders = [REMOTE_DIR]
    if any(name.startswith("wow64/") for name in hashes):
        folders.append(REMOTE_DIR + r"\wow64")
    paths = ", ".join(f"'{path}'" for path in folders)
    rc, _, err = guest_exec(domain, POWERSHELL, [
        "-NoProfile", "-NonInteractive", "-Command",
        f"$ErrorActionPreference = 'Stop'; New-Item -ItemType Directory -Force -Path {paths} | Out-Null",
    ])
    if rc != 0:
        raise RuntimeError(f"guest staging directory creation failed rc={rc}: {err}")
    for name in files:
        remote = REMOTE_DIR + "\\" + name.replace("/", "\\")
        n = push_file(domain, directory / name, remote)
        print(f"pushed {name} ({n} bytes)")
    if hashes:
        verify_received_media(domain, hashes)


def verify_received_media(domain, hashes):
    expected = json.dumps(hashes)
    script = (
        "$ErrorActionPreference = 'Stop'; "
        f"$expected = '{expected}' | ConvertFrom-Json; "
        "foreach ($member in $expected.PSObject.Properties) { "
        f"$path = Join-Path '{REMOTE_DIR}' ($member.Name.Replace('/', '\\')); "
        "if ((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $member.Value) "
        "{ throw \"SHA-256 mismatch: $path\" } }"
    )
    rc, _, err = guest_exec(domain, POWERSHELL, ["-NoProfile", "-NonInteractive", "-Command", script])
    if rc != 0:
        raise RuntimeError(f"guest staging verification failed rc={rc}: {err}")



def cmd_install(domain, matched_dir=None):
    if matched_dir is not None:
        inf = Path(matched_dir) / "osvgpu-wddm.inf"
        hashes = verify_manifest(inf, required_files(inf))
        if "osvgpu-install-wddm.exe" not in hashes:
            raise ValueError("matched media must include the pinned installer")
        verify_received_media(domain, hashes)
    rc, out, err = guest_exec(domain, REMOTE_DIR + "\\osvgpu-install-wddm.exe",
                              [REMOTE_DIR + "\\osvgpu-wddm.inf"], timeout=180)
    return report_exec((rc, out, err))


def find_device(domain):
    rc, out, err = guest_exec(
        domain, "C:\\Windows\\System32\\pnputil.exe",
        ["/enum-devices", "/connected", "/deviceids"], timeout=60)
    if rc != 0:
        raise RuntimeError(f"pnputil failed rc={rc}: {err}")
    instances = set()
    for line in out.splitlines():
        instance = line.partition(":")[2].strip()
        if instance.upper().startswith(VGPU_INSTANCE_PREFIX) and instance.count("\\") == 2:
            instances.add(instance.upper())
    if len(instances) > 1:
        raise RuntimeError("multiple connected OSVGPU devices: " + ", ".join(sorted(instances)))
    return next(iter(instances), None), out


def cmd_device_id(domain):
    instance, out = find_device(domain)
    print(instance if instance else "NOT FOUND")
    if not instance:
        print(out)


def cmd_restart_device(domain):
    instance, _ = find_device(domain)
    if not instance:
        print("device NOT FOUND; cannot restart")
        sys.exit(1)
    rc, out, err = guest_exec(domain, "C:\\Windows\\System32\\pnputil.exe",
                              ["/restart-device", instance], timeout=120)
    print(f"instance={instance}\nexitcode={rc}\nstdout:\n{out}\nstderr:\n{err}")
    return rc if rc is not None else 1


def cmd_traces(domain):
    rc, out, err = guest_exec(
        domain, "C:\\Windows\\System32\\reg.exe",
        ["query", TRACE_KEY], timeout=60)
    print(f"exitcode={rc}\n{out}\n{err}")
    return rc if rc is not None else 1


def cmd_exec(domain, path, *arg):
    return report_exec(guest_exec(domain, path, list(arg), timeout=180))


def cmd_exec_status(domain, pid):
    return report_exec(wait_guest_exec(domain, int(pid)))


def cmd_console_ready(domain):
    script = r'''
$ErrorActionPreference = 'Stop'
Add-Type -Name Console -Namespace Osvgpu -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("kernel32.dll")]
public static extern uint WTSGetActiveConsoleSessionId();
'@
$session = [Osvgpu.Console]::WTSGetActiveConsoleSessionId()
$desktop = @(Get-Process -Name explorer,dwm -ErrorAction SilentlyContinue |
    Where-Object { $_.SessionId -eq $session })
$ready = ($session -ne [uint32]::MaxValue) -and
    ($desktop.ProcessName -contains 'explorer') -and ($desktop.ProcessName -contains 'dwm')
[pscustomobject]@{ SessionId = $session; ExplorerAndDwmReady = $ready } | ConvertTo-Json -Compress
if (-not $ready) { exit 2 }
exit 0
'''
    return report_exec(guest_exec(domain,
        r"C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe",
        ["-NoProfile", "-NonInteractive", "-Command", script], timeout=30))


def report_exec(result):
    rc, out, err = result
    print(f"exitcode={rc}\nstdout:\n{out}\nstderr:\n{err}")
    return rc if rc is not None else 1


def cmd_pull(domain, remote_path, local_path):
    print(f"pulled {remote_path} ({pull_file(domain, remote_path, local_path)} bytes) to {local_path}")


def cmd_identity(domain, expected_uuid, expected_mdev):
    root = ET.fromstring(virsh(["dumpxml", "--domain", domain]))
    uuid = root.findtext("uuid", default="")
    if not root.get("id") or uuid.lower() != expected_uuid.lower():
        raise RuntimeError(f"expected active domain {expected_uuid}, got {uuid} id={root.get('id')}")
    addresses = root.findall("./devices/hostdev[@type='mdev']/source/address")
    mdevs = [entry.get("uuid", "").lower() for entry in addresses]
    if mdevs != [expected_mdev.lower()]:
        raise RuntimeError(f"expected one mdev {expected_mdev}, got {mdevs}")
    disks = {}
    for disk in root.findall("./devices/disk[@device='disk']"):
        chain = []
        level = disk
        while level is not None:
            source = level.find("source")
            if source is not None:
                chain.append(source.attrib)
            level = level.find("backingStore")
        disks[disk.find("target").get("dev")] = chain
    print(json.dumps({"domain": root.findtext("name"), "uuid": uuid, "mdev": mdevs[0],
                      "disks": disks, "nvram": root.findtext("./os/nvram")}, indent=2))


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(2)
    cmd, domain = sys.argv[1], sys.argv[2]
    status = {"identity": lambda: cmd_identity(domain, sys.argv[3], sys.argv[4]),
     "push": lambda: cmd_push(domain, sys.argv[3]),
     "install": lambda: cmd_install(domain, *sys.argv[3:]),
     "device-id": lambda: cmd_device_id(domain),
     "restart-device": lambda: cmd_restart_device(domain),
     "traces": lambda: cmd_traces(domain),
     "pull": lambda: cmd_pull(domain, sys.argv[3], sys.argv[4]),
     "exec-status": lambda: cmd_exec_status(domain, sys.argv[3]),
     "console-ready": lambda: cmd_console_ready(domain),
     "exec": lambda: cmd_exec(domain, sys.argv[3], *sys.argv[4:])}[cmd]()
    return status if status is None or 0 <= status <= 255 else 1


if __name__ == "__main__":
    sys.exit(main())
