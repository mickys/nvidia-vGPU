# Texture rendering implementation path

DWM's .250 compiler error identifies sampler s0 and SRV t0 as required.
.251 fixes double-free on this unsupported frontend path. .252 currently adds
SO state restoration while texture rendering remains the next major pipeline
implementation. Successful shader creation alone must not imply supported draw.

Implement compiler ABI metadata for per-stage SRV/sampler usage, with explicit
vkd3d register mappings across CB/SRV/sampler descriptor types. Lower NIR texture
and sampler dereferences to actual combined handles. NAK lower_tex accepts
texture_handle and sampler_handle, combining image bits0..19 and sampler
bits20..31 (vendor/windrivers2-mesa/src/nouveau/compiler/nak_nir_lower_tex.c).
Preserve D3D slots; reject unsupported dimensions/arrays until implemented.

Retain SRV/sampler objects and per-stage bindings, clear destroyed references,
and implement correct null/default semantics. Kernel must resolve source
allocation indices and build descriptors from validated dimensions/format/pitch,
never accept arbitrary descriptor GPU addresses from UMD. Keep descriptor memory
resident through GPU completion and avoid overwriting in-flight descriptors.
C997 pools: sampler0x155c..1564, texture header0x1574..157c. Pitch descriptors
are documented by vendor/open-gpu-doc/classes/3d/clc997tex.h: address bits5..48,
pitch bits5..21, width/height minusone. Validate all bitfield ranges and bounds.

GPU proof: small nonuniform RGBA texture sampled over a target with exact
staging verification, point/linear filtering, clamp/wrap, nonzero t/s slots,
updates, null bindings, rebinding and destruction. Preserve existing clear,
raster and CB regressions. Then validate actual DWM presentation visibly.
No vendor tree edits or runtime texture support claimed by this plan.
