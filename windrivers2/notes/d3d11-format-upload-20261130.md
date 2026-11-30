# sRGB and typeless RGBA8 and BGRA8 uploads on a guest (card #180, 2026-11-30)

Native pass for #132. Signed trial 2026.11.30.6306 (`main` at `039b28c1`,
default switches), slot c03, `tests/test_d3d11_format_upload.cpp`
(`make d3d11-format-upload-test`), run once as the signed-in user with `--warp`
(WARP, feature level 11_0) and once on our adapter (10_1).

For `R8G8B8A8_UNORM_SRGB`, `R8G8B8A8_TYPELESS` (sRGB view),
`B8G8R8A8_UNORM_SRGB`, `B8G8R8A8_TYPELESS` (UNORM view) and an
`R8G8B8A8_UNORM` control, each as a 256x128 default-usage texture bound to
sample and then to sample and render to: draws that sample the texture are
queued and flushed, a 99x70 rectangle at (41, 23) is updated from a wider
source right after, and a staging copy is read back.

## Result: all correct on both adapters

40 checks, none failed, on our adapter and on WARP. For each of the ten
textures every one of the 131072 bytes matched (the rectangle new, the rest the
initial data), a draw queued before the update returned the old texel and one
queued after it the new texel (sRGB views decoded within one step), and the
device was still there. After the runs: Code 0, no minidump, no `MEMORY.DMP`,
no bugcheck 1001, no display 4101, no application fault. The host's kernel
journal for the run (17:24:30 to 17:28:30, 72 kernel lines) had no `NVRM: Xid`
line; the same search over 16:25 to 16:26 finds that day's Xid 31. A `dmesg`
count was also taken but proves nothing: the kernel ring buffer had been
overwritten earlier that day.

## Whether the update waited: shown for three of the ten textures

The test times the update beside the queued draws; this is recorded, not
judged. On our adapter the load was sized once, at the start. In the first three
cases (RGBA8 control with both bindings, and `R8G8B8A8_UNORM_SRGB` to sample)
the queued work took 44 to 74 ms and the update returned in 3.8 to 4.8 ms, so
it did not wait. In the other seven the same load finished in 7.4 to 9.4 ms,
beside update calls of 3.2 to 5.8 ms, too short to tell. Why the load got
shorter was not examined. So this run does not show natively that the typeless
and BGRA8 cases avoided a lock; the offline `test_umd_upload_ring` does check
that. For those seven nothing shows that the draws were still running when the
update was made either, so their old and new texel checks do not prove ordering
against work in flight. WARP waited in all ten.
