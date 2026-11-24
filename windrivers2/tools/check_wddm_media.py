#!/usr/bin/env python3
"""Check the amd64 OSVGPU driver package before creating install media."""

import argparse
import hashlib
import re
from pathlib import Path


MANIFEST = "SHA256SUMS"


def validate_name(name):
    # Keep Win32 device names, ADS, and normalization aliases out of media.
    if (not re.fullmatch(r"[A-Za-z0-9_.-]+", name)
            or name.startswith(".") or name.endswith(".")
            or re.fullmatch(r"CON|PRN|AUX|NUL|COM[0-9]|LPT[0-9]",
                            name.split(".")[0], re.IGNORECASE)):
        raise ValueError(f"invalid media filename: {name!r}")


def add_member(members, name):
    folded = name.casefold()
    if folded in members:
        raise ValueError(f"case-insensitive media collision: {members[folded]!r}, {name!r}")
    members[folded] = name


def read_manifest(path):
    members = {}
    hashes = {}
    for line in path.read_text(encoding="ascii").splitlines():
        entry = re.fullmatch(r"([0-9a-fA-F]{64}) [ *](.+)", line)
        if not entry:
            raise ValueError("invalid SHA256SUMS entry")
        digest, name = entry.groups()
        parts = name.split("/")
        if len(parts) > 1 and (len(parts) != 2 or parts[0] != "wow64"):
            raise ValueError(f"invalid media path: {name!r}")
        validate_name(parts[-1])
        add_member(members, name)
        hashes[name] = digest.lower()
    return hashes


def verify_manifest(inf, required):
    """Verify the complete staged tree and return relative paths and hashes."""
    root = inf.parent
    manifest = root / MANIFEST
    if manifest.is_symlink() or not manifest.is_file():
        raise ValueError(f"expected a regular {MANIFEST} file")
    hashes = read_manifest(manifest)
    members = {}
    add_member(members, MANIFEST)
    files = set()
    for path in root.iterdir():
        if path == manifest:
            continue
        validate_name(path.name)
        add_member(members, path.name)
        if path.is_symlink():
            raise ValueError(f"unexpected media symlink: {path.name}")
        if path.name == "wow64" and path.is_dir():
            if not any(name.startswith("wow64/") for name in hashes):
                raise ValueError("unexpected wow64 directory")
            for child in path.iterdir():
                validate_name(child.name)
                name = f"wow64/{child.name}"
                add_member(members, name)
                if child.is_symlink() or not child.is_file():
                    raise ValueError(f"expected a regular media file: {name}")
                files.add(name)
        elif path.is_file():
            files.add(path.name)
        else:
            raise ValueError(f"unexpected media entry: {path.name}")

    nested_extras = {name for name in files if "/" in name} - required
    missing = (required | hashes.keys()) - files
    unexpected = (files - hashes.keys()) | nested_extras
    unlisted = required - hashes.keys()
    if missing or unexpected or unlisted:
        raise ValueError(f"media layout mismatch: missing={sorted(missing)}, "
                         f"unexpected={sorted(unexpected)}, unlisted={sorted(unlisted)}")
    for name, digest in hashes.items():
        if hashlib.sha256((root / name).read_bytes()).hexdigest() != digest:
            raise ValueError(f"SHA-256 mismatch: {name}")
    return hashes


def required_files(inf):
    """The OSVGPU INF lists its payload files in SourceDisksFiles."""
    section = ""
    required = {}
    validate_name(inf.name)
    add_member(required, inf.name)
    source_count = 0
    catalog = None
    for raw_line in inf.read_text(encoding="utf-8-sig").splitlines():
        line = raw_line.partition(";")[0].strip()
        if line.startswith("[") and line.endswith("]"):
            section = line[1:-1].lower()
            continue
        key, separator, value = line.partition("=")
        if not separator:
            continue
        if section == "sourcedisksfiles":
            name = key.strip().strip('"')
            fields = value.split(',')
            subdir = fields[1].strip().strip('"') if len(fields) > 1 else ''
            validate_name(name)
            if subdir and subdir != "wow64":
                raise ValueError("unexpected INF source subdirectory")
            add_member(required, f"{subdir}/{name}" if subdir else name)
            source_count += 1
        elif section == "version" and key.strip().lower() in ("catalogfile", "catalogfile.ntamd64"):
            if catalog is None or key.strip().lower().endswith(".ntamd64"):
                catalog = value.strip().strip('"')
    if not source_count or not catalog:
        raise ValueError("INF must declare SourceDisksFiles and a catalog")
    validate_name(catalog)
    add_member(required, catalog)
    return set(required.values())


def check_media(inf):
    files = required_files(inf)
    manifest = inf.parent / MANIFEST
    if manifest.exists() or manifest.is_symlink():
        verify_manifest(inf, files)
        return len(files)
    missing = sorted(name for name in files if not (inf.parent / name).is_file())
    if missing:
        raise ValueError(f"missing package files: {', '.join(missing)}")
    return len(files)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("inf", type=Path)
    args = parser.parse_args()
    try:
        count = check_media(args.inf)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{args.inf}: {error}\n")
    print(f"Verified media for {count} INF and catalog files")


if __name__ == "__main__":
    main()
