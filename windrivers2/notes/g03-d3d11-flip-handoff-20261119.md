# G03 D3D11 flip handoff on edi

On the installed .330 package, the NVIDIA HWND flip probe handed off two
correct 192×192 BGRA buffers to the runtime. Win32k and DxgKrnl recorded
both composition tokens, and DWM advanced both. The first observed
pixel mismatch was already in DWM's 800×600 output source as it presented
to the NVIDIA display. The NVIDIA discard and WARP flip controls reached
the same display with the correct pixels in DWM's source and destination.

## Bounded control and trace

Only G03 (`windrivers-w11-03`) on edi was used. The probe ran in the active
console on NVIDIA-owned `DISPLAY2` at feature level 10.1 with two opaque
BGRA8 sRGB clears, staging readback, `Present(1,0)`, `DwmFlush`, and five
interior screen samples per frame. The same sampling coordinates were
decoded independently from the eight untraced BMPs. All eight untraced
presents, readbacks, and `DwmFlush` calls succeeded.

| Backend and chain | Desktop frame 1 RGB | Desktop frame 2 RGB |
| --- | --- | --- |
| NVIDIA HWND flip | 240,240,240 | 240,240,240 |
| NVIDIA attached DirectComposition flip | 240,240,240 | 240,240,240 |
| NVIDIA HWND discard | 137,188,225 | 225,137,188 |
| WARP HWND flip | 137,188,225 | 225,137,188 |

Two early trace attempts timed out during probe initialization before any
Present. The probe's optional `trace-gate` argument after `readback` creates
`<trace-gate>.ready` after the first clear and readback. It waits up to eight
seconds for the launcher to create `<trace-gate>`. Use fresh marker paths
and also enforce a process deadline. The final launcher bounded each child
process tree to 22 seconds and each private circular trace to 16 MiB. It
captured DxgKrnl Present, DXGI, Win32k Updates, and the existing OSVGPU UMD
provider. The three gated HWND cases reproduced the corresponding control
pixel results. Trace timing was sufficiently intrusive that the elapsed
times should not be treated as a performance measurement.

## Correlated handoffs

- The NVIDIA flip probe (PID 4112) entered the UMD DXGI Present callback
  with source subresource zero and no destination, invoked the runtime
  callback, and received `S_OK` twice. The UMD's post-callback source lock
  read center DWORDs `0xff89bce1` and `0xffe189bc`, matching both earlier
  application readbacks and the expected sRGB colors. The two DxgKrnl
  event 184 records carried distinct source allocation handles.
- Both HWND flip cases registered 192×192 tokens in Win32k event 201
  with indices 0 and 1 and present counts 1 and 2. Both issued DxgKrnl
  model 2 event 215 and successful event 184 (`0x9000`, destination zero).
  The event 215 flags differed (`0x180` on NVIDIA and `0x2000180` on WARP).
  In each case event 172 followed for the matching token pointer. DWM
  (PID 1184) advanced each token through Win32k event 301 states 2, 3,
  4, and 6, matched by surface LUID and present count. NVIDIA frame 1
  additionally logged state 5. Each path reached state 3 for both frames.
- For each NVIDIA flip frame, DWM's output Present used an 800×600
  source and destination (matching the 800×600 NVIDIA display). Its
  runtime callback returned `S_OK` and the UMD trace read
  `0xfff0f0f0` at the center of both allocations. For WARP flip, the
  same OSVGPU UMD in DWM read the two expected colors from the output
  source and destination. NVIDIA discard supplied a destination to the
  app Present callback, submitted a 192×192 blit in DxgKrnl event 166,
  and produced model 3 tokens. DWM's output source and destination also
  matched both expected colors for discard.

This bounds the stale pixels to the interval after submission of the
correct NVIDIA flip buffers and before DWM's output blit. The trace does
not establish which allocation DWM sampled or where its contents first
differed. The present and open-allocation registry counters are global
and advanced during the controls too. They cannot attribute a call to
`DxgkDdiPresent` or an allocation open to a specific app token. No driver
or capability change was made because the trace does not identify a
failing callback or establish a replacement behavior.

## Evidence and retained guest state

Private local artifacts are under the ignored `windrivers2/build/g03-flip/`
directory. `control.txt` and `gated.txt` hold logs, the per-case ETLs and
decoded text hold trace evidence, and `control-pixels.zip` contains the
eight independently checked captures. The capture archive SHA-256 is
`691be97cf9982f5b9141f1e037e2f6ea40e0da1efffcc9aa0ca53dd2d6ee35ee`.
All six host test binaries passed and the gated Windows probe built.

The NVIDIA device finished at .330 (`oem7.inf`), Code 0. The signed .328
package (`oem6.inf`) remains staged. Both domain definitions still use
`g03-srgb-t3-7b476486.qcow2`, backed by `g03-sm41-candidate-326.qcow2`.
The private firmware and TPM were left in place. TPM remained present and
ready, Secure Boot reported its preflight value, and kernel and user-mode
Code Integrity remained at 2 and 1. No reboot or driver installation was
performed. The temporary tasks and trace sessions were removed.
