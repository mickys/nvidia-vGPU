pub const PROGRAMS: &str = "
make dash sh bash basename cat cmp cp cut dirname env getopt grep mkdir mv realpath rm sed sha1sum sha256sum
sort tail tee timeout tr wc test printf true false clang clang++ lld-link llvm-readobj gcc g++ cc as ld spirv-as spirv-val
x86_64-w64-mingw32-gcc x86_64-w64-mingw32-g++ x86_64-w64-mingw32-gcc-posix
x86_64-w64-mingw32-g++-posix x86_64-w64-mingw32-ar x86_64-w64-mingw32-as x86_64-w64-mingw32-dlltool x86_64-w64-mingw32-ld
x86_64-w64-mingw32-ld.bfd x86_64-w64-mingw32-objdump x86_64-w64-mingw32-strip
x86_64-w64-mingw32-windres i686-w64-mingw32-gcc i686-w64-mingw32-g++
i686-w64-mingw32-gcc-posix i686-w64-mingw32-g++-posix i686-w64-mingw32-as
i686-w64-mingw32-ld i686-w64-mingw32-ld.bfd i686-w64-mingw32-objdump
i686-w64-mingw32-strip i686-w64-mingw32-windres openssl osslsigncode genisoimage
isoinfo isovfy python3 ccache wine wineserver wineboot wine-stable wine64-stable wineserver-stable bwrap
git flock df du nice find head ls chmod stat uniq awk Xvfb xkbcomp
";

pub const SYSTEM_ROOTS: &[&str] = &[
    "/usr/lib/gcc/x86_64-w64-mingw32/16-posix",
    "/usr/lib/gcc/i686-w64-mingw32/16-posix",
    "/usr/x86_64-w64-mingw32",
    "/usr/i686-w64-mingw32",
    "/usr/share/mingw-w64",
    "/usr/lib/llvm-21/lib/clang",
    "/usr/lib/python3.14",
    "/usr/include",
    "/usr/libexec/gcc/x86_64-linux-gnu/16",
    "/usr/lib/gcc/x86_64-linux-gnu/16",
    "/usr/lib/linux",
    "/usr/lib/git-core",
    "/usr/share/xkeyboard-config-2",
    "/usr/lib/x86_64-linux-gnu/gconv",
    "/usr/lib/x86_64-linux-gnu/ossl-modules",
    "/usr/lib/x86_64-linux-gnu/wine",
    "/usr/share/wine",
    "/usr/lib/python3/dist-packages/_distutils_hack",
];

pub const SYSTEM_FILES: &[&str] = &[
    "/usr/lib/wine/wine-prefix",
    "/usr/lib/wine/wine64",
    "/usr/lib/wine/wineserver64",
    "/usr/share/doc/gcc-mingw-w64-base/copyright",
    "/usr/share/doc/mingw-w64-x86-64-dev/copyright",
    "/usr/share/vulkan/registry/vk.xml",
    "/etc/ssl/openssl.cnf",
    "/etc/ssl/certs/ca-certificates.crt",
    "/usr/lib/locale/locale-archive",
    "/usr/share/zoneinfo/Etc/UTC",
    "/usr/lib/python3/dist-packages/distutils-precedence.pth",
    "/usr/lib/x86_64-linux-gnu/crt1.o",
    "/usr/lib/x86_64-linux-gnu/crti.o",
    "/usr/lib/x86_64-linux-gnu/crtn.o",
    "/usr/lib/x86_64-linux-gnu/Scrt1.o",
    "/usr/lib/x86_64-linux-gnu/libc_nonshared.a",
    "/usr/lib/x86_64-linux-gnu/libc.so",
    "/usr/lib/x86_64-linux-gnu/libm.so",
    "/usr/lib/x86_64-linux-gnu/libmvec.so",
    "/usr/lib/x86_64-linux-gnu/libpthread.a",
    "/usr/lib/x86_64-linux-gnu/liblsan.so.0",
    "/usr/lib/x86_64-linux-gnu/libasan.so.8",
    "/usr/lib/x86_64-linux-gnu/libubsan.so.1",
];

pub const HOST: &[&str] = &["/etc/ld.so.cache", "/etc/passwd", "/etc/group", "/etc/nsswitch.conf"];

pub const DIRECTORIES: &[&str] = &[
    "sdk/shared",
    "sdk/um",
    "wdk/shared",
    "wdk/um",
    "wdk/km",
    "wdk/km-lib-x64",
    "shader-compiler/build/mesa-source/licenses",
];

pub const D3DCOMPILER: (&str, &str) = (
    "d3dcompiler/d3dcompiler_47.dll",
    "9489124759292316d11eae5ffb67b74bfaf0e1853b968137b047567f31c76232",
);

pub const CATALOG_TOOLS: &[&str] = &[
    "generate-cat-file/gencat.sh",
    "generate-cat-file/generate-cat-file",
    "generate-cat-file/strip-pe-image",
];

pub const SHADER_FILES: &[(&str, &str)] = &[
    (
        "build/mesa-nak-windows/src/nouveau/compiler/osvgpu-shader-compiler.dll",
        "5a9323ede05632b0bb75d2c61bafa34de74fff4e0a765b4d3cc0604594b999e9",
    ),
    (
        "build/mesa-source/docs/license.rst",
        "0d1a0472ecc81830e75c20d59b0ea02841e3db21255e0ebad97ab682c54d6615",
    ),
    (
        "libvkd3d-shader-1.dll",
        "3e47384c307e8b913fbd1f0d3971842b4c5e082b4acca093fcafb47d0ef66e90",
    ),
    (
        "libgcc_s_seh-1.dll",
        "bdbc26d5c3f3585a245dcf2103e58357e51e96788c3595a3baac48b61b5d7514",
    ),
    (
        "libwinpthread-1.dll",
        "6149ed2d8778bcb937711df21ae244b680b63f2dde34bc4be756866fdf033f41",
    ),
    (
        "build/mesa-source/licenses/Apache-2.0",
        "7e4d3fba250d15e9e0afa380d4b611828fa2560cc8fdebe95bcf2f01a487de12",
    ),
    (
        "build/mesa-source/licenses/BSL-1.0",
        "9b9fea7520a816107fcac2598b7c0155222f16bc430e989706b22f4367f1df7d",
    ),
    (
        "build/mesa-source/licenses/exceptions/Linux-Syscall-Note",
        "9b4084655174654608fd037e9ddb4feeadfada01cd042e9c17b05aa7105b2b9f",
    ),
    (
        "build/mesa-source/licenses/GPL-1.0-or-later",
        "8ff76f1528e6e4e9400c0f6b1f2d19d4979aaac3bcc44bb707a55389132825c4",
    ),
    (
        "build/mesa-source/licenses/GPL-2.0-only",
        "6667ad4063569cd53b13500550d93fcd3dc11bcf82c5514296af013a0b720ba5",
    ),
    (
        "build/mesa-source/licenses/MIT",
        "323c587d0ccf10e376f8bf9a7f31fb4ca6078105194b42e0b1e0ee2bc9bde71f",
    ),
    (
        "build/mesa-source/licenses/SGI-B-2.0",
        "686bf035a1fd22076416fd3b90370ac67771e884bf57f55693d51f8ce7c710a7",
    ),
    (
        "vkd3d/COPYING",
        "1f69abfaeee0131bba28ad72d87683a223743d8c9ee1da113fde10cb082f3c91",
    ),
    (
        "vkd3d/LICENSE",
        "dc626520dcd53a22f727af3ee42c770e56c97a64fe3adb063799d8ab032fe551",
    ),
    (
        "vkd3d/AUTHORS",
        "0ce4d5c704e7c3261735a39e6ce8879cc4806c97953e5de61d99b48180b29243",
    ),
];

pub(super) const CUDA_FIXTURE: &[(&str, &str)] = &[
    (
        "nvcuda64.dll",
        "6ef37da6ee0adcc234cfa948b6d969cf36a991ba5feb1b81cd950a9227b701c0",
    ),
    (
        "nvcubins.bin",
        "c1bd37bdb5c40c6cfb7eae43fcf1a99a0a756cc9e216d0cdff769cd846b2b95f",
    ),
    (
        "nvptxjitcompiler64.dll",
        "89edac050fde5024d26b136b481efdaa6df36e3a653502266a9f78b6a85eee1f",
    ),
    (
        "nvvm64.dll",
        "643ee100df9f75eae83999fed542c13cfc5e80687ac7b41620f5e26bddcde85f",
    ),
];

// Additional members of the 539.72 x64 nvumd package fixture.
pub(super) const NVUMD_FIXTURE: &[(&str, &str)] = &[
    (
        "nvopencl64.dll",
        "7be1309180da08420f230dea4e6eaaf5f881a021d79096a4280b6574f1530774",
    ),
    (
        "nvcuvid64.dll",
        "e134ad942f6bb9b25c25066c3244f3f7d996ebc202b05b127ec623da02d7ba76",
    ),
    (
        "nvencodeapi64.dll",
        "37a1ec65f9d16d50ed0d2a0a1f6f3e6164f35ad699a90496256b2100fbf19f53",
    ),
    (
        "nvml.dll",
        "30ca062a1d2e495c49536c8641a2110e2c17b16ce4f33023dd7a049be2bc8e11",
    ),
];
