# G04 .250 constant buffers pass GPU validation

Signed 2026.11.17.250 installed as oem248.inf and enabled with Code0 after
a clean target-only worker restart. The preserved disk remained inode9831773,
size43719524352 before start. No other guest/mdev or shared service changed.

Original clear PID4368 exited0: all32frames/64clears matched all2048pixels.
Original raster PID4464 exited0: unchanged16cases, failures0 including interior
solid480red and wire110red. Original CB PID5828 exited0: six cases with every
2048pixel exact: VSb3/PSb1 boundred, PSupdategreen, unboundPSzero, VSupdate
moving geometry fully offscreen, unboundVSzero restoring geometry, and rebound
VS/PSred. Code/SPHs from Windows compiler CPU probes match Linux output.

The compiler preserves D3D CB slots, lowers UBO dereferences to native LDC,
and reports stage usage masks. UMD retains validated bindings and supplies a
real cached64KiB zero allocation for missing slots. KMD validates allocation
indices/ranges before binding native CB selectors; unused slots are unbound.
CPU tests cover ABI, invalid masks, allocation/ref ownership and encoding.

Post-test: .250/Code0, native draw2560bytes, validation status/reason0, queue0,
RPCpoison0, pendingpreempt0. Original PID/status/output and staging manifest
are local in notes/evidence/wddm-20261117/g04-250. .249 package is preserved.

This proves the tested fixed-size VS/PS CB reads, default-buffer updates and
nullbindings. It does not establish texture sampling, indexed/instanced draws,
blend/depth support, visible presentation or full lifetime/TDR recovery.
