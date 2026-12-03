#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Create, track and remove vGPU round resources on the host.

Every file lives under one root (default /mnt/vgpu, on the host NVMe). Every
resource is written to an append-only ledger before it is created and after it
is removed, so `audit` can name anything left behind. Removal only ever acts
on exact paths recorded in the ledger. See windrivers2/notes/vgpu-rounds-spec.md.

Python 3.9 compatible (the host runs 3.9), standard library only.
"""

from __future__ import annotations

import argparse
import base64
import contextlib
import fcntl
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

from vgpu_admission_lock import AdmissionRefused, EDI_SLICE, LIBVIRT_PARTITION, manager_mutation

DEFAULT_ROOT = "/mnt/vgpu"
PREFIX = "vgpu-round-"
CONTROL = {"ledger.jsonl", "ledger.jsonl.1", "ledger.lock", "config.json", "bases", "slots", "evidence", "dumps", ".admission"}
LIVE_OPS = {"created", "published"}
GIB = 1 << 30
QEMU_LOG_DIR = "/var/log/libvirt/qemu"
# `virsh domstate` for a domain whose guest is executing ("idle" is libvirt's
# blocked state). Any other answer while waiting for the agent ends the wait.
ALIVE = ("running", "idle")
START_STATE_TIMEOUT_S = 10
START_SHUTDOWN_GRACE_S = 30
# Exit status of `vgpu-rounds` when a started domain shut down or reset itself
# before the guest agent answered (card #394). See `main` and the help epilog.
EXIT_DOMAIN_ENDED = 3

DEFAULT_CONFIG = {
    "mdev_parent": "0000:0e:00.0",
    "mdev_type": "nvidia-945",
    # Slot mdevs reuse the 6Q instances the retired W11 guests held.
    "slots": {
        "c01": {"mdev": "8de4b9d9-50d8-413d-82e6-1562d3f03743", "mac": "52:54:00:88:d4:01", "vnc": 5961},
        "c02": {"mdev": "d09191a1-9f2a-4b1e-aa85-1eb870637d73", "mac": "52:54:00:88:d4:02", "vnc": 5962},
        "c03": {"mdev": "c8db2323-c8d4-41c7-9995-c81c73ac0b44", "mac": "52:54:00:88:d4:03", "vnc": 5963},
        "c04": {"mdev": "6f73ca47-45cd-4d06-ba4c-318e9c42bacc", "mac": "52:54:00:88:d4:04", "vnc": 5964},
    },
    "builder": {"borrow": "c01", "mac": "52:54:00:88:d4:00", "vnc": 5960},
    "memory_mib": 8192,
    "vcpus": 4,
    "bridge": "br2",
    "vnc_listen": "192.168.88.3",
    "emulator": "/opt/qemu-11.1.2/bin/qemu-system-x86_64",
    "loader": "/opt/qemu-11.1.2/share/qemu/edk2-x86_64-secure-code.fd",
    "nvram_template": "/opt/qemu-11.1.2/share/qemu/edk2-i386-vars.fd",
    "swtpm_root": "/mnt/ssd4tb1/machines/testing/Windows-11-grid/tpm-runtime",
    "budget_gib": 200,
    "min_free_gib": 100,
    "base_reserve_gib": 40,
    "overlay_reserve_gib": 8,
    "work_disk_gib": 20,
    "evidence_cap_mib": 50,
    "evidence_rounds": 10,
    "keep_bases": 2,
    "shutdown_timeout_s": 300,
    "agent_timeout_s": 900,
}


class Refused(Exception):
    """The operation would break a rule; nothing was changed."""


class StartFailed(RuntimeError):
    """A domain start did not reach the guest agent. The domain and its TPM
    unit have already been brought to the end the message names."""

    def __init__(self, summary, tail=()):
        self.summary = summary
        self.tail = list(tail)
        super().__init__(summary + ("; QEMU log tail:\n  " + "\n  ".join(self.tail) if self.tail else ""))


class DomainEnded(StartFailed):
    """The domain shut down by itself (`shut off (shutdown)`: a guest reset or
    shutdown, which <on_reboot>destroy</on_reboot> turns into the end of QEMU)
    before the guest agent answered. The TPM unit is stopped and the domain is
    shut off, so the same start can be run again."""


# --------------------------------------------------------------------------- host access

class Host:
    """All side effects outside the root go through here so tests can stub them."""

    def run(self, argv, check=True, timeout=600):
        p = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=timeout)
        if check and p.returncode != 0:
            raise RuntimeError(f"{argv[0]} failed ({p.returncode}): {p.stderr.strip()[-500:]}")
        return p

    def sleep(self, seconds):
        time.sleep(seconds)

    def monotonic(self):
        return time.monotonic()

    def exists(self, path):
        return os.path.exists(path)

    def free_bytes(self, path):
        st = os.statvfs(path)
        return st.f_bavail * st.f_frsize

    def processes(self):
        """Command lines of running processes."""
        out = []
        for p in Path("/proc").iterdir():
            if p.name.isdigit():
                try:
                    out.append((p / "cmdline").read_bytes().replace(b"\0", b" ").decode(errors="replace"))
                except OSError:
                    pass
        return out

    # libvirt / qemu helpers built on run()
    def domains(self):
        names = self.run(["virsh", "list", "--all", "--name"]).stdout.split()
        return {n: self.domstate(n) for n in names}

    def domstate(self, name, timeout=600):
        p = self.run(["virsh", "domstate", name], check=False, timeout=timeout)
        return p.stdout.strip() if p.returncode == 0 else None

    def domstate_reason(self, name):
        """`virsh domstate --reason`, e.g. "shut off (shutdown)"; None if virsh fails."""
        try:
            p = self.run(["virsh", "domstate", name, "--reason"], check=False, timeout=START_STATE_TIMEOUT_S)
        except subprocess.TimeoutExpired:
            return None
        return p.stdout.strip() if p.returncode == 0 else None

    def qemu_log_tail(self, name, lines=12):
        """The last lines of libvirt's per-domain QEMU log for the latest start."""
        try:
            text = (Path(QEMU_LOG_DIR) / f"{name}.log").read_text(errors="replace").splitlines()
        except OSError as error:
            return [f"(QEMU log unreadable: {error})"]
        starts = [i for i, line in enumerate(text) if "starting up libvirt" in line]
        return [line[:300] for line in text[starts[-1] if starts else 0:][-lines:]]

    def domain_mdevs(self, name):
        xml = self.run(["virsh", "dumpxml", name], check=False).stdout
        return set(re.findall(r"<address uuid='([0-9a-f-]+)'", xml))

    def backing_file(self, image):
        p = self.run(["qemu-img", "info", "-U", "--output=json", image], check=False)
        if p.returncode != 0:
            return None
        return json.loads(p.stdout).get("full-backing-filename") or json.loads(p.stdout).get("backing-filename")

    def unit_active(self, unit):
        return self.run(["systemctl", "is-active", "--quiet", unit], check=False).returncode == 0

    def agent(self, domain, command, arguments=None, timeout=30):
        req = {"execute": command}
        if arguments is not None:
            req["arguments"] = arguments
        p = self.run(["virsh", "qemu-agent-command", domain, "--timeout", str(timeout), json.dumps(req)],
                     check=False, timeout=timeout if command == "guest-ping" else timeout + 30)
        if p.returncode != 0:
            return None
        return json.loads(p.stdout).get("return")


# --------------------------------------------------------------------------- ledger

class Ledger:
    def __init__(self, root: Path):
        self.root = root
        self.path = root / "ledger.jsonl"

    @contextlib.contextmanager
    def lock(self):
        with open(self.root / "ledger.lock", "a") as fh:
            fcntl.flock(fh, fcntl.LOCK_EX)
            try:
                yield
            finally:
                fcntl.flock(fh, fcntl.LOCK_UN)

    def events(self):
        if not self.path.exists():
            return []
        out = []
        for line in self.path.read_text().splitlines():
            line = line.strip()
            if not line:
                continue
            ev = json.loads(line)
            if ev.get("op") == "snapshot":
                out = list(ev["events"])
            else:
                out.append(ev)
        return out

    def append(self, op, kind, rid, **fields):
        evs = self.events()
        seq = (max((e.get("seq", 0) for e in evs), default=0)) + 1
        ev = {"seq": seq, "ts": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()), "op": op, "kind": kind, "id": rid}
        ev.update(fields)
        with open(self.path, "a") as fh:
            fh.write(json.dumps(ev, sort_keys=True) + "\n")
            fh.flush()
            os.fsync(fh.fileno())
        return ev

    def state(self):
        """Latest event per id, with fields merged forward from earlier events."""
        cur = {}
        for ev in self.events():
            merged = dict(cur.get(ev["id"], {}))
            merged.update(ev)
            cur[ev["id"]] = merged
        return cur

    def live(self, kind=None):
        return {k: v for k, v in self.state().items()
                if v["op"] in LIVE_OPS and (kind is None or v["kind"] == kind)}

    def compact(self):
        state = [v for v in self.state().values() if v["op"] != "removed" and (v["op"] != "failed" or v.get("keep"))]
        snap = {"op": "snapshot", "ts": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                "seq": max((e.get("seq", 0) for e in self.events()), default=0), "events": state}
        old = self.root / "ledger.jsonl.1"
        if old.exists():
            old.unlink()
        self.path.rename(old)
        self.path.write_text(json.dumps(snap, sort_keys=True) + "\n")


# --------------------------------------------------------------------------- helpers

def pending_build(entry):
    return entry["kind"] == "build" and (
        entry["op"] in ("intent", "created", "removing")
        or (entry["op"] == "failed" and entry.get("keep"))
    )


def paths_of(entry):
    ps = list(entry.get("paths") or [])
    if entry.get("path"):
        ps.insert(0, entry["path"])
    return ps


def remove_exact(path: Path, root: Path):
    """Remove one ledgered path. Refuses anything outside the root or the root itself."""
    path = Path(path)
    if not path.is_absolute() or root not in path.parents:
        raise Refused(f"refusing to remove {path}: not strictly inside {root}")
    if path.is_symlink() or path.is_file():
        path.unlink()
    elif path.is_dir():
        shutil.rmtree(path)


def tree_size(path: Path):
    total = 0
    for dirpath, _dirs, files in os.walk(path):
        for f in files:
            try:
                total += os.lstat(os.path.join(dirpath, f)).st_blocks * 512
            except OSError:
                pass
    return total


def next_id(prefix, existing):
    nums = [int(x[len(prefix):]) for x in existing if re.fullmatch(prefix + r"\d{4}", x)]
    return f"{prefix}{(max(nums) + 1) if nums else 1:04d}"


# What VNC shows. "vga": an emulated VGA card beside the vGPU, whose own display
# is off. "ramfb": no emulated card; the vGPU's display is on, with a boot
# framebuffer (ramfb) that firmware and a guest without the driver draw into.
DISPLAYS = ("vga", "ramfb")


# Hyper-V enlightenments for the Windows guests (card #80): the reference time
# page and synthetic timers, the virtual APIC assist, enlightened spinlocks, IPIs
# and TLB flushes. They add CPUID bits, synthetic MSRs and a clock, with no device
# or PCI address change; base b0004, installed without them, booted unchanged with
# them. synic needs vpindex; stimer needs synic
# and the hypervclock timer; tlbflush and ipi need vpindex.
HYPERV = """
    <hyperv>
      <relaxed state='on'/>
      <vapic state='on'/>
      <spinlocks state='on' retries='8191'/>
      <vpindex state='on'/>
      <runtime state='on'/>
      <synic state='on'/>
      <stimer state='on'/>
      <reset state='on'/>
      <frequencies state='on'/>
      <tlbflush state='on'/>
      <ipi state='on'/>
    </hyperv>
    """


def domain_xml(cfg, name, slot_dir: Path, mdev, mac, vnc, media=None, uuid=None, work=None,
               display="vga", managed_partition=False):
    """Slot hardware. The PCI and drive addresses are pinned to the layout the
    base was installed on; any change makes Windows reinstall devices (and our
    driver) on every fresh overlay."""
    if display not in DISPLAYS:
        raise ValueError(f"unknown display {display}")
    if display == "ramfb":
        video = """    <video>
      <model type='none'/>
    </video>"""
        mdev_display = "display='on' ramfb='on'"
    else:
        video = """    <video>
      <model type='vga' vram='16384' heads='1' primary='yes'/>
      <address type='pci' domain='0x0000' bus='0x00' slot='0x01' function='0x0'/>
    </video>"""
        mdev_display = "display='off'"
    source = f"\n      <source file='{media}'/>" if media else ""
    ident = f"\n  <uuid>{uuid}</uuid>" if uuid else ""
    resource = ""
    if managed_partition and name in {f"{PREFIX}c0{i}" for i in range(1, 5)}:
        resource = f"\n  <resource><partition>{LIBVIRT_PARTITION}</partition></resource>"
    workdisk = ""
    if work:
        workdisk = f"""
    <disk type='file' device='disk'>
      <driver name='qemu' type='qcow2' discard='unmap' detect_zeroes='unmap'/>
      <source file='{work}'/>
      <target dev='sdc' bus='sata'/>
      <serial>VGPUWORK</serial>
      <address type='drive' controller='0' bus='0' target='0' unit='2'/>
    </disk>"""
    ports = "".join(f"""
    <controller type='pci' index='{i}' model='pcie-root-port'>
      <address type='pci' domain='0x0000' bus='0x00' slot='0x02' function='0x{i - 1}'{" multifunction='on'" if i == 1 else ""}/>
    </controller>""" for i in range(1, 6))
    return f"""<domain type='kvm' xmlns:qemu='http://libvirt.org/schemas/domain/qemu/1.0'>
  <name>{name}</name>{ident}{resource}
  <memory unit='MiB'>{cfg['memory_mib']}</memory>
  <currentMemory unit='MiB'>{cfg['memory_mib']}</currentMemory>
  <vcpu placement='static'>{cfg['vcpus']}</vcpu>
  <os>
    <type arch='x86_64' machine='pc-q35-11.1'>hvm</type>
    <loader readonly='yes' secure='yes' type='pflash'>{cfg['loader']}</loader>
    <nvram template='{cfg['nvram_template']}'>{slot_dir}/nvram.fd</nvram>
  </os>
  <features><acpi/><apic/>{HYPERV}<smm state='on'/></features>
  <cpu mode='host-passthrough' check='none' migratable='off'>
    <topology sockets='1' dies='1' cores='{cfg['vcpus']}' threads='1'/>
  </cpu>
  <clock offset='localtime'>
    <timer name='hypervclock' present='yes'/>
  </clock>
  <on_poweroff>destroy</on_poweroff>
  <on_reboot>destroy</on_reboot>
  <on_crash>destroy</on_crash>
  <!-- The WDDM driver does not survive guest sleep (card #160): ACPI offers no S3 or S4. -->
  <pm><suspend-to-mem enabled='no'/><suspend-to-disk enabled='no'/></pm>
  <devices>
    <emulator>{cfg['emulator']}</emulator>
    <disk type='file' device='disk'>
      <driver name='qemu' type='qcow2' discard='unmap' detect_zeroes='unmap'/>
      <source file='{slot_dir}/disk.qcow2'/>
      <target dev='sda' bus='sata'/>
      <boot order='1'/>
      <address type='drive' controller='0' bus='0' target='0' unit='0'/>
    </disk>
    <disk type='file' device='cdrom'>
      <driver name='qemu' type='raw'/>{source}
      <target dev='sdb' bus='sata'/>
      <readonly/>
      <address type='drive' controller='0' bus='0' target='0' unit='1'/>
    </disk>{workdisk}
    <controller type='pci' index='0' model='pcie-root'/>{ports}
    <controller type='sata' index='0'>
      <address type='pci' domain='0x0000' bus='0x00' slot='0x1f' function='0x2'/>
    </controller>
    <controller type='usb' index='0' model='qemu-xhci'>
      <address type='pci' domain='0x0000' bus='0x02' slot='0x00' function='0x0'/>
    </controller>
    <controller type='virtio-serial' index='0'>
      <address type='pci' domain='0x0000' bus='0x04' slot='0x00' function='0x0'/>
    </controller>
    <interface type='bridge'>
      <mac address='{mac}'/>
      <source bridge='{cfg['bridge']}'/>
      <model type='e1000e'/>
      <address type='pci' domain='0x0000' bus='0x01' slot='0x00' function='0x0'/>
    </interface>
    <channel type='unix'>
      <target type='virtio' name='org.qemu.guest_agent.0'/>
      <address type='virtio-serial' controller='0' bus='0' port='1'/>
    </channel>
    <input type='tablet' bus='usb'><address type='usb' bus='0' port='1'/></input>
    <input type='mouse' bus='ps2'/>
    <input type='keyboard' bus='ps2'/>
    <graphics type='vnc' port='{vnc}' autoport='no' listen='{cfg['vnc_listen']}' sharePolicy='ignore'>
      <listen type='address' address='{cfg['vnc_listen']}'/>
    </graphics>
{video}
    <hostdev mode='subsystem' type='mdev' managed='no' model='vfio-pci' {mdev_display}>
      <source><address uuid='{mdev}'/></source>
      <address type='pci' domain='0x0000' bus='0x03' slot='0x00' function='0x0'/>
    </hostdev>
    <memballoon model='virtio'>
      <stats period='5'/>
      <address type='pci' domain='0x0000' bus='0x05' slot='0x00' function='0x0'/>
    </memballoon>
  </devices>
  <qemu:commandline>
    <qemu:arg value='-set'/>
    <qemu:arg value='device.sata0-0-0.rotation_rate=1'/>
    <qemu:arg value='-chardev'/>
    <qemu:arg value='socket,id=chrtpm,path=/run/{name}-tpm/swtpm.sock'/>
    <qemu:arg value='-tpmdev'/>
    <qemu:arg value='emulator,id=tpm0,chardev=chrtpm'/>
    <qemu:arg value='-device'/>
    <qemu:arg value='tpm-crb,tpmdev=tpm0'/>
    <qemu:arg value='-set'/>
    <qemu:arg value='device.hostdev0.enable-migration=off'/>
  </qemu:commandline>
</domain>
"""


# --------------------------------------------------------------------------- in-guest scripts

GATE_PS = r"""$ErrorActionPreference='Continue'
$os=Get-CimInstance Win32_OperatingSystem
$d=@(Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -like 'PCI\VEN_10DE&DEV_26B1*')
$r=[ordered]@{Computer=$env:COMPUTERNAME; Boot=$os.LastBootUpTime.ToUniversalTime().ToString('s')}
if($d.Count -eq 1){ $r.Version=$d[0].DriverVersion; $r.Oem=$d[0].InfName; $r.Code=(Get-PnpDeviceProperty -InstanceId $d[0].DeviceID -KeyName DEVPKEY_Device_ProblemCode).Data }
$r.Service=(Get-CimInstance Win32_SystemDriver -Filter "Name='osvgpu-wddm'").State
$r.Explorer=@(Get-Process explorer -IncludeUserName -ErrorAction SilentlyContinue | ForEach-Object UserName)
$r.TestSigning=[bool](bcdedit /enum '{current}' | Select-String 'testsigning\s+Yes')
$r.Bugchecks=@(Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='Microsoft-Windows-WER-SystemErrorReporting';Id=1001} -ErrorAction SilentlyContinue).Count
$b=@(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object InstanceId -match '^PCI\\VEN_1AF4&DEV_10(02|45)')
if($b.Count -eq 1){ $r.BalloonCode=(Get-PnpDeviceProperty -InstanceId $b[0].InstanceId -KeyName DEVPKEY_Device_ProblemCode).Data }
$r.BalloonService=[string](Get-Service BalloonService -ErrorAction SilentlyContinue).Status
# A D3D device on the vGPU is what loads the UMD into DWM. A driver on which no
# device can be created leaves DWM without it, or crashing and being restarted.
$r.Dwm=@(Get-Process dwm -ErrorAction SilentlyContinue | ForEach-Object { [ordered]@{Pid=$_.Id
    Umd=[bool]@($_.Modules | Where-Object ModuleName -eq 'osvgpu-wddm-umd.dll').Count} })
# DwmFaults stays null, which fails the gate, if the log cannot be read.
try { $r.DwmFaults=@(Get-WinEvent -FilterHashtable @{LogName='Application'; StartTime=$os.LastBootUpTime} -ErrorAction Stop |
    Where-Object { ($_.ProviderName -eq 'Application Error' -and $_.Id -eq 1000 -and $_.Properties[0].Value -eq 'dwm.exe') -or
        ($_.ProviderName -eq 'Dwminit' -and ($_.Level -in 1,2,3 -or $_.Message -match 'exited')) } |
    ForEach-Object { '{0} {1}: {2}' -f $_.ProviderName, $_.Id, ($_.Message -split "`n")[0].Trim() }) }
catch { if($_.FullyQualifiedErrorId -like 'NoMatchingEventsFound*'){ $r.DwmFaults=@() } else { $r.DwmFaults=$null } }
$r | ConvertTo-Json -Compress -Depth 4
"""

# The vGPU pins all guest memory, so the balloon never reclaims any. It is
# installed for its statistics, which only the BalloonService reports.
BALLOON_PS = r"""$ErrorActionPreference='Stop'
$dev=@(Get-PnpDevice -PresentOnly | Where-Object InstanceId -match '^PCI\\VEN_1AF4&DEV_10(02|45)')
if($dev.Count -ne 1){throw "need exactly one virtio balloon device ($($dev.Count))"}
$src=@(Get-Volume | Where-Object DriveLetter | ForEach-Object { foreach($sub in 'Balloon\w11\amd64','Balloon\w10\amd64','.'){
    $p=Join-Path "$($_.DriveLetter):\" $sub; if(Test-Path (Join-Path $p 'balloon.inf')){ $p; break } } })
if($src.Count -ne 1){throw "balloon media not found ($($src.Count))"}
foreach($n in 'balloon.cat','balloon.sys','blnsvr.exe'){ $s=Get-AuthenticodeSignature (Join-Path $src[0] $n); if($s.Status -ne 'Valid'){throw "signature $n $($s.Status)"} }
& pnputil.exe /add-driver (Join-Path $src[0] 'balloon.inf') /install | Out-Null
if($LASTEXITCODE -notin 0,3010){throw "pnputil $LASTEXITCODE"}
$dir=Join-Path $env:ProgramFiles 'VirtioBalloon'
New-Item -ItemType Directory -Force -Path $dir | Out-Null
if(Get-Service BalloonService -ErrorAction SilentlyContinue){ & (Join-Path $dir 'blnsvr.exe') -u | Out-Null }
Copy-Item -LiteralPath (Join-Path $src[0] 'blnsvr.exe') -Destination $dir -Force
& (Join-Path $dir 'blnsvr.exe') -i | Out-Null
if($LASTEXITCODE -ne 0){throw "blnsvr $LASTEXITCODE"}
if(-not (Get-Service BalloonService -ErrorAction SilentlyContinue)){throw 'BalloonService not registered'}
Set-Service BalloonService -StartupType Automatic
"BALLOON $((Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -eq $dev[0].InstanceId).DriverVersion)"
"""

INSTALL_PS = r"""$ErrorActionPreference='Stop'
$dev=@(Get-PnpDevice -PresentOnly -Class Display | Where-Object InstanceId -like 'PCI\VEN_10DE&DEV_26B1*')
if($dev.Count -ne 1){throw 'need exactly one osvgpu device'}
$media=@(Get-Volume | Where-Object DriveLetter | ForEach-Object { $p="$($_.DriveLetter):\"; if((Test-Path "$p\SHA256SUMS") -and (Get-FileHash "$p\SHA256SUMS").Hash -ieq '@MANIFEST@'){$p} })
if($media.Count -ne 1){throw 'package media not found'}
$m=$media[0]; $package=Join-Path $m 'wddm'
$expected=@{
@HASHES@
}
foreach($n in $expected.Keys){ if((Get-FileHash (Join-Path $package $n)).Hash -ine $expected[$n]){throw "wrong bytes $n"} }
foreach($n in 'osvgpu-wddm.cat','osvgpu-wddm.sys','osvgpu-wddm-umd.dll'){ $s=Get-AuthenticodeSignature (Join-Path $package $n); if($s.Status -ne 'Valid'){throw "signature $n $($s.Status)"} }
$version=((Get-Content -Raw (Join-Path $m 'DRIVER-VER')).Trim() -split ',')[-1]
$infVersion=[regex]::Match((Get-Content -Raw (Join-Path $package 'osvgpu-wddm.inf')),
    '(?im)^[ \t]*DriverVer[ \t]*=[^,\r\n]+,[ \t]*(\d+\.\d+\.\d+\.\d+)[ \t]*\r?$').Groups[1].Value
$info=[Diagnostics.FileVersionInfo]::GetVersionInfo((Join-Path $package 'osvgpu-wddm.sys'))
$sysVersion="$($info.FileMajorPart).$($info.FileMinorPart).$($info.FileBuildPart).$($info.FilePrivatePart)"
if ($infVersion -ne $version -or $sysVersion -ne $version) {
    throw "package version mismatch: DRIVER-VER=$version INF=$infVersion SYS=$sysVersion"
}
$before=@(Get-WindowsDriver -Online | ForEach-Object Driver)
& pnputil.exe /add-driver (Join-Path $package 'osvgpu-wddm.inf') | Out-Null
if($LASTEXITCODE -ne 0){throw "pnputil $LASTEXITCODE"}
$added=@(Get-WindowsDriver -Online | Where-Object { $_.Driver -notin $before -and (Split-Path -Leaf $_.OriginalFileName) -eq 'osvgpu-wddm.inf' })
if($added.Count -ne 1){throw 'no unique new OEM'}
& (Join-Path $m 'select.exe') $dev[0].InstanceId (Join-Path "$env:SystemRoot\INF" $added[0].Driver) $version | Out-Null
if($LASTEXITCODE -ne 0){throw "select $LASTEXITCODE"}
$power='HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Power'
New-ItemProperty -LiteralPath $power -Name HiberbootEnabled -PropertyType DWord -Value 0 -Force | Out-Null
"INSTALLED $($added[0].Driver) $version"
"""

WORK_PS = r"""$ErrorActionPreference='Stop'
$d=@(Get-Disk | Where-Object SerialNumber -match 'VGPUWORK')
if($d.Count -ne 1){throw "work disk not found ($($d.Count))"}
if($d[0].IsOffline){ Set-Disk -Number $d[0].Number -IsOffline $false }
if($d[0].IsReadOnly){ Set-Disk -Number $d[0].Number -IsReadOnly $false }
if($d[0].PartitionStyle -eq 'RAW'){
  Initialize-Disk -Number $d[0].Number -PartitionStyle GPT
  New-Partition -DiskNumber $d[0].Number -UseMaximumSize -DriveLetter W | Out-Null
  Format-Volume -DriveLetter W -FileSystem NTFS -NewFileSystemLabel WORK -Confirm:$false | Out-Null
}
$v=Get-Volume -DriveLetter W
if($v.FileSystemLabel -ne 'WORK'){throw 'W: is not the work volume'}
& icacls W:\ /grant '*S-1-5-32-545:(OI)(CI)M' | Out-Null
"WORKDISK W: $([int]($v.Size/1GB))G"
"""

FLUSH_PS = r"""$ErrorActionPreference='Stop'
foreach($l in 'C','W'){ if(Get-Volume -DriveLetter $l -ErrorAction SilentlyContinue){ Write-VolumeCache -DriveLetter $l } }
"FLUSHED"
"""

TIDY_PS = r"""$ErrorActionPreference='Continue'; $ProgressPreference='SilentlyContinue'
$active=(Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -like 'PCI\VEN_10DE&DEV_26B1*').InfName
Get-WindowsDriver -Online | Where-Object { (Split-Path -Leaf $_.OriginalFileName) -eq 'osvgpu-wddm.inf' -and $_.Driver -ne $active } | ForEach-Object { & pnputil.exe /delete-driver $_.Driver | Out-Null; "deleted $($_.Driver)" }
foreach($p in 'C:\Windows\MEMORY.DMP','C:\Windows\Minidump','C:\Windows\LiveKernelReports'){ if(Test-Path $p){ Remove-Item -LiteralPath $p -Recurse -Force -ErrorAction SilentlyContinue } }
# Windows logs kept WER reports again as new events after boot, where they read as faults of the run in progress.
foreach($p in 'C:\ProgramData\Microsoft\Windows\WER\ReportArchive','C:\ProgramData\Microsoft\Windows\WER\ReportQueue'){ if(Test-Path -LiteralPath $p){ $old=@(Get-ChildItem -LiteralPath $p -Force -ErrorAction SilentlyContinue); $old | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue; "removed $($old.Count) WER reports from $p, $(@(Get-ChildItem -LiteralPath $p -Force -ErrorAction SilentlyContinue).Count) left" } }
Get-ChildItem C:\Windows\Temp -Force -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
foreach($l in 'System','Application','Setup','Security','Microsoft-Windows-Kernel-PnP/Configuration'){ wevtutil cl $l 2>$null }
Optimize-Volume -DriveLetter C -ReTrim | Out-Null
"TIDY $active"
"""


# --------------------------------------------------------------------------- the tool

class Rounds:
    def __init__(self, root=DEFAULT_ROOT, host=None, out=None):
        self.root = Path(root)
        self.host = host or Host()
        self.ledger = Ledger(self.root)
        self.out = out or sys.stdout

    # ---- basics
    def say(self, *msg):
        print(*msg, file=self.out)

    @property
    def cfg(self):
        p = self.root / "config.json"
        cfg = dict(DEFAULT_CONFIG)
        if p.exists():
            cfg.update(json.loads(p.read_text()))
        return cfg

    def slot_dir(self, slot):
        return self.root / "slots" / slot

    def domain_name(self, slot):
        return PREFIX + slot

    def current_base(self):
        pubs = [v for v in self.ledger.live("base").values() if v["op"] == "published"]
        if not pubs:
            return None
        return max(pubs, key=lambda v: v["seq"])

    def open_round(self):
        rounds = self.ledger.live("round")
        return next(iter(rounds.values())) if rounds else None

    def require_initialised(self):
        if not (self.root / "config.json").exists():
            raise Refused(f"{self.root} is not initialised (run init)")

    def check_budget(self, extra_bytes):
        cfg = self.cfg
        used = tree_size(self.root)
        free = self.host.free_bytes(self.root)
        if used + extra_bytes > cfg["budget_gib"] * GIB:
            raise Refused(f"budget: root uses {used / GIB:.1f} GiB, +{extra_bytes / GIB:.1f} GiB exceeds {cfg['budget_gib']} GiB")
        if free - extra_bytes < cfg["min_free_gib"] * GIB:
            raise Refused(f"free space: {free / GIB:.0f} GiB free, need {cfg['min_free_gib']} GiB left after +{extra_bytes / GIB:.1f} GiB")

    # ---- init / slots
    def init(self):
        if self.root.exists() and any(self.root.iterdir()):
            raise Refused(f"{self.root} exists and is not empty")
        for d in ("bases", "slots", "evidence", "dumps"):
            (self.root / d).mkdir(parents=True, exist_ok=True)
        (self.root / "config.json").write_text(json.dumps(DEFAULT_CONFIG, indent=1) + "\n")
        self.ledger.path.touch()
        self.say(f"initialised {self.root}")

    def adopt(self):
        """Write config.json into an existing root that predates the tool."""
        if (self.root / "config.json").exists():
            raise Refused("config.json already present")
        for d in ("bases", "slots", "evidence", "dumps"):
            (self.root / d).mkdir(parents=True, exist_ok=True)
        (self.root / "config.json").write_text(json.dumps(DEFAULT_CONFIG, indent=1) + "\n")
        self.say(f"adopted {self.root}")

    def slot_define(self, count):
        self.require_initialised()
        cfg = self.cfg
        names = sorted(cfg["slots"])[:count]
        if len(names) < count:
            raise Refused(f"config has only {len(names)} slots")
        mdevs = self.host.run(["mdevctl", "list", "-d"]).stdout
        with self.ledger.lock():
            live = self.ledger.live()
            domains = self.host.domains()
            for slot in names:
                sc = cfg["slots"][slot]
                if sc["mdev"] not in mdevs:
                    raise Refused(f"{slot}: mdev {sc['mdev']} is not defined in mdevctl")
                dom = self.domain_name(slot)
                d = self.slot_dir(slot)
                xml_path = f"/etc/libvirt/qemu/{dom}.xml"
                known = f"slot/{slot}" in live and f"domain/{dom}" in live
                if dom in domains and not known:
                    raise Refused(f"{dom} exists in libvirt but not in the ledger")
                uuid = None
                if known:
                    if domains.get(dom) != "shut off":
                        raise Refused(f"{dom} must be shut off to redefine")
                    uuid = self.host.run(["virsh", "domuuid", dom]).stdout.strip() or None
                    self.say(f"{slot}: redefine {dom} (uuid {uuid})")
                else:
                    self.say(f"{slot}: define {dom} at {xml_path}, dir {d}, mdev {sc['mdev']}")
                    self.ledger.append("intent", "slot", f"slot/{slot}", path=str(d / "slot.json"), mdev=sc["mdev"])
                    d.mkdir(parents=True, exist_ok=True)
                    (d / "slot.json").write_text(json.dumps(dict(slot=slot, domain=dom, **sc), indent=1) + "\n")
                    self.ledger.append("created", "slot", f"slot/{slot}")
                    self.ledger.append("intent", "domain", f"domain/{dom}", path=xml_path, external=True)
                xml = domain_xml(cfg, dom, d, sc["mdev"], sc["mac"], sc["vnc"], uuid=uuid, work=d / "work.qcow2",
                                 managed_partition=(self.root / ".admission").is_dir())
                tmp = d / "domain.xml.tmp"
                tmp.write_text(xml)
                try:
                    self.host.run(["virsh", "define", str(tmp)])
                finally:
                    tmp.unlink()
                if not known:
                    self.ledger.append("created", "domain", f"domain/{dom}")

    def slot_display(self, slot, display):
        """Redefine one slot's domain with another display; every other slot is
        left alone. Not kept in the configuration: `slot define` goes back to
        the default."""
        self.require_initialised()
        cfg = self.cfg
        if slot not in cfg["slots"]:
            raise Refused(f"unknown slot {slot}")
        if display not in DISPLAYS:
            raise Refused(f"unknown display {display}")
        sc = cfg["slots"][slot]
        dom = self.domain_name(slot)
        d = self.slot_dir(slot)
        with self.ledger.lock():
            live = self.ledger.live()
            if f"slot/{slot}" not in live or f"domain/{dom}" not in live:
                raise Refused(f"{slot} is not defined (run slot define)")
            if self.host.domstate(dom) != "shut off":
                raise Refused(f"{dom} must be shut off to redefine")
            uuid = self.host.run(["virsh", "domuuid", dom]).stdout.strip() or None
            xml = domain_xml(cfg, dom, d, sc["mdev"], sc["mac"], sc["vnc"], uuid=uuid,
                             work=d / "work.qcow2", display=display,
                             managed_partition=(self.root / ".admission").is_dir())
            self.say(f"{slot}: redefine {dom} with display {display} (uuid {uuid})")
            tmp = d / "domain.xml.tmp"
            tmp.write_text(xml)
            try:
                self.host.run(["virsh", "define", str(tmp)])
            finally:
                tmp.unlink()

    def slot_undefine(self, slot):
        self.require_initialised()
        dom = self.domain_name(slot)
        with self.ledger.lock():
            live = self.ledger.live()
            if any(v["kind"] == "child" and v.get("slot") == slot for v in live.values()):
                raise Refused(f"{slot} holds a child; release it first")
            if self.host.domstate(dom) not in (None, "shut off"):
                raise Refused(f"{dom} is running")
            if f"domain/{dom}" in live:
                self.say(f"undefine {dom}")
                self.ledger.append("removing", "domain", f"domain/{dom}")
                self.host.run(["virsh", "undefine", dom, "--keep-nvram"], check=False)
                self.ledger.append("removed", "domain", f"domain/{dom}")
            if f"slot/{slot}" in live:
                d = self.slot_dir(slot)
                self.ledger.append("removing", "slot", f"slot/{slot}")
                if (d / "slot.json").exists():
                    (d / "slot.json").unlink()
                if d.exists() and not any(d.iterdir()):
                    d.rmdir()
                self.ledger.append("removed", "slot", f"slot/{slot}")

    # ---- bases
    def base_import(self, src_dir, src_commit, note):
        """Adopt an already-gated base directory (disk.qcow2, nvram.fd, tpm-state, base.json)."""
        self.require_initialised()
        src = Path(src_dir)
        with self.ledger.lock():
            bid = next_id("b", [k.split("/")[1] for k in self.ledger.state() if k.startswith("base/")])
            dest = self.root / "bases" / bid
            if src.resolve() != dest.resolve():
                raise Refused(f"import expects the base already placed at {dest}")
            for f in ("disk.qcow2", "nvram.fd", "tpm-state", "base.json"):
                if not (src / f).exists():
                    raise Refused(f"{src / f} missing")
            if self.host.backing_file(str(src / "disk.qcow2")):
                raise Refused("bases must be standalone images")
            meta = json.loads((src / "base.json").read_text())
            if meta.get("gate", {}).get("result") != "pass":
                raise Refused("base.json has no passing gate")
            self.ledger.append("created", "base", f"base/{bid}", path=str(dest), src_commit=src_commit, note=note,
                               driver_version=meta.get("driver_version"))
            self.say(f"imported {bid}")
            return bid

    def base_publish(self, bid):
        self.require_initialised()
        with self.ledger.lock():
            if self.open_round():
                raise Refused("a round is open; close it before publishing")
            live = self.ledger.live("base")
            key = f"base/{bid}"
            if key not in live:
                raise Refused(f"{bid} is not a live base")
            meta = json.loads((Path(live[key]["path"]) / "base.json").read_text())
            if meta.get("gate", {}).get("result") != "pass":
                raise Refused(f"{bid} has no passing gate")
            self.ledger.append("published", "base", key)
            self.say(f"published {bid}")
            self._retire_bases()

    def _retire_bases(self):
        keep = self.cfg["keep_bases"]
        live = self.ledger.live("base")
        pubs = sorted((v for v in live.values() if v["op"] == "published"),
                      key=lambda v: v["seq"], reverse=True)
        keep_ids = {v["id"] for v in pubs[:keep]}
        users = self._backing_users()
        for v in live.values():
            if v["id"] in keep_ids or v["op"] != "published":
                continue
            disk = str(Path(v["path"]) / "disk.qcow2")
            if disk in users:
                self.say(f"keep {v['id']}: still backs {', '.join(users[disk])}")
                continue
            self.say(f"retire {v['id']} at {v['path']}")
            self.ledger.append("removing", "base", v["id"])
            remove_exact(Path(v["path"]), self.root)
            self.ledger.append("removed", "base", v["id"])

    def _backing_users(self):
        users = {}
        for qc in self.root.rglob("*.qcow2"):
            b = self.host.backing_file(str(qc))
            if b:
                users.setdefault(b, []).append(str(qc))
        return users

    # ---- base build (builder slot c00 on the borrowed mdev)
    def base_build(self, package_iso=None, pins_json=None, publish=False, tidy=True, support_iso=None):
        self.require_initialised()
        pins = iso = None
        if package_iso:
            pins = json.loads(Path(pins_json).read_text())
            iso = Path(package_iso)
            if self.host.run(["sha256sum", str(iso)]).stdout.split()[0] != pins["iso_sha256"]:
                raise Refused("package ISO does not match pins.json")
        support = Path(support_iso) if support_iso else None
        if support and iso:
            raise Refused("build the package and the support drivers in separate bases (one CD drive)")
        if support and not support.is_file():
            raise Refused(f"{support}: support ISO not found")
        with self.ledger.lock():
            bid = self._base_build_locked(iso, pins, tidy, support)
        if publish:
            self.base_publish(bid)
        return bid

    def _base_build_locked(self, iso, pins, tidy, support=None):
        cfg = self.cfg
        if self.open_round():
            raise Refused("a round is open; the builder borrows a slot mdev")
        for entry in self.ledger.state().values():
            if pending_build(entry):
                raise Refused(f"{entry['id']} still owns builder files; run gc --apply once c00 is shut off")
        parent = self.current_base()
        if not parent:
            raise Refused("no published base to build from")
        borrow = cfg["builder"]["borrow"]
        mdev = cfg["slots"][borrow]["mdev"]
        dom = PREFIX + "c00"
        domains = self.host.domains()
        if domains.get(dom, "shut off") != "shut off":
            raise Refused(f"{dom}: builder must be confirmed shut off before a build")
        for name, state in domains.items():
            if state != "shut off" and mdev in self.host.domain_mdevs(name):
                raise Refused(f"mdev {mdev} is in use by {name}")
        self.check_budget((cfg["base_reserve_gib"] + cfg["overlay_reserve_gib"]) * GIB)
        bid = next_id("b", [k.split("/")[1] for k in self.ledger.state() if k.startswith("base/")])
        # The builder is a persistent domain with a fixed directory, like a slot.
        work = self.slot_dir("c00")
        build_paths = [str(work / n) for n in ("disk.qcow2", "nvram.fd", "tpm-state", "work.qcow2", "domain.xml.tmp")]
        if iso or support:
            build_paths.append(str(work / "media"))
        if any(Path(p).exists() for p in build_paths + [str(work / "media")]):
            raise Refused(f"leftover builder state in {work}; run gc --apply")
        self.ledger.append("intent", "build", f"build/{bid}", paths=build_paths, parent=parent["id"])
        work.mkdir(parents=True, exist_ok=True)
        pdir = Path(parent["path"])
        self._make_child_state(pdir, work, with_work=False)
        # The builder's work disk becomes the next base's template.
        if (pdir / "work.qcow2").exists():
            self.host.run(["qemu-img", "convert", "-O", "qcow2", str(pdir / "work.qcow2"), str(work / "work.qcow2")])
        else:
            self.host.run(["qemu-img", "create", "-q", "-f", "qcow2", str(work / "work.qcow2"), f"{cfg['work_disk_gib']}G"])
        self.host.run(["chown", "libvirt-qemu:libvirt-qemu", str(work / "work.qcow2")])
        media = None
        if iso:
            (work / "media").mkdir()
            media = work / "media" / "package.iso"
            shutil.copy2(iso, media)
        elif support:
            (work / "media").mkdir()
            media = work / "media" / "support.iso"
            shutil.copy2(support, media)
        # Define once, then only update the definition: the domain is never undefined.
        uuid = None
        if dom in domains:
            uuid = self.host.run(["virsh", "domuuid", dom]).stdout.strip() or None
        if f"domain/{dom}" not in self.ledger.live():
            self.ledger.append("intent", "domain", f"domain/{dom}", path=f"/etc/libvirt/qemu/{dom}.xml", external=True)
        xml = domain_xml(cfg, dom, work, mdev, cfg["builder"]["mac"], cfg["builder"]["vnc"], media=media,
                         uuid=uuid, work=work / "work.qcow2")
        tmp = work / "domain.xml.tmp"
        tmp.write_text(xml)
        self.host.run(["virsh", "define", str(tmp)])
        if f"domain/{dom}" not in self.ledger.live():
            self.ledger.append("created", "domain", f"domain/{dom}")
        self.ledger.append("created", "build", f"build/{bid}")
        version = None
        try:
            self._cold_start(dom, work)
            if iso:
                hashes = "\n".join(f" '{k}'='{v}'" for k, v in pins["members"].items())
                out = self._guest_ps(dom, INSTALL_PS.replace("@MANIFEST@", pins["manifest_sha256"]).replace("@HASHES@", hashes))
                m = re.search(r"INSTALLED (oem\d+\.inf) (\S+)", out)
                if not m:
                    raise RuntimeError(f"install did not report success: {out[-400:]}")
                version = m.group(2)
                self.say(f"installed {m.group(1)} {version}")
                # Let Windows persist PnP state and shut down fully. A
                # volume flush followed by destroy can lose deferred installs.
                self._clean_install_shutdown(dom)
                self._cold_start(dom, work)
                gate = self._gate(dom, version, m.group(1))
            if support:
                out = self._guest_ps(dom, BALLOON_PS)
                if not re.search(r"^BALLOON \S+", out, re.M):
                    raise RuntimeError(f"balloon install did not report success: {out[-400:]}")
                self.say(out.strip().splitlines()[-1].lower())
                self._clean_install_shutdown(dom)
                self._cold_start(dom, work)
            out = self._guest_ps(dom, WORK_PS)
            if "WORKDISK W:" not in out:
                raise RuntimeError(f"work disk not ready: {out[-300:]}")
            if tidy:
                self.say(self._guest_ps(dom, TIDY_PS).strip())
            if not iso:
                self._flush_and_kill(dom)
                self._cold_start(dom, work)
                gate = self._gate(dom, balloon=bool(support))
            version = gate["Version"]
            self._flush_and_kill(dom)
        except Exception as build_error:
            try:
                self._stop_builder(dom)
            except (RuntimeError, subprocess.TimeoutExpired) as cleanup_error:
                raise RuntimeError(
                    f"{dom}: build failed ({build_error}); cleanup failed ({cleanup_error}); "
                    f"{work} retained until the builder is confirmed off"
                ) from cleanup_error
            self.say(f"build failed; {work} kept for inspection, remove with gc --apply")
            self.ledger.append("failed", "build", f"build/{bid}", keep=True)
            raise
        dest = self.root / "bases" / bid
        self.ledger.append("intent", "base", f"base/{bid}", path=str(dest), parent=parent["id"])
        dest.mkdir()
        self.host.run(["nice", "-n", "19", "ionice", "-c2", "-n7", "qemu-img", "convert", "-O", "qcow2",
                       str(work / "disk.qcow2"), str(dest / "disk.qcow2")], timeout=7200)
        self.host.run(["qemu-img", "convert", "-O", "qcow2", str(work / "work.qcow2"), str(dest / "work.qcow2")])
        shutil.copy2(work / "nvram.fd", dest / "nvram.fd")
        shutil.copytree(work / "tpm-state", dest / "tpm-state", symlinks=True)
        self.host.run(["chown", "-R", "libvirt-qemu:libvirt-qemu", str(dest)])
        meta = {"id": bid, "parent": parent["id"], "driver_version": version,
                "package_iso_sha256": pins["iso_sha256"] if pins else None, "gate": {"result": "pass", "ts": gate["Boot"], "detail": gate}}
        (dest / "base.json").write_text(json.dumps(meta, indent=1) + "\n")
        os.chmod(dest / "disk.qcow2", 0o444)
        os.chmod(dest / "work.qcow2", 0o444)
        self.ledger.append("created", "base", f"base/{bid}", driver_version=version)
        self.ledger.append("removing", "build", f"build/{bid}")
        for bp in build_paths:
            if Path(bp).exists():
                remove_exact(Path(bp), self.root)
        self.ledger.append("removed", "build", f"build/{bid}")
        self.say(f"built {bid} from {parent['id']} with driver {version}")
        return bid

    def _make_child_state(self, base_dir: Path, dest: Path, with_work=True):
        """System overlay, NVRAM and TPM from the base. The work disk is a
        separate overlay on the base's formatted template; `child reset`
        recreates the system state and leaves the work disk alone."""
        if with_work and not (dest / "work.qcow2").exists():
            self.host.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "qcow2", "-b",
                           str(base_dir / "work.qcow2"), str(dest / "work.qcow2")])
            self.host.run(["chown", "libvirt-qemu:libvirt-qemu", str(dest / "work.qcow2")])
        self.host.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "qcow2", "-b",
                       str(base_dir / "disk.qcow2"), str(dest / "disk.qcow2")])
        shutil.copy2(base_dir / "nvram.fd", dest / "nvram.fd")
        os.chmod(dest / "nvram.fd", 0o600)
        shutil.copytree(base_dir / "tpm-state", dest / "tpm-state", symlinks=True)
        self.host.run(["chown", "-R", "libvirt-qemu:libvirt-qemu", str(dest / "disk.qcow2"),
                       str(dest / "nvram.fd"), str(dest / "tpm-state")])

    # ---- boot control
    def _tpm_unit(self, dom):
        return f"{dom}-tpm"

    def _start_tpm(self, dom, state_dir: Path):
        unit = self._tpm_unit(dom)
        if self.host.unit_active(unit):
            return
        self.host.run(["systemctl", "reset-failed", unit], check=False)
        t = self.cfg["swtpm_root"]
        placement = ["-p", f"Slice={EDI_SLICE}"] if (self.root / ".admission").is_dir() else []
        self.host.run(["systemd-run", "--unit", unit, "--uid=libvirt-qemu", "--gid=libvirt-qemu",
                       *placement, "-p", f"RuntimeDirectory={unit}", "-p", "RuntimeDirectoryMode=0750", "-p", "UMask=0077",
                       "-E", f"LD_LIBRARY_PATH={t}/usr/lib/x86_64-linux-gnu/swtpm:{t}/usr/lib/x86_64-linux-gnu",
                       f"{t}/usr/bin/swtpm", "socket", "--tpm2", "--tpmstate", f"dir={state_dir}/tpm-state,mode=0600",
                       "--ctrl", f"type=unixio,path=/run/{unit}/swtpm.sock,mode=0600"])
        for _ in range(40):
            if self.host.exists(f"/run/{unit}/swtpm.sock"):
                return
            self.host.sleep(0.25)
        raise RuntimeError(f"{unit} did not create its socket")

    def _stop_tpm(self, dom):
        unit = self._tpm_unit(dom)
        self.host.run(["systemctl", "stop", unit], check=False)
        self.host.run(["systemctl", "reset-failed", unit], check=False)

    def _poll_start_state(self, dom):
        try:
            return self.host.domstate(dom, timeout=START_STATE_TIMEOUT_S)
        except subprocess.TimeoutExpired:
            return None

    def _read_state(self, dom, tries=3):
        """Retry failed reads of a persistent slot or builder domain."""
        for attempt in range(tries):
            if attempt:
                self.host.sleep(2)
            state = self._poll_start_state(dom)
            if state:
                return state
        return None

    def _wait_start_transition(self, dom, state, shutdown_deadline=None):
        """Give a transient pause time to clear and a shutdown time to finish."""
        deadline = self.host.monotonic() + 2
        while state != "shut off" and state not in ALIVE:
            if state == "in shutdown":
                if shutdown_deadline is None:
                    shutdown_deadline = self.host.monotonic() + START_SHUTDOWN_GRACE_S
                deadline = shutdown_deadline
            remaining = deadline - self.host.monotonic()
            if remaining <= 0:
                break
            self.host.sleep(min(2, remaining))
            observed = self._poll_start_state(dom)
            if observed:
                state = observed
                if state != "in shutdown":
                    break
        return state, shutdown_deadline

    def _end_failed_start(self, dom, shutdown_deadline=None):
        """Confirm the state before cleanup and stop TPM only with the VM off."""
        state = None
        try:
            state = self._read_state(dom)
            if state == "in shutdown" and (shutdown_deadline is None or
                                           self.host.monotonic() < shutdown_deadline):
                state, _ = self._wait_start_transition(dom, state, shutdown_deadline)
                state = self._read_state(dom)
            if state is None:
                return None, None, "domain state unknown (virsh failed); domain and TPM unit left as they are"
            if state in ALIVE:
                return state, state, f"domain still {state}; TPM unit kept for it"
            reason = self.host.domstate_reason(dom)
            if state != "shut off" and reason and reason.startswith("shut off ("):
                # QEMU may have exited between the state and reason reads.
                if self._poll_start_state(dom) == "shut off":
                    state = "shut off"
            if state == "paused":
                if not reason:
                    return state, "paused (reason unreadable)", "domain and TPM unit left as they are"
                if reason not in ("paused (I/O error)", "paused (crashed)", "paused (unknown)"):
                    return state, reason, "domain and TPM unit left as they are"
            elif reason and not reason.startswith(f"{state} ("):
                # The state changed between reads. Leave it for the operator.
                return state, reason, "domain changed state; domain and TPM unit left as they are"
            reason = reason or state
            done = "TPM unit stopped"
            if state != "shut off":
                self.host.run(["virsh", "destroy", dom], check=False)
                after = self._read_state(dom)
                if after != "shut off":
                    return after, reason, (f"domain was {state}, still {after or 'unknown'} after destroy; "
                                           "TPM unit left as it is")
                done = f"domain was {state}, destroyed; TPM unit stopped"
            self._stop_tpm(dom)
            return "shut off", reason, done
        except (RuntimeError, OSError, subprocess.TimeoutExpired) as error:
            return None, state, f"cleanup failed ({error}); check the domain and its TPM unit"

    def _cold_start(self, dom, state_dir: Path, check_tpm=None):
        """Start a shut-off domain and wait for its guest agent. On any
        failure after the TPM unit started, `_end_failed_start` leaves either a
        shut-off domain with no TPM unit, or a domain that is still running
        with its TPM unit (agent timeout), or, when virsh cannot read the
        state, both untouched; the error says which."""
        state = self._read_state(dom)
        if state in ALIVE:
            raise Refused(f"{dom} is already {state}")
        if state != "shut off":
            raise Refused(f"{dom} is {state or 'in an unknown state (virsh domstate failed)'}; "
                          "it must be shut off to start (child stop --hard ends a paused or stuck domain)")
        self._start_tpm(dom, state_dir)
        try:
            if check_tpm is not None:
                check_tpm()
            self.host.run(["virsh", "start", dom])
            self._await_agent(dom)
        except StartFailed:
            raise
        except BaseException:
            _, _, done = self._end_failed_start(dom)
            self.say(f"{dom}: start failed; {done}")
            raise

    def _await_agent(self, dom):
        limit = self.cfg["agent_timeout_s"]
        started = self.host.monotonic()
        deadline = started + limit
        while self.host.monotonic() < deadline:
            remaining = deadline - self.host.monotonic()
            if remaining < 1:
                if remaining > 0:
                    self.host.sleep(remaining)
                break
            try:
                reply = self.host.agent(dom, "guest-ping", timeout=min(5, int(remaining)))
                if reply is not None and self.host.monotonic() <= deadline:
                    waited = int(self.host.monotonic() - started)
                    self.say(f"{dom}: agent up after {waited}s")
                    return
            except subprocess.TimeoutExpired:
                pass
            if self.host.monotonic() >= deadline:
                break
            # A failed state read says nothing about a persistent domain.
            state = self._poll_start_state(dom)
            if state is not None and state not in ALIVE:
                self._domain_stopped_executing(dom, state, started)
            remaining = deadline - self.host.monotonic()
            if remaining > 0:
                self.host.sleep(min(2, remaining))
        settled, reason, done = self._end_failed_start(dom)
        if reason and reason not in ALIVE:
            self._raise_failed_start(dom, reason, settled, done, started)
        raise StartFailed(f"{dom}: guest agent not up after {limit}s; {done}")

    def _domain_stopped_executing(self, dom, state, started):
        state, shutdown_deadline = self._wait_start_transition(dom, state)
        if state in ALIVE:
            return
        settled, reason, done = self._end_failed_start(dom, shutdown_deadline)
        self._raise_failed_start(dom, reason or state, settled, done, started)

    def _raise_failed_start(self, dom, reason, settled, done, started):
        waited = int(self.host.monotonic() - started)
        summary = f"{dom}: {reason} after {waited}s, before the guest agent came up; {done}"
        tail = self.host.qemu_log_tail(dom)
        if settled == "shut off" and reason == "shut off (shutdown)":
            raise DomainEnded(summary, tail)
        raise StartFailed(summary, tail)

    def _clean_install_shutdown(self, dom):
        deadline = self.host.monotonic() + self.cfg["shutdown_timeout_s"]

        def remaining():
            seconds = deadline - self.host.monotonic()
            if seconds <= 0:
                raise RuntimeError(f"{dom}: deferred install requires a clean shutdown (timed out)")
            return seconds

        try:
            state = self.host.domstate(dom, timeout=remaining())
            if state not in ("running", "idle"):
                raise RuntimeError(f"{dom}: expected a running domain before shutdown, got {state!r}")
            self.host.run(["virsh", "shutdown", dom], timeout=remaining())
            while True:
                state = self.host.domstate(dom, timeout=remaining())
                if not state:
                    raise RuntimeError(f"{dom}: shutdown state is unknown")
                if state == "shut off":
                    remaining()
                    break
                self.host.sleep(min(2, remaining()))
        except subprocess.TimeoutExpired as error:
            raise RuntimeError(f"{dom}: deferred install requires a clean shutdown (timed out)") from error
        self.say(f"{dom}: clean shutdown confirmed")
        self._stop_tpm(dom)

    def _stop_builder(self, dom):
        state = self.host.domstate(dom)
        if not state:
            raise RuntimeError(f"{dom}: cannot determine builder state")
        if state != "shut off":
            self.host.run(["virsh", "destroy", dom])
            if self.host.domstate(dom) != "shut off":
                raise RuntimeError(f"{dom}: destroy did not confirm builder shutdown")
        self._stop_tpm(dom)

    def _cold_stop(self, dom, quiet=False, discard=False):
        """Power the guest off. `discard` skips the Windows shutdown."""
        state = self.host.domstate(dom)
        if discard and state not in (None, "shut off"):
            self.host.run(["virsh", "destroy", dom], check=False)
        elif state not in (None, "shut off"):
            self.host.run(["virsh", "shutdown", dom], check=False)
            waited = 0
            while waited < self.cfg["shutdown_timeout_s"] and self.host.domstate(dom) not in (None, "shut off"):
                self.host.sleep(2)
                waited += 2
            if self.host.domstate(dom) not in (None, "shut off"):
                if not quiet:
                    self.say(f"{dom}: no clean shutdown after {waited}s, destroying")
                self.host.run(["virsh", "destroy", dom], check=False)
            elif not quiet:
                self.say(f"{dom}: clean shutdown in {waited}s")
        self._stop_tpm(dom)

    def _flush_and_kill(self, dom):
        """Write the guest's disk caches out, then power off without a Windows shutdown."""
        self._guest_ps(dom, FLUSH_PS, limit=120)
        self._stop_builder(dom)

    def _guest_ps(self, dom, script, limit=900):
        args = ["-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-EncodedCommand",
                base64.b64encode(script.encode("utf-16le")).decode()]
        r = self.host.agent(dom, "guest-exec", {"path": r"C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe",
                                                "arg": args, "capture-output": True})
        if r is None:
            raise RuntimeError(f"{dom}: guest-exec failed")
        pid = r["pid"]
        for _ in range(limit):
            st = self.host.agent(dom, "guest-exec-status", {"pid": pid})
            if st and st.get("exited"):
                out = base64.b64decode(st.get("out-data", "")).decode(errors="replace")
                if st.get("exitcode"):
                    err = base64.b64decode(st.get("err-data", "")).decode(errors="replace")
                    raise RuntimeError(f"{dom}: script exit {st['exitcode']}: {err[-800:]}")
                return out
            self.host.sleep(1)
        raise RuntimeError(f"{dom}: script did not finish in {limit}s")

    def _gate(self, dom, version=None, oem=None, balloon=False):
        self.host.sleep(15)
        out = self._guest_ps(dom, GATE_PS)
        g = json.loads(out.strip().splitlines()[-1])
        problems = []
        if version and g.get("Version") != version:
            problems.append(f"version {g.get('Version')} != {version}")
        if oem and g.get("Oem", "").lower() != oem.lower():
            problems.append(f"INF {g.get('Oem')} != {oem}")
        if g.get("Code") != 0:
            problems.append(f"code {g.get('Code')}")
        if g.get("Service") != "Running":
            problems.append(f"service {g.get('Service')}")
        if not g.get("Explorer"):
            problems.append("no desktop session")
        if not g.get("TestSigning"):
            problems.append("testsigning off")
        if balloon and g.get("BalloonCode") != 0:
            problems.append(f"balloon code {g.get('BalloonCode')}")
        if balloon and g.get("BalloonService") != "Running":
            problems.append(f"balloon service {g.get('BalloonService')}")
        if g.get("Bugchecks"):
            problems.append(f"{g['Bugchecks']} bugcheck events")
        dwm = g.get("Dwm") or []
        if not dwm:
            problems.append("no dwm.exe")
        elif not all(p.get("Umd") is True for p in dwm):
            problems.append("dwm.exe without osvgpu-wddm-umd.dll")
        faults = g.get("DwmFaults")
        if faults is None:
            problems.append("DWM events unreadable")
        elif faults:
            problems.append(f"{len(faults)} DWM fault events since boot, first: {faults[0]}")
        if problems:
            raise RuntimeError(f"{dom}: gate failed: {'; '.join(problems)}")
        self.say(f"{dom}: gate pass {g.get('Version')} code 0, desktop {','.join(g['Explorer'])}, dwm on osvgpu")
        return g

    # ---- rounds and children
    def round_open(self):
        self.require_initialised()
        cfg = self.cfg
        problems = self.audit(quiet=True)
        if problems:
            raise Refused("audit failed:\n  " + "\n  ".join(problems))
        with self.ledger.lock():
            if self.open_round():
                raise Refused("a round is already open")
            base = self.current_base()
            if not base:
                raise Refused("no published base")
            slots = sorted(k.split("/")[1] for k in self.ledger.live("slot"))
            if not slots:
                raise Refused("no slots defined")
            if not (Path(base["path"]) / "work.qcow2").exists():
                raise Refused(f"{base['id']} has no work disk template; run base build to refresh it")
            self.check_budget(len(slots) * cfg["overlay_reserve_gib"] * GIB)
            rid = next_id("r", [k.split("/")[1] for k in self.ledger.state() if k.startswith("round/")])
            self._expire_evidence(rid)
            self.ledger.append("created", "round", f"round/{rid}", base=base["id"])
            bdir = Path(base["path"])
            for slot in slots:
                d = self.slot_dir(slot)
                key = f"child/{rid}/{slot}"
                paths = [str(d / "disk.qcow2"), str(d / "nvram.fd"), str(d / "tpm-state"), str(d / "work.qcow2")]
                if any(Path(p).exists() for p in paths):
                    raise Refused(f"{slot}: leftover child state in {d}")
                self.ledger.append("intent", "child", key, paths=paths, slot=slot, round=rid, base=base["id"])
                self._make_child_state(bdir, d)
                self.ledger.append("created", "child", key)
                self.say(f"{rid}/{slot}: overlay on {base['id']}")
            self.say(f"opened {rid} on {base['id']} with {len(slots)} children")
            return rid

    def _child(self, slot):
        rnd = self.open_round()
        if not rnd:
            raise Refused("no round is open")
        key = f"child/{rnd['id'].split('/')[1]}/{slot}"
        live = self.ledger.live("child")
        if key not in live:
            raise Refused(f"{slot} holds no child in {rnd['id']}")
        return rnd, live[key]

    def child_start(self, slot, check_tpm=None):
        self._child(slot)
        dom = self.domain_name(slot)
        mdev = self.cfg["slots"][slot]["mdev"]
        for name, state in self.host.domains().items():
            if name != dom and state == "running" and mdev in self.host.domain_mdevs(name):
                raise Refused(f"mdev {mdev} is in use by {name}")
        self._cold_start(dom, self.slot_dir(slot), check_tpm)

    def child_stop(self, slot, require_clean=False, hard=False):
        """`hard` powers off at once, without asking Windows: for a guest that
        has bugchecked or hangs and would never answer. The disks, with any
        crash dump, are kept."""
        if hard and require_clean:
            raise Refused("--hard powers off without a Windows shutdown; it cannot be --require-clean")
        dom = self.domain_name(slot)
        if hard:
            self._cold_stop(dom, discard=True)
            state = self.host.domstate(dom)
            if state not in (None, "shut off"):
                raise RuntimeError(f"{dom}: still {state!r} after destroy")
            self.say(f"{dom}: powered off (hard); disks kept")
        elif require_clean:
            self._clean_install_shutdown(dom)
        else:
            self._cold_stop(dom)

    def child_reset(self, slot, start=False):
        """Revert the system disk, NVRAM and TPM to the round's base. The work disk is kept."""
        rnd, child = self._child(slot)
        self._cold_stop(self.domain_name(slot), discard=True)
        with self.ledger.lock():
            base = self.ledger.live("base")[rnd["base"]]
            d = self.slot_dir(slot)
            n = child.get("resets", 0) + 1
            self.ledger.append("created", "child", child["id"], resets=n, resetting=True)
            for name in ("disk.qcow2", "nvram.fd", "tpm-state"):
                if (d / name).exists():
                    remove_exact(d / name, self.root)
            self._make_child_state(Path(base["path"]), d)
            self.ledger.append("created", "child", child["id"], resetting=False)
        self.say(f"reset {child['id']} to {rnd['base']} (reset {n}); work disk kept")
        if start:
            self.child_start(slot)

    def child_release(self, slot, evidence=(), failed=False):
        rnd, child = self._child(slot)
        rid = rnd["id"].split("/")[1]
        self._cold_stop(self.domain_name(slot), discard=True)
        with self.ledger.lock():
            files = [Path(e) for e in evidence]
            if files:
                cap = self.cfg["evidence_cap_mib"] << 20
                total = sum(f.stat().st_size for f in files)
                if total > cap:
                    raise Refused(f"evidence is {total >> 20} MiB, cap {cap >> 20} MiB")
                dest = self.root / "evidence" / rid / slot
                self.ledger.append("intent", "evidence", f"evidence/{rid}/{slot}", path=str(dest), round=rid)
                dest.mkdir(parents=True, exist_ok=True)
                for f in files:
                    shutil.copy2(f, dest / f.name)
                self.ledger.append("created", "evidence", f"evidence/{rid}/{slot}")
            self.ledger.append("removing", "child", child["id"], failed=failed)
            for p in paths_of(child):
                if Path(p).exists():
                    remove_exact(Path(p), self.root)
            self.ledger.append("removed", "child", child["id"])
        self.say(f"released {rid}/{slot}{' (failed)' if failed else ''}")

    def round_close(self):
        rnd = self.open_round()
        if not rnd:
            raise Refused("no round is open")
        rid = rnd["id"].split("/")[1]
        for key in sorted(self.ledger.live("child")):
            if key.startswith(f"child/{rid}/"):
                self.child_release(key.split("/")[2])
        with self.ledger.lock():
            left = [k for k in self.ledger.live("child") if k.startswith(f"child/{rid}/")]
            if left:
                raise Refused(f"children still held: {left}")
            self.ledger.append("removed", "round", rnd["id"])
        self.say(f"closed {rid}")

    def _expire_evidence(self, new_rid):
        n = int(new_rid[1:])
        keep = self.cfg["evidence_rounds"]
        for v in self.ledger.live("evidence").values():
            if n - int(v["round"][1:]) >= keep:
                self.ledger.append("removing", "evidence", v["id"])
                remove_exact(Path(v["path"]), self.root)
                parent = Path(v["path"]).parent
                if parent.exists() and not any(parent.iterdir()):
                    parent.rmdir()
                self.ledger.append("removed", "evidence", v["id"])

    # ---- audit / gc / status
    def audit(self, quiet=False):
        self.require_initialised()
        problems = []
        state = self.ledger.state()
        live = {k: v for k, v in state.items() if v["op"] in LIVE_OPS}
        owned = []
        for v in live.values():
            owned += [Path(p) for p in paths_of(v) if not v.get("external")]
        for v in state.values():
            if pending_build(v) or (v["op"] == "failed" and v.get("keep")):
                owned += [Path(p) for p in paths_of(v)]
        owned_set = set(owned)

        def covered(p: Path):
            return p in owned_set or any(o in p.parents for o in owned_set) or any(p in o.parents for o in owned_set)

        for dirpath, dirs, files in os.walk(self.root):
            if Path(dirpath) == self.root and ".admission" in dirs:
                dirs.remove(".admission")
            for name in dirs + files:
                p = Path(dirpath) / name
                rel = p.relative_to(self.root)
                if len(rel.parts) == 1 and rel.parts[0] in CONTROL:
                    continue
                if rel.parts == ("slots", "c00"):
                    continue  # the builder's permanent directory
                if not covered(p):
                    problems.append(f"orphan: {p}")
                    dirs[:] = [d for d in dirs if d != name]
        for v in live.values():
            if v.get("external"):
                continue
            for p in paths_of(v):
                if not Path(p).exists():
                    problems.append(f"missing: {v['id']} {p}")
        for v in state.values():
            if v["op"] in ("intent", "removing"):
                problems.append(f"unresolved {v['op']}: {v['id']}")
        domains = self.host.domains()
        builder_state = domains.get(PREFIX + "c00", "absent")
        for v in state.values():
            if pending_build(v):
                label = "retained failed" if v["op"] == "failed" else "unfinished"
                problems.append(f"{label} build: {v['id']} (builder state: {builder_state}; "
                                "run gc --apply once c00 is shut off)")
        ours = {k.split("/", 1)[1] for k in live if k.startswith("domain/")}
        for name, st in domains.items():
            if name.startswith(PREFIX) and name not in ours:
                problems.append(f"unledgered domain: {name} ({st})")
        for name in ours:
            if name not in domains:
                problems.append(f"ledgered domain missing from libvirt: {name}")
        cfg = self.cfg
        slot_mdevs = {cfg["slots"][k.split("/")[1]]["mdev"]: k.split("/")[1] for k in live if k.startswith("slot/")}
        for name, st in domains.items():
            if st == "running" and not name.startswith(PREFIX):
                for u in self.host.domain_mdevs(name) & set(slot_mdevs):
                    problems.append(f"slot {slot_mdevs[u]} mdev {u} attached to running {name}")
        bases = {str(Path(v["path"]) / "disk.qcow2") for v in live.values() if v["kind"] == "base"}
        templates = {str(Path(v["path"]) / "work.qcow2") for v in live.values() if v["kind"] == "base"}
        for v in live.values():
            if v["kind"] == "child":
                if v.get("resetting"):
                    problems.append(f"{v['id']}: reset was interrupted; run child reset again")
                w = [p for p in paths_of(v) if p.endswith("/work.qcow2")]
                if w and Path(w[0]).exists() and self.host.backing_file(w[0]) not in templates:
                    problems.append(f"{v['id']}: work disk backing is not a live base template")
        for v in live.values():
            if v["kind"] in ("child", "build"):
                disk = paths_of(v)[0]
                if Path(disk).exists():
                    b = self.host.backing_file(disk)
                    if b not in bases:
                        problems.append(f"{v['id']}: backing {b} is not a live base")
        for v in live.values():
            if v["kind"] == "base":
                for f in ("disk.qcow2", "work.qcow2"):
                    b = self.host.backing_file(str(Path(v["path"]) / f))
                    if b:
                        problems.append(f"{v['id']}: {f} has a backing file {b}")
        for cmd in self.host.processes():
            m = re.search(r"tpmstate dir=(\S+?)/tpm-state", cmd)
            if m and str(self.root) in m.group(1):
                d = Path(m.group(1))
                dom = PREFIX + d.name
                if domains.get(dom) != "running":
                    problems.append(f"swtpm running for {d} while {dom} is not running")
        used = tree_size(self.root)
        if used > cfg["budget_gib"] * GIB:
            problems.append(f"root uses {used / GIB:.1f} GiB, budget {cfg['budget_gib']} GiB")
        if not quiet:
            for p in problems:
                self.say(p)
            self.say("audit: clean" if not problems else f"audit: {len(problems)} problem(s)")
        return problems

    def gc(self, apply=False):
        """Resolve interrupted operations. Never touches paths the ledger does not name."""
        self.require_initialised()
        actions = []
        with self.ledger.lock():
            state = self.ledger.state()
            builder = PREFIX + "c00"
            domain_id = f"domain/{builder}"
            builds = [v for v in state.values() if pending_build(v)]
            defining = state.get(domain_id, {}).get("op") == "intent"
            domains = self.host.domains() if builds or defining else {}
            builder_off = domains.get(builder, "shut off") == "shut off"
            for v in state.values():
                if pending_build(v):
                    if not builder_off:
                        self.say(f"skip {v['id']}: {builder} is active or its state is unknown")
                    else:
                        actions.append(("finish-remove" if v["op"] == "removing" else "discard", v))
                elif v["id"] == domain_id and defining and builder in domains:
                    actions.append(("record-defined", v))
                elif v["op"] == "intent" or (v["op"] == "failed" and v.get("keep")):
                    actions.append(("discard", v))
                elif v["op"] == "removing":
                    actions.append(("finish-remove", v))
            if apply and builds and builder_off:
                self._stop_tpm(builder)
            for kind, v in actions:
                if kind == "record-defined":
                    self.say(f"record persistent domain {builder}")
                    if apply:
                        self.ledger.append("created", "domain", domain_id)
                    continue
                ps = [p for p in paths_of(v) if Path(p).exists() and not v.get("external")]
                self.say(f"{kind} {v['id']}: {' '.join(ps) or '(nothing on disk)'}")
                if not apply:
                    continue
                for p in ps:
                    remove_exact(Path(p), self.root)
                self.ledger.append("failed" if kind == "discard" else "removed", v["kind"], v["id"], keep=False)
        orphans = [p for p in self.audit(quiet=True) if p.startswith("orphan:")]
        for o in orphans:
            self.say(f"{o} (not in ledger; gc will not remove it)")
        if not apply and actions:
            self.say("dry run; pass --apply to act")
        return actions

    def status(self):
        self.require_initialised()
        base = self.current_base()
        rnd = self.open_round()
        self.say(f"root {self.root}: {tree_size(self.root) / GIB:.1f} GiB used of {self.cfg['budget_gib']} GiB budget, "
                 f"{self.host.free_bytes(self.root) / GIB:.0f} GiB free on the filesystem")
        for v in sorted(self.ledger.live("base").values(), key=lambda v: v["id"]):
            mark = " (current)" if base and v["id"] == base["id"] else ""
            self.say(f"  {v['id']}{mark} driver {v.get('driver_version')} {v['op']}")
        self.say(f"  round: {rnd['id']} on {rnd['base']}" if rnd else "  round: none open")
        for k in sorted(self.ledger.live("slot")):
            slot = k.split("/")[1]
            held = [c for c in self.ledger.live("child") if c.endswith("/" + slot)]
            self.say(f"  {slot}: {self.host.domstate(self.domain_name(slot))}, {'holds ' + held[0] if held else 'idle'}")


# --------------------------------------------------------------------------- CLI

def main(argv=None):
    ap = argparse.ArgumentParser(
        prog="vgpu-rounds", description=__doc__.split("\n")[0],
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=f"""exit status:
  0  done
  1  error (a start that failed prints one 'error:' line, then the QEMU log tail)
  2  refused: a rule or the admission lock forbade it; nothing was changed
  {EXIT_DOMAIN_ENDED}  the domain shut down or reset itself before the guest agent answered
     (`virsh domstate --reason` read 'shut off (shutdown)'): child start, child
     reset --start, base build. The domain is shut off and its TPM unit stopped;
     `child start` may be run again (once), only after the first command has exited;
     never overlap the commands. After base build, run gc --apply first.""")
    ap.add_argument("--root", default=os.environ.get("VGPU_ROUNDS_ROOT", DEFAULT_ROOT))
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("init")
    sub.add_parser("adopt")
    s = sub.add_parser("slot"); ss = s.add_subparsers(dest="sub", required=True)
    x = ss.add_parser("define"); x.add_argument("count", type=int)
    x = ss.add_parser("undefine"); x.add_argument("slot")
    x = ss.add_parser("display", help="redefine one shut-off slot with another VNC display")
    x.add_argument("slot"); x.add_argument("display", choices=DISPLAYS)
    b = sub.add_parser("base"); bs = b.add_subparsers(dest="sub", required=True)
    x = bs.add_parser("import"); x.add_argument("dir"); x.add_argument("--src", required=True); x.add_argument("--note", default="")
    x = bs.add_parser("publish"); x.add_argument("id")
    x = bs.add_parser("build"); x.add_argument("--package"); x.add_argument("--pins")
    x.add_argument("--support", help="virtio-win ISO: install the balloon driver and its statistics service")
    x.add_argument("--skip-tidy", action="store_true")
    x.add_argument("--publish", action="store_true")
    r = sub.add_parser("round"); rs = r.add_subparsers(dest="sub", required=True)
    rs.add_parser("open"); rs.add_parser("close")
    c = sub.add_parser("child"); cs = c.add_subparsers(dest="sub", required=True)
    for n in ("start", "stop"):
        x = cs.add_parser(n); x.add_argument("slot")
        if n == "stop":
            x.add_argument("--require-clean", action="store_true")
            x.add_argument("--hard", action="store_true",
                           help="power off at once, keeping the disks (a bugchecked or hung guest)")
    x = cs.add_parser("reset"); x.add_argument("slot"); x.add_argument("--start", action="store_true")
    x = cs.add_parser("release"); x.add_argument("slot"); x.add_argument("--evidence", nargs="*", default=[])
    x.add_argument("--failed", action="store_true")
    sub.add_parser("audit")
    x = sub.add_parser("gc"); x.add_argument("--apply", action="store_true")
    sub.add_parser("status")
    l = sub.add_parser("ledger"); ls = l.add_subparsers(dest="sub", required=True); ls.add_parser("compact")
    a = ap.parse_args(argv)
    t = Rounds(a.root)
    readonly = a.cmd in {"audit", "status"} or (a.cmd == "gc" and not a.apply)
    try:
        operation = "/".join(filter(None, (a.cmd, getattr(a, "sub", None))))
        with contextlib.nullcontext() if readonly else manager_mutation(t.root, operation):
            if a.cmd == "init": t.init()
            elif a.cmd == "adopt": t.adopt()
            elif a.cmd == "slot" and a.sub == "define": t.slot_define(a.count)
            elif a.cmd == "slot" and a.sub == "display": t.slot_display(a.slot, a.display)
            elif a.cmd == "slot": t.slot_undefine(a.slot)
            elif a.cmd == "base" and a.sub == "import": t.base_import(a.dir, a.src, a.note)
            elif a.cmd == "base" and a.sub == "publish": t.base_publish(a.id)
            elif a.cmd == "base": t.base_build(a.package, a.pins, a.publish, tidy=not a.skip_tidy, support_iso=a.support)
            elif a.cmd == "round" and a.sub == "open": t.round_open()
            elif a.cmd == "round": t.round_close()
            elif a.cmd == "child" and a.sub == "start": t.child_start(a.slot)
            elif a.cmd == "child" and a.sub == "stop": t.child_stop(a.slot, a.require_clean, a.hard)
            elif a.cmd == "child" and a.sub == "reset": t.child_reset(a.slot, a.start)
            elif a.cmd == "child": t.child_release(a.slot, a.evidence, a.failed)
            elif a.cmd == "audit": return 1 if t.audit() else 0
            elif a.cmd == "gc": t.gc(a.apply)
            elif a.cmd == "status": t.status()
            elif a.cmd == "ledger":
                with t.ledger.lock():
                    t.ledger.compact()
    except (Refused, AdmissionRefused) as e:
        print(f"refused: {e}", file=sys.stderr)
        return 2
    except StartFailed as e:
        print(f"error: {e.summary}", file=sys.stderr)
        for line in e.tail:
            print(f"  {line}", file=sys.stderr)
        return EXIT_DOMAIN_ENDED if isinstance(e, DomainEnded) else 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
