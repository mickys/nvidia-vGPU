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

    def domstate(self, name, timeout=600):
        d = self.doms.get(name)
        return d["state"] if d else None

    def domain_mdevs(self, name):
        return set(self.doms[name]["mdevs"])

    def backing_file(self, image):
        return self.backing.get(str(image))

    def unit_active(self, unit):
        return unit in self.units

    def agent(self, domain, command, arguments=None, timeout=30):
        if self.domstate(domain) != "running":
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
                self.doms[argv[2]]["state"] = "running"
            elif sub in ("shutdown", "destroy"):
                d = self.doms.get(argv[2])
                if d:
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
        self.assertEqual(self.host.clock, clock)  # nothing was waited for
        unit = self.t._tpm_unit("vgpu-round-c01")
        self.assertIn(["systemctl", "stop", unit], self.host.log)
        self.assertEqual(sorted(p.name for p in child.iterdir()), kept)
        # Already off: nothing left to destroy.
        self.host.log.clear()
        self.t.child_stop("c01", hard=True)
        self.assertNotIn(["virsh", "destroy", "vgpu-round-c01"], self.host.log)

    def test_cold_start_gives_up_when_the_domain_ends(self):
        seed_base(self.t, self.root)
        self.t.slot_define(1)
        self.t.round_open()
        dom = "vgpu-round-c01"

        def agent(domain, command, arguments=None, timeout=30):
            if self.host.clock - start >= 6:
                self.host.doms[dom]["state"] = "shut off"  # the guest reset
            return None
        self.host.agent = agent
        start = self.host.clock
        with self.assertRaisesRegex(RuntimeError, "shut off after"):
            self.t.child_start("c01")
        self.assertLess(self.host.clock - start, 15)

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
