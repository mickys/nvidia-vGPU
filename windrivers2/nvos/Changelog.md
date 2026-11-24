# Changelog

## 2026-11-24

- Integrated C6 BGRX rectangle fill format correction in `343a9cd` (`130b341aa425d722d8aaa5f19390334d5de3429f55aa4fd579199b48b399f6d5`). Current-head KMD/UMD build, packet, C6 callback, exported D3D9 DDI, and UMD draw/readback fixtures passed offline. Native pixels remain unverified.

- Integrated signed OpenGL normal dispatch and affine conversion in `2fc9baf`. Direct `DrvSetContext` Wine replay passed exact rounded-float state and display-list checks for `glNormal3b/bv/i/iv/s/sv`. Updated six OpenGL catalog rows to Offline pass. Public WGL and native rendered pixels remain unqualified.
