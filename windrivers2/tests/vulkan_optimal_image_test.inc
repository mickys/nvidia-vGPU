// SPDX-License-Identifier: MIT
static void test_optimal_color(bool blit)
{
    test_dispatch();
    INSTANCE_FN(vkGetPhysicalDeviceFormatProperties);
    DEVICE_FN(vkCreateImage); DEVICE_FN(vkGetImageMemoryRequirements);
    DEVICE_FN(vkBindImageMemory); DEVICE_FN(vkCmdCopyImageToBuffer);
    DEVICE_FN(vkCmdCopyBufferToImage); DEVICE_FN(vkCmdCopyImage); DEVICE_FN(vkCmdBlitImage);
    constexpr uint32_t width = 69, height = 11, pitch = width + 5;
    constexpr VkImageSubresourceLayers color{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    for (VkFormat format : {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8B8A8_UNORM}) {
        const uint32_t texel = known_texel_bytes(format);
        VkFormatProperties features{};
        vkGetPhysicalDeviceFormatProperties(physical, format, &features);
        VkFormatFeatureFlags expected_features =
            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if (blit) expected_features |= VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
        REQUIRE(features.optimalTilingFeatures == expected_features);
        auto info = image_create_info(width, height, VK_IMAGE_TYPE_2D);
        info.format = format;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImageFormatProperties props{};
        REQUIRE(query_image_format(format, info.imageType, info.tiling, info.usage, 0, props) == VK_SUCCESS);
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
                    destination.current, 1, &nearest, VK_FILTER_NEAREST);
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
                std::memcpy(download.model.data() + copied, upload.model.data() + expected, texel);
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
        REQUIRE(backing);
        CHECK(!std::memcmp(backing + 16, upload.model.data() + 16 + pitch * texel, 16));
        CHECK(!std::memcmp(backing + 512, upload.model.data() + 16 + 64, texel));
#endif
        std::printf("OPTIMAL_COPY format=%d images=2 texels=%u bytes=%u guards=pass\n",
            format, 2 * width * height, 2 * width * height * texel);
        if (blit) std::printf("OPTIMAL_BLIT format=%d texels=288 filter=nearest mirror=x\n", format);
        download.destroy_buffer();
        upload.destroy_buffer();
        destination.destroy_image();
        source.destroy_image();
    }
}
