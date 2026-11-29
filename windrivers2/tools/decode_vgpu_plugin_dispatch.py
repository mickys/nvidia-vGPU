#!/usr/bin/env python3
"""List which handler the vGPU host plugin runs for each guest RPC function.

Read-only static analysis of one specific build of libnvidia-vgpu.so (535.309.01);
the binary is NVIDIA's and is not part of this repository. Work on a copy:

  python3 -I decode_vgpu_plugin_dispatch.py <copy of libnvidia-vgpu.so.535.309.01>

Needs binutils objdump. For every function with a case in the dispatcher's jump
table it prints the handler-table slot the case calls and the handlers the init
function stores in that slot. Several are stored under different conditions;
the "last block" column is the one from the init block that also holds the
handlers seen on the running plugin (see notes/d3d12-gpuva-host-interface-20261129.md).
"""
import bisect
import hashlib
import re
import struct
import subprocess
import sys

# The deployed, patched library and the unpatched one differ in 14 bytes, none
# in the code read here.
KNOWN = {
    "e5e09b3c2e3f4ebc1a5f995b0d9951d0444617ec53fab5df8893614234fb764a": "535.309.01, deployed",
    "a9e2ca850cbbce29939a9ff044d966796ac87de8544ea975093ca2c6606bf44e": "535.309.01, unpatched",
}
TABLE, ENTRIES, DEFAULT_CASE = 0x22c148, 200, 0xc6428  # index = function - 1
INIT_FUNCTION = 0x1429b0
LAST_BLOCK = (0x151700, 0x153c00)
# Handler addresses found independently, from a running plugin, before this tool.
OBSERVED = {4: 0xe3590, 5: 0xe3e50, 14: 0xe8140, 51: 0xf7c70, 52: 0xe6f90, 54: 0xbdd80}


def main(path):
    blob = open(path, "rb").read()
    digest = hashlib.sha256(blob).hexdigest()
    if digest not in KNOWN:
        sys.exit(f"unknown build {digest}: the addresses here are specific to 535.309.01")
    asm = subprocess.run(["objdump", "-d", "--no-show-raw-insn", "-M", "intel", path],
                         check=True, capture_output=True, text=True).stdout
    code, function = [], None
    lea = re.compile(r"lea\s+(r\w+),\[rip\+0x[0-9a-f]+\]\s+# ([0-9a-f]+) <")
    store = re.compile(r"mov\s+QWORD PTR \[rbx\+(0x[0-9a-f]+)\],(r\w+)")
    stored, registers = {}, {}
    for line in asm.splitlines():
        start = re.match(r"^0*([0-9a-f]+) <.+>:$", line)
        if start:
            function, registers = int(start[1], 16), {}
            continue
        found = re.match(r"^\s+([0-9a-f]+):\s+(.*)$", line)
        if not found:
            continue
        address, text = int(found[1], 16), found[2]
        code.append((address, text))
        if function != INIT_FUNCTION:
            continue
        if loaded := lea.search(text):
            registers[loaded[1]] = int(loaded[2], 16)
        elif (saved := store.search(text)) and saved[2] in registers:
            stored.setdefault(int(saved[1], 16), []).append((address, registers[saved[2]]))
    addresses = [address for address, _ in code]

    def slot_of(target):
        for _, text in code[bisect.bisect_left(addresses, target):][:60]:
            call = re.search(r"(?:call|jmp)\s+QWORD PTR \[rax(?:\+(0x[0-9a-f]+))?\]", text)
            if call:
                return int(call[1] or "0", 16)
            if re.match(r"jmp\s+(c4ee5|c4968)\b", text):
                break
        return None

    print(f"{KNOWN[digest]} sha256 {digest}")
    print("function  slot    last block handler   all handlers stored in the slot")
    last = {}
    for function in range(1, ENTRIES + 1):
        target = TABLE + struct.unpack_from("<i", blob, TABLE + 4 * (function - 1))[0]
        if target == DEFAULT_CASE:
            continue
        slot = slot_of(target)
        if slot is None:
            print(f"{function:8d}  inline")
            continue
        handlers = stored.get(slot, [])
        chosen = [h for a, h in handlers if LAST_BLOCK[0] <= a < LAST_BLOCK[1]]
        last[function] = chosen[-1] if chosen else None
        print(f"{function:8d}  0x{slot:03x}  {('0x%x' % chosen[-1]) if chosen else '-':20s} "
              + " ".join(sorted({"0x%x" % h for _, h in handlers})))
    wrong = {f: (hex(h), hex(last[f]) if last.get(f) else None)
             for f, h in OBSERVED.items() if last.get(f) != h}
    if wrong:
        sys.exit(f"does not match the handlers seen on the running plugin: {wrong}")
    print(f"matches all {len(OBSERVED)} handlers seen on the running plugin")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
