// SPDX-License-Identifier: MIT
static void test_optimal_color(bool blit, bool expanded, bool linear = false, bool tiled = true)
{
    test_dispatch();
    INSTANCE_FN(vkGetPhysicalDeviceFormatProperties);
    DEVICE_FN(vkCreateImage); DEVICE_FN(vkGetImageMemoryRequirements);
    DEVICE_FN(vkBindImageMemory); DEVICE_FN(vkCmdCopyImageToBuffer);
    DEVICE_FN(vkCmdCopyBufferToImage); DEVICE_FN(vkCmdCopyImage); DEVICE_FN(vkCmdBlitImage);
    constexpr uint32_t width = 69, height = 11, pitch = width + 5;
    constexpr VkImageSubresourceLayers color{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    struct format_case { VkFormat format; uint32_t texel, fp_component; };
    constexpr format_case cases[] = {
        {VK_FORMAT_R8_UNORM, 1, 0},
        {VK_FORMAT_R8G8B8A8_UNORM, 4, 0},
        {VK_FORMAT_R8_SNORM, 1, 0},
        {VK_FORMAT_R8_UINT, 1, 0},
        {VK_FORMAT_R8_SINT, 1, 0},
        {VK_FORMAT_R8G8_UNORM, 2, 0},
        {VK_FORMAT_R8G8_SNORM, 2, 0},
        {VK_FORMAT_R8G8_UINT, 2, 0},
        {VK_FORMAT_R8G8_SINT, 2, 0},
        {VK_FORMAT_R8G8B8A8_SNORM, 4, 0},
        {VK_FORMAT_R8G8B8A8_UINT, 4, 0},
        {VK_FORMAT_R8G8B8A8_SINT, 4, 0},
        {VK_FORMAT_R16_UNORM, 2, 0},
        {VK_FORMAT_R16_SNORM, 2, 0},
        {VK_FORMAT_R16_UINT, 2, 0},
        {VK_FORMAT_R16_SINT, 2, 0},
        {VK_FORMAT_R16_SFLOAT, 2, 2},
        {VK_FORMAT_R16G16_UNORM, 4, 0},
        {VK_FORMAT_R16G16_SNORM, 4, 0},
        {VK_FORMAT_R16G16_UINT, 4, 0},
        {VK_FORMAT_R16G16_SINT, 4, 0},
        {VK_FORMAT_R16G16_SFLOAT, 4, 2},
        {VK_FORMAT_R16G16B16A16_UNORM, 8, 0},
        {VK_FORMAT_R16G16B16A16_SNORM, 8, 0},
        {VK_FORMAT_R16G16B16A16_UINT, 8, 0},
        {VK_FORMAT_R16G16B16A16_SINT, 8, 0},
        {VK_FORMAT_R16G16B16A16_SFLOAT, 8, 2},
        {VK_FORMAT_R32_UINT, 4, 0},
        {VK_FORMAT_R32_SINT, 4, 0},
        {VK_FORMAT_R32_SFLOAT, 4, 4},
        {VK_FORMAT_R32G32_UINT, 8, 0},
        {VK_FORMAT_R32G32_SINT, 8, 0},
        {VK_FORMAT_R32G32_SFLOAT, 8, 4},
        {VK_FORMAT_R32G32B32A32_UINT, 16, 0},
        {VK_FORMAT_R32G32B32A32_SINT, 16, 0},
        {VK_FORMAT_R32G32B32A32_SFLOAT, 16, 4},
        {VK_FORMAT_B8G8R8A8_UNORM, 4, 0},
        {VK_FORMAT_R8G8B8A8_SRGB, 4, 0},
        {VK_FORMAT_B8G8R8A8_SRGB, 4, 0},
        {VK_FORMAT_A8B8G8R8_UNORM_PACK32, 4, 0},
        {VK_FORMAT_A8B8G8R8_SNORM_PACK32, 4, 0},
        {VK_FORMAT_A8B8G8R8_UINT_PACK32, 4, 0},
        {VK_FORMAT_A8B8G8R8_SINT_PACK32, 4, 0},
        {VK_FORMAT_A8B8G8R8_SRGB_PACK32, 4, 0},
        {VK_FORMAT_B4G4R4A4_UNORM_PACK16, 2, 0},
        {VK_FORMAT_R5G6B5_UNORM_PACK16, 2, 0},
        {VK_FORMAT_A1R5G5B5_UNORM_PACK16, 2, 0},
        {VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4, 0},
        {VK_FORMAT_A2B10G10R10_UINT_PACK32, 4, 0},
        {VK_FORMAT_B10G11R11_UFLOAT_PACK32, 4, 0},
        {VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, 4, 0},
    };
    for (unsigned i = 0; i < (expanded ? sizeof(cases) / sizeof(cases[0]) : 2); ++i) {
        const auto format = cases[i].format;
        const auto texel = cases[i].texel;
        const auto fp_component = cases[i].fp_component;
        if (linear && format != VK_FORMAT_R8_UNORM && format != VK_FORMAT_R8G8B8A8_UNORM &&
            format != VK_FORMAT_B8G8R8A8_UNORM) continue;
        VkFormatProperties features{};
        vkGetPhysicalDeviceFormatProperties(physical, format, &features);
        VkFormatFeatureFlags expected_features =
            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if (blit) expected_features |= VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
        if (linear) expected_features |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        const auto tiling_features = tiled ? features.optimalTilingFeatures : features.linearTilingFeatures;
        if (linear) REQUIRE((tiling_features & expected_features) == expected_features);
        else REQUIRE(tiling_features == expected_features);
        auto info = image_create_info(width, height, VK_IMAGE_TYPE_2D);
        info.format = format;
        info.tiling = tiled ? VK_IMAGE_TILING_OPTIMAL : VK_IMAGE_TILING_LINEAR;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImageFormatProperties props{};
        REQUIRE(query_image_format(format, info.imageType, info.tiling, info.usage, 0, props) == VK_SUCCESS);
        REQUIRE(props.maxExtent.width >= info.extent.width &&
            props.maxExtent.height >= info.extent.height &&
            props.maxExtent.depth >= info.extent.depth);
        REQUIRE(props.maxMipLevels >= info.mipLevels &&
            props.maxArrayLayers >= info.arrayLayers && (props.sampleCounts & info.samples));
        std::printf("OPTIMAL_LIMITS format=%d extent=%ux%ux%u mipLevels=%u arrayLayers=%u sampleCounts=0x%x\n",
            int(format), props.maxExtent.width, props.maxExtent.height, props.maxExtent.depth,
            props.maxMipLevels, props.maxArrayLayers, props.sampleCounts);
        Image source, destination;
        for (Image *image : {&source, &destination}) {
            image->current = info.initialLayout;
            REQUIRE(vkCreateImage(device, &info, nullptr, &image->handle) == VK_SUCCESS);
            VkMemoryRequirements requirements{};
            vkGetImageMemoryRequirements(device, image->handle, &requirements);
            REQUIRE(requirements.alignment && requirements.size >= width * height * texel);
            REQUIRE(requirements.memoryTypeBits & (1u << host_type));
            image->memory = allocate(requirements.size + requirements.alignment);
            REQUIRE(vkBindImageMemory(device, image->handle, image->memory, requirements.alignment) == VK_SUCCESS);
        }
        Buffer upload, download;
        upload.create_buffer(16 + pitch * height * texel);
        download.create_buffer(20 + 2 * pitch * height * texel);
        upload.reseed();
        // Keep floating-point components finite and normal while varying
        // sign and significand independently across the upload.
        if (fp_component) {
            for (size_t offset = 16; offset + fp_component <= upload.model.size(); offset += fp_component) {
                uint32_t bits = next_random();
                bits = fp_component == 2 ? (bits & 0x83ffu) | 0x3800u :
                    (bits & 0x807fffffu) | 0x3f000000u;
                std::memcpy(upload.model.data() + offset, &bits, fp_component);
            }
            std::memcpy(upload.data, upload.model.data(), upload.model.size());
        }
        if (format == VK_FORMAT_B10G11R11_UFLOAT_PACK32) {
            for (size_t offset = 16; offset + 4 <= upload.model.size(); offset += 4) {
                const uint32_t bits = (next_random() & 0x07c1f83fu) | 0x701c0380u;
                std::memcpy(upload.model.data() + offset, &bits, 4);
            }
            std::memcpy(upload.data, upload.model.data(), upload.model.size());
        }
        download.reseed();
        const VkBufferImageCopy upload_region{16, pitch, height, color, {0, 0, 0}, {width, height, 1}};
        VkBufferImageCopy download_region = upload_region;
        download_region.bufferOffset += (pitch * height * texel + 3u) & ~3u;
        // A full copy initializes the destination. A second copy crosses GOB
        // boundaries with different source and destination sector alignments.
        const VkImageCopy regions[] = {
            {color, {0, 0, 0}, color, {0, 0, 0}, {width, height, 1}},
            {color, {1, 0, 0}, color, {3, 1, 0}, {width - 3, height - 1, 1}},
        };
        const VkImageBlit nearest{color, {{28, 0, 0}, {4, 3, 1}},
            color, {{5, 3, 0}, {53, 9, 1}}};
        run_commands([&](VkCommandBuffer commands) {
            transition(commands, source, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            transition(commands, destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            vkCmdCopyBufferToImage(commands, upload.handle, source.handle, source.current, 1, &upload_region);
            transition(commands, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            for (const auto &region : regions) {
                vkCmdCopyImage(commands, source.handle, source.current, destination.handle, destination.current, 1, &region);
                transfer_barrier(commands);
            }
            if (blit)
                vkCmdBlitImage(commands, source.handle, source.current, destination.handle,
                    destination.current, 1, &nearest, linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
            transition(commands, destination, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            vkCmdCopyImageToBuffer(commands, source.handle, source.current, download.handle, 1, &upload_region);
            vkCmdCopyImageToBuffer(commands, destination.handle, destination.current, download.handle, 1, &download_region);
        });
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x) {
                const auto original = 16 + (y * pitch + x) * texel;
                const auto copied = download_region.bufferOffset + (y * pitch + x) * texel;
                auto expected = x >= 3 && y ?
                    16 + ((y - 1) * pitch + x - 2) * texel : original;
                if (blit && x >= 5 && x < 53 && y >= 3 && y < 9)
                    expected = 16 + (((y - 3) / 2) * pitch + 27 - (x - 5) / 2) * texel;
                std::memcpy(download.model.data() + original, upload.model.data() + original, texel);
                if (linear && x >= 5 && x < 53 && y >= 3 && y < 9) {
                    // Independent integer oracle for these mirrored 2x offsets.
                    // Positions are in quarter texels and bilinear weights in sixteenths.
                    const int sx = std::clamp(109 - 2 * (int(x) - 5), 16, 108);
                    const int sy = std::clamp(-1 + 2 * (int(y) - 3), 0, 8);
                    const int wx = sx % 4, wy = sy % 4;
                    for (uint32_t c = 0; c < texel; ++c) {
                        const auto read = [&](int px, int py) {
                            return upload.model[16 + (py * pitch + px) * texel + c];
                        };
                        const int x0 = sx / 4, y0 = sy / 4;
                        const int x1 = std::min(x0 + 1, 27), y1 = std::min(y0 + 1, 2);
                        const int reference = ((4-wx)*(4-wy)*read(x0,y0) + wx*(4-wy)*read(x1,y0) +
                            (4-wx)*wy*read(x0,y1) + wx*wy*read(x1,y1) + 8) / 16;
                        CHECK(std::abs(int(download.data[copied + c]) - reference) <= 1);
                        download.model[copied + c] = download.data[copied + c];
                    }
                } else {
                    std::memcpy(download.model.data() + copied, upload.model.data() + expected, texel);
                }
            }
        REQUIRE(download.matches("both optimal images and buffer guards"));
#ifdef OSVGPU_TEST_FAKE_KMT
        // Independently check a row-one sector and the first sector in the first two GOBs so an
        // upload/readback that was consistently pitch-linear cannot pass.
        const auto *backing = [&]() -> const uint8_t * {
            for (const auto &allocation : osvgpu_fake_kmt::allocations)
                if (allocation.optimal) return allocation.backing;
            return nullptr;
        }();
        if (tiled) {
            REQUIRE(backing);
            CHECK(!std::memcmp(backing + 16, upload.model.data() + 16 + pitch * texel, 16));
            CHECK(!std::memcmp(backing + 512, upload.model.data() + 16 + 64, texel));
        }
#endif
        std::printf("OPTIMAL_COPY format=%d images=2 texels=%u bytes=%u guards=pass\n",
            format, 2 * width * height, 2 * width * height * texel);
        if (linear) std::printf("LINEAR_BLIT format=%d tiling=%s texels=288 tolerance=1 mirror=x\n",
            format, tiled ? "optimal" : "linear");
        else if (blit) std::printf("OPTIMAL_BLIT format=%d texels=288 filter=nearest mirror=x\n", format);
        download.destroy_buffer();
        upload.destroy_buffer();
        destination.destroy_image();
        source.destroy_image();
    }
}
