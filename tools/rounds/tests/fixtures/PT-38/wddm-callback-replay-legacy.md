# Card #578 legacy WDDM callback replay

Base: 9fe601d743ed880fabcff9a5526d37394ce71f55.

Recorded before editing the driver or removing the scripts. For each of the five
extractors, pass windrivers2/src/kmd/wddm.c as its only argument and hash stdout.
The stop extractor additionally reads osvgpu_wddm_modes.inc beside wddm.c.

```text
a28ea6cb80b42cca588fd257f990e00a91a38ab4c7aec78d96258e31518e65ce  windrivers2/src/kmd/wddm.c
72dbf5da00c2cb7eb314c3e7cb04eb3489c952e84dac879b1e26d127c10eddbb  windrivers2/src/kmd/osvgpu_wddm_modes.inc
c75efe01c910fa8877641cdc3128ded66dd67d722040556bd5f7b408f08339ee  extract_c6_queue.inc
55f49cfd1e30c4c27a914c266b3bb9623e10e3ff68c1cc2be838fc3237722d88  extract_c6_render.inc
43b8a9f45cdc8a97032744b1a8f4302f5d0a616f062c7a8ff1ea69631fbe6016  extract_c6_types.inc
d94e200ef97f8565cf79681b24ac50fb94ac1cfa607df467447bc2f23f2bb9c0  extract_present_callbacks.inc
f59af2a64970bb83e20184c658fdb51291c93f5836fa2e079e0c424753f2ee68  extract_stop_callbacks.inc
```

Built the five fixture executables using the default feature settings and WDK
toolchain 628ca1dba69883292247beffc1c1dd7eb965df544a0d0a001d8a1b70274fcaf5.
The C6 and virtual targets add their own switches in the Makefile. All exited
zero in private Wine. These are hashes of their stdout, including CRLF.

```text
b885d502cb2a6c54ec7d0195328f05e35b26e96a6357f7a7da37c0a34b8d0066  base-stop.log
010c167a239e7fce5e0f16599c86f823621c6a2e6e7bcf2e83d25bdc70f91391  base-present_pitch.log
50f0c81cb633eabe79631a0898a04d1d4f81409f608ed6cd1513c32f7308bd16  base-c6_callbacks.log
3d5eb5678a51d3bd497cf7f7ee4b4333fc934f2abe23c0f1f17dfa8512ca0f13  base-virtual.log
47d4ce9ea7efacbc68b591c96ee6be914ff625b3265bd83ab6159e2c6cd47458  base-virtual_probe.log
```
