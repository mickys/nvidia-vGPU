/* SPDX-License-Identifier: MIT */
#include <regex.h>
#include <stdint.h>

#include "ctest.h"

static void test_wddm_adapter_bits(void)
{
    char *header = ctest_read_file(ctest_path("include/osvgpu/umd_protocol.h"), NULL);
    regex_t definition;
    uint32_t used[4] = {0};
    int copy = 0, compute = 0;

    CHECK(!regcomp(&definition,
        "^#define (OSVGPU_UMD_(FEATURE[234]?|ADAPTER)_[A-Z0-9_]+) "
        "(0x[0-9a-fA-F]+|[0-9]+)u([^[:alnum:]_]|$)", REG_EXTENDED));
    for (char *line = header, *next; line; line = next) {
        regmatch_t match[5];
        next = strchr(line, '\n');
        if (next)
            *next++ = '\0';
        if (regexec(&definition, line, 5, match, 0))
            continue;
        char *name = line + match[1].rm_so;
        line[match[1].rm_eo] = '\0';
        if (!strncmp(name, "OSVGPU_UMD_ADAPTER_INFO_", 24))
            continue;
        const unsigned word = !strncmp(name, "OSVGPU_UMD_FEATURE_", 19) ? 0 :
            !strncmp(name, "OSVGPU_UMD_FEATURE3_", 20) ? 2 :
            !strncmp(name, "OSVGPU_UMD_FEATURE4_", 20) ? 3 : 1;
        const char *number = line + match[3].rm_so;
        const unsigned long long mask = strtoull(number, NULL,
            !strncmp(number, "0x", 2) ? 16 : 10);
        CHECKF(mask && mask <= UINT32_C(0x80000000) && !(mask & (mask - 1)),
               "%s has invalid mask %#llx", name, mask);
        CHECKF(!(used[word] & mask), "%s duplicates mask %#llx in word %u", name, mask, word);
        used[word] |= (uint32_t)mask;
        if (!strcmp(name, "OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128"))
            copy = mask == 1;
        if (!strcmp(name, "OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE"))
            compute = mask == 2;
    }
    regfree(&definition);
    free(header);
    CHECK(used[0] == UINT32_MAX);
    CHECK(copy);
    CHECK(compute);
}

static const ctest_case cases[] = {
    {"test_wddm_adapter_bits", test_wddm_adapter_bits, 0},
};

int main(int argc, char **argv)
{
    return ctest_main("test_wddm_adapter_bits", cases,
                      sizeof(cases) / sizeof(*cases), argc, argv);
}
