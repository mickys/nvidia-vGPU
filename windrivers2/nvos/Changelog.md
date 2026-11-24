# Changelog

## 2026-11-24

- Integrated D3D11 callback table construction in `ac16880` (`4a1138bbe84139f20bb1f69270335048b5ff632b398b1c6aa0a054c5bf396de8`). Enabled shipping UMD and private Wine fixture passed slot, guard, relocation, and device-create checks. Public FL11 admission remains unavailable.

- Integrated OpenGL local viewer lighting state in `844f5ff` (`58d79a7b4b1ffa91a20be35792322c403ccdb4c10270c7287326cadffe0e3cbd`). Integrated ICD, fixture, and private Wine state replay passed. Review approved the source math within the implemented range; numeric pixel output remains unqualified.

- Integrated A8 ColorFill host oracle in `0501a68` (`53572c8ebed23739161c4beb7b2f9eb96bf46987e12be91a2688433b39f48dc3`). Native host build and 32-bit alpha corruption checks passed. This is tooling evidence; driver A8 and guest pixels remain unqualified.

- Integrated OpenGL integer lighting dispatch in `ed28038` (`abf5d732013caf0b906bc49ed4249d19aec47c38e0a80f27d599e619716580be`). Production ICD and private Wine `--lighting` state replay passed for implemented pnames and error controls. Local viewer and native pixels remain unverified.

- Integrated approved OpenGL raster position slots 62–85 in `91ac70f` (`a19bb8d83086fd321cf6c0a5cb10946a09f380dbcb24744b1866c991e8b07430`). Production ICD built on the combined source; approved private Wine state replay covered scalar/vector conversion and display-list capture. Native rendered pixels remain unverified.

- Integrated C6 BGRX rectangle fill format correction in `343a9cd` (`130b341aa425d722d8aaa5f19390334d5de3429f55aa4fd579199b48b399f6d5`). Current-head KMD/UMD build, packet, C6 callback, exported D3D9 DDI, and UMD draw/readback fixtures passed offline. Native pixels remain unverified.

- Integrated signed OpenGL normal dispatch and affine conversion in `2fc9baf`. Direct `DrvSetContext` Wine replay passed exact rounded-float state and display-list checks for `glNormal3b/bv/i/iv/s/sv`. Updated six OpenGL catalog rows to Offline pass. Public WGL and native rendered pixels remain unqualified.
