// SPDX-License-Identifier: MIT
enum class texel_kind {unorm, snorm, srgb, uint, sint, fp};

struct optimal_texel_description {
    texel_kind kind;
    uint8_t bytes, components;
    bool bgra;
};

static constexpr optimal_texel_description optimal_texel_format(VkFormat format)
{
    using K = texel_kind;
    switch (format) {
#define FORMATS(prefix, size, count) \
    case VK_FORMAT_##prefix##_UNORM: return {K::unorm, size, count, false}; \
    case VK_FORMAT_##prefix##_SNORM: return {K::snorm, size, count, false}; \
    case VK_FORMAT_##prefix##_UINT: return {K::uint, size, count, false}; \
    case VK_FORMAT_##prefix##_SINT: return {K::sint, size, count, false}
    FORMATS(R8, 1, 1);
    FORMATS(R8G8, 1, 2);
    FORMATS(R8G8B8A8, 1, 4);
    FORMATS(R16, 2, 1);
    FORMATS(R16G16, 2, 2);
    FORMATS(R16G16B16A16, 2, 4);
#undef FORMATS
#define WIDE(prefix, size, count) \
    case VK_FORMAT_##prefix##_UINT: return {K::uint, size, count, false}; \
    case VK_FORMAT_##prefix##_SINT: return {K::sint, size, count, false}; \
    case VK_FORMAT_##prefix##_SFLOAT: return {K::fp, size, count, false}
    WIDE(R32, 4, 1);
    WIDE(R32G32, 4, 2);
    WIDE(R32G32B32A32, 4, 4);
#undef WIDE
    case VK_FORMAT_R16_SFLOAT: return {K::fp, 2, 1, false};
    case VK_FORMAT_R16G16_SFLOAT: return {K::fp, 2, 2, false};
    case VK_FORMAT_R16G16B16A16_SFLOAT: return {K::fp, 2, 4, false};
    case VK_FORMAT_B8G8R8A8_UNORM: return {K::unorm, 1, 4, true};
    case VK_FORMAT_R8G8B8A8_SRGB: return {K::srgb, 1, 4, false};
    case VK_FORMAT_B8G8R8A8_SRGB: return {K::srgb, 1, 4, true};
    case VK_FORMAT_A8B8G8R8_UNORM_PACK32: return {K::unorm, 1, 4, false};
    case VK_FORMAT_A8B8G8R8_SNORM_PACK32: return {K::snorm, 1, 4, false};
    case VK_FORMAT_A8B8G8R8_UINT_PACK32: return {K::uint, 1, 4, false};
    case VK_FORMAT_A8B8G8R8_SINT_PACK32: return {K::sint, 1, 4, false};
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return {K::srgb, 1, 4, false};
    default: return {};
    }
}

struct packed_texel_description {
    uint8_t bytes, widths[4], shifts[4];
    texel_kind kind;
};

static constexpr packed_texel_description packed_texel_format(VkFormat format)
{
    using K = texel_kind;
    switch (format) {
    case VK_FORMAT_B4G4R4A4_UNORM_PACK16: return {2, {4,4,4,4}, {4,8,12,0}, K::unorm};
    case VK_FORMAT_R5G6B5_UNORM_PACK16: return {2, {5,6,5,0}, {11,5,0,0}, K::unorm};
    case VK_FORMAT_A1R5G5B5_UNORM_PACK16: return {2, {5,5,5,1}, {10,5,0,15}, K::unorm};
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return {4, {10,10,10,2}, {0,10,20,30}, K::unorm};
    case VK_FORMAT_A2B10G10R10_UINT_PACK32: return {4, {10,10,10,2}, {0,10,20,30}, K::uint};
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return {4, {11,11,10,0}, {0,11,22,0}, K::fp};
    case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32: return {4, {9,9,9,0}, {0,9,18,0}, K::fp};
    default: return {};
    }
}

static constexpr uint32_t optimal_texel_bytes(VkFormat format)
{
    const auto desc = optimal_texel_format(format);
    return desc.bytes * desc.components + packed_texel_format(format).bytes;
}

static texel_kind optimal_numeric_class(VkFormat format)
{
    const auto packed = packed_texel_format(format);
    const auto kind = packed.bytes ? packed.kind : optimal_texel_format(format).kind;
    return kind == texel_kind::uint || kind == texel_kind::sint ? kind : texel_kind::fp;
}

static double clamp_texel(double value, double low, double high)
{
    return std::isnan(value) ? 0 : value < low ? low : value > high ? high : value;
}

static double round_texel_even(double value)
{
    const double lower = std::floor(value);
    const double fraction = value - lower;
    return lower + (fraction > 0.5 || (fraction == 0.5 && std::fmod(lower, 2.0) != 0));
}

static double decode_half(uint32_t bits)
{
    const uint32_t exp = (bits >> 10) & 31u, frac = bits & 1023u;
    const double magnitude = exp == 31 ? (frac ? NAN : INFINITY) :
        exp ? std::ldexp(1024.0 + frac, static_cast<int>(exp) - 25) :
        std::ldexp(static_cast<double>(frac), -24);
    return bits & 0x8000u ? -magnitude : magnitude;
}

static uint32_t encode_half(double value)
{
    const uint32_t sign = std::signbit(value) ? 0x8000u : 0;
    const double magnitude = std::fabs(value);
    if (std::isnan(value)) return sign | 0x7e00u;
    if (magnitude >= 65520) return sign | 0x7c00u;
    if (magnitude < 0x1p-14)
        return sign | static_cast<uint32_t>(round_texel_even(std::ldexp(magnitude, 24)));
    int exponent;
    const double fraction = std::frexp(magnitude, &exponent);
    return sign | (static_cast<uint32_t>(exponent + 13) * 1024u +
        static_cast<uint32_t>(round_texel_even(fraction * 2048)));
}

static double decode_texel_component(texel_kind kind, uint32_t bytes, const unsigned char *data)
{
    uint32_t raw = 0;
    std::memcpy(&raw, data, bytes);
    if (kind == texel_kind::fp) {
        if (bytes == 2) return decode_half(raw);
        float value;
        std::memcpy(&value, &raw, sizeof(value));
        return value;
    }
    const uint64_t range = UINT64_C(1) << (bytes * 8);
    if (kind == texel_kind::uint) return raw;
    if (kind == texel_kind::sint || kind == texel_kind::snorm) {
        const auto signed_value = static_cast<int64_t>(raw) -
            (raw >= range / 2 ? static_cast<int64_t>(range) : 0);
        if (kind == texel_kind::sint) return static_cast<double>(signed_value);
        return clamp_texel(static_cast<double>(signed_value) / (range / 2 - 1), -1, 1);
    }
    const double norm = static_cast<double>(raw) / (range - 1);
    if (kind != texel_kind::srgb) return norm;
    return norm <= 0.04045 ? norm / 12.92 : std::pow((norm + 0.055) / 1.055, 2.4);
}

static void encode_texel_component(texel_kind kind, uint32_t bytes, double value, unsigned char *data)
{
    uint32_t raw = 0;
    const uint64_t range = UINT64_C(1) << (bytes * 8);
    if (kind == texel_kind::fp) {
        if (bytes == 2) raw = encode_half(value);
        else {
            const float fp = static_cast<float>(value);
            std::memcpy(&raw, &fp, sizeof(raw));
        }
    } else if (kind == texel_kind::sint) {
        const double max = static_cast<double>(range / 2);
        raw = static_cast<uint32_t>(static_cast<int64_t>(clamp_texel(value, -max, max - 1)));
    } else if (kind == texel_kind::uint) {
        raw = static_cast<uint32_t>(clamp_texel(value, 0, static_cast<double>(range - 1)));
    } else if (kind == texel_kind::snorm) {
        raw = static_cast<uint32_t>(static_cast<int64_t>(
            round_texel_even(clamp_texel(value, -1, 1) * (range / 2 - 1))));
    } else if (kind == texel_kind::unorm && bytes == 1) {
        raw = linear_unorm8(static_cast<float>(value));
    } else {
        value = clamp_texel(value, 0, 1);
        if (kind == texel_kind::srgb)
            value = value <= 0.0031308 ? value * 12.92 : 1.055 * std::pow(value, 1.0 / 2.4) - 0.055;
        raw = static_cast<uint32_t>(round_texel_even(value * (range - 1)));
    }
    std::memcpy(data, &raw, bytes);
}

static uint32_t texel_component_index(optimal_texel_description desc, uint32_t channel)
{
    return desc.bgra && (channel == 0 || channel == 2) ? 2 - channel : channel;
}

static texel_kind texel_component_kind(optimal_texel_description desc, uint32_t channel)
{
    return desc.kind == texel_kind::srgb && channel == 3 ? texel_kind::unorm : desc.kind;
}

static uint32_t encode_ufloat(double value, uint32_t width)
{
    const uint32_t fraction_bits = width - 5;
    const uint32_t one = 1u << fraction_bits;
    if (std::isnan(value)) return (31u << fraction_bits) | (one >> 1);
    if (value <= 0) return 0;
    if (value >= 65536) return 31u << fraction_bits;
    if (value < 0x1p-14)
        return static_cast<uint32_t>(round_texel_even(std::ldexp(value, 14 + fraction_bits)));
    int exponent;
    const double fraction = std::frexp(value, &exponent);
    return (static_cast<uint32_t>(exponent + 13) << fraction_bits) +
        static_cast<uint32_t>(round_texel_even(fraction * 2 * one));
}

static void decode_color_texel(VkFormat format, const unsigned char *in, double value[4])
{
    const auto packed = packed_texel_format(format);
    if (packed.bytes) {
        uint32_t raw = 0;
        std::memcpy(&raw, in, packed.bytes);
        for (uint32_t i = 0; i < 4 && packed.widths[i]; ++i) {
            const uint32_t width = packed.widths[i], max = (1u << width) - 1;
            const uint32_t bits = (raw >> packed.shifts[i]) & max;
            if (format == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32)
                value[i] = std::ldexp(static_cast<double>(bits), static_cast<int>(raw >> 27) - 24);
            else if (packed.kind == texel_kind::fp)
                value[i] = decode_half(bits << (15 - width));
            else if (packed.kind == texel_kind::uint)
                value[i] = bits;
            else
                value[i] = static_cast<double>(bits) / max;
        }
        return;
    }
    const auto desc = optimal_texel_format(format);
    for (uint32_t i = 0; i < desc.components; ++i)
        value[i] = decode_texel_component(texel_component_kind(desc, i), desc.bytes,
            in + texel_component_index(desc, i) * desc.bytes);
}

static void encode_color_texel(VkFormat format, const double value[4], unsigned char *out)
{
    const auto packed = packed_texel_format(format);
    if (packed.bytes) {
        uint32_t raw = 0;
        if (format == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32) {
            double rgb[3];
            double largest = 0;
            for (uint32_t i = 0; i < 3; ++i) {
                rgb[i] = clamp_texel(value[i], 0, 65408);
                if (rgb[i] > largest) largest = rgb[i];
            }
            int exponent = 0;
            std::frexp(largest, &exponent);
            int shared = exponent + 15;
            if (shared < 0) shared = 0;
            if (round_texel_even(std::ldexp(largest, 24 - shared)) > 511) ++shared;
            raw = static_cast<uint32_t>(shared) << 27;
            for (uint32_t i = 0; i < 3; ++i)
                raw |= static_cast<uint32_t>(round_texel_even(std::ldexp(rgb[i], 24 - shared))) << (i * 9);
        } else {
            for (uint32_t i = 0; i < 4 && packed.widths[i]; ++i) {
                const uint32_t width = packed.widths[i], max = (1u << width) - 1;
                uint32_t bits;
                if (packed.kind == texel_kind::fp) bits = encode_ufloat(value[i], width);
                else if (packed.kind == texel_kind::uint)
                    bits = static_cast<uint32_t>(clamp_texel(value[i], 0, max));
                else bits = static_cast<uint32_t>(round_texel_even(clamp_texel(value[i], 0, 1) * max));
                raw |= bits << packed.shifts[i];
            }
        }
        std::memcpy(out, &raw, packed.bytes);
        return;
    }
    const auto desc = optimal_texel_format(format);
    for (uint32_t i = 0; i < desc.components; ++i)
        encode_texel_component(texel_component_kind(desc, i), desc.bytes, value[i],
            out + texel_component_index(desc, i) * desc.bytes);
}

static void encode_optimal_clear(VkFormat format, const VkClearColorValue &color, unsigned char *out)
{
    const auto kind = optimal_numeric_class(format);
    double value[4];
    for (uint32_t i = 0; i < 4; ++i)
        value[i] = kind == texel_kind::sint ? static_cast<double>(color.int32[i]) :
            kind == texel_kind::uint ? static_cast<double>(color.uint32[i]) : color.float32[i];
    encode_color_texel(format, value, out);
}

static void convert_optimal_texel(VkFormat source, const unsigned char *from,
    VkFormat destination, unsigned char *to)
{
    if (linear_texel_bytes(source) && linear_texel_bytes(destination)) {
        linear_convert_texel(source, from, destination, to);
        return;
    }
    if (source == destination) {
        std::memcpy(to, from, optimal_texel_bytes(source));
        return;
    }
    double value[4] = {0, 0, 0, 1};
    decode_color_texel(source, from, value);
    encode_color_texel(destination, value, to);
}
