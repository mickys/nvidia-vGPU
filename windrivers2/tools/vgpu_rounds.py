#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Create, track and remove vGPU round resources on the host.

Every file lives under one root (default /mnt/ssd4tb1/vgpu-rounds). Every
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

DEFAULT_ROOT = "/mnt/ssd4tb1/vgpu-rounds"
PREFIX = "vgpu-round-"
CONTROL = {"ledger.jsonl", "ledger.jsonl.1", "ledger.lock", "config.json", "bases", "slots", "evidence", "dumps"}
LIVE_OPS = {"created", "published"}
GIB = 1 << 30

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
    "min_free_gib": 300,
    "base_reserve_gib": 40,
    "overlay_reserve_gib": 8,
    "evidence_cap_mib": 50,
    "evidence_rounds": 10,
    "keep_bases": 2,
    "shutdown_timeout_s": 120,
    "agent_timeout_s": 900,
}


class Refused(Exception):
    """The operation would break a rule; nothing was changed."""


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

    def domstate(self, name):
        p = self.run(["virsh", "domstate", name], check=False)
        return p.stdout.strip() if p.returncode == 0 else None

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
                     check=False, timeout=timeout + 30)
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
        state = [v for v in self.state().values() if v["op"] not in ("removed", "failed")]
        snap = {"op": "snapshot", "ts": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                "seq": max((e.get("seq", 0) for e in self.events()), default=0), "events": state}
        old = self.root / "ledger.jsonl.1"
        if old.exists():
            old.unlink()
        self.path.rename(old)
        self.path.write_text(json.dumps(snap, sort_keys=True) + "\n")


# --------------------------------------------------------------------------- helpers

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


def domain_xml(cfg, name, slot_dir: Path, mdev, mac, vnc, media=None):
    cdrom = ""
    if media:
        cdrom = f"""
    <disk type='file' device='cdrom'>
      <driver name='qemu' type='raw'/>
      <source file='{media}'/>
      <target dev='sdb' bus='sata'/>
      <readonly/>
    </disk>"""
    return f"""<domain type='kvm' xmlns:qemu='http://libvirt.org/schemas/domain/qemu/1.0'>
  <name>{name}</name>
  <memory unit='MiB'>{cfg['memory_mib']}</memory>
  <vcpu placement='static'>{cfg['vcpus']}</vcpu>
  <os>
    <type arch='x86_64' machine='pc-q35-11.1'>hvm</type>
    <loader readonly='yes' secure='yes' type='pflash'>{cfg['loader']}</loader>
    <nvram template='{cfg['nvram_template']}'>{slot_dir}/nvram.fd</nvram>
  </os>
  <features><acpi/><apic/><smm state='on'/></features>
  <cpu mode='host-passthrough' check='none' migratable='off'>
    <topology sockets='1' dies='1' cores='{cfg['vcpus']}' threads='1'/>
  </cpu>
  <clock offset='localtime'/>
  <on_poweroff>destroy</on_poweroff>
  <on_reboot>destroy</on_reboot>
  <on_crash>destroy</on_crash>
  <devices>
    <emulator>{cfg['emulator']}</emulator>
    <disk type='file' device='disk'>
      <driver name='qemu' type='qcow2' discard='unmap' detect_zeroes='unmap'/>
      <source file='{slot_dir}/disk.qcow2'/>
      <target dev='sda' bus='sata'/>
      <boot order='1'/>
    </disk>{cdrom}
    <controller type='usb' model='qemu-xhci'/>
    <controller type='virtio-serial'/>
    <interface type='bridge'>
      <mac address='{mac}'/>
      <source bridge='{cfg['bridge']}'/>
      <model type='e1000e'/>
    </interface>
    <channel type='unix'><target type='virtio' name='org.qemu.guest_agent.0'/></channel>
    <input type='tablet' bus='usb'/>
    <graphics type='vnc' port='{vnc}' autoport='no' listen='{cfg['vnc_listen']}' sharePolicy='ignore'>
      <listen type='address' address='{cfg['vnc_listen']}'/>
    </graphics>
    <video><model type='vga' vram='16384' heads='1' primary='yes'/></video>
    <hostdev mode='subsystem' type='mdev' managed='no' model='vfio-pci' display='off'>
      <source><address uuid='{mdev}'/></source>
    </hostdev>
    <memballoon model='none'/>
  </devices>
  <qemu:commandline>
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
$r.Bugchecks=@(Get-WinEvent -FilterHashtable @{LogName='System';Id=1001,41,6008;StartTime=$os.LastBootUpTime} -ErrorAction SilentlyContinue).Count
$r.Store=@(Get-WindowsDriver -Online | Where-Object { (Split-Path -Leaf $_.OriginalFileName) -eq 'osvgpu-wddm.inf' } | ForEach-Object { "$($_.Driver):$($_.Version)" })
$r | ConvertTo-Json -Compress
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
$before=@(Get-WindowsDriver -Online | ForEach-Object Driver)
& pnputil.exe /add-driver (Join-Path $package 'osvgpu-wddm.inf') | Out-Null
if($LASTEXITCODE -ne 0){throw "pnputil $LASTEXITCODE"}
$added=@(Get-WindowsDriver -Online | Where-Object { $_.Driver -notin $before -and (Split-Path -Leaf $_.OriginalFileName) -eq 'osvgpu-wddm.inf' })
if($added.Count -ne 1){throw 'no unique new OEM'}
& (Join-Path $m 'select.exe') $dev[0].InstanceId (Join-Path "$env:SystemRoot\INF" $added[0].Driver) $version | Out-Null
if($LASTEXITCODE -ne 0){throw "select $LASTEXITCODE"}
"INSTALLED $($added[0].Driver) $version"
"""

TIDY_PS = r"""$ErrorActionPreference='Continue'; $ProgressPreference='SilentlyContinue'
$active=(Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -like 'PCI\VEN_10DE&DEV_26B1*').InfName
Get-WindowsDriver -Online | Where-Object { (Split-Path -Leaf $_.OriginalFileName) -eq 'osvgpu-wddm.inf' -and $_.Driver -ne $active } | ForEach-Object { & pnputil.exe /delete-driver $_.Driver | Out-Null; "deleted $($_.Driver)" }
foreach($p in 'C:\Windows\MEMORY.DMP','C:\Windows\Minidump','C:\Windows\LiveKernelReports'){ if(Test-Path $p){ Remove-Item -LiteralPath $p -Recurse -Force -ErrorAction SilentlyContinue } }
Get-ChildItem C:\Windows\Temp -Force -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
wevtutil el | ForEach-Object { wevtutil cl "$_" 2>$null }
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
        return json.loads(p.read_text()) if p.exists() else dict(DEFAULT_CONFIG)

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
                if f"slot/{slot}" in live and f"domain/{dom}" in live:
                    self.say(f"{slot}: already defined")
                    continue
                if dom in domains and f"domain/{dom}" not in live:
                    raise Refused(f"{dom} exists in libvirt but not in the ledger")
                self.say(f"{slot}: define {dom} at {xml_path}, dir {d}, mdev {sc['mdev']}")
                self.ledger.append("intent", "slot", f"slot/{slot}", path=str(d / "slot.json"), mdev=sc["mdev"])
                d.mkdir(parents=True, exist_ok=True)
                (d / "slot.json").write_text(json.dumps(dict(slot=slot, domain=dom, **sc), indent=1) + "\n")
                self.ledger.append("created", "slot", f"slot/{slot}")
                self.ledger.append("intent", "domain", f"domain/{dom}", path=xml_path, external=True)
                xml = domain_xml(cfg, dom, d, sc["mdev"], sc["mac"], sc["vnc"])
                tmp = d / "domain.xml.tmp"
                tmp.write_text(xml)
                try:
                    self.host.run(["virsh", "define", str(tmp)])
                finally:
                    tmp.unlink()
                self.ledger.append("created", "domain", f"domain/{dom}")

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
    def base_build(self, package_iso, pins_json, publish=False):
        self.require_initialised()
        cfg = self.cfg
        pins = json.loads(Path(pins_json).read_text())
        iso = Path(package_iso)
        if self.host.run(["sha256sum", str(iso)]).stdout.split()[0] != pins["iso_sha256"]:
            raise Refused("package ISO does not match pins.json")
        with self.ledger.lock():
            if self.open_round():
                raise Refused("a round is open; the builder borrows a slot mdev")
            parent = self.current_base()
            if not parent:
                raise Refused("no published base to build from")
            borrow = cfg["builder"]["borrow"]
            mdev = cfg["slots"][borrow]["mdev"]
            for name, state in self.host.domains().items():
                if state == "running" and mdev in self.host.domain_mdevs(name):
                    raise Refused(f"mdev {mdev} is in use by {name}")
            self.check_budget((cfg["base_reserve_gib"] + cfg["overlay_reserve_gib"]) * GIB)
            bid = next_id("b", [k.split("/")[1] for k in self.ledger.state() if k.startswith("base/")])
            work = self.root / "bases" / f"{bid}.build"
            self.ledger.append("intent", "build", f"build/{bid}", path=str(work), parent=parent["id"])
            work.mkdir(parents=True)
            pdir = Path(parent["path"])
            self._make_child_state(pdir, work)
            (work / "media").mkdir()
            shutil.copy2(iso, work / "media" / "package.iso")
            self.ledger.append("created", "build", f"build/{bid}")
        dom = PREFIX + "c00"
        xml = domain_xml(cfg, dom, work, mdev, cfg["builder"]["mac"], cfg["builder"]["vnc"], media=work / "media" / "package.iso")
        (work / "domain.xml").write_text(xml)
        try:
            self._cold_start(dom, work, transient=True)
            hashes = "\n".join(f" '{k}'='{v}'" for k, v in pins["members"].items())
            out = self._guest_ps(dom, INSTALL_PS.replace("@MANIFEST@", pins["manifest_sha256"]).replace("@HASHES@", hashes))
            m = re.search(r"INSTALLED (oem\d+\.inf) (\S+)", out)
            if not m:
                raise RuntimeError(f"install did not report success: {out[-400:]}")
            version = m.group(2)
            self.say(f"installed {m.group(1)} {version}")
            self._cold_stop(dom)
            self._cold_start(dom, work, transient=True)
            self.say(self._guest_ps(dom, TIDY_PS).strip())
            self._cold_stop(dom)
            self._cold_start(dom, work, transient=True)
            gate = self._gate(dom, version)
            self._cold_stop(dom)
        except Exception:
            self._cold_stop(dom, quiet=True)
            self.say(f"build failed; {work} kept for inspection, remove with gc --apply")
            with self.ledger.lock():
                self.ledger.append("failed", "build", f"build/{bid}", keep=True)
            raise
        with self.ledger.lock():
            dest = self.root / "bases" / bid
            self.ledger.append("intent", "base", f"base/{bid}", path=str(dest), parent=parent["id"])
            dest.mkdir()
            self.host.run(["nice", "-n", "19", "ionice", "-c2", "-n7", "qemu-img", "convert", "-O", "qcow2",
                           str(work / "disk.qcow2"), str(dest / "disk.qcow2")], timeout=7200)
            shutil.copy2(work / "nvram.fd", dest / "nvram.fd")
            shutil.copytree(work / "tpm-state", dest / "tpm-state", symlinks=True)
            meta = {"id": bid, "parent": parent["id"], "driver_version": version,
                    "package_iso_sha256": pins["iso_sha256"], "gate": {"result": "pass", "ts": gate["Boot"], "detail": gate}}
            (dest / "base.json").write_text(json.dumps(meta, indent=1) + "\n")
            os.chmod(dest / "disk.qcow2", 0o444)
            self.ledger.append("created", "base", f"base/{bid}", driver_version=version)
            self.ledger.append("removing", "build", f"build/{bid}")
            remove_exact(work, self.root)
            self.ledger.append("removed", "build", f"build/{bid}")
        self.say(f"built {bid} from {parent['id']} with driver {version}")
        if publish:
            self.base_publish(bid)
        return bid

    def _make_child_state(self, base_dir: Path, dest: Path):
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
        self.host.run(["systemd-run", "--unit", unit, "--uid=libvirt-qemu", "--gid=libvirt-qemu",
                       "-p", f"RuntimeDirectory={unit}", "-p", "RuntimeDirectoryMode=0750", "-p", "UMask=0077",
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

    def _cold_start(self, dom, state_dir: Path, transient=False):
        if self.host.domstate(dom) == "running":
            raise Refused(f"{dom} is already running")
        self._start_tpm(dom, state_dir)
        if transient:
            self.host.run(["virsh", "create", str(state_dir / "domain.xml")])
        else:
            self.host.run(["virsh", "start", dom])
        limit = self.cfg["agent_timeout_s"]
        waited = 0
        while waited < limit:
            if self.host.agent(dom, "guest-ping", timeout=5) is not None:
                self.say(f"{dom}: agent up after {waited}s")
                return
            self.host.sleep(5)
            waited += 5
        raise RuntimeError(f"{dom}: guest agent not up after {limit}s")

    def _cold_stop(self, dom, quiet=False):
        state = self.host.domstate(dom)
        if state not in (None, "shut off"):
            self.host.run(["virsh", "shutdown", dom], check=False)
            waited = 0
            while waited < self.cfg["shutdown_timeout_s"] and self.host.domstate(dom) not in (None, "shut off"):
                self.host.sleep(5)
                waited += 5
            if self.host.domstate(dom) not in (None, "shut off"):
                if not quiet:
                    self.say(f"{dom}: no clean shutdown after {waited}s, destroying")
                self.host.run(["virsh", "destroy", dom], check=False)
        self._stop_tpm(dom)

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

    def _gate(self, dom, version=None):
        self.host.sleep(30)
        out = self._guest_ps(dom, GATE_PS)
        g = json.loads(out.strip().splitlines()[-1])
        problems = []
        if version and g.get("Version") != version:
            problems.append(f"version {g.get('Version')} != {version}")
        if g.get("Code") != 0:
            problems.append(f"code {g.get('Code')}")
        if g.get("Service") != "Running":
            problems.append(f"service {g.get('Service')}")
        if not g.get("Explorer"):
            problems.append("no desktop session")
        if not g.get("TestSigning"):
            problems.append("testsigning off")
        if g.get("Bugchecks"):
            problems.append(f"{g['Bugchecks']} bugcheck/dirty-shutdown events")
        if problems:
            raise RuntimeError(f"{dom}: gate failed: {'; '.join(problems)}")
        self.say(f"{dom}: gate pass {g.get('Version')} code 0, desktop {','.join(g['Explorer'])}")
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
            self.check_budget(len(slots) * cfg["overlay_reserve_gib"] * GIB)
            rid = next_id("r", [k.split("/")[1] for k in self.ledger.state() if k.startswith("round/")])
            self._expire_evidence(rid)
            self.ledger.append("created", "round", f"round/{rid}", base=base["id"])
            bdir = Path(base["path"])
            for slot in slots:
                d = self.slot_dir(slot)
                key = f"child/{rid}/{slot}"
                paths = [str(d / "disk.qcow2"), str(d / "nvram.fd"), str(d / "tpm-state")]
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

    def child_start(self, slot):
        self._child(slot)
        dom = self.domain_name(slot)
        mdev = self.cfg["slots"][slot]["mdev"]
        for name, state in self.host.domains().items():
            if name != dom and state == "running" and mdev in self.host.domain_mdevs(name):
                raise Refused(f"mdev {mdev} is in use by {name}")
        self._cold_start(dom, self.slot_dir(slot))

    def child_stop(self, slot):
        self._cold_stop(self.domain_name(slot))

    def child_release(self, slot, evidence=(), failed=False):
        rnd, child = self._child(slot)
        rid = rnd["id"].split("/")[1]
        self._cold_stop(self.domain_name(slot))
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
            if v["op"] == "failed" and v.get("keep"):
                owned.append(Path(v["path"]))
        owned_set = set(owned)

        def covered(p: Path):
            return p in owned_set or any(o in p.parents for o in owned_set) or any(p in o.parents for o in owned_set)

        for dirpath, dirs, files in os.walk(self.root):
            for name in dirs + files:
                p = Path(dirpath) / name
                rel = p.relative_to(self.root)
                if len(rel.parts) == 1 and rel.parts[0] in CONTROL:
                    continue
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
        ours = {k.split("/", 1)[1] for k in live if k.startswith("domain/")}
        for name, st in domains.items():
            if name.startswith(PREFIX) and name not in ours and not (name == PREFIX + "c00" and st == "running"):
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
        for v in live.values():
            if v["kind"] in ("child", "build"):
                disk = paths_of(v)[0] if v["kind"] == "child" else str(Path(v["path"]) / "disk.qcow2")
                if Path(disk).exists():
                    b = self.host.backing_file(disk)
                    if b not in bases:
                        problems.append(f"{v['id']}: backing {b} is not a live base")
        for v in live.values():
            if v["kind"] == "base":
                b = self.host.backing_file(str(Path(v["path"]) / "disk.qcow2"))
                if b:
                    problems.append(f"{v['id']}: base has a backing file {b}")
        for cmd in self.host.processes():
            m = re.search(r"tpmstate dir=(\S+?)/tpm-state", cmd)
            if m and str(self.root) in m.group(1):
                d = Path(m.group(1))
                dom = PREFIX + ("c00" if d.name.endswith(".build") else d.name)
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
            for v in self.ledger.state().values():
                if v["op"] == "intent" or (v["op"] == "failed" and v.get("keep")):
                    actions.append(("discard", v))
                elif v["op"] == "removing":
                    actions.append(("finish-remove", v))
            for kind, v in actions:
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
    ap = argparse.ArgumentParser(prog="vgpu-rounds", description=__doc__.split("\n")[0])
    ap.add_argument("--root", default=os.environ.get("VGPU_ROUNDS_ROOT", DEFAULT_ROOT))
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("init")
    sub.add_parser("adopt")
    s = sub.add_parser("slot"); ss = s.add_subparsers(dest="sub", required=True)
    x = ss.add_parser("define"); x.add_argument("count", type=int)
    x = ss.add_parser("undefine"); x.add_argument("slot")
    b = sub.add_parser("base"); bs = b.add_subparsers(dest="sub", required=True)
    x = bs.add_parser("import"); x.add_argument("dir"); x.add_argument("--src", required=True); x.add_argument("--note", default="")
    x = bs.add_parser("publish"); x.add_argument("id")
    x = bs.add_parser("build"); x.add_argument("--package", required=True); x.add_argument("--pins", required=True)
    x.add_argument("--publish", action="store_true")
    r = sub.add_parser("round"); rs = r.add_subparsers(dest="sub", required=True)
    rs.add_parser("open"); rs.add_parser("close")
    c = sub.add_parser("child"); cs = c.add_subparsers(dest="sub", required=True)
    for n in ("start", "stop"):
        x = cs.add_parser(n); x.add_argument("slot")
    x = cs.add_parser("release"); x.add_argument("slot"); x.add_argument("--evidence", nargs="*", default=[])
    x.add_argument("--failed", action="store_true")
    sub.add_parser("audit")
    x = sub.add_parser("gc"); x.add_argument("--apply", action="store_true")
    sub.add_parser("status")
    l = sub.add_parser("ledger"); ls = l.add_subparsers(dest="sub", required=True); ls.add_parser("compact")
    a = ap.parse_args(argv)
    t = Rounds(a.root)
    try:
        if a.cmd == "init": t.init()
        elif a.cmd == "adopt": t.adopt()
        elif a.cmd == "slot" and a.sub == "define": t.slot_define(a.count)
        elif a.cmd == "slot": t.slot_undefine(a.slot)
        elif a.cmd == "base" and a.sub == "import": t.base_import(a.dir, a.src, a.note)
        elif a.cmd == "base" and a.sub == "publish": t.base_publish(a.id)
        elif a.cmd == "base": t.base_build(a.package, a.pins, a.publish)
        elif a.cmd == "round" and a.sub == "open": t.round_open()
        elif a.cmd == "round": t.round_close()
        elif a.cmd == "child" and a.sub == "start": t.child_start(a.slot)
        elif a.cmd == "child" and a.sub == "stop": t.child_stop(a.slot)
        elif a.cmd == "child": t.child_release(a.slot, a.evidence, a.failed)
        elif a.cmd == "audit": return 1 if t.audit() else 0
        elif a.cmd == "gc": t.gc(a.apply)
        elif a.cmd == "status": t.status()
        elif a.cmd == "ledger":
            with t.ledger.lock():
                t.ledger.compact()
    except Refused as e:
        print(f"refused: {e}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
