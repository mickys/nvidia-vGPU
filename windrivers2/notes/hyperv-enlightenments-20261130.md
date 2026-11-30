# Hyper-V enlightenments for the round guests (card #80), 2026-11-30

## Change

`tools/vgpu_rounds.py` `domain_xml` now gives every slot (and the base
builder, which uses the same function) a `<hyperv>` block (relaxed, vapic,
spinlocks 8191, vpindex, runtime, synic, stimer, reset, frequencies, tlbflush,
ipi) and the `hypervclock` timer. These add CPUID bits, synthetic MSRs and a
clock for the guest. No device, drive or PCI address moves, and base b0004,
installed without them, booted unchanged with them. The HPET and other timers are left at libvirt's defaults.
Owner approval: the coordinator's comment on #80 of 2026-11-30.

Slots on `edi` change only when they are redefined with this tool. The
vGPU-only display needs `slot display <slot> ramfb` (plain `slot define` goes
back to the emulated VGA). The tool installed on `edi` does not have this
change, and redefining with it removes the block again.

## Measured on one slot

c02, base b0004, release driver 2026.11.30.6000, vGPU only (ramfb). The slot
was redefined with this tool for the second run and put back afterwards (its
definition compared identical to the first; the other slots' definition files
were not written). Each run: reset, first boot, clean stop, cold boot, 30 s
after the desktop, then `test_d3d11_dynamic_buffers --latency-rounds 3` with
`typeperf` sampling. **One run each.**

The host was not equally busy. Just before the measured cold boot, with c02
off, the load average was 6.20 with two other round guests running and 8 % GPU
"before", and 3.29 with one other and 0 % "after". The snapshots at the end of
each run, with c02 still up, both show one other round guest and 0 % GPU, at a
load average of 5.43 and 5.44. Nothing recorded the host during the tests
themselves. The difference at boot can account for part of the boot figures. It
is unlikely to account for the per-call figures, which differ by factors of two
to eighty, but no run under equal load was made.

| | before | after |
| --- | --- | --- |
| guest sees: `QueryPerformanceFrequency` | 100 MHz | 10 MHz (the Hyper-V reference clock) |
| `child start` to guest agent | 17.1 s | 12.9 s |
| Windows boot time (event 100) / main path | 47.7 s / 15.8 s | 32.4 s / 9.8 s |
| one draw and wait, p50 / p90 | 276 / 423 us | 85 / 90 us |
| single draws, per-round p99 (3 rounds) | 640-724 us | 107-134 us |
| 4096-draw bursts, per draw until idle | 184-193 us | 64-66 us |
| time inside `Draw` in the bursts | 137-150 us | 49-50 us |
| buffer phases, record time for 6 frames | 726-804 ms | 220-270 ms |
| `Map` NO_OVERWRITE, p50 / p99 | 7.97 / 230 us | 0.10 / 0.90 us |
| `Map` DISCARD (constants), p50 / p99 | 19.6 / 771 us | 2.9 / 148 us |
| % interrupt time, busy samples (mean) | 7.8 | 0.49 |
| % DPC time, busy samples (mean) | 18.2 | 19.1 |
| interrupts per second, busy samples (mean) | 8,592 | 20,703 |
| DPCs queued per second, busy samples (mean) | 10,296 | 28,078 |

The Windows boot times come from the newest event 100 at the time of the query.
Its `TimeCreated` was not saved, so the logs do not show that it belongs to the
measured cold boot rather than an earlier boot of the same run.

The last four rows come from the `typeperf` samples, one a second. A sample is
busy when DPCs queued per second is above 5,000: that gives 30 of 36 samples
"before" and 11 of 17 "after" (the idle ones are all below 500, the busy ones
all above 7,000). A mean over every sample is not comparable, because each run
has six idle samples and the "after" window is shorter. Interrupt time fell.
**DPC time did not** (18.2 and 19.1 %; without the first and last busy sample,
18.3 and 20.5 %), while interrupts and queued DPCs per second more than doubled.

The `sample_256` GPU load, which is bound by the GPU, did not change (685 and
699 ms). The five pixel hashes are
the same in both runs, `wrong_pixels` is 0, and both boots ended with no
minidump and no bugcheck event.

`HypervisorPresent` is true in both runs: Windows already saw a hypervisor.

Not measured: a game or the desktop under use, an equal-load repeat, which of
the flags matters, and a base build with the block.
