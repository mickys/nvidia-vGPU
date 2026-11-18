# .250 constant-buffer source integration

The source draw packet is now1768bytes and carries VS/PS usage masks and14
allocation references per stage. Its maximum63references fit the existing
64entry context allocation list. Kernel validation checks buffers, masks,
16byte logical sizes, 256byte hardware alignment,64KiB limits and actual
backing bounds. Used null references cannot become GPU address zero. Unused
packet entries must be zero. Render also requires write tracking on the target.

The C997 encoder emits CB selectors from kernel-owned addresses and binds
stage groups0(VS) and4(PS). It explicitly unbinds unused slots. Resource-free
streams now use632dwords; all28slots bound use744, below the existing768word
command area. Portable tests independently decode addresses above4GiB,
selector sizes and stage/slot mapping, test full64KiB and aligned subranges,
and verify malformed packets leave output untouched.

UMD VS/PS/GS callbacks retain constant-buffer objects with device ownership,
buffer type, bind flags and size checks. ResourceDestroy removes retained
bindings. Draw uses only shader-required VS/PS slots, deduplicates allocation
handles and marks them read-only. The CPU-only Windows test exercises actual
UMD callback construction through the kernel validator and native encoder,
including shared VS/PS resources and rejection of missing bindings.

Host tests, ASan/UBSan, Windows/Wine callback tests and KMD/UMD builds pass.
No .250 driver was packaged or installed. G04 remains on GPU-verified .249.

GPU constant-buffer admission remains off. The source now creates a private
64KiB zero buffer for missing used slots and reuses it across draws. Actual
UMD CPU tests verify allocation, all-zero contents, residency, packet refs,
reuse, cleanup and uncertain-failure caching. The common private-buffer helper
also serves shader images. Uncertain backing lifetime remains a recovery gap.

The Windows compiler DLL was rebuilt and its ABI probe passed in Wine for
resource-free/default and opt-in shaders, b0 and b3 CB fixtures. Native code
and SPHs match Linux output exactly. Native G04 CPU verification and actual
GPU constant-buffer reads, updates and unbound-zero tests remain required
before admitting CB shaders through the UMD. Broader resources, remaining
pipeline modes, visible presentation and complete recovery remain part of
the active driver goal.


## Native compiler and admission validation

The signed CPU payload ran on G04 while .249/Code0 remained installed. Eight
new CPU cases exited 0: normal PS, opt-in resource-free VS/PS, constant b0/b3,
GPU CB fixtures VS b3/PS b1, and default CB rejection. Produced code/SPHs match
Linux bytes. Original default VS produced matching files, but the QGA launch
reply was lost; its PID and exit status are unavailable and it was not replayed.
Evidence: tmp/compiler-250-cbuf-native/recovery-complete.json and per-case PID,
status and native output files. The continuation helper initially failed Python
parsing before any guest action; fixed and syntax-checked before launching.

UMD admission now requests BOUND_CBUFS and rejects out-of-range mask bits.
Windows/Wine CPU test explicitly verifies the invalid-mask rejection/free
path. Host tests and signed .250 package/catalog checks pass. No GPU CB result
has yet been recorded. The six-case native test covers bound red, PS update to
green, unbound PS zero, VS update moving geometry offscreen, unbound VS zero,
and restored bindings/data. Every case compares all 2048 staging pixels.
