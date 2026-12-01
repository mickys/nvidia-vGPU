# Finding what fails in LogonUI at logon, without a debugger

`tools/logon_ddi_trace.py` runs a trace build of the user-mode driver on a round
child, cold boots it, and reports for every process what the driver refused and
which calls failed, next to the LogonUI application faults of the same boot.

    make ... OSVGPU_DDI_TRACE=1 <build>/osvgpu-wddm-umd.dll
    python3 -I tools/logon_ddi_trace.py c04 --umd <that dll> \
        --package <trial.iso> --stage <its directory> --boots 5 --out <run dir>

The released base driver cannot create a D3D device, so pass a trial package.
Hold the slot first; the script resets the child before and after.

In a trace build:
- With the directory `C:\ProgramData\osvgpu\trace` present, each process writes
  `<exe>-<pid>.log` there (otherwise the old single file is used). In the one boot compared, the task bar was drawn
  late with this folder present (`d3d9-taskbar-ddi-trace-20261201.md`).
- Every refused `CalcPrivate*Size` logs `Refused size <file> line <n>` (the value
  is the source line, in hex). The runtime turns such a refusal into
  `E_OUTOFMEMORY` for the application **without** calling `pfnSetErrorCb`, which
  is why a trace of errors and callbacks alone shows nothing.
- `CheckFormatSupport` and `CheckMultisample` log their answers.
- Each `OpenResource` also logs `OpenedOrigin` (pitch origin 2 another user-mode driver's surface, 3 standard
  surface, 4 primary; allocation; width; height). A copy, update or DXGI Blt into an opened surface logs
  `OpenedWrite` (operation 1 copy, 2 update, 3 Blt; origin; allocation; width; height; 1 if a copy packet was queued
  while it ran, 0 for the lock path; a Blt, with or without Resolve, is logged on entry and says 0). `Map`,
  `GenerateMips`, `ResolveSubresource`, unordered access view clears and the GPU's draws and clears are not logged.

`summary.json` lists, per boot, the faults and per-process `refused`,
`rejected_srv_formats` (DXGI format numbers) and `failures`. A refusal on its
own is not a cause: the runtime and applications probe. Compare a boot that
faults with one that does not, or the same driver with and without the fix.

## First use: card #38 (LogonUI c000027b), 2026-11-29/30, slot c04

Trial 2026.11.29.5950, flipping at its default (on). Both arms are main
`19ae6d4b` plus this tracing; arm B adds card #2's patch as it was staged then
(patch SHA-256 `e59739bd…`). Only the trace UMD differs between the arms; the
rest of the package is B's.

| arm | cold boots | LogonUI c000027b (`Windows.UI.Xaml.dll+0x90e1a3`) | refused size queries |
|---|---|---|---|
| A, without #2 | 5 | 5 of 5 | one per boot, in the faulting LogonUI only: buffer SRV, `R16_SINT` (59), 262144 elements, 512 KiB buffer |
| B, with #2 | 6 (3 + 3) | 0 of 6 | none |

So the fault is the UMD refusing a typed buffer view, which #2's
`include/osvgpu/texture.h` change accepts. One more B boot, from a run that the
tool aborted, had no fault either. The XAML virtual call at `+0x21572e` was not
named: that this refusal is what it returns is inferred from the A/B and from
the `E_OUTOFMEMORY` in the earlier dump. In B, LogonUI still gets `RenderCb`
`E_FAIL` on indexed instanced draws and loses its device (card #55).
The B result shows that there is no fault, not that LogonUI draws correctly.
