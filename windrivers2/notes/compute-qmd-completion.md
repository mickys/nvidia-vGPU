# Ada compute QMD completion encoding

The optional release uses QMDV03_00 release 0: a 40-bit byte address,
FE_SYSMEMBAR, enable, one-word semaphore and a 32-bit payload. Address zero
keeps the release fields zero. The caller must supply an aligned, mapped
four-byte GPU address disjoint from the QMD, CB0 and program ranges.

The NVIDIA class header names the barrier FE_SYSMEMBAR, but does not describe
its ordering scope or establish when shader stores become observable to the CPU
or another engine. No release programming example was found in the available
Nouveau source. Completion ordering and native visibility therefore remain
open for hardware qualification; the encoded request alone is not evidence of
fence retirement or memory visibility. This encoder is not wired into KMD and
does not advertise compute support.
