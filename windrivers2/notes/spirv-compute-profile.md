# SM89 compute resource profile ABI 1

Use the optional compiler export `osvgpu_compiler_compile_spirv_compute_profile`
(ordinal 11). Zero the result, initialize its size and profile ABI, then
initialize `native.program.size` and `native.program.abi` as for other
compiler exports. Free the returned program with `osvgpu_compiler_free`.
The code begins at instruction zero with no graphics SPH. The program
reports its byte size and GPR budget. `native.local_size` is the fixed
workgroup size. The legacy single-store fields in `native` are unused.

CB0 contains one little-endian 64-bit address at byte `8 * slot` for
each used storage binding. Each address points to the start of the
descriptor window. If `reads_num_workgroups` is set, three little-endian
32-bit dispatch group counts start at CB0 byte 128. Use base group zero.
Slots 1–13 use the existing uniform and push constant representation.
Bind each at its logical origin and cover the conservative read extent.
Push slots refer to an immutable snapshot of push constants at dispatch.

Each storage access records a slot, access direction, byte offset, width
and stride. A zero stride is a fixed half-open interval starting at the
offset. A nonzero stride describes the indexed term in the address and
sets the dynamic-address flag. It does not supply an index bound. The
records describe SPIR-V accesses conservatively. Optimizations can drop
reads or split or combine native instructions. Unsupported SPIR-V ops
and invalid types or layouts are compile errors.

## Compiler scope

A module contains one straight-line compute entry with a literal LocalSize.
SPIR-V 1.0 supports Uniform with BufferBlock and SPIR-V 1.3 also supports
StorageBuffer with Block. Storage block members are 32-bit float or
integer scalars and vectors, with an optional trailing runtime array of
one of these types. Array indexing can use a constant or a computed
scalar integer. Vector components and structure fields use constant
indices. Uniform and push blocks use static addressing. The export
supports GlobalInvocationId, LocalInvocationId, WorkgroupId and
NumWorkgroups. It rejects, among other constructs, atomics, memory
operands, barriers, shared memory, pointer arithmetic instructions,
fixed-size arrays, structured control flow and specialization constants.

## Kernel admission requirements

Treat all user-mode code and metadata as untrusted. A structural admission
implementation must validate a kernel-owned immutable copy of the entire
executable and decode every 16-byte SM89 instruction. Require an explicit
opcode, operand, modifier, predicate, and control-field allow-list and
prove bounded execution with a valid terminal exit. Derive the register
budget and all memory operations independently. Reject unsupported
address spaces, indirect control flow, barriers, and local, shared or
call-stack use. Validate the QMD workgroup geometry, dispatch dimensions,
GPR encoding, code size and entry point against the admitted program and
device limits using checked arithmetic.

Track address provenance through native register writes and arithmetic.
Require each global memory instruction to derive its address from a
kernel-populated CB0 descriptor slot and prove its entire byte interval
inside that slot. Check CBUF reads against the corresponding kernel-owned
binding. Cross-check the decoded intervals and permissions with the
reported metadata. Reject dynamic addresses until a native proof or a
validated bounds-check sequence establishes coverage for every invocation.
Apply the same rule if native decoding discovers a dynamic address absent
from the metadata flags.

Resolve every descriptor against the dispatch's layout and live, resident,
permitted mappings. Validate window size, GPU address width, alignment,
arithmetic overflow, read/write permissions, writable overlap with private
pages or executable storage, and allocation lifetime through retirement.
Populate control buffers and the QMD from validated state and prevent
concurrent mutation of executable bytes, GPU mappings, or control data.
The existing exact-image gate remains the launch authority until those
checks are implemented and qualified.
