# Shader compiler migration fixtures

Recorded from base `81fa74ca14cda20bdd70c6522ca5c2a6bad0edc1`. Run legacy
Python with `python3 -I -B` from a private checkout. The fixture directory
contains no guest captures.

- `frontend-check.json` is the output of `check_shader_frontend.py --compiler
  <host-vkd3d-compiler>`. Its source is `tests/shaders/colour.hlsl`.
- `colour.trace` transcribes the SHDR, ISGN and OSGN sections from the two
  DXBC files produced by that run into the UMD's ShaderCapture record format.
  PIDs and guest results are synthetic.
- `colour-captures.json` is the output of the unchanged legacy
  `replay_shader_capture.py` module's `captures()` function for that trace.
  `capture-{0,1}.{dxbc,code,sph,tokens,json}` are the corresponding artifacts
  from its full CPU replay. `opt-ins.trace` transcribes the vertex ID and typed
  float buffer shaders in the same format. Its four JSON files are the legacy
  replay summaries for the four combinations of CLI opt-ins.
  The legacy recorder also produced `opt-ins-vertex.{code,sph}` (shader 0
  with `--zero-based-vertex-id`) and `opt-ins-buffer.{code,sph}` (shader 1
  with `--buffer-loads`). Recording with both flags gave the same native
  bytes for each shader.
- `frontend-native-check.json` and `colour.{vs,ps}.{dxbc,code,sph}` are the
  manifest and baselines from the legacy frontend run with `--nak-probe`.
  `bridge-check.json` is the legacy compiler bridge report.
- `sm5-reference.sha256` records legacy DXBC, native code and SPH output
  from the run with the previous DLL. The HLSL compiler was Microsoft
  D3DCompile via the existing `hlsl_to_dxbc` implementation, invoked through
  an FXC-argument adapter.
- `windows-parity-reference.sha256` records the legacy bridge inputs and
  host outputs consumed by the legacy Windows parity run.

## Case mapping

| Legacy input or check | C case |
| --- | --- |
| Frontend colour VS and PS, stage and token count, SPIR-V validation | `colour_vs`, `colour_ps` in `test_shader_frontend` |
| Optional native target, stage, alignment, code and header sizes | `colour_vs_native`, `colour_ps_native` |
| Bridge colour baseline, busy output, release, resource opt-in, older ABIs and invalid framing | `colour_vs`, `colour_ps` in `test_compiler_bridge` |
| Noperspective centroid PS 4.0 and 4.1 | `centroid_ps_4_0`, `centroid_ps_4_1` |
| Flag refusal, opt-in and CB masks, including cleanup and nonzero slots | `constant`, `constant_slot`, `cbuf_draw_vs`, `cbuf_draw_ps` |
| Repeated sampled frontend failure and release | `frontend_failure_cleanup_repeated` |
| Texture slot masks, probe vertex success and repeated ownership | `textured_draw_ps`, `textured_draw_vs` in `test_compiler_bridge` |
| Default rejection and zero-based draw ID opt-in | `vertex_id`, `instance_id` |
| Typed float and unsigned buffer opt-in, SRV and buffer masks | `buffer_load`, `buffer_load_uint` |
| Fragment discard helper and scalar depth output | `clip`, `depth` |
| SM4/SM5 implicit sample code and SPH parity, disabled opt-in, optional previous DLL comparison | `implicit_sample` |
| Explicit LOD encodings and handles, optional previous DLL comparison, disabled opt-in for input LOD | `ps_lod_constant`, `ps_lod_input`, `ps_lod_temp`, `ps_lod_zero` |
| Unsupported FXC operations | `ps_lod_offset`, `ps_lod_array`, `ps_bias`, `ps_load`, `ps_cmp`, `ps_grad_offset`, `ps_grad_array` |
| TXD operand order and handles, optional previous DLL rejection, disabled opt-in for input gradients | `ps_grad`, `ps_grad_input`, `ps_grad_mixed`, `ps_grad_mixed_reverse` |
| Malformed extended SAMPLE, LOD and TXD operands | The 18 `sample-*`, `lod-*`, and `grad-*` cases keep the exact legacy names |
| Windows/host code and SPH equality, unbound vertex ID refusal | `textured_draw_ps`, `textured_draw_vs`, `vertex_id_rejection` in `test_texture_compiler_parity` |
| Capture completeness, PID pairing, bounded fields, framing and identity deduplication | `incomplete_and_deduplicated` |
| DXBC signatures, tokens and unknown system values | `serialize_dxbc` |
| Colour CPU replay and native output bytes | `replay_colour` |
| Replay opt-in status and native code and SPH bytes on success | `replay_default`, `replay_zero_based_vertex_id`, `replay_buffer_loads`, `replay_both_opt_ins` |
