# Offline SM89 physical store compilation

The physical store compiler entry point is separate from the descriptor-backed
compute entry point. It accepts a bounded SPIR-V 1.3 profile with a 64-bit
runtime address at push-constant offset zero and a single aligned 32-bit store.
The backend loads the little-endian address from CB0 bytes 0–7. The caller
must provide a live writable GPU mapping and bind those bytes before hardware
execution. Existing typed compute dispatch has no path to this entry point.

The compiler test checks rejection without code ownership, deterministic legacy
compatibility, nonzero physical code, and changed code when the store value
changes. The test executes the compiler offline. It does not dispatch the code.
Vulkan pipeline/dispatch integration and native GPU qualification remain open.
