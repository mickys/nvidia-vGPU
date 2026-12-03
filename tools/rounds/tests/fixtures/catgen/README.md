# Catalogue recordings

The WDDM and WGL vectors use DriverVer `12/03/2026,2026.12.3.20000`,
`SOURCE_DATE_EPOCH=1796256000`, and `LC_ALL=C`. The output basenames are
`osvgpu-wddm.cat.unsigned` and `osvgpu-wgl.cat.unsigned`.

The unsigned outputs were captured from the kit's `gencat.sh` and
`generate-cat-file` in the imported PT-07-1r toolchain
`5a14643222f60a504f930a568b3bbf481a6c1a18195bc39cab0b8dc9807c829d`.
The corresponding `.argv` files record the legacy script's `-d` output
with the executable path removed. They preserve the ordered member
names, SHA-1 hashes and PE markers that the legacy generator received.

To reproduce the recording, build the default trial WDDM and WGL extension
packages with PT-07-1r. From the package directory run:

```text
bash <toolchain>/generate-cat-file/gencat.sh -G <guid> -T 261203000000Z \
    -o <output> -h 'PCI\VEN_10DE&DEV_26B1&SUBSYS_170E10DE' \
    -O _v100_X64_24H2 -A 2:10.0 <members>
```

Use the GUID and member basenames recorded in the corresponding `.argv`
file. Use `-d` on a second invocation to capture the generator input.
The files are the signed package members from the Makefile recipes. WDDM
was recorded directly from PT-07-1r's retained cold package. For WGL, the
two members were the tracked INF and the built ICD signed with the same
test identity and `-time 1796256000`.

The `.cat` files use the repository's test leaf and CA, the Makefile's
catalogue signing titles, and osslsigncode 2.14 with
`sign -time 1796256000 -h sha256`. Compare the complete files with `cmp`.
