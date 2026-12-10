/* SPDX-License-Identifier: MIT */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../src/kmd/wddm.c"
#pragma GCC diagnostic pop

#include "ctest.h"

static void test_hdr_scanout(void)
{
    static osvgpu_wddm_adapter adapter;
    UCHAR edid[128];
    DXGK_DEVICE_DESCRIPTOR descriptor = {
        .DescriptorLength = sizeof(edid), .DescriptorBuffer = edid,
    };
    CHECK(osvgpu_wddm_query_device_descriptor(&adapter, 0, &descriptor) == STATUS_SUCCESS);
    CHECK(edid[126] == (OSVGPU_INTERNAL_MODE_LIST ? 2 : OSVGPU_INTERNAL_HDR_SCANOUT));
    UCHAR sum = 0;
    for (unsigned i = 0; i < sizeof(edid); ++i)
        sum += edid[i];
    CHECK(sum == 0);
    descriptor.DescriptorOffset = sizeof(edid);
    const NTSTATUS extension = osvgpu_wddm_query_device_descriptor(&adapter, 0, &descriptor);
    if (OSVGPU_INTERNAL_HDR_SCANOUT) {
        CHECK(extension == STATUS_SUCCESS);
        CHECK(edid[0] == 2 && edid[1] == 3 && edid[2] == 15);
        CHECK(edid[4] == 0xe3 && edid[5] == 5 && edid[6] == 0x80);
        CHECK(edid[8] == 0xe6 && edid[9] == 6 && edid[10] == 5 && edid[11] == 1);
        CHECK(edid[12] == 128 && edid[13] == 96 && edid[14] == 20);
        for (unsigned i = 0; i < sizeof(edid); ++i)
            sum += edid[i];
        CHECK(sum == 0);
    } else {
        CHECK(extension == (OSVGPU_INTERNAL_MODE_LIST ? STATUS_SUCCESS : STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA));
    }

    DXGK_DISPLAY_DRIVERCAPS_EXTENSION caps;
    DXGKARG_QUERYADAPTERINFO query = {
        .Type = DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION,
        .pOutputData = &caps, .OutputDataSize = sizeof(caps),
    };
    CHECK(osvgpu_wddm_query_adapter_info(&adapter, &query) == STATUS_SUCCESS);
    CHECK(caps.HdrFP16ScanoutSupport == OSVGPU_INTERNAL_HDR_SCANOUT);
    CHECK(caps.HdrARGB10ScanoutSupport == OSVGPU_INTERNAL_HDR_SCANOUT);
    CHECK(caps.Hdr10MetadataSupport == OSVGPU_INTERNAL_HDR_SCANOUT);
    DXGK_COLORIMETRY color;
    DXGK_QUERYCOLORIMETRYOVERRIDESIN in = {0};
    query.Type = DXGKQAITYPE_QUERYCOLORIMETRYOVERRIDES;
    query.pInputData = &in;
    query.InputDataSize = sizeof(in);
    query.pOutputData = &color;
    query.OutputDataSize = sizeof(color);
    CHECK(osvgpu_wddm_query_adapter_info(&adapter, &query) == STATUS_SUCCESS);
    CHECK(color.StandardColorimetryFlags.BT2020RGB == OSVGPU_INTERNAL_HDR_SCANOUT);
    CHECK(color.StandardColorimetryFlags.ST2084 == OSVGPU_INTERNAL_HDR_SCANOUT);
    CHECK(color.MaxLuminance == (OSVGPU_INTERNAL_HDR_SCANOUT ? 8000000 : 0));
    CHECK(osvgpu_wddm_primary_format_bytes(D3DDDIFMT_A16B16G16R16F) ==
          (OSVGPU_INTERNAL_HDR_SCANOUT ? 8 : 0));
    CHECK(osvgpu_wddm_primary_format_bytes(D3DDDIFMT_A2B10G10R10) ==
          (OSVGPU_INTERNAL_HDR_SCANOUT ? 4 : 0));

    const D3DDDIFORMAT formats[] = {D3DDDIFMT_A16B16G16R16F, D3DDDIFMT_A2B10G10R10};
    const UINT storage[] = {OSVGPU_DXGI_FORMAT_RGBA16_FLOAT, OSVGPU_DXGI_FORMAT_RGB10A2_UNORM};
    for (unsigned i = 0; i != 2; ++i) {
        D3DKMDT_SHAREDPRIMARYSURFACEDATA surface = {.Width = 1920, .Height = 1080, .Format = formats[i]};
        osvgpu_wddm_primary_desc desc = {0};
        DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA request = {
            .StandardAllocationType = D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE,
            .pCreateSharedPrimarySurfaceData = &surface,
            .pAllocationPrivateDriverData = &desc,
        };
        CHECK(osvgpu_wddm_get_standard_allocation_driver_data(&adapter, &request) ==
              ((OSVGPU_INTERNAL_HDR_SCANOUT || (!i && OSVGPU_INTERNAL_DESKTOP_DUPLICATION)) ?
               STATUS_SUCCESS : STATUS_NOT_SUPPORTED));
        if (OSVGPU_INTERNAL_HDR_SCANOUT || (!i && OSVGPU_INTERNAL_DESKTOP_DUPLICATION)) {
            CHECK(desc.format == storage[i] && desc.pitch == 1920u * (i ? 4u : 8u));
            CHECK(desc.allocation_bytes == ((desc.pitch * 1080u + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u)));
        }
    }

    ULONG pixels[2] = {0};
    osvgpu_wddm_allocation primary = {
        .magic = OSVGPU_WDDM_ALLOCATION_MAGIC, .is_primary = TRUE,
        .backing_system_address = pixels,
        .desc = { .width = 1, .height = 1, .pitch = 8, .allocation_bytes = 8 },
    };
    DXGK_ALLOCATIONLIST allocations[2] = {0};
    allocations[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation = &primary;
    DXGKARG_PRESENT flip = {.pAllocationList = allocations, .NumSrcAllocations = 1};
    for (unsigned i = 0; i != 2; ++i) {
        primary.desc.format = storage[i];
        CHECK(osvgpu_wddm_present_mmio_flip(&flip) ==
            (OSVGPU_INTERNAL_HDR_SCANOUT ? STATUS_SUCCESS : STATUS_INVALID_HANDLE));
    }
    primary.is_primary = FALSE;
    CHECK(osvgpu_wddm_present_mmio_flip(&flip) == STATUS_INVALID_HANDLE);

    D3DDDI_HDR_METADATA_HDR10 payload = {0};
    DXGK_HDR_METADATA metadata = {
        .Type = D3DDDI_HDR_METADATA_TYPE_HDR10, .Size = sizeof(payload) - 1, .pMetaData = &payload,
    };
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 mpo = {.pHDRMetaData = &metadata};
    CHECK(osvgpu_wddm_set_source_address_mpo3(&adapter, &mpo) ==
          (OSVGPU_INTERNAL_HDR_SCANOUT ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS));
#if OSVGPU_INTERNAL_HDR_SCANOUT
    DXGK_COLORIMETRY adjusted = {.MaxLuminance = 1234567};
    CHECK(osvgpu_wddm_set_target_colorimetry(&adapter, 1, adjusted) == STATUS_INVALID_PARAMETER);
    CHECK(osvgpu_wddm_set_target_colorimetry(&adapter, 0, adjusted) == STATUS_SUCCESS);
    CHECK(adapter.adjusted_colorimetry.MaxLuminance == 1234567);

    primary.is_primary = TRUE;
    DXGK_PRIMARYCONTEXTDATA binding = {
        .hAllocation = &primary, .SegmentId = OSVGPU_APERTURE_SEGMENT_ID,
    };
    DXGK_PRIMARYCONTEXTDATA *contexts[] = { &binding };
    DXGK_MULTIPLANE_OVERLAY_PLANE3 plane = {
        .InputFlags.Enabled = 1, .ContextCount = 1, .ppContextData = contexts,
        .PlaneAttributes = {.SrcRect = {.right = 1, .bottom = 1}, .DstRect = {.right = 1, .bottom = 1}},
    };
    DXGK_MULTIPLANE_OVERLAY_PLANE3 *planes[] = { &plane };
    mpo.PlaneCount = 1;
    mpo.ppPlanes = planes;
    metadata.Size = sizeof(payload);
    payload.RedPrimary[0] = 35400;
    CHECK(osvgpu_wddm_set_source_address_mpo3(&adapter, &mpo) == STATUS_SUCCESS);
    payload.RedPrimary[0] = 0;
    mpo.pHDRMetaData = NULL;
    CHECK(osvgpu_wddm_set_source_address_mpo3(&adapter, &mpo) == STATUS_SUCCESS);
    CHECK(adapter.hdr10_metadata_valid && adapter.hdr10_metadata.RedPrimary[0] == 35400);
    mpo.pHDRMetaData = &metadata;
    metadata.Type = D3DDDI_HDR_METADATA_TYPE_NONE;
    metadata.Size = 0;
    metadata.pMetaData = NULL;
    CHECK(osvgpu_wddm_set_source_address_mpo3(&adapter, &mpo) == STATUS_SUCCESS);
    CHECK(!adapter.hdr10_metadata_valid);
#endif
}

int main(int argc, char **argv)
{
    const ctest_case cases[] = {{ "test_hdr_scanout", test_hdr_scanout, 0 }};
    return ctest_main("test_hdr_scanout", cases, RTL_NUMBER_OF(cases), argc, argv);
}
