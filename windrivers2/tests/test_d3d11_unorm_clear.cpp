// SPDX-License-Identifier: MIT
// What ClearRenderTargetView stores in an R8G8B8A8_UNORM target, on the Open
// Source vGPU adapter and on WARP (card #238, found by card #211).
//
// The rule judged by: the Direct3D 11.3 functional specification, 3.2.3.6
// FLOAT -> UNORM: NaN gives 0, the value is clamped to [0, 1] and multiplied by
// 255, and the conversion to an integer (add 0.5, drop the fraction) "is
// permitted tolerance of 0.6f ULP (on the integer side)". 5.2.3.1 says of
// clears that the floating point values "must be converted to the fully
// qualified format type of the View" by the type conversion rules of 3.2.
// So a stored byte is allowed when it is at most 0.6 from the exact value of
// the 32-bit float times 255 (exact in a double).
//
// Judged, on both devices: every clear fills the whole target with one texel;
// every stored byte is allowed. The vGPU is not required to equal WARP: every
// value where they differ is printed with both errors.
//
//   exact     k/255 for k = 0..255
//   half      the float nearest (k+0.5)/255 and the floats next to it,
//             k = 0..254
//   off-half  (k+0.35)/255 and (k+0.65)/255, k = 0..254: one byte is allowed
//   random    512 values in [0, 1) from a fixed generator
//   special   NaN, infinities, values outside [0, 1], zeros and a denormal
//   card      the colour of #211's run, (37/255, 0.9, 0.1, 211/255), at
//             100x20 and 513x257, every texel
//
//   switches  for each k = 0..254, the two neighbouring floats between
//             (k+0.35)/255 and (k+0.65)/255 where the stored byte goes from k
//             to k+1, found by bisection
//
// Each swept value is given to all four channels at once.
//
// The switches bound every other float: if a larger value never stores a
// smaller byte, all floats up to the lower neighbour store k and all from the
// upper one k+1, so no float is further from its byte than the worse of those
// two. That order is assumed between the values cleared; it is checked over all
// of them (the sweep and the bisection steps), not over every float.
//
// Usage: test_d3d11_unorm_clear [--self-test]
// --self-test checks the judging rule alone and makes no device.
// Exit 0: every check passed. 1: a check failed. 2: setup failure.
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <vector>
#include "../src/um/osvgpu_test_adapter.hpp"

namespace {

const double tolerance = 0.6;
unsigned checks, failures;

void judge(const char *what, bool good)
{
    ++checks;
    if (!good) ++failures;
    printf("check %s %s\n", what, good ? "PASS" : "FAIL");
}

void need(HRESULT status, const char *what)
{
    if (SUCCEEDED(status)) return;
    printf("%s failed hr=0x%08lx\n", what, static_cast<unsigned long>(status));
    std::exit(2);
}

// The value times 255 after the rule's NaN and clamp steps, exact: a float has
// 24 significant bits and 255 has 8.
double exact_of(float value)
{
    if (std::isnan(value) || value < 0.0f) return 0.0;
    if (value > 1.0f) return 255.0;
    return static_cast<double>(value) * 255.0;
}

double error_of(float value, unsigned byte)
{
    return std::fabs(static_cast<double>(byte) - exact_of(value));
}

bool allowed(float value, unsigned byte) { return error_of(value, byte) <= tolerance; }

unsigned nearest_of(float value)
{
    return static_cast<unsigned>(std::floor(exact_of(value) + 0.5));
}

// The rule's own steps carried out in 32-bit floats, to compare with WARP.
unsigned float32_steps(float value)
{
    volatile float c = value;
    if (std::isnan(value) || value < 0.0f) c = 0.0f;
    else if (value > 1.0f) c = 1.0f;
    volatile float scaled = c * 255.0f;
    volatile float raised = scaled + 0.5f;
    return static_cast<unsigned>(raised);
}

unsigned bits_of(float value)
{
    unsigned bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

float float_of(unsigned bits)
{
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

// What a conversion stored for the values it was given, by bit pattern. For
// floats of 0 or more the patterns are in the values' order.
typedef std::map<unsigned, unsigned> stored_bytes;
typedef std::function<unsigned(float)> converter;

// Whether no larger value stored a smaller byte.
bool in_order(const stored_bytes &seen)
{
    unsigned last = 0;
    for (const auto &entry : seen) {
        if (entry.second < last) return false;
        last = entry.second;
    }
    return true;
}

struct switches {
    bool found = true;   // every k: k below, k+1 above, nothing else between
    bool allowed = true; // both neighbours of every switch
    double least = 1.0, most = 0.0; // exact value minus k at the upper neighbour
    double largest = 0.0; // the worse neighbour's error, over every k
};

// Finds, for each k, the neighbouring floats where `convert` goes from k to
// k+1. `report` is called with k and the two patterns.
switches find_switches(const converter &convert, stored_bytes &seen,
    const std::function<void(unsigned, unsigned, unsigned)> &report)
{
    switches out;
    for (unsigned k = 0; k < 255; ++k) {
        unsigned low = bits_of(static_cast<float>((k + 0.35) / 255.0));
        unsigned high = bits_of(static_cast<float>((k + 0.65) / 255.0));
        const unsigned at_low = convert(float_of(low)), at_high = convert(float_of(high));
        seen[low] = at_low;
        seen[high] = at_high;
        if (at_low != k || at_high != k + 1) {
            out.found = false;
            continue;
        }
        while (high - low > 1) {
            const unsigned middle = low + (high - low) / 2;
            const unsigned byte = convert(float_of(middle));
            seen[middle] = byte;
            if (byte == k) low = middle;
            else {
                if (byte != k + 1) out.found = false;
                high = middle;
            }
        }
        const double down = error_of(float_of(low), k);
        const double up = error_of(float_of(high), k + 1);
        out.allowed = out.allowed && down <= tolerance && up <= tolerance;
        const double fraction = exact_of(float_of(high)) - k;
        if (fraction < out.least) out.least = fraction;
        if (fraction > out.most) out.most = fraction;
        if (down > out.largest) out.largest = down;
        if (up > out.largest) out.largest = up;
        if (report) report(k, low, high);
    }
    return out;
}

// A conversion that rounds up from `threshold` above a whole step.
converter rounding_from(double threshold)
{
    return [threshold](float value) {
        const double exact = exact_of(value);
        const double whole = std::floor(exact);
        return static_cast<unsigned>(exact - whole >= threshold ? whole + 1 : whole);
    };
}

struct sample {
    const char *set;
    float value;
};

std::vector<sample> sweep_values()
{
    std::vector<sample> out;
    for (unsigned k = 0; k < 256; ++k)
        out.push_back({"exact", static_cast<float>(k / 255.0)});
    for (unsigned k = 0; k < 255; ++k) {
        const float half = static_cast<float>((k + 0.5) / 255.0);
        out.push_back({"half", std::nextafterf(half, 0.0f)});
        out.push_back({"half", half});
        out.push_back({"half", std::nextafterf(half, 1.0f)});
    }
    for (unsigned k = 0; k < 255; ++k) {
        out.push_back({"off-half", static_cast<float>((k + 0.35) / 255.0)});
        out.push_back({"off-half", static_cast<float>((k + 0.65) / 255.0)});
    }
    unsigned state = 0x238u;
    for (unsigned i = 0; i < 512; ++i) {
        state = state * 1664525u + 1013904223u;
        // 24 bits, so that the float below 1 is not rounded up to it.
        out.push_back({"random", static_cast<float>(state >> 8) / 16777216.0f});
    }
    const float inf = std::numeric_limits<float>::infinity();
    const float specials[] = {std::numeric_limits<float>::quiet_NaN(), inf, -inf, -1.0f,
        2.0f, -0.0f, 1.0000001f, -0.000001f, 1.0e-40f};
    for (float value : specials)
        out.push_back({"special", value});
    return out;
}

int self_test()
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    // 0.9f is 0.89999998: 229.499994 of 255, and both neighbours are allowed.
    judge("0.9: 229 allowed", allowed(0.9f, 229));
    judge("0.9: 230 allowed", allowed(0.9f, 230));
    judge("0.9: 228 refused", !allowed(0.9f, 228));
    judge("0.9: 231 refused", !allowed(0.9f, 231));
    judge("0.9: nearest is 229", nearest_of(0.9f) == 229);
    judge("0.9: float32 steps give 230", float32_steps(0.9f) == 230);
    judge("0.1: 25 and 26 allowed, 24 and 27 refused", allowed(0.1f, 25) &&
        allowed(0.1f, 26) && !allowed(0.1f, 24) && !allowed(0.1f, 27));
    bool one_off_half = true, exact_one = true;
    for (unsigned k = 0; k < 255; ++k) {
        const float low = static_cast<float>((k + 0.35) / 255.0);
        const float high = static_cast<float>((k + 0.65) / 255.0);
        one_off_half = one_off_half && allowed(low, k) && !allowed(low, k + 1) &&
            allowed(high, k + 1) && !allowed(high, k);
    }
    for (unsigned k = 0; k < 256; ++k) {
        const float value = static_cast<float>(k / 255.0);
        exact_one = exact_one && allowed(value, k) && !allowed(value, k + 1) &&
            (!k || !allowed(value, k - 1));
    }
    judge("off-half values allow one byte", one_off_half);
    judge("k/255 allows only k", exact_one);
    judge("NaN gives 0 only", allowed(nan, 0) && !allowed(nan, 1));
    judge("below 0 gives 0 only", allowed(-1.0f, 0) && !allowed(-1.0f, 1));
    judge("above 1 gives 255 only", allowed(2.0f, 255) && !allowed(2.0f, 254));
    judge("values: 256 exact, 765 half, 510 off-half, 512 random, 9 special",
        sweep_values().size() == 256 + 765 + 510 + 512 + 9);
    // The bisection against conversions whose switch points are known: one
    // within the tolerance and two outside it, one on each side.
    const double thresholds[] = {0.55, 0.62, 0.38};
    for (double threshold : thresholds) {
        stored_bytes seen;
        const switches got = find_switches(rounding_from(threshold), seen, nullptr);
        char label[128];
        snprintf(label, sizeof(label), "switches at %.2f are found there and %s", threshold,
            threshold == 0.55 ? "allowed" : "refused");
        judge(label, got.found && got.allowed == (threshold == 0.55) && in_order(seen) &&
            std::fabs(got.least - threshold) < 0.001 && std::fabs(got.most - threshold) < 0.001);
    }
    stored_bytes disordered;
    disordered[bits_of(0.25f)] = 64;
    disordered[bits_of(0.5f)] = 63;
    judge("a larger value with a smaller byte is seen", !in_order(disordered));
    printf("self-test: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

IDXGIAdapter *our_adapter()
{
    IDXGIFactory *factory = nullptr;
    need(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory)),
         "CreateDXGIFactory");
    IDXGIAdapter *adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC info = {};
        adapter->GetDesc(&info);
        if (info.VendorId == 0x10de && wcsstr(info.Description, L"Open Source vGPU"))
            return adapter;
        adapter->Release();
    }
    puts("Open Source vGPU adapter not found");
    std::exit(2);
}

struct gpu {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
};

gpu create_gpu(bool warp)
{
    gpu g;
    IDXGIAdapter *adapter = warp ? nullptr : our_adapter();
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL selected = D3D_FEATURE_LEVEL_10_0;
    need(D3D11CreateDevice(adapter, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN,
        nullptr, 0, levels, 3, D3D11_SDK_VERSION, &g.device, &selected, &g.context),
        "D3D11CreateDevice");
    if (!warp && !osvgpu_test_adapter_identity(g.device, adapter)) std::exit(2);
    printf("%s feature level 0x%x from the list 11_0/10_1/10_0\n", warp ? "warp" : "ours",
        selected);
    return g;
}

struct target {
    ID3D11Texture2D *texture = nullptr, *staging = nullptr;
    ID3D11RenderTargetView *view = nullptr;
    UINT width = 0, height = 0;
};

target create_target(const gpu &g, UINT width, UINT height)
{
    target t;
    t.width = width;
    t.height = height;
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    need(g.device->CreateTexture2D(&desc, nullptr, &t.texture), "CreateTexture2D target");
    need(g.device->CreateRenderTargetView(t.texture, nullptr, &t.view), "CreateRTV");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    need(g.device->CreateTexture2D(&desc, nullptr, &t.staging), "CreateTexture2D staging");
    return t;
}

// Clears and reads the whole target back, rows packed.
std::vector<unsigned char> clear_and_read(const gpu &g, const target &t,
    const float colour[4])
{
    g.context->ClearRenderTargetView(t.view, colour);
    g.context->CopyResource(t.staging, t.texture);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    need(g.context->Map(t.staging, 0, D3D11_MAP_READ, 0, &mapped), "Map");
    std::vector<unsigned char> out(static_cast<size_t>(t.width) * t.height * 4);
    for (UINT y = 0; y < t.height; ++y)
        memcpy(&out[static_cast<size_t>(y) * t.width * 4],
            static_cast<const unsigned char *>(mapped.pData) +
                static_cast<size_t>(y) * mapped.RowPitch, static_cast<size_t>(t.width) * 4);
    g.context->Unmap(t.staging, 0);
    need(g.device->GetDeviceRemovedReason(), "device removed");
    return out;
}

bool uniform(const std::vector<unsigned char> &bytes)
{
    for (size_t i = 4; i < bytes.size(); ++i)
        if (bytes[i] != bytes[i % 4]) return false;
    return true;
}

struct tally {
    unsigned values = 0, differ = 0;
    unsigned bad[2] = {}, not_nearest[2] = {}, warp_float32 = 0, ours_float32 = 0;
};

void sweep(const gpu &ours, const gpu &warp, stored_bytes seen[2])
{
    const gpu *const devices[2] = {&ours, &warp};
    const target targets[2] = {create_target(ours, 4, 4), create_target(warp, 4, 4)};
    const std::vector<sample> values = sweep_values();
    const char *const sets[] = {"exact", "half", "off-half", "random", "special"};
    tally tallies[5];
    bool whole[2] = {true, true}, channels[2] = {true, true};
    double largest[2] = {};
    for (const sample &s : values) {
        unsigned set = 0;
        while (strcmp(sets[set], s.set)) ++set;
        tally &t = tallies[set];
        ++t.values;
        const float colour[4] = {s.value, s.value, s.value, s.value};
        unsigned char stored[2][4];
        for (unsigned d = 0; d < 2; ++d) {
            const std::vector<unsigned char> bytes =
                clear_and_read(*devices[d], targets[d], colour);
            whole[d] = whole[d] && uniform(bytes);
            memcpy(stored[d], bytes.data(), 4);
            if (!std::isnan(s.value) && !std::signbit(s.value))
                seen[d][bits_of(s.value)] = stored[d][0];
            for (unsigned c = 0; c < 4; ++c) {
                channels[d] = channels[d] && stored[d][c] == stored[d][0];
                if (!allowed(s.value, stored[d][c])) {
                    ++t.bad[d];
                    printf("outside %s %s bits=%08x channel=%u byte=%u exact=%.9f\n",
                        d ? "warp" : "ours", s.set, bits_of(s.value), c, stored[d][c],
                        exact_of(s.value));
                }
                if (stored[d][c] != nearest_of(s.value)) ++t.not_nearest[d];
                const double error = error_of(s.value, stored[d][c]);
                if (error > largest[d]) largest[d] = error;
            }
        }
        for (unsigned c = 0; c < 4; ++c) {
            if (stored[1][c] == float32_steps(s.value)) ++t.warp_float32;
            if (stored[0][c] == float32_steps(s.value)) ++t.ours_float32;
        }
        if (memcmp(stored[0], stored[1], 4)) {
            ++t.differ;
            printf("differ %s bits=%08x value=%.9g exact=%.9f ours=%u,%u,%u,%u "
                "warp=%u,%u,%u,%u ours_error=%.9f warp_error=%.9f\n", s.set,
                bits_of(s.value), s.value, exact_of(s.value),
                stored[0][0], stored[0][1], stored[0][2], stored[0][3],
                stored[1][0], stored[1][1], stored[1][2], stored[1][3],
                error_of(s.value, stored[0][0]), error_of(s.value, stored[1][0]));
        }
    }
    unsigned bad[2] = {};
    for (unsigned set = 0; set < 5; ++set) {
        const tally &t = tallies[set];
        bad[0] += t.bad[0];
        bad[1] += t.bad[1];
        printf("set %s values=%u bytes_each=%u values_that_differ=%u outside ours=%u warp=%u "
            "not_nearest ours=%u warp=%u equal_to_float32_steps ours=%u warp=%u\n",
            sets[set], t.values, t.values * 4, t.differ, t.bad[0], t.bad[1],
            t.not_nearest[0], t.not_nearest[1], t.ours_float32, t.warp_float32);
    }
    printf("largest error ours=%.9f warp=%.9f\n", largest[0], largest[1]);
    judge("sweep: every clear fills the target with one texel, ours", whole[0]);
    judge("sweep: every clear fills the target with one texel, warp", whole[1]);
    judge("sweep: the four channels store the same byte, ours", channels[0]);
    judge("sweep: the four channels store the same byte, warp", channels[1]);
    judge("sweep: every byte within 0.6 of the exact value, ours", bad[0] == 0);
    judge("sweep: every byte within 0.6 of the exact value, warp", bad[1] == 0);
}

void switch_points(const gpu &ours, const gpu &warp, stored_bytes seen[2])
{
    const gpu *const devices[2] = {&ours, &warp};
    for (unsigned d = 0; d < 2; ++d) {
        const char *const name = d ? "warp" : "ours";
        const target t = create_target(*devices[d], 4, 4);
        bool whole = true;
        unsigned clears = 0;
        const converter convert = [&](float value) {
            const float colour[4] = {value, value, value, value};
            const std::vector<unsigned char> bytes = clear_and_read(*devices[d], t, colour);
            whole = whole && uniform(bytes) && bytes[0] == bytes[1] &&
                bytes[0] == bytes[2] && bytes[0] == bytes[3];
            ++clears;
            return static_cast<unsigned>(bytes[0]);
        };
        const switches got = find_switches(convert, seen[d],
            [name](unsigned k, unsigned low, unsigned high) {
                printf("switch %s k=%u last_k_bits=%08x exact=%.9f first_next_bits=%08x "
                    "exact=%.9f\n", name, k, low, exact_of(float_of(low)), high,
                    exact_of(float_of(high)));
            });
        printf("switches %s clears=%u first_next_minus_k least=%.9f most=%.9f "
            "largest_error=%.9f values_in_order_check=%zu\n", name, clears, got.least, got.most,
            got.largest, seen[d].size());
        char label[128];
        snprintf(label, sizeof(label), "switches: every k steps to k+1, %s", name);
        judge(label, got.found && whole);
        snprintf(label, sizeof(label), "switches: both sides of every step within 0.6, %s", name);
        judge(label, got.found && got.allowed);
        snprintf(label, sizeof(label), "no larger value stored a smaller byte, %s", name);
        judge(label, in_order(seen[d]));
    }
}

void card_colour(const gpu &ours, const gpu &warp)
{
    const float colour[4] = {37.0f / 255.0f, 0.9f, 0.1f, 211.0f / 255.0f};
    const UINT sizes[2][2] = {{100, 20}, {513, 257}};
    for (const auto &size : sizes) {
        const target a = create_target(ours, size[0], size[1]);
        const target b = create_target(warp, size[0], size[1]);
        const std::vector<unsigned char> x = clear_and_read(ours, a, colour);
        const std::vector<unsigned char> y = clear_and_read(warp, b, colour);
        size_t differing = 0, outside[2] = {};
        for (unsigned c = 0; c < 4; ++c) {
            size_t texels = 0;
            for (size_t i = c; i < x.size(); i += 4) {
                texels += x[i] != y[i];
                outside[0] += !allowed(colour[c], x[i]);
                outside[1] += !allowed(colour[c], y[i]);
            }
            differing += texels;
            printf("card %ux%u channel=%u bits=%08x exact=%.9f ours=%u warp=%u "
                "texels_that_differ=%zu ours_error=%.9f warp_error=%.9f\n", size[0], size[1],
                c, bits_of(colour[c]), exact_of(colour[c]), x[c], y[c], texels,
                error_of(colour[c], x[c]), error_of(colour[c], y[c]));
        }
        printf("card %ux%u bytes_that_differ=%zu of %zu\n", size[0], size[1], differing,
            x.size());
        char label[128];
        snprintf(label, sizeof(label), "card %ux%u one texel everywhere, ours and warp",
            size[0], size[1]);
        judge(label, uniform(x) && uniform(y));
        snprintf(label, sizeof(label), "card %ux%u every byte of every texel allowed",
            size[0], size[1]);
        judge(label, outside[0] == 0 && outside[1] == 0);
    }
}

} // namespace

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc == 2 && !strcmp(argv[1], "--self-test"))
        return self_test();
    if (argc != 1) {
        puts("usage: test_d3d11_unorm_clear [--self-test]");
        return 2;
    }
    const gpu ours = create_gpu(false);
    const gpu warp = create_gpu(true);
    card_colour(ours, warp);
    stored_bytes seen[2];
    sweep(ours, warp, seen);
    switch_points(ours, warp, seen);
    printf("RESULT %s checks=%u failures=%u\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
