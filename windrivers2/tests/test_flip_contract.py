#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check miniport presentation declarations and replay Present entry guards."""

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile


def fixture(source):
    caps = re.search(r"caps->FlipCaps\.FlipOnVSyncMmIo = (\w+);", source)[1]
    features = re.search(r"info->features = ([^;]+);", source)[1]
    alignment = re.search(r"caps->PresentationCaps\.AlignmentShift = (\w+);", source)
    alignment_shift = alignment[1] if alignment else "0"
    present = source.split("static NTSTATUS APIENTRY osvgpu_wddm_present(", 1)[1]
    start = present.index("NTSTATUS status =")
    end = present.index("source = args->pAllocationList", start)
    # Retain the actual guards and status assignments. Stop before allocations
    # are accessed, and stub out telemetry and types unrelated to the guards.
    guards = present[start:end]
    return r"""
#include <stdio.h>
#include "osvgpu/umd_protocol.h"
#include "osvgpu/wire.h"
#define TRUE 1
#define FALSE 0
#define STATUS_INVALID_PARAMETER 0xc000000du
#define STATUS_NOT_SUPPORTED 0xc00000bbu
#define PASSED_ENTRY_GUARDS 0u
typedef unsigned int ULONG;
typedef unsigned int NTSTATUS;
typedef struct { int magic; void *adapter; } Device;
typedef struct { int magic; Device *device; } Context;
typedef struct {
    void *pDmaBuffer, *pAllocationList, *pDmaBufferPrivateData;
    unsigned int DmaBufferPrivateDataSize, NumSrcAllocations, NumDstAllocations;
    struct {
        unsigned int Value;
        int Blt, ColorFill, Flip, Rotate, SrcColorKey, DstColorKey, LinearToSrgb,
            FlipStereo, FlipStereoTemporaryMono, FlipStereoPreferRight,
            BltStereoUseRight, FlipWithMultiPlaneOverlay, RedirectedFlip;
    } Flags;
} Present;
#define OSVGPU_WDDM_CONTEXT_MAGIC 1
#define OSVGPU_WDDM_DEVICE_MAGIC 2
#define InterlockedIncrement(counter) (++*(counter))
#define osvgpu_wddm_record_qword(name, value) ((void)(value))

static ULONG osvgpu_wddm_present_call_count;

static NTSTATUS present_entry(Context *context, Present *args)
{
    void *adapter;
    int *private_data;
""" + guards + r"""
    return PASSED_ENTRY_GUARDS;
done:
    return status;
}

int main(void)
{
    int backing;
    Device device = {OSVGPU_WDDM_DEVICE_MAGIC, &backing};
    Context context = {OSVGPU_WDDM_CONTEXT_MAGIC, &device};
    Present request = {0};
    request.pAllocationList = request.pDmaBufferPrivateData = &backing;
    request.DmaBufferPrivateDataSize = sizeof(backing);
    request.NumSrcAllocations = 1;

    request.Flags.Flip = 1;
    const NTSTATUS mmio = present_entry(&context, &request);
    request.pDmaBuffer = &backing;
    const NTSTATUS dma_flip = present_entry(&context, &request);
    request.Flags.Flip = 0;
    request.Flags.RedirectedFlip = 1;
    const NTSTATUS redirected_flip = present_entry(&context, &request);
    request.Flags.RedirectedFlip = 0;
    request.Flags.Blt = 1;
    request.NumDstAllocations = 1;
    const NTSTATUS blt = present_entry(&context, &request);

    request.pDmaBuffer = NULL;
    const NTSTATUS null_dma_blt = present_entry(&context, &request);

    const int advertised = """ + caps + r""";
    printf("FlipOnVSyncMmIo=%d null-DMA flip=%#x DMA flip=%#x "
           "redirected flip=%#x blit entry=%#x null-DMA blit=%#x\n",
           advertised, mmio, dma_flip, redirected_flip, blt, null_dma_blt);
    if (blt != PASSED_ENTRY_GUARDS || null_dma_blt != STATUS_INVALID_PARAMETER)
        return 3;
    if (advertised && mmio != PASSED_ENTRY_GUARDS)
        return 1;
    if (!advertised && (mmio != STATUS_INVALID_PARAMETER ||
                        dma_flip != STATUS_NOT_SUPPORTED ||
                        redirected_flip != STATUS_NOT_SUPPORTED))
        return 4;
    const unsigned features = """ + features + r""";
    const unsigned pitch_shift = """ + alignment_shift + r""";
    printf("private features=%#x blit pitch shift=%u (encoder alignment=%u bytes)\n",
           features, pitch_shift, OSVGPU_TWOD_PITCH_ALIGNMENT);
    if (features != (OSVGPU_UMD_FEATURE_COPY_PAGE | OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR) ||
        pitch_shift >= 16 || (1u << pitch_shift) != OSVGPU_TWOD_PITCH_ALIGNMENT)
        return 5;
    return 0;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, nargs="?",
                        default=Path(__file__).resolve().parents[1] / "src/kmd/wddm.c")
    parser.add_argument("--expect-known-gap", action="store_true",
                        help="require reproduction of advertised MMIO flip rejection")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        test = Path(directory) / "present"
        subprocess.run(
            [*shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall",
             "-Wextra", "-Werror", "-I", Path(__file__).resolve().parents[1] / "include",
             "-x", "c", "-o", test, "-"],
            input=fixture(args.source.read_text()), text=True, check=True,
        )
        status = subprocess.run([test]).returncode
    if args.expect_known_gap:
        return 0 if status == 1 else 1
    return status


if __name__ == "__main__":
    raise SystemExit(main())
