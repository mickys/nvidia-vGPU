# Host tests of the unmodified driver sources

Card PT-37. These tests build the real miniport sources (`src/kmd/wddm.c`,
`src/wire.c`, `src/draw.c`, `src/kmd/osvgpu_wddm_stretch.c`) with the host
compiler. They link them against a fake kernel and run them as ordinary
programs under `make test` or `make test-c`. Most driver-facing tests include
`wddm.c` whole so its static functions are reachable. The host build uses
the default driver feature defines, with explicit overrides for cases
that exercise optional paths.

Three make fragments use `sed` to prepare host-only includes:

- Lifecycle compiles the full miniport and redirects hardware object,
  channel and copy setup calls inside StartDevice to fixture functions.
- Fence notification compiles the full miniport and redirects graphics
  packet starts and snapshot queue requests to the fixture so it can
  control publication and observe snapshots.
- Allocation formats inserts observations around allocation admission
  and backing in a full miniport copy. It also extracts paging callbacks,
  GPU-MMU residency assignments, and UMD upload and geometry checks for
  fixtures that supply their types and hardware responses. The PROGRAM
  fixture reuses the legacy storage model with its standalone main removed.

```
tests/host/
  case-map.toml                  mapping from script-style Python suites to C case IDs
  test_ctest_runner.c            deadline and process cleanup self-tests
  ctest.h                         case runner, prints the rounds-ctest format
  fake/include/ntifs.h            fake <ntifs.h>: types, NTSTATUS, Rtl/Ke/Ex/Mm/Zw/Io/Ps declarations
  fake/include/dispmprt.h         fake <dispmprt.h>: D3DDDI/D3DKMDT/DXGK types the miniport uses
  fake/fakewdk.h                  control interface a test uses to drive the fake
  fake/fakewdk.c                  the fake kernel itself
  test_wddm_resource_handles.c    first suite: C port of tests/test_wddm_resource_handles.py
```

The build rules are in `mk/host-tests/330-c_test_wddm_resource_handles.mk`.
`FAKE_WDK_CFLAGS` and `FAKE_WDK_OBJECTS` defined there are for later suites
to reuse. Objects go to `$(BUILD)/fake-wdk/`. A stamp file rebuilds them when
a feature switch changes, and gcc `-MMD` files track every header and `.inc`
that `wddm.c` pulls in.

## The fake WDK headers

The headers declare what the miniport sources use, with the WDK's names and
signatures. They are not a copy of the WDK. Each type was written from the
documented interface and then checked against what the driver compiles.

- **Layouts that cross the driver boundary.** These match the WDK where the
  driver's own `C_ASSERT`s or wire formats depend on them. For example,
  `DXGK_DRIVERCAPS` keeps the WDK offsets (`HybridDiscrete` at 0x21f, size
  0x250), and `WCHAR` is 16 bits.
- **Compiler flags.** The host build therefore needs `-fshort-wchar`, so that
  `L""` literals and the 432-byte `osvgpu_wddm_source_identity_event` match
  the driver build. It also needs `-fms-extensions`. `ntifs.h` refuses to
  compile under `_WIN32`/`_MSC_VER`, so a Windows include path can never
  pick it up.
- **Annotations and SEH.** SAL annotations and calling conventions expand to
  nothing. `__try` becomes `if (1)` and `__except(e)` becomes
  `else if (0 && (e))`, so an exception filter compiles but never runs. The
  fake raises no structured exceptions.
- **Kernel objects.** `KEVENT`, `KMUTEX`, `FAST_MUTEX`, `KDPC`, `MDL` and the
  timers have fields the fake uses, such as `fake_type`, `fake_pfns` and
  `queued`. Driver code treats them as opaque, as it does in the WDK.
- **Gaps.** A miniport source that uses something the headers lack fails to
  compile. Add the WDK declaration under its WDK name. Do not add a
  driver-specific shortcut.

## The fake kernel model

Everything runs on one host thread. The fake never runs driver code
concurrently, and it runs deferred work only when a test asks for it.

| Area | Model |
| --- | --- |
| Clock | 100 ns ticks starting at 0, with the performance counter at 10 MHz. Time advances only when the driver stalls (`KeStallExecutionProcessor`), sleeps (`KeDelayExecutionThread`), waits with a timeout that cannot be satisfied, or the test calls `fake_clock_advance_100ns`. The driver's RPC timeouts (3.125 s) therefore elapse in microseconds of real time. |
| IRQL and locks | The fake tracks the current IRQL. Spin locks raise to DISPATCH_LEVEL and fast mutexes to APC_LEVEL. Acquiring a lock twice, releasing one that is not held, waiting at raised IRQL, and acquiring at the wrong IRQL are each fatal. `fake_locks_held()` counts what is held. |
| Pool | Each block has a header and sits on a list. Freeing an unknown block or freeing twice is fatal, and `fake_pool_live()` counts live blocks. |
| Physical memory | Guest physical address = host virtual address, and PFN = address >> 12. Contiguous memory and MDL pages are page-aligned host allocations, and each has its own live counter. `MmMapIoSpace` returns the address unchanged. |
| Events, threads | `PsCreateSystemThread` records the thread without starting it. A wait on a thread object runs that thread to completion, and `PsTerminateSystemThread` returns to the wait via `longjmp`. Waiting on an unsignalled event with no timeout is fatal, because nothing else can ever signal it. |
| DPCs, timers, work items | Each is queued. `fake_run_dpcs()`, `fake_fire_timers()` (whatever is due on the fake clock) and `fake_run_work_items()` run them at the IRQL the kernel would use. |
| Registry | One key namespace with values looked up by name. A test reads them with `fake_registry_value()` and seeds them with `fake_registry_seed()`. The driver's trace values (`RpcFailureTrace`, `CreateAllocation*Trace`, ...) land here. |
| RM transport | The host side of the vGPU RPC channel, at register level. `fake_rm_attach()` allocates BAR0 and the send, receive and message pages. When the driver rings the doorbell at BAR0 0x8f000 + 0x50, the fake decodes the retained message descriptor from the send page, hands the request to the test's handler, and then writes the reply the way the host does: result word, send-ring get, receive-ring put. The constants are written independently of `include/osvgpu`, so a protocol change on the driver side shows up as a failure. |
| DXGK | `fake_dxgkrnl_interface()` fills a `DXGKRNL_INTERFACE` with counting callbacks. `DxgkInitialize` records the DDI table. `DxgkCbSynchronizeExecution` runs the routine at device IRQL. `DxgkCbQueryVidPnInterface` returns `STATUS_NOT_SUPPORTED`; it is the extension point for VidPN tests (PT-38). |

**Fault injection.** `fake_fault_once(kind, n)` fails the nth call of a kind
from now on, once. `fake_fault_always(kind)` fails every call until
`fake_fault_clear`. The kinds are pool, contiguous memory, MDL pages,
`MmMapLockedPagesSpecifyCache`, registry open and set, work item, timer and
system thread. The RM handler injects transport faults per request:

- `FAKE_RM_REPLY` with any RM status;
- `FAKE_RM_NO_REPLY`: the request is consumed but never answered, so the
  driver times out and poisons the channel;
- `FAKE_RM_NOT_CONSUMED`;
- `FAKE_RM_BAD_HEADER`: the reply carries the wrong sequence number;
- `FAKE_RM_NO_RING_POST`: the result is written but the receive ring is never
  posted.

**Misuse is fatal, as a bug check would be.** `fake_fatal()` calls
`fake_fatal_hook`. `ctest.h` points that hook at the current case, so the
case fails with the fake's message.

**Limits.**

- Single-threaded. Races between the DPC, the ISR and submission threads are
  not modelled; interleavings must be driven explicitly by the test.
- No structured exceptions.
- VidPN is not modelled.
- `IoGetDevicePropertyData` finds nothing.
- PCI config space reads return zeros.
- Security checks always pass.
- Mutex waits are nonrecursive. Absolute wait and delay times do not advance
  the fake clock, and delays do not check IRQL.
- Timer callbacks must keep their timer alive until `fake_fire_timers()`
  returns. Use process isolation to clean up MDL and contiguous allocations.
- Fault injection and the RM actions for unconsumed requests, bad headers,
  and missing ring posts are available for later suites to cover.

Each of these is a stub that a later suite can grow, using the same names.

## The result format and the runner

`ctest.h` prints the `rounds-ctest` format of DESIGN §6.4 on stdout:

```
CASE <name> PASS
CASE <name> FAIL <one-line reason>
SUITE <suite> total=<n> passed=<n> failed=<n>
```

- **Isolation.** Each case runs in its own forked process with a timeout
  (120 s by default). A crash, an abort, a fake bug check or a timeout fails
  only that case, and no fake state carries over to the next one. The parent
  enforces the deadline with a monotonic clock and kills the case process
  group on timeout.
- **Output.** The case's own stdout is redirected to stderr, so stdout holds
  only result lines.
- **Exit status.** The binary exits 0 only if every selected case passed.
- **Options.** `--list` lists the cases, `--case NAME` (repeatable) selects
  cases, and `--root DIR` sets where repository paths resolve. The default is
  the current directory, which is `windrivers2` under make.
- **Checks.** `CHECK(expr)` and `CHECKF(expr, fmt, ...)` fail the case with
  the file, line and expression. `ctest_fail(fmt, ...)` fails it with a
  message.

`ctest.h` is written here rather than vendored. A vendored framework
(Unity, greatest, cmocka) would bring its own output format to adapt, and
none of them isolates cases by process. The runner depends only on POSIX.

Every C test binary using `ctest.h` must link `$(CTEST_OBJECT)` and
`$(CTEST_LSAN_FLAGS)`. AddressSanitizer also provides the LeakSanitizer
runtime. `make check-host-test` audits the link recipes. LeakSanitizer needs
ptrace for its per-case check. If ptrace is unavailable, the check fails
and the case reports exit status 23. `LSAN_OPTIONS=detect_leaks=0` silently
disables leak checking.

The passing `c_test_ctest_runner` suite runs the deadline and cleanup probes
under `make test-c`. It captures the inner results and checks the timeout,
signal, and descendant exit status. A descendant that leaves the case's
process group (for example via `setsid` or `setpgid`) escapes the cleanup kill.

The fence suite keeps the legacy scenario names and uses the full miniport
with threaded synchronization callbacks and a deterministic timer and clock.
The fixture substitutes successor hardware publication and observes snapshot
requests at their call boundaries, as the legacy scenarios do.

The same-boot suite builds the full miniport with arm C enabled. It keeps
the legacy script's single case and uses a stable synthetic PFN pool and RM
ring peer across successive adapter starts. Registry operations and locks use
the fake WDK. At raised IRQL the actual miniport refuses adoption without a
registry trace write, so the C case checks the returned refusal reason, preservation of the
record, and the absence of a write. It runs with ASan and UBSan and checks
registry handle balance and lock ordering.

## Adding a suite

1. Write `tests/host/test_<area>.c`. Include the driver source it tests, then
   `fakewdk.h` and `ctest.h`. Name each case after the Python test or
   section it carries over (`test_xxx`), and end with `ctest_main()`.
2. Add `mk/host-tests/NNN-c_test_<area>.mk`. Use a number after 330 so that
   `FAKE_WDK_CFLAGS` is defined. Add a compile rule using
   `$(fake-wdk-compile)`, link the object with `$(FAKE_WDK_OBJECTS)`, make the
   binary a prerequisite of `test:`, and register it with `HOST_TEST_CASES`
   and `host-test-<case>`. Also make it a prerequisite of `test-c:` and
   register it with `C_HOST_TEST_CASES`.
3. Run `make check-host-test`, `make test-c` and `make test`. The C-only
   target prints `SUITES <n>` before running the registered binaries in order.

## test_wddm_resource_handles: case mapping

`tests/test_wddm_resource_handles.py` is a script. It has no unittest cases,
so it counts as one case named after its file. Each C case carries over one
section of it, with the same assertions, against the real RPC path instead
of a stubbed `rpc_exchange`. The C cases each start with a fresh adapter. Python
reuses one adapter, so its live-allocation limit section starts with a
nonzero cursor. The C churn and reuse cases still exercise cursor wrap.
The C header scan checks each definition, while Python deduplicates by name.

| C case | Python section |
| --- | --- |
| `test_fixed_handles_asserted` | `fixed` dict: every `0xc1d3xxxx`/`0xc1d9xxxx` define in `include/osvgpu/*.h` is distinct and has an `OSVGPU_ASSERT_FIXED_HANDLE(name);` line in `wddm.c` |
| `test_no_bare_fixed_handles` | the `bare` loop: once comments are removed, `wddm.c` and `src/kmd/osvgpu_wddm_*` name no handle of the two families except their bases |
| `test_churn_past_handle_space` | "Churn": a kept allocation plus 200000 allocate/free cycles, with rising serials, no reuse of the kept handle, the suffix cleared on free, 200001 MAPPED and 200001 FREE address records, the last FREE at the kept address, and nothing held or live afterwards |
| `test_limit_on_live_allocations` | "The limit is on live allocations": exhaustion returns `STATUS_INSUFFICIENT_RESOURCES` without an RPC, and freeing `all[1000]` lets its suffix be reused |
| `test_refused_allocation_step_holds_nothing` | "A host that refuses any allocation step": memory, virtual and map refusals |
| `test_refused_free_keeps_suffix` | "A refused free keeps the suffix" |
| `test_uncertain_reply_poisons_channel` | "An uncertain reply poisons the channel". The host here never answers, so the driver's own timeout poisons the channel and writes `RpcFailureTrace`; the Python fixture's mock sets the flag itself |

In both suites, the fake host holds every fixed handle as live for the whole
run and fails as soon as the driver issues a handle it still holds. The C
suite reads the fixed handles from the headers when it runs. In the Python
suite, the GPU address events are counted by a macro that replaces
`osvgpu_wddm_va_event`. The C suite runs the real `osvgpu_wddm_va_event` and
reads `adapter->va_history`.

## RPC failure and adapter capability bits

The adapter-bits suite scans the driver ABI header at runtime, as the Python
script does. It checks single-bit masks, uniqueness within each of the three
words, a full primary word and the fixed copy and compute assignments.

The RPC suite uses the real miniport and wire encoder with capture enabled
to exercise the capture receipt. Its host supplies replies through the fake
RM ring. Registry checks sample the actual value and its write count by name.
The fake delay hook can simulate a failed bootstrap sleep or complete a copy
at a deterministic poll. A per-address physical translation override drives
the descriptor failure without making the message page unreadable.

| C case | Python section |
| --- | --- |
| `test_escape_mutex_release` | `releases` source scan: only the unlock helper releases the mutex |
| `check_capture_reply` | Refused, missing, malformed and unacknowledged replies, and thread isolation |
| `test_success_refusal_unmapped` | Main's success, host refusal and unmapped BAR paths |
| `test_poisoned_once` | All seven exchange failures and the different start attempt |
| `test_token_refusal` | Copy-channel token step with 0, 256 and 24 |
| `check_guest_info` | Bootstrap publication latch and failure steps |
| `check_dynamic_map` | Dynamic map success, refusal and poisoning |
| `check_alias_free` | Alias cleanup after a refused map, including a failed free |
| `check_copy` | Copy completion and timeout poisoning |
| `check_under_escape_mutex` | Deferred records, preserved snapshots, and raised-IRQL release |

The real transport requires send put/get to match before validating their
alignment, so the invalid send-ring fixture supplies matching misaligned
indices. A misaligned receive index reaches the real acknowledgement failure.
The full alias-free exchange writes its own trace on transport failure. To
observe the valid token at stage 7, the suite fails the next contiguous
allocation. These inputs let the suite check the same driver decisions with
the complete driver functions linked.

The debug snapshot port exercises the complete miniport callback and packet
packer. The case checks the little-endian v1–v3 wire layouts that the legacy
reader consumed, including the exact size cutoffs, untouched bytes beyond the
requested buffer, and the difference between fence zero and an unobserved
completion. The legacy Python suite separately runs its Python reader.

The DDI-table port checks the actual Render and Present pointers captured by
the fake kernel at registration. It compiles the miniport twice with shared-map
tracing forced off and on. Host-only compiler instrumentation checks the order
of DMA tracking and the inner callbacks for both variants. A source check also
rejects redundant slot assignments that leave the registered pointer unchanged.

### Lifecycle, release and delivery

The lifecycle script maps to eleven C cases in `case-map.toml`. The four
StopDevice private-backing cases are C-only because the Python fixture stubs
backing teardown. The C fixture
uses the miniport's actual Add/Start/Stop/Remove callbacks, fake WDK allocation
and timer faults, and the fake RM host. At the doorbell it reads the ring PFNs
the guest published. Its host build substitutes the hardware-only object,
channel and copy setup calls inside StartDevice, matching the legacy fixture.
The refused POST callback checks that admission was open when POST started.

The release and delivery binaries keep the nine and seventeen corresponding
unittest method names. They use the actual Make recipes and package tool APIs.
The release binary calls the legacy production functions through an argv
adapter and compares captured Make arguments, stamps, and records in C. The
delivery binary runs the legacy guest CLI with a PATH containing only its
local QGA/SSH stand-in. The stand-in records requests and supplies responses;
no guest is contacted. The signed package and selector are fixtures.
These two C harnesses still need the packaging and guest implementations
available until the replacement tools are wired in during cutover.

Set `TMPDIR` to an absolute, private workspace directory. Each package suite
creates a `<suite>.XXXXXX` directory there for case fixtures and captured
child output. After all selected cases pass, the suite removes the directory.
On a usage error, it removes an empty directory. If a failure leaves captured
data, the suite keeps the directory and prints its path to stderr. Each command
runs inside the existing C case deadline. Fixture builds use explicit local
output paths.

## test_wddm_allocation_formats

The script-level case maps to six runner cases. The port compiles the full
miniport against the fake WDK for allocation backing, descriptor admission
and the legacy feature matrix. Admission checks stop just before MDL allocation.
Section-backed and ordinary allocations run through the actual backing
and residency-flag paths with a responding fake RM host. The extra GPU-MMU
residency check compiles the production flag assignments with GPU-MMU enabled.

The paging fixture tracks PFN locks during the production map and unmap
callbacks, including refused free and uncertain registration. The synthetic and
hash-verified triangle PROGRAM cases share the legacy storage model and check
the real miniport's admission verdict and the public UMD geometry gate.

### Shader compiler checks

Use a private run directory for `BUILD`, `TMPDIR` and `WINEPREFIX`. The
shader suites run on the CPU and use the same test case runner as the host
tests. The case mapping and recording origin are in
[the shader fixture notes](../../../tools/rounds/tests/fixtures/pt39-shader/README.md).

The host targets are `test_shader_frontend`, `test_compiler_bridge` and
`test_shader_capture_replay`. Set `SHADER_COMPILER_HOST_TESTS=1` to include
all three in `test-c` and `test` on a provisioned machine. Set the applicable
environment variables before running make.

| Variable | Input |
| --- | --- |
| `SHADER_VKD3D` | Host vkd3d-compiler with HLSL and SPIR-V support |
| `SHADER_SPIRV_VAL` | Optional SPIR-V validator path. Defaults to `spirv-val` |
| `SHADER_NAK_PROBE` | Optional host native probe for the two native frontend cases |
| `SHADER_HOST_LIBRARY` | Host SM89 shader compiler shared library |
| `SHADER_NATIVE_FIXTURES` | Optional override for the recorded `colour.{vs,ps}.{dxbc,code,sph}` native probe baselines |
| `SHADER_VKD3D_LIBRARY` | Host vkd3d-shader shared library for DXBC serialization |

The Windows targets are `test_sm5_texture_compiler` and
`test_texture_compiler_parity`. Pass `WINDOWS_TEST_RUNNER=/path/to/wine`
explicitly on the make command line, and export the private `WINEPREFIX`
before make. The probe is cross-built by the target. Set
`SHADER_WINDOWS_LIBRARY` to the Windows compiler DLL staged beside its
runtime DLLs. Set `SHADER_FXC` for the SM5 suite and optionally
`SHADER_BASELINE_LIBRARY` to a compiler DLL with SampleLevel support from
before SampleGrad landed. The Windows comparison suite also uses
`SHADER_VKD3D` and `SHADER_HOST_LIBRARY`.
