// SPDX-License-Identifier: MIT
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

extern "C" bool osvgpu_vulkan_fixture_compute_pipeline(const uint32_t *, size_t);

int main(int argc, char **argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s compute.spv\n", argv[0]);
        return 2;
    }
    FILE *file = std::fopen(argv[1], "rb");
    if (!file || std::fseek(file, 0, SEEK_END)) return 2;
    const long size = std::ftell(file);
    if (size < 20 || (size & 3) || std::fseek(file, 0, SEEK_SET)) return 2;
    std::vector<uint32_t> words(static_cast<size_t>(size) / sizeof(uint32_t));
    if (std::fread(words.data(), 1, static_cast<size_t>(size), file) !=
            static_cast<size_t>(size) || std::fclose(file) || words[0] != 0x07230203u) {
        std::fprintf(stderr, "invalid SPIR-V fixture\n");
        return 2;
    }
    if (!osvgpu_vulkan_fixture_compute_pipeline(words.data(),
            words.size() * sizeof(uint32_t))) {
        std::fprintf(stderr, "Vulkan compute pipeline fixture failed\n");
        return 1;
    }
    std::puts("PASS compiler-backed pipeline creation, public bind/dispatch recording, validation, rollback, reset lifetime and independent shader ownership; dispatch is not submitted");
    return 0;
}
