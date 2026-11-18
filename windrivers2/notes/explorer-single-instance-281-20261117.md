# Explorer DrawIndexedInstanced failure after visible presentation

.281 passes R8_UINT five-case hardware rendering, hazard transitions, indexed
regressions and interactive red/green screen pixels. DWM PID1160 stays alive.
The extended presentation task lost its wrapper (0xC000013A); child1248 was
subsequently observed alive, then already exited at scoped cleanup. Its output
was not retained, so the soak is inconclusive. The retained task was removed.

Application events show repeated Explorer, Start Menu and Search failures.
A naturally occurring Explorer dump2248 was captured without restarting it.
Temporary per-exe WER configuration and user folder ACL were restored.
Local dump: tmp/g04-281-explorer-2248.dmp (7770269 bytes, ignored).

Cached-symbol CDB identifies c0000409 subcode10, GUARD_ICALL_CHECK_FAILURE.
The stack includes d3d11 CContext::DrawIndexedInstanced_<4>+0x45 and
D2D CD3DDeviceLevel1::DrawDynamicVB. Disassembly loads a callback from
context+0x620, then guard-dispatches. The source callback table leaves
pfnDrawIndexedInstanced null. Unwound RBX=1 is the saved instance count;
stack arguments at rsp+0x20/0x28 are zero base vertex/start instance.
The reconstructed runtime arguments include index count6 and firstIndex5.
The minidump is partial; callback table memory itself was not inspected.

The .282 change registers DrawIndexedInstanced and DrawInstanced. It admits
exactly one instance starting at zero, routing through existing validated draw
packets. Empty draws are no-ops. Multiple instances/nonzero starts reject via
DEVICEREMOVED; existing per-instance stream and instance-ID shader rejection
remain. This is bounded single-instance support, not general instancing.

CPU tests cover index formats16/32, positive/negative base vertices, zero-work
calls, nonindexed single-instance calls, and no-submit rejection for multiple
instances, nonzero start instance and per-instance vertex data. Existing UMD
packet/lifetime suite passes. New reference probe uses DrawIndexedInstanced
with the six existing index/base-vertex fixtures; WARP/hardware validation next.

Contract: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/nc-d3d10umddi-pfnd3d10ddi_drawindexedinstanced
Evidence: tmp/g04-explorer-stack-281-output.txt,
tmp/g04-explorer-instanced-disasm-281-output.txt,
tmp/g04-soak-state-281-output.txt, tmp/g04-soak-cleanup-281-output.txt,
tmp/single-instance-cpu.txt.

WARP six-case DrawIndexedInstanced reference passed, as did the signed .282
package build/signature verification. Staging upload is active.

.282 live validation: installed oem280.inf, target-only fresh-worker cycle,
Code0 and manifest-verified probes. Six single-instance hardware cases passed.
R8 child5424 passed all five exact-pixel cases; its wrapper PID1820 result was
recovered after transient QGA status timeouts, without replaying the test.

The first shell-health check preceded completion of slow login. A subsequent
check passed, and at19:40:50 DWM1168, Explorer4412, SearchHost4700 and
StartMenuExperienceHost3096 were alive with zero shell crash events since boot.
The bounded trace shows one unsupported single-instance call in LogonUI1160;
this remains a known unsupported state, not evidence of post-login shell failure.

Sustained interactive presentation child6188 is ongoing. A checkpoint verified
frames0..148 with exact alternating screen pixels. A noninvasive CDB stack
showed GetPixel (not a stuck Clear call), and CDB detached cleanly. Driver
queue/validation/RPCpoison/preempt counters remained zero. Final soak result
and post-soak health are pending; do not claim the 240-frame run complete yet.

Final: original child6188 exited0 with all240 exact visible frames. The retained
task was removed. Independent local parsing verified240 S_OK presents and
sequential matching pixels. Final shell health19:46:49 retains allfour process
IDs and zero shell crash events since boot; driver health counters remain zero.
See driver-milestone-282-20261117.md for the consolidated result and limits.
