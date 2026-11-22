"""Verify retained browser capture artifacts before interpreting evidence."""

import hashlib
import re


def verified_text(capture, name, digest):
    raw = (capture / name).read_bytes()
    if hashlib.sha256(raw).hexdigest() != digest.lower():
        raise ValueError(f"{name} hash mismatch")
    return raw.decode("utf-8-sig").splitlines()


def verify_raw(capture, metadata):
    for name, key in (("kernel.etl", "etl_sha256"), ("ci.evtx", "ci_evtx_sha256")):
        digest = metadata[key]
        if not isinstance(digest, str) or not re.fullmatch(r"[0-9a-fA-F]{64}", digest):
            raise ValueError(f"invalid {key}")
        if hashlib.sha256((capture / name).read_bytes()).hexdigest() != digest.lower():
            raise ValueError(f"{name} hash mismatch")
