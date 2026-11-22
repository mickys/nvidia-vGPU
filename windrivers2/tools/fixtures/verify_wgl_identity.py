#!/usr/bin/env python3
"""Check one native WGL fixture receipt against a pinned signed-manifest hash.

The caller must authenticate the manifest and separately establish the native
process exit status. This checks receipt consistency, not loaded image bytes.
"""
import argparse
import re
from pathlib import Path


def verify(log: str, mode: str, expected_hash: str, exit_code: int) -> bool:
    if exit_code != 0 or not re.fullmatch(r"[0-9a-fA-F]{64}", expected_hash):
        return False
    relevant = ("PFD=", "ProcessId=", "Identity", "ICDPath=", "RendererAddressSource=",
                "RendererTrampoline=")
    receipt = [line for line in log.splitlines() if line.startswith(relevant)]
    if len(receipt) < 2:
        return False
    pixel_format, process = receipt[:2]
    birth = re.fullmatch(r"ProcessId=([1-9]\d*) ProcessBirthFiletime=([1-9]\d*)", process)
    pixel_mode = re.fullmatch(r"PFD=[1-9]\d* flags=0x[0-9a-fA-F]+ generic=([01])(?: .*)?",
                              pixel_format)
    if not birth or not pixel_mode:
        return False
    if mode == "generic":
        return pixel_mode[1] == "1" and receipt[2:] == ["IdentityControl=Generic"]
    if mode != "hardware" or pixel_mode[1] != "0":
        return False
    digest = expected_hash.lower()
    renderer = re.escape("OSVGPU hardware ICD (D3D11 triangle)")
    address = r"(?:0x)?[0-9a-fA-F]+"
    required = (
        r"RendererAddressSource=DrvSetContext\.client_dispatch\.glGetString"
        rf" RendererAddress={address} OwnerBase={address}",
        rf"RendererTrampoline={renderer} RendererICD={renderer}",
        rf"ICDPath=.+ ICDSHA256={digest}",
        rf"IdentityBegin=1 InstalledSHA256={digest} LoadedBytes=unproven",
        rf"IdentityContinuity=1 ProcessId={birth[1]} FileVolume=\d+ FileId=[0-9a-f]{{32}}",
        r"IdentityAccepted=1",
    )
    return len(receipt) == len(required) + 2 and all(
        re.fullmatch(pattern, line) for pattern, line in zip(required, receipt[2:]))


def selftest() -> None:
    digest = "a" * 64
    good = ("PFD=1 flags=0x0 generic=0\nProcessId=42 ProcessBirthFiletime=123\n"
            "RendererAddressSource=DrvSetContext.client_dispatch.glGetString RendererAddress=001 OwnerBase=002\n"
            "RendererTrampoline=OSVGPU hardware ICD (D3D11 triangle) "
            "RendererICD=OSVGPU hardware ICD (D3D11 triangle)\n"
            f"ICDPath=C:\\icd.dll ICDSHA256={digest}\n"
            f"IdentityBegin=1 InstalledSHA256={digest} LoadedBytes=unproven\n"
            "IdentityContinuity=1 ProcessId=42 FileVolume=7 FileId=" + "01" * 16 +
            "\nIdentityAccepted=1\n")
    assert verify(good, "hardware", digest, 0)
    for bad in (good.replace("ProcessId=42 FileVolume", "ProcessId=43 FileVolume"),
                good.replace("IdentityContinuity=1", "IdentityContinuity=0"),
                good.replace(digest, "b" * 64), good + "IdentityAccepted=1\n",
                good + "IdentityReject=context-delete\n",
                good + "PFD=2 flags=0x0 generic=1\n",
                good.replace("IdentityContinuity=1", "IdentityAccepted=1\nIdentityContinuity=1")
                    .removesuffix("IdentityAccepted=1\n")):
        assert not verify(bad, "hardware", digest, 0)
    assert not verify(good, "hardware", digest, 16)
    generic = "PFD=1 flags=0x0 generic=1\nProcessId=44 ProcessBirthFiletime=124\nIdentityControl=Generic\n"
    assert verify(generic, "generic", digest, 0)
    assert not verify(generic + "IdentityReject=context-delete\n", "generic", digest, 0)
    assert not verify(generic, "hardware", digest, 0)
    assert not verify(good, "generic", digest, 0)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true")
    parser.add_argument("--log", type=Path)
    parser.add_argument("--mode", choices=("hardware", "generic"))
    parser.add_argument("--manifest-sha256")
    parser.add_argument("--exit-code", type=int)
    args = parser.parse_args()
    if args.selftest:
        selftest()
        print("offline cases passed")
    else:
        if not all((args.log, args.mode, args.manifest_sha256, args.exit_code is not None)):
            parser.error("--log, --mode, --manifest-sha256 and --exit-code are required")
        if not verify(args.log.read_text(errors="replace"), args.mode,
                      args.manifest_sha256, args.exit_code):
            raise SystemExit("identity receipt rejected")
        print("identity receipt consistent")
