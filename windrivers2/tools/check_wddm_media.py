#!/usr/bin/env python3
"""Check the amd64 OSVGPU driver package before creating install media."""

import argparse
from pathlib import Path


def required_files(inf):
    """The OSVGPU INF lists its payload files in SourceDisksFiles."""
    section = ""
    required = {inf.name}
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
            if not name or name in ('.', '..') or '/' in name or "\\" in name:
                raise ValueError("invalid INF source filename")
            if subdir and subdir != "wow64":
                raise ValueError("unexpected INF source subdirectory")
            required.add(f"{subdir}/{name}" if subdir else name)
            source_count += 1
        elif section == "version" and key.strip().lower() in ("catalogfile", "catalogfile.ntamd64"):
            if catalog is None or key.strip().lower().endswith(".ntamd64"):
                catalog = value.strip().strip('"')
    if not source_count or not catalog:
        raise ValueError("INF must declare SourceDisksFiles and a catalog")
    if not catalog or catalog in (".", "..") or "/" in catalog or "\\" in catalog:
        raise ValueError("invalid INF catalog filename")
    required.add(catalog)
    return required


def check_media(inf):
    files = required_files(inf)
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
    print(f"Verified presence of {count} INF and catalog files")


if __name__ == "__main__":
    main()
