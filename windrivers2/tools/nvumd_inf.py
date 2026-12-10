"""Generate the native nvumd INF from the common WDDM installation sections."""
from pathlib import Path
import sys


def insert_after(text, line, extra):
    anchor = line + "\n"
    if text.count(anchor) != 1:
        raise ValueError(f"expected exactly one INF anchor: {line}")
    return text.replace(anchor, anchor + extra + "\n")


def render(source, files):
    text = insert_after(source, "[SourceDisksFiles]", "\n".join(f"{f}=1" for f in files))
    text = insert_after(text, "[OsVgpuUmd.Files]", "\n".join(files))
    return insert_after(text, "[OsVgpu.Software]", r'HKR,,OpenCLDriverName,0x00000000,"%13%\nvopencl64.dll"')


if __name__ == "__main__":
    base, manifest, output = map(Path, sys.argv[1:])
    output.write_text(render(base.read_text(), manifest.read_text().splitlines()))
