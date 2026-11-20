#include <float.h>
#include <math.h>
#include <stdio.h>

#include "osvgpu/texture.h"

typedef int BOOL;
typedef int32_t INT;
typedef uint32_t UINT;
typedef float FLOAT;
enum {
    FALSE, TRUE, D3D10_DDI_FILTER_ANISOTROPIC = 0x55,
    D3D10_DDI_TEXTURE_ADDRESS_CLAMP = 3,
    D3D10_DDI_TEXTURE_ADDRESS_BORDER = 4,
    D3D10_DDI_COMPARISON_NEVER = 1,
};

typedef struct {
    UINT Filter, AddressU, AddressV, AddressW, MaxAnisotropy, ComparisonFunc;
    FLOAT MinLOD, MaxLOD, MipLODBias, BorderColor[4];
} D3D10_DDI_SAMPLER_DESC;

#include "sampler_packet.inc"

_Static_assert(FLT_RADIX == 2 && FLT_MANT_DIG == 24 && FLT_MAX_EXP == 128 &&
               FLT_MIN_EXP == -125, "binary32 float required");
_Static_assert(DBL_MANT_DIG >= 53, "at least binary64 precision required");

enum { BIAS_MIN = -4096, LOD_MAX = 4095 };

static unsigned checks;
static unsigned mismatches;

/* The positive magnitude enters code n at the exact rational (2n-1)/512.
 * These small integer numerators and power-of-two divisions are exact. */
static float threshold(int code)
{
    return ldexpf((float)(2 * code - 1), -9);
}

static int exact_magnitude(float magnitude, int max_code)
{
    int low = 0;
    int high = max_code;
    while (low < high) {
        int middle = (low + high + 1) / 2;
        if (magnitude < threshold(middle))
            high = middle - 1;
        else
            low = middle;
    }
    return low;
}

static float code_value(int code)
{
    return ldexpf((float)code, -8);
}

static void check(float bias, float minimum, float maximum)
{
    D3D10_DDI_SAMPLER_DESC desc = {
        .AddressU = 1, .AddressV = 1, .AddressW = 1,
        .MinLOD = minimum, .MaxLOD = maximum, .MipLODBias = bias,
    };
    struct osvgpu_texture_sampler sampler = {0};
    const int expected_accept = bias >= code_value(BIAS_MIN) &&
                                bias <= code_value(LOD_MAX);
    const int accepted = osvgpu_sampler_packet(&desc, &sampler);
    ++checks;
    if (accepted != expected_accept) {
        ++mismatches;
        fprintf(stderr, "bias=%a min=%a max=%a accepted=%d expected=%d\n",
                bias, minimum, maximum, accepted, expected_accept);
        return;
    }
    if (!accepted)
        return;

    const int expected_bias = bias < 0 ? -exact_magnitude(-bias, -BIAS_MIN) :
                                         exact_magnitude(bias, LOD_MAX);
    const unsigned expected_min = exact_magnitude(minimum, LOD_MAX);
    const unsigned expected_max = exact_magnitude(maximum, LOD_MAX);
    uint32_t words[8] = {0};
    const int header_status = osvgpu_sampler_header(&sampler, words);
    const unsigned encoded_bias = (words[1] >> 12) & 0x1fff;
    const unsigned expected_encoding = (uint32_t)expected_bias & 0x1fff;
    const unsigned encoded_min = words[2] & 0xfff;
    const unsigned encoded_max = (words[2] >> 12) & 0xfff;
    if (header_status || sampler.lod_bias != expected_bias ||
        encoded_bias != expected_encoding || sampler.min_lod != expected_min ||
        sampler.max_lod != expected_max ||
        encoded_min != expected_min || encoded_max != expected_max) {
        ++mismatches;
        fprintf(stderr, "bias=%a min=%a max=%a: bias code=%d expected=%d, "
                "encoded bias=%#x expected=%#x, min/max=%u/%u encoded=%u/%u expected=%u/%u, header=%d\n",
                bias, minimum, maximum, sampler.lod_bias, expected_bias, encoded_bias,
                expected_encoding, sampler.min_lod, sampler.max_lod,
                encoded_min, encoded_max, expected_min, expected_max, header_status);
    }
}

static void check_neighborhood(float value, int is_clamp)
{
    const float samples[] = {nextafterf(value, -INFINITY), value,
                             nextafterf(value, INFINITY)};
    for (unsigned i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
        if (is_clamp)
            check(0, samples[i], samples[i]);
        else
            check(samples[i], 0, 0);
    }
}

static void check_anisotropy(void)
{
    const int selectors[] = {-1, 0, 1, -1, 2, -1, 3, -1, 4, -1, 5, -1, 6, -1, -1, -1, 7, -1};
    D3D10_DDI_SAMPLER_DESC desc = {
        .Filter = D3D10_DDI_FILTER_ANISOTROPIC,
        .AddressU = 1, .AddressV = 1, .AddressW = 1, .MaxLOD = FLT_MAX,
    };
    for (unsigned ratio = 0; ratio < sizeof(selectors) / sizeof(selectors[0]); ++ratio) {
        struct osvgpu_texture_sampler sampler = {0};
        uint32_t words[8];
        const int selector = selectors[ratio];
        const uint32_t expected[8] = {
            0x2000u | ((uint32_t)(selector < 0 ? 0 : selector) << 20),
            selector > 0 ? 0xf2 : 0xe2, 0xfff000,
        };
        desc.MaxAnisotropy = ratio;
        const int accepted = osvgpu_sampler_packet(&desc, &sampler);
        ++checks;
        if (accepted != (selector >= 0) ||
            (accepted && (osvgpu_sampler_header(&sampler, words) ||
                          memcmp(words, expected, sizeof(words))))) {
            ++mismatches;
            fprintf(stderr, "unexpected sampler admission or C997 words for %ux\n", ratio);
        }
    }
}

int main(void)
{
    check_anisotropy();
    for (int code = 1; code <= -BIAS_MIN; ++code)
        check_neighborhood(-threshold(code), 0);
    for (int code = 1; code <= LOD_MAX; ++code) {
        check_neighborhood(threshold(code), 0);
        check_neighborhood(threshold(code), 1);
    }
    check_neighborhood(code_value(BIAS_MIN), 0);
    check_neighborhood(code_value(LOD_MAX), 0);
    check_neighborhood(0.0f, 0);
    check(-0.0f, 0, 0);
    check_neighborhood(0.0f, 1);
    check_neighborhood(code_value(LOD_MAX), 1);

    /* Cross one threshold at a time, with distinct codes in every pair. */
    check(0, nextafterf(threshold(1), -INFINITY), threshold(449));
    check(0, threshold(1), threshold(449));
    check(0, threshold(129), nextafterf(threshold(449), -INFINITY));
    check(0, threshold(129), threshold(449));

    printf("sampler LOD: %u checks, %u mismatches\n", checks, mismatches);
    return mismatches != 0;
}
