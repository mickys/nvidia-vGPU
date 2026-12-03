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

The signed WDDM and WGL catalogues above are reference files. The encoding
test reads only the unsigned catalogues and the recorded generator arguments.

## File-input recording

The default multicall test uses the files in `generate/`. The text inputs
are a CRLF INF, an empty file, and the literal `MZ but no PE` followed by LF.
The DLL was compiled from `int sample(void) { return 7; }` with
`x86_64-w64-mingw32-gcc -x c - -shared -nostdlib -Wl,--entry,0,--no-insert-timestamp -s`,
then signed with the repository test leaf and key using
`osslsigncode sign -time 1796256000 -h sha256`. Its certificate table
exercises the PE stripping path.

Run the following command in a copy of the input directory using the
legacy Windows 10.0.26100.0 kit. Run it again with `-d` and remove the
executable path from the output to obtain `legacy.argv`.

```text
LC_ALL=C bash <kit>/generate-cat-file/gencat.sh \
    -G 56a979b3-f005-41fc-a643-02425473f90d -T 261203000000Z \
    -o osvgpu-wddm.cat.unsigned -h PNP0F13 -O _v100_X64_24H2 -A 2:10.0 \
    D-signed.dll C-not-pe.bin B-empty A-text.inf
```

The GUID uses the DriverVer and output basename above. The legacy script
writes catalogues with identical bytes in two different directories. Its
recorded hash order differs from both invocation order and filename order.
