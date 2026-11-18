# Presentation scheduler evidence

`.232` serializes Render's lazy graphics setup with the allocation/map/free
RPC builders. On G04, the graphics channel reaches stage 12, allocation RPC
poisoned is zero, and a subsequent 32-frame /64-clear runtime-map regression
passes. The interactive presentation probe instead exits with a user-mode
access violation. DWM repeatedly faults 0x889800b3. This is progress on the
observed RPC race, not proof of safe general failure recovery.

`.233` reads physical Present's fixed source/destination allocation-list slots
independently of the WDDM2 counts. Fresh enable gives Code0 and an active
800x600 display, but activation later crashes with VIDEO_SCHEDULER_INTERNAL_ERROR.
The interactive test launch failed at QGA guest-exec; there is no proof it ran.

The recovered `.233` MEMORY.DMP header gives bugcheck `0x119`, parameters
`2, ffffffffc000000d, ffffeb05818c3910, ffff8208d69750a0`. The later minidump
`111626-19218-01.dmp` grew from zero to 1,702,604 bytes during recovery.
Subtype 2 / invalid-parameter status points to command submission failure.

The source has concrete scheduler contract gaps: Present immediately copies
or fills CPU mappings and emits no DMA, whereas SubmitCommand rejects
Present/Flip/RedirectedPresent flags and requires clear-only DMA private data.
Do not fix this by returning success without completing work and its fence.
Present needs a queued command that preserves ordering after rendering, owns
its copied metadata through execution, and reports completion through the
existing scheduler fence/interrupt path. The visible red/green probe must pass
on the attached OSVGPU output before claiming presentation works.

Post-crash registry values may predate DISPATCH-level failures because registry
recording skips non-PASSIVE calls. In particular, its last Present failure and
zero GPU addresses do not identify the fatal packet. Capture failing submit
arguments in nonpaged state and persist them later for reliable attribution.

G04 is responsive under no-vGPU recovery XML; installed `.233`. No other VM,
mdev, host manager, or shared service was changed. Uncertain-RPC user-page
retention, partial paging, hardware scanout, general draw/shaders, and recovery
remain separate incomplete work.

## Candidate `.234`

Present emits hardware 2D commands instead of copying CPU mappings. The
project-authored encoder follows NVIDIA's [FERMI_TWOD_A methods](https://nvidia.github.io/open-gpu-doc/classes/twod/cl902d.h):
pitch-linear source/destination, SRCCOPY, explicit render/clip/key state,
point-sampled unscaled rectangles, BGRA/RGBA format conversion, and solid
ARGB rectangles. A separate class object binds subchannel 3. Rendering remains
on subchannel 0. This needs hardware validation on the assigned mdev.

Present emits bounded DMA batches and records the next rectangle in
MultipassOffset. If rectangles remain it returns the [documented DMA-buffer
exhaustion status](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-dxgkddi_present).
Each submitted stream is copied into nonpaged queue storage and uses the
existing GPU semaphore/fence retirement path after preceding render work.
Submit accepts trusted Present streams via an explicit private-data kind.
Flips and other unsupported operations remain rejected, not falsely completed.

Wire tests independently decode FIFO headers and assert subchannel, 40-bit
addresses, formats, rectangle geometry, launch method, destination/source
bounds, capacity failure without writes, address overflow and class-object
request bounds. Existing wire/ioctl tests pass. Build/signatures pass.

G04 recovery SetupAPI helper verified the exact target hardware ID and set
SPDRP_CONFIGFLAGS's CONFIGFLAG_DISABLED bit (before 0, after 1), preserving all
other flags. Its effect on enumeration must be checked before installing .234.
This avoids booting the crashing .233 display path during validation setup.

## `.234` runtime and null callback

Fresh .234 installation is Code0 / Start0, with OSVGPU active 800x600.
Present resolves source/destination GPU VAs, allocates the 2D object, emits
196-byte blit streams, and reports success. Initial snapshot: 7 completed
submissions, zero timeouts, drained queue, no first submit rejection or RPC
poisoning. The later 32-frame /64-clear regression passes through runtime
mappings. This proves queued GPU command execution; visible frames still fail.
DWM continues to fault 0x889800b3, so desktop stability remains incomplete.

The diagnostic user probe prints AfterClear and AfterFlush, then faults in
Present with RIP0. It saves an MDMP (124203 bytes), return address
7ffc192590b6 = d3d11.dll RVAe90b6. The copied runtime binary SHA256 is
9253355cd78fbc6aacb72e91be264d04b145ef06d64cbf496c8de3e5f0e44edb.
REA Ghidra bytes at preferred VA1800e9080 (80 bytes, complete read), Evidence
`ev_15c477ea190b17c185900efd760943eb2cb86d6d109bada04ee1d79236e04538`,
include a function-table load at +1b8 immediately before the indirect guarded
call returning at e90b6. The broad procedure assembly was partial for this
cold region; the focused byte read supplies the actual call-site evidence.

The x64 SDK maps table offset1b8 to pfnRelocateDeviceFuncs in both D3D10 and
D3D11 tables. The UMD currently leaves that field null. Register arguments fit
the device handle and relocated table pointer. This is strong attribution to
that missing callback, with dynamic confirmation pending the fix.

[Microsoft's relocation contract](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/nc-d3d10umddi-pfnd3d10ddi_relocatedevicefuncs)
notifies the driver of the new table location. Candidate .235 retains it in
the device structure and supplies the callback, with an ABI offset assertion.
The driver caches no individual dispatch-entry pointers requiring adjustment.
Build/signatures pass; runtime proof pending. REA session was closed after
saving its Evidence JSON locally under tmp.

## `.235` runtime, next `.236`

Fresh .235 enable completes Code0 / Start0. The interactive trace (after
allowing the micky account to append to the trace file) records
RelocateDeviceFuncs updated. Clear and Flush return; Present now returns
887a0005 without an access violation. GetDeviceRemovedReason returns887a0020
(driver internal error). Visible frames remain unproven and DWM still faults.
Post-probe snapshot: 105 successful queued completions, no timeout/rejection/
RPC poison, queue drained. The subsequent 32-frame/64-clear regression passes.

The first enable call lost its QGA launch response. The original process7692
was found live, then guest-exec-status recovered its exit0/output. It was not
restarted. Both presentation tasks finished; no test process/task remained.

The captured interactive trace ends after relocation and never records DXGI
PresentCb. Candidate .236 adds entry/validation-stage diagnostics and only
checks destination subresource index when a destination resource is supplied.
That guard is a contract fix; attribution of the observed error to it is not
established. .236 builds and signatures pass, but runtime validation is pending.

Source is now .236; G04 still has .235 installed. After final-state capture,
only the target device is disabled to stop repeated DWM faults while preparing
the next test. Goal remains incomplete; no visible-red/green success claim.

Final .235 active snapshot after regression: 395 successful completions,
zero timeout/rejection/RPC poison, queue0/highwater2. The target was then
disabled successfully (Code22); G04 remains running original XML, Basic Display
OK, no probes/tasks/trace sessions. Source .236 is built/signed but not staged
or installed. The dump module and copied d3d11 PE agree on timestamp2981777561,
SizeOfImage2486272, checksum2599390, strengthening the call-site identity join.

### .236 completed / .237 shared-resource candidate

The original retained .236 interactive child completed with exit1, without a
second launch. Clear and Flush returned, then Present returned887a0005 with
removal reason887a0020. The new UMD trace reports flags1, source index0,
destination index0, destination present, then `DXGI Present invalid destination`.
No runtime Present callback is reached in this client. Snapshot: completed and
pending fence134, success134, queue0/highwater1, timeout0, rejection0, RPC poison0.
The exact original task was deleted after confirming its done file and no live
child. This narrows the defect to UMD destination initialization/ownership.

The UMD OpenResource path was still a stub returning zero private bytes. .237
reserves the full private structure, accepts one existing per-process allocation
handle, validates the 56-byte ordinary or 40-byte standard allocation metadata,
normalizes the descriptor, and retains the supplied runtime resource identity.
It never uses the creator's process address or allocates replacement backing.
Malformed metadata reports device removal through the core-layer callback.
CPU staging copies permit opened resources and continue to use LockCb mappings;
client-VA debug reads are conditional. Standard metadata now has one shared
protocol declaration, preserving the KMD's 40-byte ABI. Present diagnostics also
separate bad magic, device mismatch and unallocated destinations.
Build and signature verification passed. Runtime validation is pending.


### .237 crash attribution / .238 preemption candidate

.237 fresh enable passed: Code0, version0.1.0.237, StartTrace0. The original
interactive probe237-open created its device/swapchain/RTV and reached Frame0
BeforeClear. It never returned from the first clear; no .237 DXGI Present entry
or OpenResource result was observed. Do not attribute this crash to the new
shared-resource opener without further evidence.

Recovered MEMORY.DMP: bugcheck119 parameters2, ffffffffc00000bb,
fffff50e1b3338c0, ffffb30e65218e70. CDB !analyze confirms the stack includes
VidSchiSubmitPreemptionCommand, then VidSchiSendToExecutionQueueWithWait and
VidSchiSendToExecutionQueue. The exact preemption callback returns
STATUS_NOT_SUPPORTED (c00000bb). Microsoft's PreemptCommand documentation
explicitly identifies this subtype and parameter3 as PREEMPTCOMMAND. This is
a concrete missing contract, separate from SubmitCommand's validation.

The post-crash snapshot had success15/timeout0, queue inactive, lastsubmit0,
firstreject0, RPCpoison0, GPU2D Present196bytes/status0. These are persisted
snapshots, not proof of the final scheduler state at the bugcheck. G04 recovered
with no-vGPU XML. Exact-target SetupAPI disable set ConfigFlags0 to1. Preserved
overlay inode9831773, current size42045669376 after crash dump writes.

.238 replaces the preemption stub with a pending preemption fence. Existing
bounded DMA packets drain using GPU semaphore/GPGET completion; an idle queue
reports immediately. Interrupt-synchronized notification publishes any final
unreported DMA completion before DMA_PREEMPTED and queues the scheduler DPC.
No executing buffer is discarded or reported complete without GPU proof.
Counters persist preemption requests/reports/pending/notification status.
Build/signature verification passed; live validation pending. General hardware
preemption of a stuck buffer and TDR recovery are still incomplete.

Sources:
- https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-dxgkddi_preemptcommand
- https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/ns-d3dkmddi-_dxgkargcb_notify_interrupt_data


### .238 completes Present but visible pixel fails

Original238-preempt child completed normally, exit1. Device/swapchain/RTV,
Clear/Flush all return successfully. The UMD trace proves OpenResource allocated
private storage and opened allocation40000580. It then validates both resources,
makes destination resident, invokes runtime PresentCb, receivesS_OK, and public
IDXGISwapChain::Present returnsS_OK. EvictCb cleanup returns0. This validates the
shared-resource opener on this live destination. The test reads visible pixel
00ceb7ee at1456,136 instead of red000000ff and fails. No visible-frame success
is claimed. Snapshot success68/timeout0/reject0. Preemption request/report counts
are0: .238 did not reproduce the preemption request; the new callback remains
unexercised despite the absence of the .237 crash.

The original scheduled task auto-removed after done1. The extra DxgKrnl session
OSVGPU-G04-PRESENT-238 stopped successfully. .239 builds/signs successfully and
adds read-only runtime LockCb source/destination center pixels, dimensions and
formats after successful PresentCb, plus DXGI Blt entry trace. Not installed.
This will separate GPU copy correctness from downstream composition/visibility.


### Correction: scheduler fence originally disabled wait-for-idle

While .239 was enabling (Code0/Start0, no pixel probe launched), inspection of
the exact C56F channel class header found a concrete release-ordering bug.
The inherited PFIFO probe semaphore emits legacy SEMAPHORED0x1c value01100002:
bit20 is1, RELEASE_WFI_DIS. For this legacy method, WFI_EN is0. This polarity is
opposite the newer SEM_EXECUTE bit20 definitions, so the exact method matters.
Existing sema/GPGET completion counters establish FIFO progress; they are NOT
by themselves proof that 2D/3D engines completed or that push backing is safe
to reuse. Prior successful public readback tests remain observations, but the
scheduler fence guarantee was incorrect. Do not describe previous counters as
GPU-confirmed retirement without this limitation.

.240 adds a separate graphics-fence encoder clearing legacy bit20 while leaving
the original transport-probe encoder unchanged. Only scheduler packet fences
switch to it. Unit regression independently decodes method0x10/count4, release
operation2, WFI0, four-byte payload1 and expected payload, plus null arguments.
Wire/ioctl tests and signed package verification pass. No .240 runtime test yet.
The .239 source/destination pixel diagnostics are retained in .240.

Primary header: https://nvidia.github.io/open-gpu-doc/classes/host/clc56f.h


### .240 runtime: GPU pixels correct, visible composition still fails

Fresh enable .240: script0, exactversion240, Code0, Start0. Original interactive
240-wfi ran once, parent timed out120s and retained its task. The original child
later finished done1; no child remained, exact task removed, extra ETW240 stopped.
Present returnedS_OK. Screen1456,136 was00ceb7ee instead ofred000000ff.
New read-only runtime LockCb diagnostics prove source centerff0000ff inRGBA
format1c and shared destination centerffff0000 inBGRAformat57, both320x240;
locks/unlocks allS_OK. This establishes the actual clear/blit/format conversion
for the observed red frame rather than relying only on completion counters.
WFI-enabled snapshot:111completions/0timeout/0rejection; preemption counts0.
The visible failure remains. DWM repeatedly crashed during this test in
matching dwmcore.dll10.0.26100.9974/RVA2386e6 with exception889800b3; application
records at21:08:41 through21:10:59 show this ongoing restart loop. A compositor
contract gap needs attribution; shader stubs are known but not yet causally
linked to this specific failfast. Sequence240 regression pending.


.240 follow-up: sequence regression completed0:32frames/64clears, all2048
checkedpixels/frame equal alternating red/green. This includes corrected
wait-for-idle fences. Full output preserved locally in g04-sequence-240-run.txt.
A natural DWM minidump capture is pending, bounded to one small dump and120s,
restoring the previously absent per-dwm registry configuration in finally.


Post-regression .240 snapshot proves new preemption path exercised: requests1,
reports1, pending0, notificationstatus0. Queue0/highwater2, completions344,
timeout0, firstreject0, RPCpoison0. No test processes/task remain. This supersedes
earlier unexercised-path observations. Natural DWM minidump1813757bytes captured,
local copy saved, temporary per-DWM WER configuration removed and its folder
DWM grant removed. CDB exception-stack analysis pending.


### DWM creation failure: exact unsupported result and feature-level list

Matching public-symbol CDB stack from natural dwm.exe.4264.dmp:
MilFailFastForHR -> CFailFastError destructor -> CD3DDevice::CreateD3D11Device
+1b6 -> device manager -> CDxHandleBitmapRealization::EnsureD2DBitmap -> GDI
sprite/legacy-token composition. Broad !analyze waited on symbol work; stopped
only its verified dump-only CDB PID7932. Focused offline stack with matching
cached DWM PDB completed0; no live DWM attached or stopped.

Copied guest dwmcore.dll SHA256a3c7441a4b53a302f836a3b9b04efa343e320e2d0cffce730601f89689fb7b48.
PE timestamp4270570c, ImageSize484000, checksum48407d match dump/CDB module;
PDB DCF0C9C9BAEFE1CC9AC4140D683DE8CA age1. REA Ghidra static procedure at
180238530 corresponds to the public-symbol entry. Dossier parent
 ev_709fad945669ed7df52ea7c9c875d528a68dc5703a992b7fba78e4374e8356a0;
pseudocode ev_c7977927c4b980b1e677676360a9fd8b6bd0122124050044d404be6238476f50;
call-site assembly ev_0162f919cf4b91887d448af31b7bb9d065f71a4dd828dcea5cd534d7658ab8fa.
At1802386dd it saves D3D11CreateDevice EAX atRSP+50 before the failfast RA6e6.
Historical frameRSP4b3857f1f0 +50 contains887a0004 (DXGI_ERROR_UNSUPPORTED).
Stack pFeatureLevels4b3857f3a8 contains9300,9200,9100 and count3: levels9.3/9.2/
9.1, while UMD currently advertises only10.0. These are dump observations,
not an inference that all D3D11 creation fails.

Helper1802387bc dossier parent
 ev_8af2db7ebebb72fd633028c07325a7521ec3ee151f8b8f18a8d8d4603e76b300;
pseudocode ev_054f5aad01591518dff38588d1c7b7fc6cb2fdf8b05e2a55a064ec0c8400d427;
assembly ev_1260c55d7fcb47dcf9fcf339b9af286d11ef292e3557ee172f5eeb23d4957ffe.
It calls adapter vtable+48 (CheckInterfaceSupport) with ID3D10Device1 IID
9b7e4c8f-342c-4106-a19f-4f2704f689f0, then ID3D10Device IID
9b7e4c0f-342c-4106-a19f-4f2704f689f0. If Device1 fails, Device succeeds, vendor
10de and returned version<=7000f000b18e1, it clamps maximum level to9300;
otherwise Device allowsa000. Both interface failures also clamp9300. Therefore
low/absent version metadata is a specific hypothesis, not yet a proven cause.
The unsupported feature-level request is established; public DXGI checks and
D3D11 feature10/feature9 creation probes are next before changing metadata/caps.

Full REA bundle exported to ignored g04-240/dwm-rea-evidence.json (9records,
880967bytes), provider session closed. Static pseudocode is inferred and uses
unresolved names/types; it is not original Microsoft source or executed behavior.
Source: https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiadapter-checkinterfacesupport


Public240-device probecompleted1, once: CheckInterfaceSupport(D3D10) S_OK /
UMDVersion0; D3D10.1 unsupported. D3D11CreateDevice explicit10.0 BGRA20 and
DWMflagsA9 both return887a0004, as does requested9.x. Thus zero version is
confirmed, but metadata alone cannot address full10.0 creation rejection.
Current trace has four GetCaps3Dpipeline markers; CreateDevice entry is logged
after its validation, so its absence cannot distinguish no call from rejected
interface/callback tables. .241 built/signed adds pre-validation interface,
runtime version, flags and missing-callback mask, plus capability type/size and
supported-version discovery. It never inspects callbacks for an unsupported
interface. No rendering behavior change. Not yet staged/installed.


### .241 negotiation result / .242 Win7 DDI10.0 support

.241 installed and fresh-enabled0, Code0, exactversion241. Original public
241-device completed1;10.0 and9.x D3D11 creation remain887a0004. New trace shows
GetCaps82/size4 and GetSupportedVersions twice-counted calls returning only
interfacea0001/build40000. No pre-validation CreateDevice marker occurs in the
observed tail: this identifies version discovery rejection rather than a known
missing-callback mask. Metadata remains0; no version change made.

Microsoft Version Discovery Support explicitly lists D3D10_0_7_DDI_SUPPORTED
(10.0 on Windows7) separately from D3D10_0_DDI_SUPPORTED (Vista). SDK defines
Win7 interfacea0009/build0, using the existing D3D10 device-function table.
.242 advertises Win7 before Vista, accepts both interfaces, and handles undersized
version arrays with ERROR_INSUFFICIENT_BUFFER before writes. Hardware pipeline
caps remain10.0. Build/signature verification passes; live validation pending.
This supersedes the initial assumption that DDI10.1 must be the next bridge;
no10.1 function table was added. Shader/draw/full recovery remain unfinished.
Source: https://learn.microsoft.com/en-us/windows-hardware/drivers/display/version-discovery-support


### .242 validates D3D11 rendering; DWM-specific failure persists

Original242-device completed0: D3D11CreateDevice BGRA10.0 S_OK/a000,
DWMflagsA9/10.0 S_OK/a000, DWMflagsA9/9.x S_OK/9300. Win7 DDI10.0 support is
runtime validated. New actual D3D11 clear test completed0:32frames,64GPUclears,
all2048pixels/frame match red/green via CopyResource/stagingMap. Extended flags
probe242-flags also completed0 for10A9 at10.0 and9.x. Do not equate these public
API successes with complete shader/draw support or visible composition.

DWM242 natural dump5852 (1808395bytes) still has the same creation stack and
887a0004 at frame28f797eb50+50. Active modules omitOSVGPU; onlyd3d10warp.dll
appears in unloaded modules. This does not identify the failing loader branch.
The bounded CIlog query had no relevant records. Sampled DWMsession1 PID4756
policies2/4/8/10 all0 and protectionFFFFFFFE; CIlog isenabled. No signature-policy
or protected-process cause is established. WERtemporarykey restored absent.

Post-render242 snapshot: Start0, preemption4requests/4reports/pending0/notify0,
queue0/highwater2, completions542, timeout0, rejection0, RPCpoison0. No test left.

Both current signed driver binaries have NO Windows VERSIONINFO resource and
public DXGI reports UMDVersion0. .243 introduces authored generator and COFF
resource linkage for both binaries. Windows INF/FileVersion is calendar release
2026.11.16.243, while ProductVersion remains experimental0.1.0.243. Strings name
OSVGPU contributors and the open-source experimental driver; no NVIDIA product
version is claimed. Both embedded PE fixed versions match the INF. This resolves
actual missing version metadata and the known DWM vendor-version age heuristic;
whether it fixes DWM creation remains unproven until runtime validation.

.243 source/package builds, signatures verify, diffcheck passes. Not staged or
installed. Guarded probe wrappers now accept explicit ExpectedDriverVersion,
retaining prior0.1.0 default for old candidates. No shader/cap expansion made.


### .243 loader isolation exposes INF path defect

.243 fresh enable0/Code0/Start0. In-root public243-device returns0 with UMDVersion
07ea000b001000f3 and createdadapterLUID0014c78c matching requested10de:26b1 for
10.0, DWM10.0 and9.x. DWM still fails889800b3. Registry inspection then identifies
the packaging defect: copy destination13 stores UMD in DriverStore, while
UserModeDriverName is four bare filenames and System32 has no such DLL. The
old proprietary UserModeDriverNameWoW still points atnvldumd.dll. Root probes
run beside stagedUMD and can therefore mask a failed installed-driver search.

Clean-loader243-clean copies the exe alone to a freshdirectory, uses it as
workingdir and limits only this wrapperprocess's childPATH toWindows directories,
restoringPATH in finally. This reproduces failure: DXGIversion0, all creation
887a0004, exit1. No rerun of original243-device or243-clean. This means earlier
public successes prove stagedcode works, not correct installed package loading.

.244 fixes UserModeDriverName to explicit %13% paths and removes only the stale
WoW UMD registration (no32bitUMD provided). Metadata remains autogenerated with
FileVersion2026.11.16.244/ProductVersion0.1.0.244. Validate next with clean loader
and require actual LoadedUmdPath in DriverStore before accepting global loading.
Sources:
- https://learn.microsoft.com/en-us/windows-hardware/drivers/display/loading-a-user-mode-display-driver
- https://learn.microsoft.com/en-us/windows-hardware/drivers/display/adding-software-registry-settings

### .244 installed loading and Direct2D failure

Clean-loader 244-clean passes all three D3D11 creation cases, with matching
NVIDIA adapter LUID and LoadedUmdPath in the current Driver Store package.
This confirms the absolute INF UMD path fixes the installed-loader defect.
DWM now fails with c00001ad at RVA1cc380. Natural minidump7408 (1638688 bytes)
shows CD2DFactory::CreateD2DDevice -> CD2DContext::InitializeD2D ->
CD3DDevice::Init, rather than the earlier CreateD3D11Device loader failure.
OSVGPU UMD is present in the module list. The WER override was removed.

A bounded 30-second observation grants only AppendData on the existing trace
file to DWM SID S-1-5-90-0-1 and restores the original SDDL in finally;
TraceAclRestored=True. Seven resource attempts reject dimension before creation.
Do not equate fatal-memory-exhaustion with actual physical RAM exhaustion:
unsupported resource dimensions currently return SIZE_T(-1) from the UMD.
A new D2D diagnostic uses public ID2D1Factory1::CreateDevice after the same
D3D11/adapter/path checks, with individual HRESULTs and cleanup. It builds
with warnings as errors and runs once under clean-loader ID244-d2d-clean.

Original244-d2d-clean completed exit1: all three D3D11 device creations S_OK,
all actual loaded UMD paths in Driver Store, all adapter LUID checks pass.
All three D2D factory creations S_OK, then each CreateDevice returns8007000e.
No retry, process termination, VM power change, driver installation or mdev reset.
Next candidate source traces resource dimension/usage/bind/map/format/size;
the installed immutable244 package has not been changed.

### .245 buffer allocation and CPU transfers

Adds a distinct BUFFER flag to the allocation descriptor (same 56-byte ABI):
width and pitch count bytes, height is one, DXGI format is UNKNOWN. KMD accepts
that exact shape, pins/maps the real backing pages, and describes vertex data;
texture command validators continue rejecting UNKNOWN format. No texture-shaped
surrogate or fake shader execution is introduced.

UMD supports bounded vertex/index/constant buffers with immutable initial data,
default UpdateSubresource uploads, dynamic WRITE_DISCARD/NOOVERWRITE callbacks,
and staging readback. CPU mapping locks the runtime allocation synchronously;
DISCARD reuses it after earlier accesses complete, without promising renaming.
Readback copy counts bytes for buffers and checks matching resource flags.
Shader resource buffers, general shaders/draw and recovery remain unfinished.

The new public buffers probe checks every one of 256 bytes for immutable initial
upload, default update, and dynamic map upload through CopyResource + staging
Map. It retains adapter identity and installed UMD path checks. Local build with
warnings-as-errors, signed245 package verification and host wire/ioctl tests pass.
Guest validation is pending; no buffer correctness claim before readback passes.

245 install/guarded fresh enable completed0: PnPCode0/StartTrace0. Worker
recreation was confined to the target, verified overlayinode9831773 and
size42143121408 before shutdown and start. Original245-buffers-clean is live
PID8520, with all immutable/default/dynamic 256-byte readbacks already S_OK for
10.0 BGRA and10.0DWM;9.x is still finishing. Actual UMD path is DriverStore
osvgpu-wddm.inf_amd64_20a10f310f4294ce and created LUID00107add matches target.

Natural DWM dump7180,1663570bytes, captured without restart; WER restoredTrue.
CDB exception c0000409 subcode0xa FAST_FAIL_GUARD_ICALL_CHECK_FAILURE. Stack
now reaches CD3DDevice::GenerateShaders+0xc7 after CD3DDevice::Init+0x24b,
beyond the prior Direct2D-device initialization failure. Missing shader DDIs
are the next source-contract gap; exact null target is not yet identified.

Original245-buffers-clean finished0: all9 exact256-byte readbacks pass.
Original245-d2d-clean finished0: all3 D2DDevice creations S_OK, compared with
all3 8007000e on244. Trace identifies default constant buffers width48/4000,
formatUNKNOWN, and CreateResource called. This resolves the attributed D2D
initialization failure. Clear regression245-clear-clean launched once next.

Remaining implementation gate after245: shader objects and native compilation,
input layout and stage/buffer bindings, actual hardware draw commands with
pixel readback; then desktop presentation and recovery. The GenerateShaders
stack is evidence of the next initialization boundary, not shader correctness.
Buffer readback alone cannot satisfy the complete vGPU-driver objective.

Original245-clear-clean completed0:32frames/64GPUclears,2048pixel comparisons
per frame, zero mismatches throughout. Fresh exe-only loader directory and
matching NVIDIA LUID00107add. This checks the buffer changes did not regress
the existing texture clear/copy/map path. Full shader/draw and visible desktop
presentation are still unimplemented/unverified.

Final245 health: PnPCode0/exactversion,Start0,queue0/highwater2,completions222,
timeouts0,RPCpoison0,preempt1request/1report/status0/pending0,ActiveProbeCount0.
First health query duplicated a wildcard property and exited1 after printing
values; corrected explicit-property query completed0 and is authoritative.

### .246 shader source work (not installed)

Adds authored SM4 token framing validation, bounded private shader sizing,
owned code/signatures, stage-specific create/bind and destruction callbacks.
Bytecode/signature pointers supplied by the runtime are copied into runtime-
allocated private object storage. Destruction clears any matching bound stage.
Objects explicitly retain native_status=E_PENDING: these are compiler inputs,
not executable GPU programs. .245 remains installed and shader draws remain
unimplemented. The source INF is advanced to246 to avoid reusing245 metadata.

Validation: malformed framing tests pass (truncation, excessive counts,
zero-length/cross-end instructions, truncated custom data, unsupported stage/
version). WDK compile/link checks pass. Microsoft shader DDIs provide tokenized
programs plus stage signatures; see:
https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/nc-d3d10umddi-pfnd3d10ddi_createvertexshader
https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/nc-d3d10umddi-pfnd3d10ddi_calcprivateshadersize

Compiler exploration uses ignored vendor/windrivers2-vkd3d, upstream HEAD
cf315f982ada1f3eca5feb05246c20e9f0751bdc. Host library/tools built at
build/vkd3d-host. Authored tests/shaders/colour.hlsl translates to SM4 DXBC and
SPIR-V for VS/PS; both SPIR-V outputs pass spirv-val --target-env vulkan1.0.
Extracted SHDR streams (27/15dwords) pass our framing parser. This demonstrates
frontend viability only; native compilation and GPU execution remain pending.

Ignored vendor/windrivers2-mesa is a local copy of the existing full26.3.0-devel
source, allowing Meson fallback downloads without touching the macos lane.
NAK configure is at build/mesa-nak-host; needs cbindgen>=0.28 (local cargo build
running). Bindgen0.71.1 and Meson/python dependencies are under ignored build/.
No guest install, power/mdev operation or shared host service change this turn.

NAK backend now builds successfully. The authored offline nak_shader_probe
uses SPIR-V -> NIR, nak_preprocess_nir, nak_lower_nir_before_linking and
nak_compile_shader for SM89. It opens no GPU device. VS output112bytes,
PS256bytes,24GPRs each,128-byteSPH each; native compiler assembly shows VS
store/PS interpolation both at attribute0x90. Auxiliary sample/printf constant
tables in this probe are unused zero definitions, explicitly not a runtimeABI.

Reproducible check:
python3 tools/check_shader_frontend.py --nak-probe build/mesa-nak-host/src/nouveau/compiler/osvgpu-nak-probe
It verifies frontend token stage/length, SPIR-V validation, native size/alignment,
header size and records hashes/assembly in ignored build/shader-fixtures/.
No native binary has been executed on G04. Next integrate the compiler on
Windows, real pipeline bindings and WDDMdraw commands before GPU validation.

### Windows compiler port

WindowsPE vkd3d frontend and NAKbackend both build and run under privateWine.
Frontend VS/PS SPIRV is valid and matchesLinux after strippingdebugrecords.
Backend code/SPH outputs matchLinux byte-for-byte (112/256bytecode;128byteSPH).
Crosscompiler uses Ruststable1.99.1 plus x86_64-pc-windows-gnu target and MinGW
POSIX C/C++ for NIR/NAK. The vkd3d frontend C build uses its own MinGWWin32
runtime in a separate directory. NoGPUdevice is opened by either compiletool.

Reproducible dedicated-source patches: remove stray unguardedClang22include
for hostCLC19; enable existingportableELFheaders forWindowsconfiguration;
pass -mno-ms-bitfields through explicitsharedpre_args (Mesonfilters it out of
bindgen's inheritedmachineflags); omit unusedDRMheader from NILdeclarations on
Windows. Bitfield size assertion remains enabled and nowpasses.

G04 CPU-only compilerprobe246-native is staging to a freshdirectory while
installeddriver remains245/Code0. Firstguard failed beforemutation due missing
named -InstanceId, correctedafter terminalfailure; failedlocalevidence retained.
No actual shaderdraw or driver246install yet.

OriginalG04 probe246-native completed0. Archive4670855bytes and expandedfiles
hash-match. Both Windowsfrontend/backend calls perstage completed0 on actual
WindowsG04. PulledSPIRVvalidates and matchesLinux afterdebugstrip. All4 native
code/SPH outputs are byte-identical toLinux: VS112bytes,PS256bytes,SPH128each.
This is CPU-only compatibility evidence, not GPUshader execution. NoD3Ddevice,
BARwrite, driverinstallation, power/mdev orsharedservice change occurred.

Next implement stable compilerABI and ownedSM4/signature adapter, then native
program allocation/binding and actualWDDMdrawcommands. Auxiliaryconstant table
ABI and resource lowering still required for broader shaders. Live245 remains.

### In-process SM4 compiler ABI and UMD source hookup

include/osvgpu/compiler.h defines ABI1:56-byte request,168-byte output onx64;
normalizedSystemValue/Register/Mask signatures have no runtimeownedpointer
retention. src/compiler/compiler.c builds signature/SHDR sections, serializes
DXBC with upstreamchecksum, compilesSPIRV and nativeSM89 code. Caller retains
inputs; DLL owns returnedcode until exportedfree. Busyoutputs andunknownABI
are rejected. Resource descriptors andsample-location tables withoutdriver
lowering returnunsupported. No zero runtime bindings are passed off as support.

Linuxcheck_compiler_bridge.py passes rawSM4/signature-adapter nativebaseline
comparison, compile/free/busyownership, badABI, malformedframing and clean
constant-buffer rejection. Windowscompiler_abi_probe.c verifies DLLload andsame
ownership/ABI checks. Wine andactualG04 compiler-246-abi pass; G04 nativecode
andSPHs matchpriorLinuxbaseline. Fixtureconstant.vs returns-2 as expected.
This is CPU-onlyvalidation and noGPUshaderexecution.

UMDsource now loadscompilerDLL relative to its ownmodule using explicit
DLL-load-dir/System32 flags, normalizes its ownedDDIsignatures, caches program
andvalidatesoutputmetadata. Per-device shaderlist enablesfreeingprograms on
individualstate destruction or finaldevice cleanup before FreeLibrary. Native
failure retainsIR/status for deferredDraw handling; never suppliesGPUcode as
compiled when unavailable. Source246 UMDbuild passes; installed245 notchanged.
Next resource/tablelowering andnativeGPUprogram/binding/draw path, then real
runtime/package andpixelvalidation. No fullrenderer orrecoverycompletion claim.

### Native shader upload/binding foundations (source only)

Reference NVK uploads Turing/Ada graphics programs as128-byteSPH followed by
128-bit instructions, code128-bytealigned. Authored shader imagepackers page-pad
andzero tails, validate sizes/capacities andcheckoverflow. Tests verify hardware
layout, padding anduntouchedcapacity beyondmappedimage.

C997binding encoder selectsVSslot1/group0 orPSslot5/group4, sets64-bitprogram
address, GPRcount andceil(image/256)prefetch clamped127. Tests independently
decode method addresses/counts/data andexercisebadalignment, stage/GPR/capacity
andVAendbounds. This onlybindsprograms; fullgraphicscontext/SPH setupanddraw
commands remainpending. It has not run ontheGPU.

UMDsource stagesimages inimmutabledevice-private systemmemory allocations,
makes themresident andpairs allocation-handle destruction. Microsoft documents
hResourceNULL deviceassociation andhandle-list deallocation:
https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dumddi/ns-d3dumddi-_d3dddicb_allocate
https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dumddi/ns-d3dumddi-_d3dddicb_deallocate
The existingKMD retains anMDL onuncertainRPCfailure, so thispath preservesVAD
backing onuncertainallocation/deallocation failures ratherthanfreeingpossibly
publishedmemory. Thatfailureretention/cleanup isnot completeenginerecovery.

UMDinputlayouts nowown copiedelementdescriptors; VB/topology, viewport,
scissor andrender-target bindings areretainedforcommandconstruction. Handles
andbounds checked beforestatecommit; destructionclearsmatchingbindings.
BothUMD andKMDbuild/link pass afterthese changes. Live245 wasnotchanged.
Noactualdrawpacket yet: next validateallocatedprogram/VB/RT handles inKMD,
constructfullpipeline/draw stream andverifyGPUshaderpixelreadback.
