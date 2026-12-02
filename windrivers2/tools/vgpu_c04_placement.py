#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Local operator transaction for the retained c04 persistent definition."""

import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

from vgpu_admission_lock import (
    AdmissionRefused, C04_CUSTODY_FENCES, EDI_CGROUP, EDI_SLICE,
    LIBVIRT_PARTITION, common_lock, private,
)
from vgpu_rounds import Refused
from vgpu_c04_broker import (
    BASE, CAP, CHILD, DIGEST, DOMAIN, FENCE, GIB, IN_FLIGHT, LEASE, MDEV, NONCE,
    PENDING, ROOT, ROUND, UUID, LinuxBackend, read, record, refuse, retire,
)

CAPS = {"cpu.max": "1600000 100000", "memory.high": "60740705894",
        "memory.max": "67489673216"}


ET.register_namespace("qemu", "http://libvirt.org/schemas/domain/qemu/1.0")


def digest(xml):
    return hashlib.sha256(xml.encode("utf-8")).hexdigest()


def parse(xml):
    # Reject constructs that ElementTree would drop or expand.
    if len(xml.encode("utf-8")) > 48 * 1024 or "<!" in xml or "<?" in xml:
        refuse("unsupported persistent XML")
    return ET.fromstring(xml)


def normalized(xml):
    # Keep order and nonblank character data, including qemu argument values.
    root = parse(xml)
    # Libvirt serializes resource in its own schema order.
    resource = root.find("resource")
    if resource is not None:
        root.remove(resource)
        root.append(resource)
    for node in root.iter():
        if node.text is not None and not node.text.strip() and len(node):
            node.text = None
        if node.tail is not None and not node.tail.strip():
            node.tail = None
    return ET.canonicalize(ET.tostring(root, encoding="unicode"))


def candidate(original):
    root = parse(original)
    if (root.tag != "domain" or [node.text for node in root.findall("name")] != [DOMAIN]
            or [node.text for node in root.findall("uuid")] != [UUID]):
        refuse("persistent definition is not exact c04")
    resources = root.findall("resource")
    if len(resources) > 1 or (resources and resources[0].findall("partition")):
        refuse("persistent resource partition already present or ambiguous")
    if resources:
        resource = resources[0]
    else:
        resource = ET.Element("resource")
        root.insert(list(root).index(root.find("uuid")) + 1, resource)
    ET.SubElement(resource, "partition").text = LIBVIRT_PARTITION
    return ET.tostring(root, encoding="unicode")


class PlacementBackend(LinuxBackend):
    def run(self, argv, **kwargs):
        if argv[0] == "virsh":
            argv = ["virsh", "--connect", "qemu:///system", *argv[1:]]
        return super().run(argv, **kwargs)

    def verify_slice(self):
        if self.unit(EDI_SLICE, ("ActiveState", "ControlGroup")) != {
            "ActiveState": "active", "ControlGroup": EDI_CGROUP
        }:
            refuse("nested project slice is not active")
        if any((self.slice / name).read_text().strip() != value for name, value in CAPS.items()):
            refuse("effective slice caps differ from G04 approval")
        cpu = os.sysconf("SC_NPROCESSORS_ONLN")
        ram = os.sysconf("SC_PHYS_PAGES") * os.sysconf("SC_PAGE_SIZE")
        if cpu < 32 or 2 * int(CAPS["memory.max"]) > ram:
            refuse("approved caps exceed half this host")
        if (self.slice / "cgroup.events").read_text().splitlines().count("populated 0") != 1:
            refuse("project slice is not empty")

    def snapshot(self):
        self.verify_slice()
        if shutil.disk_usage(self.root).free < 100 * GIB:
            refuse("host storage is below the admission floor")
        if self.run(["virsh", "domstate", UUID]).stdout.strip() != "shut off":
            refuse("exact c04 is not shut off")
        fields = self.unit(DOMAIN + "-tpm.service", ("LoadState", "ActiveState", "SubState"))
        if (fields["LoadState"] not in {"loaded", "not-found"}
                or fields["ActiveState"] != "inactive" or fields["SubState"] != "dead"):
            refuse("round c04 TPM inactivity unconfirmed")
        info = self.run(["virsh", "dominfo", UUID]).stdout.splitlines()
        for key, expected in (("Persistent:", "yes"), ("Autostart:", "disable")):
            if [line.split(":", 1)[1].strip() for line in info if line.startswith(key)] != [expected]:
                refuse("c04 must be persistent with autostart disabled")

        current_round, child = self.rounds._child("c04")
        xml = self.run(["virsh", "dumpxml", UUID, "--inactive", "--security-info"]).stdout
        root = parse(xml)
        devices = root.findall("devices/hostdev[@type='mdev']/source/address")
        if (root.tag != "domain" or [node.text for node in root.findall("name")] != [DOMAIN]
                or [node.text for node in root.findall("uuid")] != [UUID]
                or [node.get("uuid") for node in devices] != [MDEV]
                or current_round["id"] != ROUND or current_round["base"] != BASE
                or child["id"] != CHILD or child["base"] != BASE
                or self.rounds.cfg["slots"]["c04"]["mdev"] != MDEV):
            refuse("retained c04 identity changed")
        return xml, dict(child_sequence=child["seq"], retained_paths=self.retained_sources(child, root))

    def define(self, directory, xml):
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=directory) as source:
            source.write(xml)
            source.flush()
            self.run(["virsh", "define", "--validate", source.name])


def approved(directory, action, attempt, pin):
    if not NONCE.fullmatch(attempt) or not DIGEST.fullmatch(pin):
        refuse("invalid placement attempt or approval digest")
    approval = read(directory / f"c04-placement-{attempt}-{action}-approval.json", pin)
    fields = {"action", "attempt", "uuid", "child", "expires_unix_ns", "before_sha256",
              "identity", "executables"}
    if action == "rollback":
        fields.add("apply_receipt_sha256")
    if (type(approval) is not dict or set(approval) != fields
            or (approval["action"], approval["attempt"], approval["uuid"], approval["child"])
            != (action, attempt, UUID, CHILD)
            or type(approval["expires_unix_ns"]) is not int
            or type(approval["executables"]) is not dict
            or set(approval["executables"]) != {"/usr/bin/virsh", "/usr/bin/systemctl"}
            or any(not isinstance(value, str) or not DIGEST.fullmatch(value) for value in
                   [approval["before_sha256"], *approval["executables"].values(),
                    *([approval["apply_receipt_sha256"]] if action == "rollback" else [])])):
        refuse("placement approval does not bind this exact operation")
    return approval


def transaction(root, backend, action, attempt, pin):
    if action not in {"apply", "rollback"}:
        refuse("unknown placement action")
    with common_lock(root) as directory:
        if any(os.path.lexists(directory / name) for name in
               (*C04_CUSTODY_FENCES, FENCE, IN_FLIGHT, LEASE, PENDING)):
            refuse("custody or unresolved dispatch blocks placement")
        approval = approved(directory, action, attempt, pin)
        backend.deployment = {"executables": approval["executables"]}
        receipt_path = directory / f"c04-placement-{attempt}-{action}.json"
        if os.path.lexists(receipt_path):
            refuse("placement operation already recorded")

        for name in ("ledger.lock", "ledger.jsonl"):
            private(root / name)
        with (root / "ledger.lock").open("rb") as ledger_lock:
            try:
                fcntl.flock(ledger_lock, fcntl.LOCK_SH | fcntl.LOCK_NB)
            except BlockingIOError:
                refuse("manager ledger is busy")
            before, identity = backend.snapshot()
            if (digest(before) != approval["before_sha256"]
                    or identity != approval["identity"]):
                refuse("c04 definition or retained child differs from approval")
            if action == "apply":
                target = candidate(before)
            else:
                forward = read(directory / f"c04-placement-{attempt}-apply.json",
                               approval["apply_receipt_sha256"])
                if (forward["action"] != "apply" or forward["attempt"] != attempt
                        or forward["identity"] != identity or forward["after_sha256"] != digest(before)
                        or normalized(candidate(forward["before_xml"])) != normalized(before)):
                    refuse("rollback does not match the verified apply receipt")
                target = forward["before_xml"]

            if time.time_ns() >= approval["expires_unix_ns"]:
                refuse("placement approval expired")
            fence = directory / PENDING
            result = dict(action=action, attempt=attempt, approval_sha256=pin, identity=identity,
                          before_xml=before, before_sha256=digest(before), target_sha256=digest(target))
            # Reserve room for the post-define digest in the bounded receipt.
            if len(json.dumps(result)) + 128 > CAP:
                refuse("placement receipt would exceed its readback bound")
            record(fence, result)
            rechecked, retained = backend.snapshot()
            if (rechecked != before or retained != identity
                    or time.time_ns() >= approval["expires_unix_ns"]):
                refuse("c04 state or approval changed before dispatch")
            backend.define(directory, target)
            after, retained = backend.snapshot()
            if normalized(after) != normalized(target) or retained != identity:
                refuse("persistent c04 readback or retained identity changed")
            result["after_sha256"] = digest(after)
            record(receipt_path, result)
            retire(fence)
            return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("apply", "rollback"))
    parser.add_argument("attempt")
    parser.add_argument("approval_sha256")
    args = parser.parse_args()
    if os.geteuid() != 0:
        parser.exit(1, "placement requires the reviewed local root operator\n")
    os.environ["LC_ALL"] = "C"
    os.umask(0o077)
    try:
        private(ROOT, directory=True)
        result = transaction(ROOT, PlacementBackend(ROOT, time.monotonic() + 60),
                             args.action, args.attempt, args.approval_sha256)
    except (AdmissionRefused, Refused, OSError, ValueError, KeyError, ET.ParseError,
            subprocess.SubprocessError) as error:
        parser.exit(1, f"placement refused or uncertain: {error}\n")
    print(json.dumps({key: value for key, value in result.items() if key != "before_xml"},
                     sort_keys=True))


if __name__ == "__main__":
    main()
