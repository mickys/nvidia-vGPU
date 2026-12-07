# Mesa wglgears resize qualification

Apply `wglgears-resize.patch` to the unmodified Mesa demos 8.4.0
`src/wgl/wglgears.c`. Its SHA-256 is
`6d2874b51133aff738559f0f3271c259c4b244b8b15363d5b5e5708453f6bd56`.
Put a copy of that file in a scratch directory and build there with MinGW-w64.

```sh
patch --fuzz=0 -p1 < "$fixtures/wglgears-resize.patch"
x86_64-w64-mingw32-gcc -std=gnu11 -O2 -I"$fixtures" wglgears.c \
  -Wl,--no-insert-timestamp -o gears.exe -lopengl32 -lgdi32 -luser32 -ladvapi32 -lcrypt32 -lpsapi
```

Run `gears.exe -info` in the interactive Windows desktop on the intended
display. The renderer and pixel format identify whether WGL selected the
hardware ICD or GDI Generic. A run passes only after four successful swaps
with changing, window-owned red, green, and blue desktop samples at 300×300
and four more at 394×311. Save stdout, stderr, the native process exit, and
the signed loaded-image hashes. Use a bounded outer process watchdog to
catch native calls that never return.

For the hardware run, set `OSVGPU_EXPECTED_ICD_PATH` to the complete installed
ICD path and `OSVGPU_EXPECTED_ICD_SHA256` to its 64-digit SHA-256 from the
authenticated signed release manifest. Run Generic in a separate fresh process.
The fixture records PID and creation FILETIME before accepting the ICD, hashes
the installed file opened by the process, and compares the OpenGL renderer with a
direct call through the ICD's `DrvSetContext` client dispatch slot. The slot
address must be executable memory owned by the same loaded ICD base. The
ordinary `glGetString` address in `opengl32` is a trampoline and is not used
as evidence of ICD ownership. `IdentityAccepted=1` is emitted only after the
final process-lifetime check following successful context deletion. The fixture
holds the installed file handle with write and delete sharing denied,
compares Windows volume and 128-bit file ID across the run, reopens the installed
name, and brackets the mapped module's NT path and process birth.
`IdentityControl=Generic` labels the separate control and never accepts hardware.
Pass the authenticated manifest SHA-256, native exit code, mode, and captured
log to `wgl_identity::verify` in rounds-core. Its fixture tests replay accepted
and rejected receipts.
Matching installed and mapped paths and hashing installed bytes cannot prove
the bytes of an image already mapped in memory. Retain independent loaded-image
evidence for that claim; replacement before the first bracket is inconclusive.

The desktop capture uses one BitBlt per attempt and checks a 25×25 grid
for window ownership and gear colors. The fixture waits for a change after
each swap before submitting another frame. Each sample reports the grid
hash and color counts. A 3-second visibility budget applies to each swap,
with elapsed phase markers for native calls. The log separately shows
when the old 12-second budget measured from first swap would expire.

Use `-legacy-cost` on a separate diagnostic run. It measures a full GL
readback before the first swap, captures the desktop at that size, and
resizes after one visible frame, like the archived fixture. It reports
the elapsed time and 12-second cutoff immediately after SetWindowPos
returns. It then draws and swaps at the new size and independently samples
the resized output with 625 GetPixel calls. These capture methods report
sampled colors and window ownership. The hash compares the ordered
RGB samples across captures.
