# Compiler failure cleanup .251

Observed .250 DWM natural dump7580 (1754599bytes) records c0000374 at
ntdll heap free during osvgpu_compiler_compile+0x257. Compiler frame returns
FAILED(-3), with SPIR-V code pointer/size still populated. Error text reports
missing sampler(type3) and SRV(type0) bindings for register0. Dump-only CDB
processes exited0. Original DXBC heap was absent from this minidump; attempted
.writemem is incomplete and must not be used as a shader fixture.

REA symbol-scoped GNU disassembly of the exact signed .250 compiler maps
+0x257 to return from vkd3d_shader_free_shader_code(&spirv). Evidence
 ev_6c8230da94615cc968a8bf6e0cba86950586108eb0094abd86d5350c7e348338
artifact SHA256062302e898fed20122be37190a2cb6411da29a2b60e1526ff9785d9477d546a8.
Source mapping compiler.c:177 and vendor spirv.c:10808 show failed generated
SPIR-V freed without clearing the output pointer. Source is read-only; no
vendor patch. This supports a double-free diagnosis, rather than GPU corruption.

Authored sampled.hlsl reproduces abort134/free():double free in the Linux
bridge before the fix. compiler.c now tracks DXBC/SPIR-V ownership only after
successful API return. Sixteen repeated frontend failures pass after rebuilding;
existing successful shader/native byte and CB mask checks remain unchanged.
Windows compiler rebuilt and native Windows probe in Wine also passes repeated
frontend-failure cleanup with no output. .251 is being packaged; native G04
CPU verification/install/compositor follow-up are pending.

The capture temporarily configured one natural WER dump and restored the
per-DWM key absent, removed its folder grant, and did not restart DWM. Evidence
is local in notes/evidence/wddm-20261117/g04-250. No REA binary session opened.
