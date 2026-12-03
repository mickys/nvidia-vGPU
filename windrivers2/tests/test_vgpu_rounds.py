#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise vgpu_rounds against a temporary root and a simulated host."""

import base64
import io
import json
import os
from pathlib import Path
import sys
import subprocess
import tempfile
import unittest
from xml.etree import ElementTree
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import vgpu_rounds as vr  # noqa: E402
from check_wddm_version import check_version  # noqa: E402

GATE_OK = {"Computer": "VGPU-BASE", "Boot": "2026-11-27T07:00:00", "Version": "2026.11.27.358", "Oem": "oem7.inf",
           "Code": 0, "Service": "Running", "Explorer": ["VGPU-BASE\\micky"], "TestSigning": True, "Bugchecks": 0,
           "Store": ["oem7.inf:2026.11.27.358"], "Dwm": [{"Pid": 1172, "Umd": True}], "DwmFaults": []}


class FakeHost:
    def __init__(self, root):
        self.root = Path(root)
        self.doms = {}          # name -> {"state", "mdevs", "persistent"}
        self.backing = {}       # image path -> backing path
        self.units = set()
        self.log = []
        self.free = 1000 * vr.GIB
        self.mdevctl = "\n".join(s["mdev"] for s in vr.DEFAULT_CONFIG["slots"].values())
        self.gate = dict(GATE_OK)
        self.procs = []
        self.clock = 0
        self.virsh_latency = 0.012
        self.qemu_logs = {}         # domain -> lines of its latest start
        self.domstate_fails = []    # per domstate call: None = virsh fails, "timeout" = raises, else a real read
        self.start_fails = False    # `virsh start` exits non-zero
        self.destroy_sticks = False  # `virsh destroy` leaves the state alone

    # Host interface
    def sleep(self, s):
        self.clock += s

    def monotonic(self):
        return self.clock

    def exists(self, path):
        return True

    def free_bytes(self, path):
        return self.free

    def processes(self):
        return list(self.procs)

    def domains(self):
        return {n: self.domstate(n) for n in self.doms}

    def virsh_call(self, argv, timeout):
        self.clock += min(self.virsh_latency, timeout)
        if timeout < self.virsh_latency:
            raise subprocess.TimeoutExpired(argv, timeout)

    def domstate(self, name, timeout=600):
        argv = ["virsh", "domstate", name]
        self.virsh_call(argv, timeout)
        if self.domstate_fails:
            how = self.domstate_fails.pop(0)
            if how == "timeout":
                self.clock += timeout - self.virsh_latency
                raise subprocess.TimeoutExpired(argv, timeout)
            if how is None:
                return None
        d = self.doms.get(name)
        return d["state"] if d else None

    def domstate_reason(self, name):
        self.virsh_call(["virsh", "domstate", name, "--reason"], 10)
        d = self.doms.get(name)
        return f"{d['state']} ({d.get('reason', 'unknown')})" if d else None

    def qemu_log_tail(self, name, lines=12):
        return self.qemu_logs.get(name, [])[-lines:]

    def domain_mdevs(self, name):
        return set(self.doms[name]["mdevs"])

    def backing_file(self, image):
        return self.backing.get(str(image))

    def unit_active(self, unit):
        return unit in self.units

    def agent(self, domain, command, arguments=None, timeout=30):
        self.virsh_call(["virsh", "qemu-agent-command", domain], timeout)
        if self.doms.get(domain, {}).get("state") != "running":
            return None
        if command == "guest-ping":
            return {}
        if command == "guest-exec":
            script = base64.b64decode(arguments["arg"][-1]).decode("utf-16le")
            self.last_script = script
            self.log.append(["guest-exec", script])
            return {"pid": 7}
        if command == "guest-exec-status":
            s = self.last_script
            if "FLUSHED" in s:
                out = "FLUSHED\n"
            elif "WORKDISK" in s:
                out = "WORKDISK W: 20G\n"
            elif "BALLOON " in s:
                out = "BALLOON 100.101.104.30200\n"
            elif "INSTALLED" in s:
                out = "INSTALLED oem7.inf 2026.11.27.358\n"
            elif "TIDY" in s:
                out = "TIDY oem7.inf\n"
            else:
                out = json.dumps(self.gate) + "\n"
            return {"exited": True, "exitcode": 0, "out-data": base64.b64encode(out.encode()).decode()}
        raise AssertionError(command)

    def run(self, argv, check=True, timeout=600):
        self.log.append(argv)

        class P:
            returncode = 0
            stdout = ""
            stderr = ""
        p = P()
        cmd = argv[0]
        if cmd == "nice":
            argv = argv[argv.index("qemu-img"):]
            cmd = "qemu-img"
        if cmd == "mdevctl":
            p.stdout = self.mdevctl
        elif cmd == "qemu-img" and argv[1] == "create":
            if "-b" in argv:
                img = argv[-1]
                self.backing[img] = argv[argv.index("-b") + 1]
            else:
                img = argv[-2]
            Path(img).write_bytes(b"QFI")
        elif cmd == "qemu-img" and argv[1] == "convert":
            Path(argv[-1]).write_bytes(b"QFI-flat")
        elif cmd == "sha256sum":
            p.stdout = "aa" * 32 + "  x\n"
        elif cmd == "virsh":
            sub = argv[1]
            if sub == "define":
                xml = Path(argv[2]).read_text()
                name = xml.split("<name>")[1].split("</name>")[0]
                mdev = xml.split("<address uuid='")[1].split("'")[0]
                self.doms[name] = {"state": "shut off", "mdevs": [mdev], "persistent": True}
            elif sub == "create":
                xml = Path(argv[2]).read_text()
                name = xml.split("<name>")[1].split("</name>")[0]
                mdev = xml.split("<address uuid='")[1].split("'")[0]
                self.doms[name] = {"state": "running", "mdevs": [mdev], "persistent": False}
            elif sub == "start":
                if self.start_fails:
                    p.returncode = 1
                    if check:
                        raise RuntimeError("virsh failed (1): error: Failed to start domain")
                else:
                    self.doms[argv[2]].update(state="running", reason="booted")
            elif sub in ("shutdown", "destroy"):
                d = self.doms.get(argv[2])
                if d and not (sub == "destroy" and self.destroy_sticks):
                    d["reason"] = "destroyed" if sub == "destroy" else "shutdown"
                    if d["persistent"]:
                        d["state"] = "shut off"
                    else:
                        del self.doms[argv[2]]
            elif sub == "domuuid":
                p.stdout = "11111111-2222-3333-4444-555555555555\n"
            elif sub == "undefine":
                self.doms.pop(argv[2], None)
        elif cmd == "systemd-run":
            self.units.add(argv[2])
        elif cmd == "systemctl" and argv[1] == "stop":
            self.units.discard(argv[2])
        return p


def make(tmp):
    root = Path(tmp) / "vgpu-rounds"
    host = FakeHost(root)
    out = io.StringIO()
    t = vr.Rounds(root, host=host, out=out)
    t.init()
    return t, host, root


def seed_base(t, root, bid="b0001", version="2026.11.27.357"):
    d = root / "bases" / bid
    d.mkdir(parents=True)
    (d / "disk.qcow2").write_bytes(b"QFI-base")
    (d / "work.qcow2").write_bytes(b"QFI-work")
    (d / "nvram.fd").write_bytes(b"\0" * 16)
    (d / "tpm-state").mkdir()
    (d / "tpm-state" / "tpm2-00.permall").write_bytes(b"tpm")
    (d / "base.json").write_text(json.dumps({"id": bid, "driver_version": version, "gate": {"result": "pass"}}))
    t.base_import(d, "7e9540c2", "test")
    t.base_publish(bid)


class RoundsTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.t, self.host, self.root = make(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def everything_under_root(self):
        return sorted(str(p.relative_to(self.root)) for p in self.root.rglob("*"))

    def test_round_lifecycle_leaves_nothing_behind(self):
        seed_base(self.t, self.root)
        self.t.slot_define(3)
        self.assertEqual(sorted(self.host.doms), ["vgpu-round-c01", "vgpu-round-c02", "vgpu-round-c03"])
        before = self.everything_under_root()
        self.assertEqual(self.t.audit(quiet=True), [])
        rid = self.t.round_open()
        self.assertEqual(rid, "r0001")
        for slot in ("c01", "c02", "c03"):
            disk = self.root / "slots" / slot / "disk.qcow2"
            self.assertTrue(disk.exists())
            self.assertEqual(self.host.backing[str(disk)], str(self.root / "bases/b0001/disk.qcow2"))
        self.assertEqual(self.t.audit(quiet=True), [])
        self.t.child_start("c01")
        self.assertEqual(self.host.domstate("vgpu-round-c01"), "running")
        self.assertIn("vgpu-round-c01-tpm", self.host.units)
        ev = Path(self.tmp.name) / "result.json"
        ev.write_text("{}")
        self.t.child_release("c01", evidence=[ev])
        self.assertEqual(self.host.domstate("vgpu-round-c01"), "shut off")
        self.assertNotIn("vgpu-round-c01-tpm", self.host.units)
        self.assertFalse((self.root / "slots/c01/disk.qcow2").exists())
        self.assertTrue((self.root / "evidence/r0001/c01/result.json").exists())
        self.t.round_close()
        self.assertEqual(self.t.audit(quiet=True), [])
        after = [p for p in self.everything_under_root() if not p.startswith("evidence/")]
        self.assertEqual(after, before)

    def test_reboot_is_a_cold_restart(self):
        seed_base(self.t, self.root)
        self.t.slot_define(1)
        xml = [a for a in self.host.log if a[:2] == ["virsh", "define"]]
        self.assertTrue(xml)
        text = vr.domain_xml(self.t.cfg, "vgpu-round-c01", self.root / "slots/c01", "u", "m", 1)
        self.assertIn("<on_reboot>destroy</on_reboot>", text)

    def test_orphans_are_reported_not_removed(self):
        seed_base(self.t, self.root)
        self.t.slot_define(1)
        stray = self.root / "slots" / "c01" / "leftover.qcow2"
        stray.write_bytes(b"x")
        top = self.root / "junk.iso"
        top.write_bytes(b"x")
        problems = self.t.audit(quiet=True)
        self.assertIn(f"orphan: {stray}", problems)
        self.assertIn(f"orphan: {top}", problems)
        self.t.gc(apply=True)
        self.assertTrue(stray.exists() and top.exists())
        with self.assertRaises(vr.Refused):
            self.t.round_open()

    def test_interrupted_create_is_resolved_by_gc(self):
        seed_base(self.t, self.root)
        partial = self.root / "slots" / "c09.partial"
        partial.mkdir(parents=True)
        (partial / "disk.qcow2").write_bytes(b"half")
        self.t.ledger.append("intent", "child", "child/r0009/c09", paths=[str(partial)])
        self.assertIn("unresolved intent: child/r0009/c09", self.t.audit(quiet=True))
        self.t.gc(apply=False)
        self.assertTrue(partial.exists())
        self.t.gc(apply=True)
        self.assertFalse(partial.exists())
        self.assertEqual(self.t.audit(quiet=True), [])

    def test_slot_mdev_in_use_elsewhere_blocks_round(self):
        seed_base(self.t, self.root)
        self.t.slot_define(1)
        self.host.doms["windrivers-w11-01"] = {"state": "running", "persistent": True,
                                               "mdevs": [vr.DEFAULT_CONFIG["slots"]["c01"]["mdev"]]}
        with self.assertRaises(vr.Refused) as cm:
            self.t.round_open()
        self.assertIn("attached to running windrivers-w11-01", str(cm.exception))

    def test_unledgered_slot_domain_is_reported(self):
        seed_base(self.t, self.root)
        self.host.doms["vgpu-round-c07"] = {"state": "shut off", "mdevs": [], "persistent": True}
        self.assertIn("unledgered domain: vgpu-round-c07 (shut off)", self.t.audit(quiet=True))

    def test_retention_keeps_two_and_respects_backing(self):
        seed_base(self.t, self.root, "b0001")
        seed_base(self.t, self.root, "b0002")
        stray_user = self.root / "bases" / "b0002" / "user.qcow2"
        self.host.backing[str(stray_user)] = str(self.root / "bases/b0001/disk.qcow2")
        stray_user.write_bytes(b"x")
        seed_base(self.t, self.root, "b0003")
        self.assertTrue((self.root / "bases/b0001").exists(), "b0001 still backs a file")
        stray_user.unlink()
        del self.host.backing[str(stray_user)]
        seed_base(self.t, self.root, "b0004")
        self.assertFalse((self.root / "bases/b0001").exists())
        self.assertFalse((self.root / "bases/b0002").exists())
        self.assertEqual(self.t.current_base()["id"], "base/b0004")

    def test_publish_refused_while_round_open(self):
        seed_base(self.t, self.root)
        self.t.slot_define(1)
        self.t.round_open()
        with self.assertRaises(vr.Refused):
            self.t.base_publish("b0001")

    def test_budget(self):
        seed_base(self.t, self.root)
        self.t.slot_define(2)
        self.host.free = 101 * vr.GIB
        with self.assertRaises(vr.Refused) as cm:
            self.t.round_open()
        self.assertIn("free space", str(cm.exception))

    def test_remove_exact_refuses_outside_root(self):
        with self.assertRaises(vr.Refused):
            vr.remove_exact(Path(self.tmp.name), self.root)
        with self.assertRaises(vr.Refused):
            vr.remove_exact(self.root, self.root)

    def _pins(self):
        iso = Path(self.tmp.name) / "package.iso"
        iso.write_bytes(b"iso")
        pins = Path(self.tmp.name) / "pins.json"
        pins.write_text(json.dumps({"iso_sha256": "aa" * 32, "manifest_sha256": "bb" * 32,
                                    "members": {"osvgpu-wddm.inf": "cc" * 32}}))
        return iso, pins

    def test_base_build_produces_standalone_gated_base(self):
        seed_base(self.t, self.root)
        self.t.slot_define(1)
        iso, pins = self._pins()
        bid = self.t.base_build(iso, pins, publish=True)
        self.assertEqual(bid, "b0002")
        d = self.root / "bases/b0002"
        self.assertTrue((d / "disk.qcow2").exists())
        self.assertIsNone(self.host.backing.get(str(d / "disk.qcow2")))
        self.assertFalse((self.root / "slots/c00/disk.qcow2").exists())
        self.assertEqual(json.loads((d / "base.json").read_text())["driver_version"], "2026.11.27.358")
        self.assertEqual(self.t.current_base()["id"], "base/b0002")
        self.assertEqual(self.host.domstate("vgpu-round-c00"), "shut off", "builder stays defined")
        self.assertFalse([a for a in self.host.log if a[:2] in (["virsh", "create"], ["virsh", "undefine"])])
        starts = [a for a in self.host.log if a[:2] == ["virsh", "start"]]
        self.assertEqual(len(starts), 2, "install and gate use separate cold boots")
        install = next(i for i, entry in enumerate(self.host.log)
                       if entry[0] == "guest-exec" and "INSTALLED" in entry[1])
        install_script = self.host.log[install][1]
        self.assertIn("package version mismatch", install_script)
        self.assertIn("-Name HiberbootEnabled -PropertyType DWord -Value 0", install_script)
        self.assertEqual([entry[:2] for entry in self.host.log[install+1:]
                          if entry[:2] in (["virsh", "shutdown"], ["virsh", "start"], ["virsh", "destroy"])],
                         [["virsh", "shutdown"], ["virsh", "start"], ["virsh", "destroy"]])
        gate = self.host.log.index(["guest-exec", vr.GATE_PS])
        self.assertGreater(gate, self.host.log.index(starts[1], install))
        self.assertLess(gate, self.host.log.index(["guest-exec", vr.TIDY_PS]))
        self.assertTrue((d / "work.qcow2").exists())
        self.assertIsNone(self.host.backing.get(str(d / "work.qcow2")))
        self.assertEqual(self.t.audit(quiet=True), [])

    def test_tidy_removes_kept_wer_reports_before_clearing_the_logs(self):
        # Windows logs a kept report again after boot, so a base must keep none.
        removal = next(line for line in vr.TIDY_PS.splitlines() if "WER\\ReportQueue" in line)
        for folder in ("ReportArchive", "ReportQueue"):
            self.assertIn(rf"'C:\ProgramData\Microsoft\Windows\WER\{folder}'", removal)
        # The folders stay; only what is in them goes.
        self.assertIn("Get-ChildItem -LiteralPath $p -Force", removal)
        self.assertNotIn("Remove-Item -LiteralPath $p", removal)
        self.assertLess(vr.TIDY_PS.index(removal), vr.TIDY_PS.index("wevtutil cl"))

    def test_base_build_rejects_shutdown_timeout_after_install(self):
        seed_base(self.t, self.root)
        iso, pins = self._pins()
        run = self.host.run

        def ignore_shutdown(argv, *args, **kwargs):
            if argv[:2] == ["virsh", "shutdown"]:
                self.host.log.append(argv)
                return None
            return run(argv, *args, **kwargs)

        self.host.run = ignore_shutdown
        with self.assertRaisesRegex(RuntimeError, "deferred install requires a clean shutdown"):
            self.t.base_build(iso, pins, publish=True)
        self.assertNotIn(["guest-exec", vr.GATE_PS], self.host.log)
        self.assertEqual(self.t.current_base()["id"], "base/b0001")

    def test_trial_version_guard_rejects_mismatched_fixed_resource(self):
        inf = self.root / "trial.inf"
        inf.write_text("[Version]\nDriverVer=11/27/2026,2026.11.27.9032\n")
        sys_file = self.root / "trial.sys"
        with patch("check_wddm_version.subprocess.run") as windres:
            windres.return_value.stdout = " FILEVERSION 2026, 11, 27, 357\n"
            with self.assertRaisesRegex(ValueError, "9032 differs from SYS FILEVERSION .*357"):
                check_version(inf, sys_file, "windres")
            windres.return_value.stdout = " FILEVERSION 2026, 11, 27, 9032\n"
            self.assertEqual(check_version(inf, sys_file, "windres"), "2026.11.27.9032")

    def test_base_build_shutdown_command_failure(self):
        seed_base(self.t, self.root)
        run = self.host.run

        def fail_shutdown(argv, check=True, timeout=600):
            if argv[:2] == ["virsh", "shutdown"]:
                self.assertTrue(check)
                raise RuntimeError("shutdown request failed")
            return run(argv, check, timeout)

        self.host.run = fail_shutdown
        with self.assertRaisesRegex(RuntimeError, "shutdown request failed"):
            self.t.base_build(*self._pins())
        self.assertNotIn(["guest-exec", vr.GATE_PS], self.host.log)

    def test_base_build_rejects_already_off_and_unknown_shutdown_state(self):
        builder = "vgpu-round-c00"
        for state, message in (("shut off", "expected a running domain"),
                               (None, "shutdown state is unknown")):
            with self.subTest(state=state):
                self.host.doms[builder] = {"state": state or "running", "persistent": True}
                if state is None:
                    run = self.host.run

                    def lose_state(argv, *args, **kwargs):
                        result = run(argv, *args, **kwargs)
                        if argv[:2] == ["virsh", "shutdown"]:
                            self.host.doms[builder]["state"] = None
                        return result

                    self.host.run = lose_state
                with self.assertRaisesRegex(RuntimeError, message):
                    self.t._clean_install_shutdown(builder)

    def test_child_stop_require_clean_uses_confirmed_shutdown(self):
        seed_base(self.t, self.root)
        self.t.slot_define(1)
        self.t.round_open()
        with self.assertRaisesRegex(RuntimeError, "expected a running domain"):
            self.t.child_stop("c01", require_clean=True)
        self.t.child_start("c01")
        self.t.child_stop("c01", require_clean=True)
        self.assertEqual(self.host.domstate("vgpu-round-c01"), "shut off")
        self.assertNotIn(["virsh", "destroy", "vgpu-round-c01"], self.host.log)

    def test_child_stop_hard_powers_off_at_once_and_keeps_the_disks(self):
        seed_base(self.t, self.root)
        self.t.slot_define(1)
        self.t.round_open()
        self.t.child_start("c01")
        child = self.t.slot_dir("c01")
        kept = sorted(p.name for p in child.iterdir())
        self.assertIn("disk.qcow2", kept)
        self.host.log.clear()
        clock = self.host.clock
        with self.assertRaisesRegex(vr.Refused, "require-clean"):
            self.t.child_stop("c01", require_clean=True, hard=True)
        self.assertEqual(self.host.log, [])
        self.assertEqual(self.host.domstate("vgpu-round-c01"), "running")
        self.t.child_stop("c01", hard=True)
        self.assertEqual(self.host.domstate("vgpu-round-c01"), "shut off")
        self.assertIn(["virsh", "destroy", "vgpu-round-c01"], self.host.log)
        self.assertNotIn(["virsh", "shutdown", "vgpu-round-c01"], self.host.log)
        self.assertLess(self.host.clock - clock, 0.1)  # only command latency
        unit = self.t._tpm_unit("vgpu-round-c01")
        self.assertIn(["systemctl", "stop", unit], self.host.log)
        self.assertEqual(sorted(p.name for p in child.iterdir()), kept)
        # Already off: nothing left to destroy.
        self.host.log.clear()
        self.t.child_stop("c01", hard=True)
        self.assertNotIn(["virsh", "destroy", "vgpu-round-c01"], self.host.log)

    # ---- card #394: a start that does not reach the guest agent
    def open_c01(self):
        seed_base(self.t, self.root)
        self.t.slot_define(1)
        self.t.round_open()
        return "vgpu-round-c01"

    def after(self, seconds, change):
        """From `seconds` after the start on, apply `change` at each agent ping."""
        start = self.host.clock

        def agent(domain, command, arguments=None, timeout=30):
            if self.host.clock - start >= seconds:
                change()
            return None
        self.host.agent = agent

    def tpm_stopped(self, dom):
        unit = self.t._tpm_unit(dom)
        return ["systemctl", "stop", unit] in self.host.log and unit not in self.host.units

    def guest_reset(self, dom):
        # The guest reset: with <on_reboot>destroy</on_reboot> QEMU exits.
        self.host.doms[dom].update(state="shut off", reason="shutdown")
        self.host.qemu_logs[dom] = ["2026-12-03 03:55:21.043+0000: starting up libvirt version: 7.0.0",
                                    "2026-12-03 03:55:23.841+0000: shutting down, reason=shutdown"]

    def test_cold_start_gives_up_when_the_domain_ends(self):
        dom = self.open_c01()
        start = self.host.clock
        self.after(6, lambda: self.guest_reset(dom))
        with self.assertRaises(vr.DomainEnded) as caught:
            self.t.child_start("c01")
        message = str(caught.exception)
        self.assertEqual(caught.exception.summary,
                         f"{dom}: shut off (shutdown) after 6s, before the guest agent came up; TPM unit stopped")
        self.assertIn("shutting down, reason=shutdown", message)
        self.assertLess(self.host.clock - start, 15)
        self.assertTrue(self.tpm_stopped(dom))
        self.assertNotIn(["virsh", "destroy", dom], self.host.log)
        # The same start can simply be run again.
        self.host.agent = FakeHost.agent.__get__(self.host)
        self.t.child_start("c01")
        self.assertEqual(self.host.domstate(dom), "running")
        self.assertIn(self.t._tpm_unit(dom), self.host.units)

    def test_other_shut_off_reasons_fail_without_the_retry_code(self):
        dom = self.open_c01()
        for reason in ("crashed", "destroyed", "failed"):
            with self.subTest(reason=reason):
                self.host.log.clear()
                self.after(4, lambda: self.host.doms[dom].update(state="shut off", reason=reason))
                with self.assertRaises(vr.StartFailed) as caught:
                    self.t.child_start("c01")
                self.assertNotIsInstance(caught.exception, vr.DomainEnded)
                self.assertIn(f"shut off ({reason}) after 4s", caught.exception.summary)
                self.assertTrue(self.tpm_stopped(dom))

    def test_virsh_failure_while_running_keeps_waiting_and_keeps_the_tpm(self):
        """F1: a failed `virsh domstate` (None, or a timeout) says nothing about
        the domain; it must neither end the wait nor stop the swtpm."""
        dom = self.open_c01()
        pings = []

        def agent(domain, command, arguments=None, timeout=30):
            if not pings:  # from the first ping on, while the domain runs
                self.host.domstate_fails = [None, None, "timeout", None, None, None]
            pings.append(self.host.clock)
            return {} if len(pings) > 6 else None
        self.host.agent = agent
        self.t.child_start("c01")
        self.assertEqual(self.host.domstate_fails, [])  # every failure was met
        self.assertEqual(self.host.domstate(dom), "running")
        unit = self.t._tpm_unit(dom)
        self.assertIn(unit, self.host.units)
        self.assertNotIn(["systemctl", "stop", unit], self.host.log)
        self.assertNotIn(["virsh", "destroy", dom], self.host.log)

    def test_agent_timeout_with_virsh_failing_leaves_the_running_domain_its_tpm(self):
        dom = self.open_c01()
        cfg = json.loads((self.root / "config.json").read_text())
        cfg["agent_timeout_s"] = 20
        (self.root / "config.json").write_text(json.dumps(cfg))
        self.after(0, lambda: self.host.domstate_fails or self.host.domstate_fails.extend([None] * 10))
        with self.assertRaises(vr.StartFailed) as caught:
            self.t.child_start("c01")
        self.assertIn("guest agent not up after 20s; domain still running; TPM unit kept for it",
                      caught.exception.summary)
        unit = self.t._tpm_unit(dom)
        self.assertIn(unit, self.host.units)
        self.assertNotIn(["systemctl", "stop", unit], self.host.log)
        self.assertEqual(self.host.domstate(dom), "running")

    def test_unreadable_state_after_the_domain_left_running_touches_nothing(self):
        dom = self.open_c01()
        cfg = json.loads((self.root / "config.json").read_text())
        cfg["agent_timeout_s"] = 10
        (self.root / "config.json").write_text(json.dumps(cfg))
        self.after(0, lambda: self.host.domstate_fails or self.host.domstate_fails.extend([None] * 50))
        with self.assertRaises(vr.StartFailed) as caught:
            self.t.child_start("c01")
        self.assertIn("domain state unknown (virsh failed); domain and TPM unit left as they are",
                      caught.exception.summary)
        self.assertIn(self.t._tpm_unit(dom), self.host.units)

    def test_active_states_but_running_are_destroyed_then_the_tpm_stopped(self):
        """F2: a paused (I/O error), pmsuspended, in-shutdown or preserved
        crashed domain still holds the mdev. It is destroyed, then its TPM
        stopped, so the next start works."""
        dom = self.open_c01()
        for state, reason in (("paused", "I/O error"), ("paused", "crashed"),
                              ("paused", "unknown"), ("pmsuspended", "unknown"),
                              ("in shutdown", "unknown"), ("crashed", "panicked")):
            with self.subTest(state=state):
                self.host.log.clear()
                started = self.host.clock
                self.after(4, lambda: self.host.doms[dom].update(state=state, reason=reason))
                with self.assertRaises(vr.StartFailed) as caught:
                    self.t.child_start("c01")
                self.assertNotIsInstance(caught.exception, vr.DomainEnded)
                expected = 34 if state == "in shutdown" else 6
                self.assertIn(f"{state} ({reason}) after {expected}s", caught.exception.summary)
                self.assertAlmostEqual(self.host.clock - started, expected, delta=0.5)
                self.assertIn(f"domain was {state}, destroyed; TPM unit stopped", caught.exception.summary)
                self.assertIn(["virsh", "destroy", dom], self.host.log)
                self.assertEqual(self.host.domstate(dom), "shut off")
                self.assertTrue(self.tpm_stopped(dom))
                # The next start is not blocked by what the failed one left.
                self.host.agent = FakeHost.agent.__get__(self.host)
                self.t.child_start("c01")
                self.assertEqual(self.host.domstate(dom), "running")
                self.t.child_stop("c01", hard=True)

    def test_shutdown_completes_after_five_seconds(self):
        dom = self.open_c01()
        self.after(0, lambda: self.host.doms[dom].update(state="in shutdown", reason="unknown"))
        real = self.host.domstate
        def state(name, timeout=600):
            if self.host.clock >= 5:
                self.guest_reset(dom)
            return real(name, timeout)
        self.host.domstate = state
        with self.assertRaises(vr.DomainEnded):
            self.t.child_start("c01")
        self.assertNotIn(["virsh", "destroy", dom], self.host.log)
        self.assertTrue(self.tpm_stopped(dom))

    def assert_paused_start_preserved(self, dom, message):
        err = io.StringIO()
        with patch.object(vr, "Host", lambda: self.host), patch("sys.stderr", err), patch("sys.stdout", io.StringIO()):
            self.assertEqual(vr.main(["--root", str(self.root), "child", "start", "c01"]), 1)
        self.assertEqual(sum(line.startswith("error:") for line in err.getvalue().splitlines()), 1)
        self.assertIn(message, err.getvalue())
        self.assertEqual(self.host.doms[dom]["state"], "paused")
        self.assertNotIn(["virsh", "destroy", dom], self.host.log)
        self.assertIn(self.t._tpm_unit(dom), self.host.units)
        self.assertNotIn(["systemctl", "stop", self.t._tpm_unit(dom)], self.host.log)

    def test_operator_and_libvirt_paused_reasons_are_left_untouched(self):
        dom = self.open_c01()
        for reason in ("user", "migrating", "saving", "dumping", "watchdog", "from snapshot",
                       "shutting down", "creating snapshot", "starting up", "post-copy",
                       "post-copy error", "future reason"):
            with self.subTest(reason=reason):
                self.guest_reset(dom)
                self.after(0, lambda: self.host.doms[dom].update(state="paused", reason=reason))
                self.assert_paused_start_preserved(dom, f"paused ({reason})")

    def test_paused_reason_failure_or_timeout_leaves_domain_and_tpm(self):
        dom = self.open_c01()
        reason_host = vr.Host()
        self.host.domstate_reason = reason_host.domstate_reason
        for times_out in (False, True):
            with self.subTest(times_out=times_out):
                def run(argv, check=True, timeout=600):
                    self.assertEqual(argv, ["virsh", "domstate", dom, "--reason"])
                    if times_out:
                        raise subprocess.TimeoutExpired(argv, timeout)
                    return subprocess.CompletedProcess(argv, 1, stdout="")

                reason_host.run = run
                self.guest_reset(dom)
                self.after(0, lambda: self.host.doms[dom].update(state="paused", reason="user"))
                self.assert_paused_start_preserved(dom, "paused (reason unreadable)")

    def test_shutdown_after_pause_gets_a_full_grace_period(self):
        dom = self.open_c01()
        self.after(0, lambda: self.host.doms[dom].update(state="paused", reason="I/O error"))
        real = self.host.domstate

        def state(name, timeout=600):
            if self.host.clock >= 27:
                self.guest_reset(dom)
            elif self.host.clock >= 1:
                self.host.doms[dom].update(state="in shutdown", reason="unknown")
            return real(name, timeout)

        self.host.domstate = state
        with self.assertRaises(vr.DomainEnded):
            self.t.child_start("c01")
        self.assertTrue(self.tpm_stopped(dom))
        self.assertNotIn(["virsh", "destroy", dom], self.host.log)

    def test_shutdown_read_failures_do_not_restart_grace_period(self):
        dom = self.open_c01()
        self.after(0, lambda: self.host.doms[dom].update(state="in shutdown", reason="unknown"))
        failures = iter((False, "timeout", None, False, None, False))
        timeouts = []
        real = self.host.domstate

        def state(name, timeout=600):
            if self.host.doms[dom]["state"] == "in shutdown":
                timeouts.append(timeout)
                self.host.domstate_fails = [next(failures, False)]
            return real(name, timeout)

        self.host.domstate = state
        with self.assertRaisesRegex(vr.StartFailed, "domain was in shutdown, destroyed"):
            self.t.child_start("c01")
        self.assertGreater(len(timeouts), 6)
        self.assertTrue(all(type(timeout) is int and timeout == 10 for timeout in timeouts))
        self.assertAlmostEqual(self.host.clock, 30, delta=0.5)
        self.assertTrue(self.tpm_stopped(dom))

    def test_fake_virsh_timeout_is_enforced(self):
        dom = self.open_c01()
        started = self.host.clock
        with self.assertRaises(subprocess.TimeoutExpired):
            self.host.domstate(dom, timeout=0.001)
        self.assertAlmostEqual(self.host.clock - started, 0.001)
        self.assertEqual(self.host.domstate(dom, timeout=1), "shut off")

    def test_shutdown_completing_at_reason_read_stops_tpm(self):
        dom = self.open_c01()
        self.after(0, lambda: self.host.doms[dom].update(state="in shutdown", reason="unknown"))
        real = self.host.domstate_reason

        def reason(name):
            self.guest_reset(dom)
            return real(name)

        self.host.domstate_reason = reason
        with self.assertRaises(vr.DomainEnded):
            self.t.child_start("c01")
        self.assertTrue(self.tpm_stopped(dom))
        self.assertNotIn(["virsh", "destroy", dom], self.host.log)

    def test_agent_ping_subprocess_respects_integer_timeout(self):
        host = vr.Host()
        with patch.object(host, "run", return_value=subprocess.CompletedProcess(
                [], 0, stdout='{"return": {}}')) as run:
            self.assertEqual(host.agent("slot", "guest-ping", timeout=1), {})
        self.assertEqual(run.call_args.args[0][3:5], ["--timeout", "1"])
        self.assertEqual(run.call_args.kwargs["timeout"], 1)

    def test_agent_wait_counts_call_time(self):
        dom = self.open_c01()
        timeouts = []

        def agent(domain, command, arguments=None, timeout=30):
            self.assertIs(type(timeout), int)
            self.assertGreaterEqual(timeout, 1)
            timeouts.append(timeout)
            self.host.clock += timeout
            raise subprocess.TimeoutExpired(["virsh"], timeout)

        self.host.agent = agent
        start = self.host.clock
        with self.assertRaisesRegex(vr.StartFailed, "guest agent not up after 900s"):
            self.t.child_start("c01")
        self.assertAlmostEqual(self.host.clock - start, 900, delta=1)
        self.assertLess(timeouts[-1], 5)
        self.assertNotIn(["virsh", "destroy", dom], self.host.log)

    def test_a_brief_pause_is_read_again_before_destroying(self):
        dom = self.open_c01()
        pings, reads = [], []

        def agent(domain, command, arguments=None, timeout=30):
            pings.append(self.host.clock)
            if len(pings) == 2:
                self.host.doms[dom]["state"] = "paused"
            return {} if len(pings) == 3 else None
        real = self.host.domstate

        def domstate(name, timeout=600):
            state = real(name, timeout)
            reads.append(state)
            if state == "paused":  # back to running by the second look
                self.host.doms[dom]["state"] = "running"
            return state
        self.host.agent = agent
        self.host.domstate = domstate
        self.t.child_start("c01")
        self.assertEqual(reads[-2:], ["paused", "running"])
        self.assertNotIn(["virsh", "destroy", dom], self.host.log)
        self.assertIn(self.t._tpm_unit(dom), self.host.units)

    def test_destroy_that_does_not_confirm_leaves_the_tpm(self):
        dom = self.open_c01()
        self.host.destroy_sticks = True
        self.after(2, lambda: self.host.doms[dom].update(state="paused", reason="I/O error"))
        with self.assertRaises(vr.StartFailed) as caught:
            self.t.child_start("c01")
        self.assertIn("domain was paused, still paused after destroy; TPM unit left as it is",
                      caught.exception.summary)
        self.assertIn(self.t._tpm_unit(dom), self.host.units)

    def test_no_failed_launch_leaves_the_tpm_behind(self):
        """F3: `virsh start` failing, or the TPM check refusing, stop the unit."""
        dom = self.open_c01()
        self.host.start_fails = True
        with self.assertRaisesRegex(RuntimeError, "Failed to start domain"):
            self.t.child_start("c01")
        self.assertTrue(self.tpm_stopped(dom))
        self.host.start_fails = False
        self.host.log.clear()

        def refuse():
            raise vr.Refused("wrong slice")
        with self.assertRaises(vr.Refused):
            self.t._cold_start(dom, self.root / "slots/c01", check_tpm=refuse)
        self.assertNotIn(["virsh", "start", dom], self.host.log)
        self.assertTrue(self.tpm_stopped(dom))
        self.assertEqual(self.host.domstate(dom), "shut off")

    def test_start_refuses_a_domain_that_is_not_shut_off_before_any_tpm(self):
        dom = self.open_c01()
        for state, expect in (("paused", "is paused; it must be shut off"), ("running", "already running")):
            with self.subTest(state=state):
                self.host.doms[dom]["state"] = state
                self.host.log.clear()
                with self.assertRaisesRegex(vr.Refused, expect):
                    self.t.child_start("c01")
                self.assertFalse(any(a[0] == "systemd-run" for a in self.host.log))
        self.host.doms[dom]["state"] = "shut off"
        self.host.domstate_fails = [None] * 4  # `domains()`, then three reads
        with self.assertRaisesRegex(vr.Refused, "unknown state"):
            self.t.child_start("c01")

    def test_reason_timeout_still_stops_the_tpm(self):
        """F3: `virsh domstate --reason` timing out must not skip the cleanup."""
        host = vr.Host()

        def run(argv, check=True, timeout=600):
            raise subprocess.TimeoutExpired(argv, timeout)
        host.run = run
        self.assertIsNone(host.domstate_reason("vgpu-round-c01"))
        dom = self.open_c01()
        self.host.domstate_reason = host.domstate_reason
        self.after(4, lambda: self.guest_reset(dom))
        with self.assertRaises(vr.StartFailed) as caught:
            self.t.child_start("c01")
        # Without the reason it is not known to be a guest reset: no retry code.
        self.assertNotIsInstance(caught.exception, vr.DomainEnded)
        self.assertIn("shut off after 4s", caught.exception.summary)
        self.assertTrue(self.tpm_stopped(dom))

    def test_cli_exit_codes_for_a_failed_start(self):
        """F4: exit 3 and one `error:` line for "ended before the agent came
        up", exit 1 for other start failures; documented in --help."""
        dom = self.open_c01()
        argv = ["--root", str(self.root), "child", "start", "c01"]
        self.after(4, lambda: self.guest_reset(dom))
        err = io.StringIO()
        with patch.object(vr, "Host", lambda: self.host), patch("sys.stderr", err), patch("sys.stdout", io.StringIO()):
            self.assertEqual(vr.main(argv), vr.EXIT_DOMAIN_ENDED)
        lines = err.getvalue().splitlines()
        self.assertEqual(lines[0], f"error: {dom}: shut off (shutdown) after 4s, before the guest agent came up; "
                                   "TPM unit stopped")
        self.assertEqual(lines[1:], ["  " + x for x in self.host.qemu_logs[dom]])
        self.assertNotIn("Traceback", err.getvalue())
        self.after(4, lambda: self.host.doms[dom].update(state="paused", reason="I/O error"))
        err = io.StringIO()
        with patch.object(vr, "Host", lambda: self.host), patch("sys.stderr", err), patch("sys.stdout", io.StringIO()):
            self.assertEqual(vr.main(argv), 1)
        self.assertTrue(err.getvalue().startswith(f"error: {dom}: paused (I/O error) after 6s"))
        out = io.StringIO()
        with patch("sys.stdout", out), self.assertRaises(SystemExit):
            vr.main(["--help"])
        self.assertIn("3  the domain shut down or reset itself before the guest agent answered", out.getvalue())

    def test_failed_builder_start_is_cleaned_up_and_keeps_its_exit(self):
        """`base build` goes through the same start: a guest reset there ends
        with DomainEnded (exit 3) and the builder off with no TPM."""
        seed_base(self.t, self.root)
        builder = "vgpu-round-c00"
        orig = self.host.run

        def run(argv, check=True, timeout=600):
            p = orig(argv, check, timeout)
            if argv[:3] == ["virsh", "start", builder]:
                self.guest_reset(builder)
            return p
        self.host.run = run
        with self.assertRaises(vr.DomainEnded):
            self.t.base_build()
        self.assertEqual(self.host.domstate(builder), "shut off")
        self.assertTrue(self.tpm_stopped(builder))

    def test_qemu_log_tail_reads_the_latest_start(self):
        with tempfile.TemporaryDirectory() as d:
            log = Path(d) / "vgpu-round-c02.log"
            log.write_text("2026-12-01 16:57:00.000+0000: starting up libvirt version: 7.0.0\n"
                           "old session line\n"
                           "2026-12-01 16:57:45.469+0000: shutting down, reason=shutdown\n"
                           "2026-12-03 03:55:21.043+0000: starting up libvirt version: 7.0.0\n"
                           "LC_ALL=C \\\n"
                           "2026-12-03 03:55:23.841+0000: shutting down, reason=shutdown\n")
            with patch.object(vr, "QEMU_LOG_DIR", d):
                tail = vr.Host().qemu_log_tail("vgpu-round-c02")
                self.assertEqual(tail[0], "2026-12-03 03:55:21.043+0000: starting up libvirt version: 7.0.0")
                self.assertEqual(tail[-1], "2026-12-03 03:55:23.841+0000: shutting down, reason=shutdown")
                self.assertNotIn("old session line", tail)
                self.assertEqual(vr.Host().qemu_log_tail("vgpu-round-c02", lines=1),
                                 ["2026-12-03 03:55:23.841+0000: shutting down, reason=shutdown"])
                self.assertIn("unreadable", vr.Host().qemu_log_tail("vgpu-round-c09")[0])

    def test_shutdown_deadline_includes_virsh_time(self):
        builder = "vgpu-round-c00"
        self.host.doms[builder] = {"state": "running"}
        limit = self.t.cfg["shutdown_timeout_s"]
        timeouts = []

        def state(name, timeout):
            timeouts.append(timeout)
            self.host.clock += timeout / 2
            return "running"

        def slow_request(argv, check=True, timeout=600):
            timeouts.append(timeout)
            raise subprocess.TimeoutExpired(argv, timeout)

        self.host.domstate = state
        self.host.run = slow_request
        with self.assertRaisesRegex(RuntimeError, "timed out"):
            self.t._clean_install_shutdown(builder)
        self.assertEqual(timeouts, [limit, limit / 2])

    def test_gc_keeps_builder_files_when_active_or_state_unknown(self):
        seed_base(self.t, self.root)
        builder = "vgpu-round-c00"
        run = self.host.run

        def fail_cleanup(argv, check=True, timeout=600):
            if argv[:2] == ["virsh", "destroy"]:
                self.assertTrue(check)
                raise RuntimeError("destroy failed")
            return run(argv, check, timeout)

        self.host.run = fail_cleanup
        self.host.gate["Code"] = 43
        with self.assertRaisesRegex(RuntimeError, "cleanup failed.*destroy failed"):
            self.t.base_build(*self._pins())
        build = "build/b0002"
        self.assertEqual(self.t.ledger.state()[build]["op"], "created")
        work = self.root / "slots/c00/disk.qcow2"
        for state in ("running", "paused", None):
            self.host.doms[builder]["state"] = state
            self.assertTrue(any(build in p for p in self.t.audit(quiet=True)))
            # Exercise a retained failure from an earlier tool as well.
            for op in ("created", "failed", "intent", "removing"):
                self.t.ledger.append(op, "build", build, keep=(op == "failed"))
                self.t.gc(apply=True)
                self.assertTrue(work.exists())
                self.assertEqual(self.t.ledger.state()[build]["op"], op)
        self.host.doms[builder]["state"] = "shut off"
        self.t.gc(apply=True)
        self.assertFalse(work.exists())

    def test_interrupted_define_xml_is_ledgered_and_collectible(self):
        seed_base(self.t, self.root)
        run = self.host.run

        def interrupt_define(argv, *args, **kwargs):
            result = run(argv, *args, **kwargs)
            if argv[:2] == ["virsh", "define"]:
                raise KeyboardInterrupt()
            return result

        self.host.run = interrupt_define
        with self.assertRaises(KeyboardInterrupt):
            self.t.base_build(*self._pins())
        xml = self.root / "slots/c00/domain.xml.tmp"
        self.assertTrue(xml.exists())
        self.assertIn(str(xml), self.t.ledger.state()["build/b0002"]["paths"])
        self.assertFalse(any(p.startswith("orphan:") for p in self.t.audit(quiet=True)))
        self.t.gc(apply=True)
        self.assertFalse(xml.exists())
        self.assertEqual(self.t.audit(quiet=True), [])

    def test_base_build_gate_rejects_wrong_published_inf(self):
        seed_base(self.t, self.root)
        iso, pins = self._pins()
        self.host.gate["Oem"] = "oem8.inf"
        with self.assertRaisesRegex(RuntimeError, "INF oem8.inf != oem7.inf"):
            self.t.base_build(iso, pins, publish=True)
        self.assertEqual(self.t.current_base()["id"], "base/b0001")

    def test_base_build_gate_failure_keeps_work_until_gc(self):
        seed_base(self.t, self.root)
        iso, pins = self._pins()
        self.host.gate["Code"] = 43
        with self.assertRaises(RuntimeError):
            self.t.base_build(iso, pins)
        work = self.root / "slots/c00/disk.qcow2"
        self.assertTrue(work.exists())
        self.assertEqual(self.t.current_base()["id"], "base/b0001")
        self.assertEqual(self.host.domstate("vgpu-round-c00"), "shut off")
        self.t.ledger.compact()
        self.assertTrue(any("retained failed build: build/b0002" in p for p in self.t.audit(quiet=True)))
        with self.assertRaisesRegex(vr.Refused, "build/b0002.*gc --apply"):
            self.t.base_build(iso, pins)
        self.t.gc(apply=True)
        self.assertFalse(work.exists())
        self.assertEqual(self.t.audit(quiet=True), [])
        self.host.gate["Code"] = 0
        self.assertEqual(self.t.base_build(iso, pins), "b0002")

    def test_base_build_refuses_borrowed_mdev_in_use(self):
        seed_base(self.t, self.root)
        iso, pins = self._pins()
        self.host.doms["other"] = {"state": "running", "persistent": True,
                                   "mdevs": [vr.DEFAULT_CONFIG["slots"]["c01"]["mdev"]]}
        with self.assertRaises(vr.Refused):
            self.t.base_build(iso, pins)
        self.assertFalse((self.root / "slots/c00").exists())

    def test_child_reset_reverts_system_and_keeps_work_disk(self):
        seed_base(self.t, self.root)
        self.t.slot_define(1)
        self.t.round_open()
        d = self.root / "slots/c01"
        (d / "disk.qcow2").write_bytes(b"dirty system")
        (d / "work.qcow2").write_bytes(b"my traces")
        self.t.child_start("c01")
        self.t.child_reset("c01", start=True)
        self.assertEqual((d / "disk.qcow2").read_bytes(), b"QFI")
        self.assertEqual((d / "work.qcow2").read_bytes(), b"my traces")
        self.assertEqual(self.host.domstate("vgpu-round-c01"), "running")
        self.assertEqual(self.t.ledger.live("child")["child/r0001/c01"]["resets"], 1)
        self.t.round_close()
        self.assertFalse((d / "work.qcow2").exists())
        self.assertEqual(self.t.audit(quiet=True), [])

    def test_refresh_build_without_package_adds_work_template(self):
        seed_base(self.t, self.root)
        (self.root / "bases/b0001/work.qcow2").unlink()
        self.t.slot_define(1)
        with self.assertRaises(vr.Refused):
            self.t.round_open()
        self.host.gate["Version"] = "2026.11.27.357"
        bid = self.t.base_build(publish=True)
        self.assertTrue((self.root / "bases" / bid / "work.qcow2").exists())
        self.assertEqual(len([a for a in self.host.log if a[:2] == ["virsh", "start"]]), 2)
        self.t.round_open()
        self.assertEqual(self.t.audit(quiet=True), [])

    def defined_xml(self):
        """Every XML handed to `virsh define` from here on."""
        defined, run = [], self.host.run

        def record(argv, **kwargs):
            if argv[:2] == ["virsh", "define"]:
                defined.append(Path(argv[2]).read_text())
            return run(argv, **kwargs)
        self.host.run = record
        return defined

    def test_slot_xml_offers_no_guest_sleep_in_either_display(self):
        from xml.etree import ElementTree

        for display in vr.DISPLAYS:
            text = vr.domain_xml(self.t.cfg, "n", self.root / "slots/c01", "u", "m", 1,
                                 display=display)
            pm = ElementTree.fromstring(text).findall("pm")
            self.assertEqual(len(pm), 1, display)
            self.assertEqual({child.tag: child.get("enabled") for child in pm[0]},
                             {"suspend-to-mem": "no", "suspend-to-disk": "no"}, display)

    def test_slot_display_redefines_only_that_slot(self):
        seed_base(self.t, self.root)
        defined = self.defined_xml()
        self.t.slot_define(4)
        default = list(defined)
        self.assertEqual(len(default), 4)
        for text in default:
            self.assertIn("<model type='vga' vram='16384' heads='1' primary='yes'/>", text)
            self.assertIn("model='vfio-pci' display='off'>", text)
            self.assertNotIn("ramfb", text)
        defined.clear()
        self.t.slot_display("c04", "ramfb")
        self.assertEqual(len(defined), 1)
        trial = defined[0]
        self.assertIn("<name>vgpu-round-c04</name>", trial)
        self.assertIn("<uuid>11111111-2222-3333-4444-555555555555</uuid>", trial)
        self.assertIn("model='vfio-pci' display='on' ramfb='on'>", trial)
        video = trial.split("<video>")[1].split("</video>")[0]
        self.assertEqual(video.strip(), "<model type='none'/>")
        self.assertIn("<graphics type='vnc' port='5964'", trial)
        # Nothing but the display differs from the default definition.
        def rest(text):
            # A first definition has no UUID line; a redefinition keeps it.
            text = text.replace("\n  <uuid>11111111-2222-3333-4444-555555555555</uuid>", "")
            head, tail = text.split("<video>")
            return head, tail.split("</video>")[1].replace("display='on' ramfb='on'", "display='off'")
        self.assertEqual(rest(trial), rest(default[3]))
        defined.clear()
        self.t.slot_display("c04", "vga")
        self.assertEqual(len(defined), 1)
        self.assertEqual(defined[0].replace(
            "\n  <uuid>11111111-2222-3333-4444-555555555555</uuid>", ""), default[3])
        self.assertIn("slot='0x01'", defined[0].split("<video>")[1].split("</video>")[0])

    def test_slot_display_refusals(self):
        seed_base(self.t, self.root)
        self.t.slot_define(1)
        defined = self.defined_xml()
        for slot, display in (("c09", "ramfb"), ("c01", "qxl"), ("c02", "ramfb")):
            with self.assertRaises(vr.Refused):
                self.t.slot_display(slot, display)
        self.host.doms["vgpu-round-c01"]["state"] = "running"
        with self.assertRaises(vr.Refused):
            self.t.slot_display("c01", "ramfb")
        self.assertEqual(defined, [])
        with self.assertRaises(ValueError):
            vr.domain_xml(self.t.cfg, "n", self.root, "u", "m", 1, display="qxl")

    def test_slot_layout_matches_base_and_redefine_keeps_uuid(self):
        seed_base(self.t, self.root)
        self.t.slot_define(1)
        self.t.slot_define(1)
        text = vr.domain_xml(self.t.cfg, "n", self.root / "slots/c01", "u", "m", 1, uuid="U", work="/w")
        self.assertIn("<uuid>U</uuid>", text)
        hostdev = text.split("<hostdev")[1].split("</hostdev>")[0]
        self.assertIn("bus='0x03'", hostdev)
        serial = text.split("<controller type='virtio-serial'")[1].split("</controller>")[0]
        self.assertIn("bus='0x04'", serial)
        self.assertIn(["virsh", "domuuid", "vgpu-round-c01"], self.host.log)
        balloon = text.split("<memballoon")[1].split("</memballoon>")[0]
        self.assertIn("model='virtio'", balloon)
        self.assertIn("<stats period='5'/>", balloon)
        self.assertIn("bus='0x05'", balloon, "the balloon has its own root port; older addresses stay put")
        self.assertEqual(text.count("model='pcie-root-port'"), 5)
        self.assertIn("<currentMemory unit='MiB'>8192</currentMemory>", text)

    def test_slot_xml_has_hyperv_enlightenments_in_both_displays(self):
        for display in vr.DISPLAYS:
            text = vr.domain_xml(self.t.cfg, "n", self.root / "slots/c01", "u", "m", 1,
                                 display=display)
            root = ElementTree.fromstring(text)
            features = root.find("features")
            hyperv = features.find("hyperv")
            self.assertIsNotNone(hyperv, display)
            for name in ("relaxed", "vapic", "spinlocks", "vpindex", "runtime", "synic",
                         "stimer", "reset", "frequencies", "tlbflush", "ipi"):
                self.assertEqual(hyperv.find(name).get("state"), "on", (display, name))
            self.assertEqual(hyperv.find("spinlocks").get("retries"), "8191")
            for kept in ("acpi", "apic", "smm"):
                self.assertIsNotNone(features.find(kept), (display, kept))
            clock = root.find("clock")
            self.assertEqual(clock.get("offset"), "localtime")
            timers = {t.get("name"): t.get("present") for t in clock.findall("timer")}
            self.assertEqual(timers, {"hypervclock": "yes"}, display)

    def test_support_build_installs_balloon_and_gates_it(self):
        seed_base(self.t, self.root)
        self.t.slot_define(1)
        support = Path(self.tmp.name) / "virtio-win.iso"
        support.write_bytes(b"iso")
        self.host.gate.update(Version="2026.11.27.357", BalloonCode=0, BalloonService="Running")
        bid = self.t.base_build(publish=True, support_iso=support)
        log = self.host.log
        install = log.index(["guest-exec", vr.BALLOON_PS])
        self.assertEqual([e[:2] for e in log[install + 1:] if e[:2] in (["virsh", "shutdown"], ["virsh", "start"])][:2],
                         [["virsh", "shutdown"], ["virsh", "start"]], "the driver install is persisted by a clean shutdown")
        self.assertGreater(log.index(["guest-exec", vr.GATE_PS]), install)
        self.assertFalse((self.root / "slots/c00/media").exists())
        self.assertEqual(self.t.current_base()["id"], f"base/{bid}")
        self.assertEqual(self.t.audit(quiet=True), [])

    def test_support_build_fails_gate_without_balloon_service(self):
        seed_base(self.t, self.root)
        self.t.slot_define(1)
        support = Path(self.tmp.name) / "virtio-win.iso"
        support.write_bytes(b"iso")
        self.host.gate.update(Version="2026.11.27.357", BalloonCode=0, BalloonService="Stopped")
        with self.assertRaisesRegex(RuntimeError, "balloon service Stopped"):
            self.t.base_build(support_iso=support)
        iso, pins = self._pins()
        with self.assertRaises(vr.Refused):
            self.t.base_build(iso, pins, support_iso=support)

    def test_base_build_gate_requires_dwm_on_the_vgpu_without_faults(self):
        seed_base(self.t, self.root)
        iso, pins = self._pins()
        crash = "Application Error 1000: Faulting application name: dwm.exe"
        good = {"Pid": 1172, "Umd": True}
        for change, reason in (
                ({"Dwm": []}, "no dwm.exe"),
                ({"Dwm": None}, "no dwm.exe"),
                ({"Dwm": [{"Pid": 1172, "Umd": False}]}, "without osvgpu-wddm-umd.dll"),
                ({"Dwm": [good, {"Pid": 2000, "Umd": False}]}, "without osvgpu-wddm-umd.dll"),
                ({"DwmFaults": [crash, "Dwminit 9009: exited"]},
                 "2 DWM fault events since boot, first: Application Error 1000"),
                ({"DwmFaults": None}, "DWM events unreadable")):
            with self.subTest(change=change):
                self.host.gate = dict(GATE_OK, **change)
                with self.assertRaisesRegex(RuntimeError, "gate failed: .*" + reason):
                    self.t.base_build(iso, pins, publish=True)
                self.assertEqual(self.t.current_base()["id"], "base/b0001")
                self.t.gc(apply=True)
        # A gate report that lacks both fields is refused for both reasons.
        self.host.gate = {k: v for k, v in GATE_OK.items() if k not in ("Dwm", "DwmFaults")}
        with self.assertRaisesRegex(RuntimeError, "no dwm.exe; DWM events unreadable"):
            self.t.base_build(iso, pins)
        self.t.gc(apply=True)
        self.host.gate = dict(GATE_OK)
        bid = self.t.base_build(iso, pins, publish=True)
        meta = json.loads((self.root / "bases" / bid / "base.json").read_text())
        self.assertEqual((meta["gate"]["detail"]["Dwm"], meta["gate"]["detail"]["DwmFaults"]), ([good], []))

    def test_killed_build_is_reported_and_collected(self):
        seed_base(self.t, self.root)
        work = self.root / "slots/c00/disk.qcow2"
        work.parent.mkdir()
        work.write_bytes(b"x")
        self.host.backing[str(work)] = str(self.root / "bases/b0001/disk.qcow2")
        self.t.ledger.append("intent", "build", "build/b0002", paths=[str(work)])
        self.t.ledger.append("created", "build", "build/b0002")
        self.assertTrue(any(p.startswith("unfinished build") for p in self.t.audit(quiet=True)))
        self.t.gc(apply=True)
        self.assertFalse(work.exists())
        self.assertEqual(self.t.audit(quiet=True), [])

    def test_reset_and_release_skip_the_guest_shutdown(self):
        seed_base(self.t, self.root)
        self.t.slot_define(1)
        self.t.round_open()
        self.t.child_start("c01")
        self.host.log.clear()
        self.t.child_reset("c01")
        self.assertIn(["virsh", "destroy", "vgpu-round-c01"], self.host.log)
        self.assertNotIn(["virsh", "shutdown", "vgpu-round-c01"], self.host.log)

    def test_ledger_compact_keeps_live_state(self):
        seed_base(self.t, self.root)
        self.t.slot_define(1)
        self.t.round_open()
        self.t.round_close()
        live_before = self.t.ledger.live()
        self.t.ledger.compact()
        self.assertEqual(self.t.ledger.live().keys(), live_before.keys())
        self.assertTrue((self.root / "ledger.jsonl.1").exists())
        self.assertEqual(self.t.audit(quiet=True), [])


if __name__ == "__main__":
    unittest.main(verbosity=1)
