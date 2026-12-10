#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <cmath>
#include <new>
#include <limits>
#include <memory>
#include <algorithm>
#include <array>
#include <deque>
#include <map>
#include <optional>
#include <vector>
#include <string>
#include <sstream>
#include <string.h>
#include <type_traits>
#include <utility>
#include <cstdint>
#include <climits>
#include "osvgpu_gl_compute.h"
#include "osvgpu_gl_icd_abi.h"

#ifndef OSVGPU_INTERNAL_INTEROP_BACKING
#define OSVGPU_INTERNAL_INTEROP_BACKING 0
#endif

// Experimental amd64 ICD for immediate-mode fixed-function rendering and swap.
namespace {
constexpr LONG depth_free_format = 1, depth16_format = 2, depth32_format = 3;
constexpr LONG srgb_depth32_format = 4, depth24_stencil8_format = 5;
constexpr LONG pixel_format_count = depth24_stencil8_format;

constexpr unsigned max_texture_levels = 11;
constexpr GLsizei max_texture_size = 1 << (max_texture_levels - 1);
constexpr GLsizei max_pixel_map_table = 256;
// Bound captured client data per list while allowing a maximum-size mip chain.
constexpr size_t max_list_payload_bytes = 32 * 1024 * 1024;
alignas(8) LONG64 image_revision = 0;

constexpr bool srgb_capable(int index)
{
    return index == srgb_depth32_format;
}

struct DepthFormat {
    DXGI_FORMAT storage;
    BYTE bits, stencil_bits;
};

constexpr DepthFormat depth_format(int index)
{
    switch (index) {
    case depth24_stencil8_format: return {DXGI_FORMAT_D24_UNORM_S8_UINT, 24, 8};
    case depth16_format: return {DXGI_FORMAT_D16_UNORM, 16, 0};
    case depth32_format:
    case srgb_depth32_format: return {DXGI_FORMAT_D32_FLOAT, 32, 0};
    default: return {DXGI_FORMAT_UNKNOWN, 0, 0};
    }
}

constexpr UINT max_vertices = 4095;
constexpr unsigned max_list_nesting = 64;
constexpr GLsizei max_viewport = D3D10_REQ_TEXTURE2D_U_OR_V_DIMENSION;
struct Matrix {
    GLfloat values[16];
};
constexpr Matrix identity_matrix = {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
constexpr UINT modelview_depth = 32, projection_depth = 2, texture_depth = 2;

struct MatrixStack {
    Matrix top = identity_matrix;
    Matrix saved[modelview_depth - 1] = {};
    UINT depth = 1;
};

Matrix multiply(const Matrix &left, const Matrix &right)
{
    Matrix result = {};
    for (UINT col = 0; col < 4; ++col)
        for (UINT row = 0; row < 4; ++row)
            for (UINT k = 0; k < 4; ++k)
                result.values[col * 4 + row] += left.values[k * 4 + row] * right.values[col * 4 + k];
    return result;
}

struct Vec3 {
    GLfloat x, y, z;
};

GLfloat dot(Vec3 a, Vec3 b)
{
    return a.x*b.x + a.y*b.y + a.z*b.z;
}

Vec3 cross(Vec3 a, Vec3 b)
{
    return {a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x};
}

Vec3 normalized(Vec3 v)
{
    const auto length = std::hypot(v.x, v.y, v.z);
    return length > 0 ? Vec3{v.x/length, v.y/length, v.z/length} : Vec3{};
}

Vec3 transform_normal(const Matrix &matrix, Vec3 n)
{
    const auto *m = matrix.values;
    const Vec3 x = {m[0], m[1], m[2]}, y = {m[4], m[5], m[6]}, z = {m[8], m[9], m[10]};
    // Columns of the inverse transpose of the modelview linear part.
    const Vec3 a = cross(y, z), b = cross(z, x), c = cross(x, y);
    const GLfloat det = dot(x, a);
    if (det == 0)
        return {}; // Singular modelview has undefined transformed normals.
    return {(a.x*n.x + b.x*n.y + c.x*n.z)/det,
            (a.y*n.x + b.y*n.y + c.y*n.z)/det,
            (a.z*n.x + b.z*n.y + c.z*n.z)/det};
}

template<typename Scalar>
void transform(const Matrix &matrix, const Scalar *input, Scalar *output)
{
    for (UINT row = 0; row < 4; ++row) {
        output[row] = 0;
        for (UINT col = 0; col < 4; ++col)
            output[row] += matrix.values[col * 4 + row] * input[col];
    }
}

// Solve modelview^T * eye_plane = object_plane in double precision.
// The matrix is column-major, so each stored column is one row of the system.
void transform_plane(const Matrix &matrix, const GLdouble *equation, GLdouble *eye_plane)
{
    GLdouble system[4][5];
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned col = 0; col < 4; ++col)
            system[row][col] = matrix.values[row * 4 + col];
        system[row][4] = equation[row];
    }
    for (unsigned col = 0; col < 4; ++col) {
        unsigned pivot = col;
        for (unsigned row = col + 1; row < 4; ++row)
            if (std::abs(system[row][col]) > std::abs(system[pivot][col]))
                pivot = row;
        if (system[pivot][col] == 0) {
            // OpenGL leaves the result undefined for a singular modelview.
            std::fill_n(eye_plane, 4, 0.0);
            return;
        }
        std::swap(system[col], system[pivot]);
        const GLdouble divisor = system[col][col];
        for (unsigned i = col; i < 5; ++i)
            system[col][i] /= divisor;
        for (unsigned row = 0; row < 4; ++row) {
            if (row == col)
                continue;
            const GLdouble factor = system[row][col];
            for (unsigned i = col; i < 5; ++i)
                system[row][i] -= factor * system[col][i];
        }
    }
    for (unsigned row = 0; row < 4; ++row)
        eye_plane[row] = system[row][4];
}

constexpr unsigned light_count = 8;
constexpr unsigned user_clip_planes = 6;

struct Light {
    bool enabled = false;
    GLfloat ambient[4] = {0, 0, 0, 1};
    GLfloat diffuse[4] = {0, 0, 0, 1};
    GLfloat specular[4] = {0, 0, 0, 1};
    GLfloat position[4] = {0, 0, 1, 0};
    GLfloat attenuation[3] = {1, 0, 0};
    GLfloat spot_direction[3] = {0, 0, -1};
    GLfloat spot_exponent = 0;
    GLfloat spot_cutoff = 180;
};

struct Material {
    GLfloat ambient[4] = {.2f, .2f, .2f, 1};
    GLfloat diffuse[4] = {.8f, .8f, .8f, 1};
    GLfloat specular[4] = {0, 0, 0, 1};
    GLfloat emission[4] = {0, 0, 0, 1};
    GLfloat shininess = 0;
    GLfloat color_indexes[3] = {0, 1, 1};
};

struct ArrayVertex {
    GLfloat color_index = 1;
    GLfloat position[4];
    GLfloat color[4];
    GLfloat uv[4];
    GLfloat fog_coord;
    Vec3 normal;
    GLboolean edge = GL_TRUE;
};

struct Vertex {
    GLfloat position[4];
    GLfloat color[4];
    GLfloat uv[4];
    GLfloat fog_coord;
    GLfloat color_index = 1;
    GLfloat back_color[4];
    GLdouble user_distance[user_clip_planes];
    GLfloat line_origin[2];
    GLfloat line_direction[2];
    GLuint line_phase;
};

// This backend exposes aliased point rasterization. OpenGL 1.1 rounds the
// requested width to an integer, treats a rounded zero as one, then clamps
// to the implementation's non-antialiased maximum. Keep request state raw.
GLfloat aliased_point_width(GLfloat requested)
{
    const double rounded = std::floor(static_cast<double>(requested) + 0.5);
    return static_cast<GLfloat>(std::clamp(rounded, 1.0, 64.0));
}

GLfloat aliased_point_center(GLfloat window_coordinate, GLfloat width)
{
    return std::fmod(width, 2.0f) == 1.0f
        ? std::floor(window_coordinate) + 0.5f
        : std::floor(window_coordinate + 0.5f);
}

GLfloat aliased_point_clip_half_extent(GLfloat width, GLsizei viewport_extent)
{
    return width / static_cast<GLfloat>(viewport_extent);
}

struct BoundaryVertex {
    Vertex vertex;
    bool edge;
};

struct FogState {
    GLfloat color[4] = {};
    GLfloat start = 0, end = 1, density = 1, mode = GL_EXP;
    GLenum source = GL_FRAGMENT_DEPTH_EXT;
};

constexpr unsigned line_stipple_bit(GLushort pattern, unsigned factor, uint64_t counter)
{
    const unsigned repeat = factor < 1 ? 1 : factor > 256 ? 256 : factor;
    return (pattern >> ((counter / repeat) & 15u)) & 1u;
}

struct FragmentConstants {
    GLfloat color[4];
    GLfloat linear_scale, linear_offset, density, mode;
    GLfloat explicit_coord, alpha_func, alpha_ref;
    GLuint drawable_height;
    GLuint stipple_rows[32];
    GLfloat env_color[4];
    GLuint line_pattern, line_factor, line_enabled, texture_format;
};
static_assert(sizeof(FragmentConstants) % 16 == 0);
static_assert(offsetof(FragmentConstants, stipple_rows) == 48);
static_assert(offsetof(FragmentConstants, env_color) == 176);
static_assert(offsetof(FragmentConstants, line_pattern) == 192);
static_assert(sizeof(FragmentConstants) == 208);

struct LogicConstants { GLuint operation, padding[3]; };
static_assert(sizeof(LogicConstants) == 16);

bool owns_monitor(IDXGIAdapter1 *adapter, HMONITOR monitor)
{
    if (!monitor)
        return false;
    IDXGIOutput *output = nullptr;
    for (UINT i = 0; adapter->EnumOutputs(i, &output) == S_OK; ++i) {
        DXGI_OUTPUT_DESC desc = {};
        const bool matches = SUCCEEDED(output->GetDesc(&desc)) &&
            desc.AttachedToDesktop && desc.Monitor == monitor;
        output->Release();
        if (matches)
            return true;
    }
    return false;
}

bool same_adapter(LUID a, LUID b)
{
    return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
}

IDXGIAdapter1 *select_adapter(IDXGIFactory1 *factory, HMONITOR monitor,
                              const LUID *required, LUID &luid, bool &attached)
{
    IDXGIAdapter1 *adapter = nullptr, *selected = nullptr;
    attached = false;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 desc = {};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && desc.VendorId == 0x10de &&
            desc.DeviceId == 0x26b1 && desc.SubSysId == 0x170e10de &&
            !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
            wcsstr(desc.Description, L"Open Source vGPU") &&
            (!required || same_adapter(*required, desc.AdapterLuid))) {
            attached = owns_monitor(adapter, monitor);
            if (required || attached || !selected) {
                if (selected) selected->Release();
                selected = adapter;
                luid = desc.AdapterLuid;
                if (required || attached)
                    break;
                continue;
            }
        }
        adapter->Release();
    }
    return selected;
}

DWORD discover_adapter(HMONITOR monitor, LUID &luid, bool &attached)
{
    IDXGIFactory1 *factory = nullptr;
    const HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1),
                                         reinterpret_cast<void **>(&factory));
    if (FAILED(hr))
        return static_cast<DWORD>(hr);
    auto *adapter = select_adapter(factory, monitor, nullptr, luid, attached);
    factory->Release();
    if (!adapter)
        return static_cast<DWORD>(DXGI_ERROR_NOT_FOUND);
    adapter->Release();
    return ERROR_SUCCESS;
}

// DXGI factories snapshot adapters. A fresh enumeration finds the selected
// adapter by LUID and observes its currently attached outputs.
bool adapter_owns_current_output(LUID luid, HMONITOR monitor)
{
    IDXGIFactory1 *factory = nullptr;
    if (!monitor || FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1),
            reinterpret_cast<void **>(&factory))))
        return false;
    bool owns = false;
    IDXGIAdapter1 *adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 desc = {};
        const bool selected = SUCCEEDED(adapter->GetDesc1(&desc)) &&
            same_adapter(desc.AdapterLuid, luid);
        if (selected)
            owns = owns_monitor(adapter, monitor);
        adapter->Release();
        if (selected)
            break;
    }
    factory->Release();
    return owns;
}

enum class TextureMode : unsigned { none, modulate, decal, replace_rgba, replace_rgb, blend_rgb, blend_rgba, replace_alpha, blend_intensity, count };

using StipplePattern = std::array<GLuint, 32>;

enum class ListOp { viewport, line_stipple, front_face, depth_range, polygon_offset, polygon_mode, point_size, line_width, edge_flag, polygon_stipple, begin, end, vertex, rectangle, raster_position, bitmap, translate, normal, color, material, shade, call, call_offset, list_base, enable, disable, alpha_func, blend_func, logic_op, init_names, load_name, pop_name, push_name, pass_through, draw_pixels, copy_pixels,
                    tex_coord, bind_texture, tex_env, texture_upload, array_draw, fog, hint,
                    fog_coord, push_attrib, pop_attrib, color_material, light_model, light, clip_plane, tex_gen_mode, tex_gen_plane,
                    copy_texture_image, copy_texture_subimage,
                    clear, clear_accum, clear_index, clear_color, clear_depth, clear_stencil, depth_mask, stencil_mask, scissor, stencil_func, stencil_op, color_mask, draw_buffer, read_buffer, scale, push_matrix, pop_matrix, matrix_mode, load_identity, load_matrix, mult_matrix, prioritize_textures, map_grid1, map_grid2, map1, map2, eval1, eval2, eval_point1, eval_mesh1, eval_point2, eval_mesh2, tex_parameter, tex_border, index, index_mask, pixel_transfer_f, pixel_transfer_i, pixel_map, pixel_zoom };

struct PixelStoreState {
    GLint alignment = 4, row_length = 0, skip_rows = 0, skip_pixels = 0;
    GLint swap_bytes = GL_FALSE, lsb_first = GL_FALSE;
    GLint image_height = 0, skip_images = 0;
};

// OpenGL 1.1 pixel transfer state. Supported texture uploads apply RGBA and
// color-index transfer; stencil readback and DrawPixels apply S_TO_S. This state is saved by
// GL_PIXEL_MODE_BIT together with the PixelMap tables.
struct PixelMapTable {
    std::array<GLdouble, max_pixel_map_table> values{};
    GLsizei size = 1;
};

constexpr std::array<GLenum, 10> pixel_map_names = {
    GL_PIXEL_MAP_I_TO_I, GL_PIXEL_MAP_S_TO_S, GL_PIXEL_MAP_I_TO_R,
    GL_PIXEL_MAP_I_TO_G, GL_PIXEL_MAP_I_TO_B, GL_PIXEL_MAP_I_TO_A,
    GL_PIXEL_MAP_R_TO_R, GL_PIXEL_MAP_G_TO_G, GL_PIXEL_MAP_B_TO_B,
    GL_PIXEL_MAP_A_TO_A
};

struct PixelTransferState {
    GLfloat zoom_x = 1, zoom_y = 1;
    GLfloat red_scale = 1, green_scale = 1, blue_scale = 1, alpha_scale = 1;
    GLfloat red_bias = 0, green_bias = 0, blue_bias = 0, alpha_bias = 0;
    GLfloat depth_scale = 1, depth_bias = 0;
    GLint index_shift = 0, index_offset = 0;
    bool map_color = false, map_stencil = false;
};

constexpr unsigned max_name_stack_depth = 64;
struct SelectionState {
    bool buffer_specified = false;
    GLenum mode = GL_RENDER;
    GLuint *buffer = nullptr;
    GLsizei capacity = 0;
    size_t written = 0;
    GLint hits = 0;
    std::array<GLuint, max_name_stack_depth> names{};
    unsigned name_count = 0;
    bool hit = false, overflow = false;
    GLdouble min_depth = 1, max_depth = 0;
};

struct FeedbackState {
    GLfloat *buffer = nullptr;
    GLsizei capacity = 0;
    size_t written = 0;
    GLenum type = GL_2D;
    bool buffer_specified = false;
    bool overflow = false;
    bool line_continuation = false;
};

struct BitmapView {
    const GLubyte *bits;
    uint64_t pitch, skip_rows, skip_bits;
    bool lsb_first;

    bool pixel(uint64_t x, uint64_t y) const
    {
        const uint64_t bit = skip_bits + x;
        const unsigned shift = bit % 8;
        return bits[(y + skip_rows) * pitch + bit / 8] & (1u << (lsb_first ? shift : 7 - shift));
    }
};

struct TextureUpload {
    GLenum target = GL_TEXTURE_2D;
    GLint level = 0, x = 0, y = 0;
    GLsizei width = 0, height = 0;
    GLenum internal_format = GL_NONE; // GL_NONE denotes a subimage update.
    GLenum requested_format = GL_NONE;
    std::unique_ptr<GLubyte[]> pixels;
    GLenum source_format = GL_RGBA;
    struct Pixel { double rgba[4]; uint64_t index; float float_index; bool index_is_float; };
    std::unique_ptr<Pixel[]> decoded;
    TextureUpload() = default;
    TextureUpload(GLenum t, GLint l, GLint px, GLint py, GLsizei w, GLsizei h,
                  GLenum internal, GLenum requested, std::unique_ptr<GLubyte[]> data = {})
        : target(t), level(l), x(px), y(py), width(w), height(h), internal_format(internal),
          requested_format(requested), pixels(std::move(data)) {}
    TextureUpload(TextureUpload &&) noexcept = default;
    TextureUpload &operator=(TextureUpload &&) noexcept = default;
    TextureUpload(const TextureUpload &) = delete;
    TextureUpload &operator=(const TextureUpload &) = delete;
};
enum ArrayAttribute : unsigned { array_vertex = 1, array_color = 2, array_texcoord = 4, array_fog = 8,
                                 array_normal = 16, array_edge = 32, array_index = 64 };

constexpr size_t core_map_alignment = 64;

GLubyte *core_aligned_buffer(GLubyte *bytes)
{
    const auto address = reinterpret_cast<uintptr_t>(bytes);
    return reinterpret_cast<GLubyte *>((address + core_map_alignment - 1) & ~(core_map_alignment - 1));
}

struct CoreBuffer {
    std::unique_ptr<GLubyte[]> bytes;
    size_t byte_count = 0;
    GLenum usage = GL_STATIC_DRAW;
    GLbitfield storage_flags = 0, map_access = 0;
    size_t map_offset = 0, map_length = 0;
    std::unique_ptr<GLubyte[]> map_staging;
    GLubyte *mapping = nullptr;
    bool immutable = false;

#if OSVGPU_INTERNAL_INTEROP_BACKING
    bool dx_registered = false, dx_locked = false;
#endif

    bool blocks_gpu_access() const
    {
#if OSVGPU_INTERNAL_INTEROP_BACKING
        if (dx_registered && !dx_locked) return true;
#endif
        return map_access && !(map_access & GL_MAP_PERSISTENT_BIT);
    }
    size_t size() const { return byte_count; }
    GLubyte *data() const { return core_aligned_buffer(bytes.get()); }
};

struct BufferBinding {
    GLuint name = 0;
    std::shared_ptr<CoreBuffer> object{};
};

struct ClientArray {
    uintptr_t base = 0;
    size_t stride = 0;
    unsigned components = 4;
    GLenum type = GL_FLOAT;
    GLsizei specified_stride = 0; // Queried stride may be zero for tightly packed arrays.
    std::shared_ptr<CoreBuffer> buffer{};

    size_t size() const
    {
        if (type == GL_DOUBLE)
            return components * sizeof(GLdouble);
        if (type == GL_SHORT || type == GL_UNSIGNED_SHORT)
            return components * sizeof(GLshort);
        if (type == GL_BYTE || type == GL_UNSIGNED_BYTE)
            return components * sizeof(GLbyte);
        return components * sizeof(GLfloat);
    }

    bool contains_address(uint64_t index) const
    {
        if (buffer)
            return !buffer->blocks_gpu_access() && stride && base <= buffer->size() && size() <= buffer->size() - base &&
                   index <= (buffer->size() - base - size()) / stride;
        return base && stride && UINTPTR_MAX - base >= size() - 1 &&
               index <= (UINTPTR_MAX - base - (size() - 1)) / stride;
    }

    const GLubyte *address(size_t index) const
    {
        const auto offset = base + index * stride;
        return buffer ? buffer->data() + offset : reinterpret_cast<const GLubyte *>(offset);
    }

    void read(size_t index, GLfloat *values, bool normalize = false) const
    {
        const auto *data = address(index);
        const auto load = [&](auto tag) {
            using Scalar = decltype(tag);
            for (unsigned i = 0; i < components; ++i) {
                Scalar value;
                memcpy(&value, data + i * sizeof(Scalar), sizeof(value));
                double converted = static_cast<double>(value);
                if constexpr (std::is_integral_v<Scalar>) {
                    if (normalize) {
                        if constexpr (std::is_signed_v<Scalar>)
                            converted = (2.0 * converted + 1.0) /
                                (2.0 * std::numeric_limits<Scalar>::max() + 1.0);
                        else
                            converted /= std::numeric_limits<Scalar>::max();
                    }
                }
                values[i] = static_cast<GLfloat>(converted);
            }
        };
        switch (type) {
        case GL_BYTE: load(GLbyte{}); break;
        case GL_UNSIGNED_BYTE: load(GLubyte{}); break;
        case GL_SHORT: load(GLshort{}); break;
        case GL_UNSIGNED_SHORT: load(GLushort{}); break;
        case GL_INT: load(GLint{}); break;
        case GL_UNSIGNED_INT: load(GLuint{}); break;
        case GL_DOUBLE: load(GLdouble{}); break;
        default: load(GLfloat{}); break;
        }
    }

};

template <typename Scalar>
GLfloat normalized_component(Scalar value)
{
    if constexpr (std::is_integral_v<Scalar>) {
        // OpenGL 1.1 maps the full signed range linearly to [-1, 1].
        return static_cast<GLfloat>((2.0 * value + 1.0) /
                                    (2.0 * std::numeric_limits<Scalar>::max() + 1.0));
    } else {
        return static_cast<GLfloat>(value);
    }
}

template <typename Scalar>
GLfloat read_normal_component(const GLubyte *data)
{
    Scalar value;
    memcpy(&value, data, sizeof(value));
    return normalized_component(value);
}

template <typename Scalar>
Vec3 read_array_normal(const GLubyte *data)
{
    return {read_normal_component<Scalar>(data),
            read_normal_component<Scalar>(data + sizeof(Scalar)),
            read_normal_component<Scalar>(data + 2 * sizeof(Scalar))};
}

template<typename Scalar>
GLfloat read_index_array_value(const GLubyte *data)
{
    Scalar value;
    memcpy(&value, data, sizeof(value));
    return static_cast<GLfloat>(value);
}

struct ClientArrays {
    ClientArray vertex, color, texcoord;
    ClientArray index_array{0, sizeof(GLfloat), 1};
    ClientArray fog{0, sizeof(GLfloat), 1};
    ClientArray normal{0, 3 * sizeof(GLfloat), 3};
    ClientArray edge{0, sizeof(GLboolean), 1, GL_UNSIGNED_BYTE};
    unsigned enabled = 0;

    bool contains_address(uint64_t index) const
    {
        return (!(enabled & array_vertex) || vertex.contains_address(index)) &&
               (!(enabled & array_color) || color.contains_address(index)) &&
               (!(enabled & array_texcoord) || texcoord.contains_address(index)) &&
               (!(enabled & array_fog) || fog.contains_address(index)) &&
               (!(enabled & array_normal) || normal.contains_address(index)) &&
               (!(enabled & array_edge) || edge.contains_address(index)) &&
               (!(enabled & array_index) || index_array.contains_address(index));
    }

    ArrayVertex read(size_t index) const
    {
        ArrayVertex value = {};
        value.position[3] = value.color[3] = value.uv[3] = 1;
        if (enabled & array_vertex)
            vertex.read(index, value.position);
        if (enabled & array_color)
            color.read(index, value.color, true);
        if (enabled & array_texcoord)
            texcoord.read(index, value.uv);
        if (enabled & array_fog)
            fog.read(index, &value.fog_coord);
        if (enabled & array_index) {
            const auto *data = index_array.address(index);
            switch (index_array.type) {
            case GL_UNSIGNED_BYTE: value.color_index = read_index_array_value<GLubyte>(data); break;
            case GL_SHORT: value.color_index = read_index_array_value<GLshort>(data); break;
            case GL_INT: value.color_index = read_index_array_value<GLint>(data); break;
            case GL_DOUBLE: value.color_index = read_index_array_value<GLdouble>(data); break;
            default: value.color_index = read_index_array_value<GLfloat>(data); break;
            }
        }
        if (enabled & array_normal) {
            const auto *data = normal.address(index);
            switch (normal.type) {
            case GL_BYTE: value.normal = read_array_normal<GLbyte>(data); break;
            case GL_SHORT: value.normal = read_array_normal<GLshort>(data); break;
            case GL_INT: value.normal = read_array_normal<GLint>(data); break;
            case GL_DOUBLE: value.normal = read_array_normal<GLdouble>(data); break;
            default: value.normal = read_array_normal<GLfloat>(data); break;
            }
        }
        if (enabled & array_edge)
            value.edge = *edge.address(index) != GL_FALSE;
        return value;
    }
};

struct TexGen {
    bool enabled = false;
    GLenum mode = GL_EYE_LINEAR;
    GLdouble object_plane[4] = {}, eye_plane[4] = {};
};

constexpr unsigned max_attrib_depth = 16;
constexpr GLenum saved_enables[] = {GL_TEXTURE_1D, GL_TEXTURE_2D, GL_DEPTH_TEST, GL_FRAMEBUFFER_SRGB,
    GL_COLOR_LOGIC_OP, GL_INDEX_LOGIC_OP, GL_BLEND, GL_ALPHA_TEST, GL_FOG, GL_LIGHTING, GL_NORMALIZE, GL_CULL_FACE, GL_COLOR_MATERIAL, GL_CLIP_PLANE0, GL_CLIP_PLANE1, GL_CLIP_PLANE2,
    GL_CLIP_PLANE3, GL_CLIP_PLANE4, GL_CLIP_PLANE5,
    GL_TEXTURE_GEN_S, GL_TEXTURE_GEN_T, GL_TEXTURE_GEN_R, GL_TEXTURE_GEN_Q, GL_SCISSOR_TEST, GL_STENCIL_TEST, GL_POLYGON_STIPPLE,
    GL_POLYGON_OFFSET_FILL, GL_LINE_STIPPLE, GL_MAP1_COLOR_4, GL_MAP1_INDEX, GL_MAP1_NORMAL,
    GL_MAP1_TEXTURE_COORD_1, GL_MAP1_TEXTURE_COORD_2, GL_MAP1_TEXTURE_COORD_3,
    GL_MAP1_TEXTURE_COORD_4, GL_MAP1_VERTEX_3, GL_MAP1_VERTEX_4,
    GL_MAP2_COLOR_4, GL_MAP2_INDEX, GL_MAP2_NORMAL, GL_MAP2_TEXTURE_COORD_1,
    GL_MAP2_TEXTURE_COORD_2, GL_MAP2_TEXTURE_COORD_3, GL_MAP2_TEXTURE_COORD_4,
    GL_MAP2_VERTEX_3, GL_MAP2_VERTEX_4, GL_AUTO_NORMAL};

struct RasterPosition {
    GLfloat window[4] = {0, 0, 0, 1};
    GLfloat color[4] = {1, 1, 1, 1};
    GLfloat uv[4] = {0, 0, 0, 1};
    GLfloat fog_coord = 0;
    bool valid = true;
};

struct ScissorState {
    GLint x = 0, y = 0;
    GLsizei width = 0, height = 0;
    bool initialized = false, enabled = false;
};

struct StencilState {
    bool enabled = false;
    GLenum func = GL_ALWAYS;
    GLint ref = 0;
    GLuint read_mask = ~0u, write_mask = ~0u;
    GLint clear_value = 0;
    GLenum fail = GL_KEEP, depth_fail = GL_KEEP, pass = GL_KEEP;
};

constexpr D3D11_STENCIL_OP stencil_operation(GLenum op)
{
    switch (op) {
    case GL_KEEP: return D3D11_STENCIL_OP_KEEP;
    case GL_ZERO: return D3D11_STENCIL_OP_ZERO;
    case GL_REPLACE: return D3D11_STENCIL_OP_REPLACE;
    case GL_INCR: return D3D11_STENCIL_OP_INCR_SAT;
    case GL_DECR: return D3D11_STENCIL_OP_DECR_SAT;
    case GL_INVERT: return D3D11_STENCIL_OP_INVERT;
    case GL_INCR_WRAP: return D3D11_STENCIL_OP_INCR;
    case GL_DECR_WRAP: return D3D11_STENCIL_OP_DECR;
    default: return static_cast<D3D11_STENCIL_OP>(0);
    }
}

struct AlphaTest {
    bool enabled = false;
    GLenum func = GL_ALWAYS;
    GLclampf ref = 0;
};

struct PolygonOffset {
    GLfloat factor = 0, units = 0, clamp = 0;
    bool enabled = false;
};

struct EvaluatorGrid {
    GLint segments = 1;
    GLdouble first = 0, last = 1;
};

GLdouble eval_grid_coordinate(const EvaluatorGrid &grid, GLint i)
{
    if (i == 0) return grid.first;
    if (i == grid.segments) return grid.last;
    if (grid.first == grid.last) return grid.first;
    const GLdouble t = static_cast<GLdouble>(i) / grid.segments;
    const GLdouble difference = grid.last - grid.first;
    if (std::isfinite(difference)) return std::fma(t, difference, grid.first);
    return 2.0 * std::fma(t, grid.last * 0.5 - grid.first * 0.5, grid.first * 0.5);
}

constexpr unsigned max_eval_order = 8;
constexpr unsigned map1_components[] = {4, 1, 3, 1, 2, 3, 4, 3, 4};
constexpr unsigned map2_components[] = {4, 1, 3, 1, 2, 3, 4, 3, 4};

int map1_index(GLenum target)
{
    return target >= GL_MAP1_COLOR_4 && target <= GL_MAP1_VERTEX_4 ?
        static_cast<int>(target - GL_MAP1_COLOR_4) : -1;
}

int map2_index(GLenum target)
{
    return target >= GL_MAP2_COLOR_4 && target <= GL_MAP2_VERTEX_4 &&
        target != GL_MAP2_GRID_DOMAIN && target != GL_MAP2_GRID_SEGMENTS ?
        static_cast<int>(target - GL_MAP2_COLOR_4) : -1;
}

struct EvaluatorMap1 {
    GLint order = 1;
    GLdouble first = 0, last = 1;
    GLdouble coefficients[max_eval_order][4] = {};
    bool enabled = false;
};

struct EvaluatorMap2 {
    GLint uorder = 1, vorder = 1;
    GLdouble ufirst = 0, ulast = 1, vfirst = 0, vlast = 1;
    GLdouble coefficients[max_eval_order][max_eval_order][4] = {};
    bool enabled = false;
};

std::array<EvaluatorMap1, ARRAYSIZE(map1_components)> initial_maps1()
{
    std::array<EvaluatorMap1, ARRAYSIZE(map1_components)> maps;
    std::fill_n(maps[0].coefficients[0], 4, 1.0);
    maps[1].coefficients[0][0] = 1;
    maps[2].coefficients[0][2] = 1;
    maps[6].coefficients[0][3] = maps[8].coefficients[0][3] = 1;
    return maps;
}

std::array<EvaluatorMap2, ARRAYSIZE(map2_components)> initial_maps2()
{
    std::array<EvaluatorMap2, ARRAYSIZE(map2_components)> maps;
    std::fill_n(&maps[0].coefficients[0][0][0], 4, 1.0);
    maps[1].coefficients[0][0][0] = 1;
    maps[2].coefficients[0][0][2] = 1;
    maps[6].coefficients[0][0][3] = maps[8].coefficients[0][0][3] = 1;
    return maps;
}

struct ServerAttrib {
    std::array<GLenum, 5> hints;
    bool viewport_set, normalize, cull;
    GLint viewport_x, viewport_y;
    GLsizei viewport_width, viewport_height;
    GLenum matrix_mode, cull_face, front_face;
    GLfloat color_clear_value[4];
    bool blend, color_logic_op, index_logic_op;
    GLenum blend_src, blend_dst, logic_op;
    GLfloat accum_clear_value[4];
    GLfloat color_index;
    GLfloat point_size;
    GLuint index_write_mask;
    bool auto_normal;
    EvaluatorGrid grid1, grid2[2];
    std::array<bool, ARRAYSIZE(map1_components)> maps1_enabled;
    std::array<bool, ARRAYSIZE(map2_components)> maps2_enabled;
    GLuint list_base;
    std::array<GLclampd, 2> depth_range;
    GLfloat clear_index;
    PolygonOffset polygon_offset;
    StipplePattern stipple;
    bool stipple_enabled, line_stipple_enabled, edge;
    GLint line_stipple_factor;
    GLushort line_stipple_pattern;
    GLenum polygon_mode[2];
    GLfloat line_width;
    AlphaTest alpha_test;
    ScissorState scissor;
    StencilState stencil;
    UINT8 color_write_mask;
    GLenum draw_buffer, read_buffer;
    GLclampd depth_clear_value;
    GLenum depth_func;
    bool depth_test, depth_write;
    GLbitfield mask;
    TexGen texgen[4];
    GLenum texture_env;
    GLfloat texture_env_color[4];
    FogState fog;
    bool fog_enabled, enables[ARRAYSIZE(saved_enables)], lights[light_count];
    GLfloat fog_index, fog_coord, color[4], uv[4];
    PixelTransferState pixel_transfer;
    std::array<PixelMapTable, pixel_map_names.size()> pixel_maps;
    Vec3 normal;
    RasterPosition raster_position;
    bool lighting, color_material, two_sided, local_viewer;
    bool clip_plane_enabled[user_clip_planes];
    GLfloat scene_ambient[4];
    GLdouble eye_plane[user_clip_planes][4];
    GLenum shade, color_material_face, color_material_mode;
    Light light_state[light_count];
    Material front_material, back_material;
};

constexpr unsigned max_client_attrib_depth = 16;

struct ClientAttrib {
    GLbitfield mask = 0;
    ClientArrays arrays;
    PixelStoreState pack, unpack;
};

unsigned client_array_bit(GLenum name)
{
    switch (name) {
    case GL_VERTEX_ARRAY: return array_vertex;
    case GL_INDEX_ARRAY: return array_index;
    case GL_NORMAL_ARRAY: return array_normal;
    case GL_EDGE_FLAG_ARRAY: return array_edge;
    case GL_FOG_COORDINATE_ARRAY_EXT: return array_fog;
    case GL_COLOR_ARRAY: return array_color;
    case GL_TEXTURE_COORD_ARRAY: return array_texcoord;
    default: return 0;
    }
}

struct ListCommand {
    ListOp op;
    GLenum first = 0, second = 0;
    GLfloat values[4] = {};
    std::unique_ptr<TextureUpload> upload = {};
    std::unique_ptr<ArrayVertex[]> array_vertices = {};
    unsigned array_attributes = 0;
    GLdouble plane[4] = {};
    std::unique_ptr<GLubyte[]> bitmap = {};
    GLsizei pixel_width = 0, pixel_height = 0;
    GLenum pixel_format = GL_RGBA;
    GLint copy_x = 0, copy_y = 0;
    std::unique_ptr<GLfloat[]> pixel_data = {};
    std::unique_ptr<GLuint[]> pixel_indices = {};
    std::unique_ptr<GLdouble[]> pixel_map_values = {};
    GLsizei pixel_map_size = 0;
    Matrix matrix = identity_matrix;
    GLint args[8] = {};
};

struct DisplayList {
    GLuint name;
    DisplayList *next = nullptr;
    ListCommand *commands = nullptr;
    size_t count = 0, capacity = 0, payload_bytes = 0;
    bool defined = false;

    LONG refs = 1;

    void retain() { InterlockedIncrement(&refs); }
    void release()
    {
        if (!InterlockedDecrement(&refs))
            delete this;
    }

    ~DisplayList() { delete[] commands; }
};

struct TextureExtent {
    GLsizei width = 0, height = 0;
    GLenum format = 1;
};

struct TexturePixels {
    std::unique_ptr<GLubyte[]> data;
    LONG64 revision = 0;
};

struct TextureLevel {
    UINT width = 0, height = 0;
    GLenum format = 1; // Storage layout used by uploads and sampling.
    GLenum requested_format = 1; // Original TexImage2D internal format.
    std::shared_ptr<TexturePixels> pixels{};
    UINT depth = 1;

    GLubyte *rgba() const { return pixels ? pixels->data.get() : nullptr; }
    void replace(std::unique_ptr<GLubyte[]> bytes)
    {
        pixels = std::make_shared<TexturePixels>();
        pixels->data = std::move(bytes);
    }
};

GLenum copy_texture_base_format(GLint internal_format);

GLenum texture_internal_format(const TextureLevel &level)
{
    switch (level.requested_format) {
    case 1: return GL_LUMINANCE;
    case 2: return GL_LUMINANCE_ALPHA;
    case 3: return GL_RGB;
    case 4: return GL_RGBA;
    default: return level.requested_format;
    }
}

GLenum texture_logical_format(const TextureLevel &level)
{
    const GLenum base = copy_texture_base_format(static_cast<GLint>(texture_internal_format(level)));
    return base == GL_NONE ? level.format : base;
}

// The namespace owns one reference. Each binding keeps its own reference
// so a deleted name can be reused while another context still has it bound.
struct Texture {
    GLuint name = 0;
    Texture *next = nullptr;
    unsigned refs = 1;
#if OSVGPU_INTERNAL_INTEROP_BACKING
    bool dx_registered = false, dx_locked = false;
#endif
    bool defined = false;
    GLenum target = GL_NONE; // Set on first bind; names cannot change texture dimensionality.
    GLfloat priority = 1.0f;
    GLfloat border_color[4] = {};
    GLenum min_filter = GL_NEAREST_MIPMAP_LINEAR, mag_filter = GL_LINEAR;
    GLenum wrap_s = GL_REPEAT, wrap_t = GL_REPEAT, wrap_r = GL_REPEAT;
    LONG64 revision = 0;
    std::string debug_label{};
    unsigned immutable_levels = 0, view_min_level = 0;
    TextureLevel levels[max_texture_levels] = {};
    using CubeLevels = std::array<std::array<TextureLevel, max_texture_levels>, 6>;
    std::unique_ptr<CubeLevels> cube_levels{};
    void release()
    {
        if (!--refs)
            delete this;
    }
};

LONG64 texture_level_revision(const Texture &texture, const TextureLevel &image)
{
    return image.pixels ? std::max(texture.revision, image.pixels->revision) : texture.revision;
}

void mark_texture_level(Texture &texture, TextureLevel &image)
{
    texture.revision = InterlockedIncrement64(&image_revision);
    if (image.pixels) image.pixels->revision = texture.revision;
}

struct Backend;

struct CoreReleaseQuery {
    void operator()(ID3D11Query *query) const { query->Release(); }
};
using CoreQueryPtr = std::unique_ptr<ID3D11Query, CoreReleaseQuery>;

struct CoreReleaseQueue {
    void operator()(ID3D11DeviceContext *queue) const { queue->Release(); }
};

struct CoreGpuFence {
    CoreQueryPtr event;
    std::unique_ptr<ID3D11DeviceContext, CoreReleaseQueue> queue;
    Backend *backend;
    std::string label;
};

struct ListSpace {
    SRWLOCK lock = SRWLOCK_INIT;
    LONG refs = 1;
    bool shared = false; // Protected by contexts_lock.
    DisplayList *lists = nullptr;
    SRWLOCK texture_lock = SRWLOCK_INIT;
    Texture *textures = nullptr;
    GLuint next_texture = 1;
    SRWLOCK fence_lock = SRWLOCK_INIT;
    std::map<UINT_PTR, std::shared_ptr<CoreGpuFence>> fences;

    void release()
    {
        if (!InterlockedDecrement(&refs))
            delete this;
    }

    ~ListSpace()
    {
        while (textures) {
            auto *texture = textures;
            textures = texture->next;
            texture->release();
        }
        while (lists) {
            auto *list = lists;
            lists = list->next;
            list->release();
        }
    }
};

template <bool exclusive>
struct ListLock {
    SRWLOCK &lock;

    explicit ListLock(ListSpace &space) : ListLock(space.lock) {}

    explicit ListLock(SRWLOCK &lock) : lock(lock)
    {
        if constexpr (exclusive)
            AcquireSRWLockExclusive(&lock);
        else
            AcquireSRWLockShared(&lock);
    }

    ~ListLock()
    {
        if constexpr (exclusive)
            ReleaseSRWLockExclusive(&lock);
        else
            ReleaseSRWLockShared(&lock);
    }
};

constexpr wchar_t drawable_property[] = L"OSVGPU.GL.Drawable";
constexpr wchar_t window_generation_property[] = L"OSVGPU.GL.WindowGeneration";
// These objects move together when a failed drawable is taken out of service.
struct DrawableStorage {
    IDXGISwapChain *swap = nullptr;
    ID3D11Texture2D *target = nullptr, *readback = nullptr;
    ID3D11Texture2D *front = nullptr, *front_readback = nullptr, *front_pending = nullptr;
    bool has_front_pixels = false;
    ID3D11RenderTargetView *view = nullptr, *srgb_view = nullptr;
    ID3D11DepthStencilView *depth_view = nullptr;
    ID3D11DepthStencilState *stencil_write_state = nullptr;
    UINT8 stencil_write_state_mask = 0;
    ID3D11Texture2D *stencil_readback = nullptr;
    UINT stencil_byte = 0;
    bool has_pixels = false;
    osvgpu_gl_context_handle active = 0;
    ID3D11Device *compute_device = nullptr;
    ID3D11DeviceContext *compute_queue = nullptr;
    IDXGIFactory1 *factory = nullptr;
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *immediate = nullptr;
    bool tried_device = false;
    DWORD device_error = ERROR_SUCCESS;

    ID3D11BlendState *blend_state = nullptr;
    ID3D11DepthStencilState *depth_state = nullptr;
    ID3D11VertexShader *vs = nullptr;
    std::array<ID3D11PixelShader *, 256> core_output_shaders{};
    ID3D11Buffer *core_output_buffer = nullptr;
    ID3D11Buffer *core_integer_texture_buffer = nullptr;
    ID3D11PixelShader *pixel_shaders[3][2][2][2][2][2][2][2][3][2][static_cast<unsigned>(TextureMode::count)] = {};
    ID3D11Buffer *fragment_buffer = nullptr, *logic_buffer = nullptr;
    ID3D11Texture2D *logic_snapshot = nullptr;
    ID3D11ShaderResourceView *logic_snapshot_view = nullptr;
    UINT logic_snapshot_width = 0, logic_snapshot_height = 0;
    bool logic_support_checked = false, logic_op_native = false;
    ID3D11ShaderResourceView *sample_view[2] = {};
    ID3D11SamplerState *samplers[128] = {};
    FLOAT sampler_borders[128][4] = {};
    unsigned sampler_addresses[128] = {};
    std::array<GLfloat, 3> sampler_lod[128]{};
    LONG64 sample_revision[2] = {};
    UINT sample_levels[2] = {};
    ID3D11InputLayout *layout = nullptr;
    ID3D11Buffer *vertex_buffer = nullptr;
    ID3D11RasterizerState *raster[2][2][2][3] = {};
    ID3D11RasterizerState *biased_raster[2][2][2][3] = {};
    bool tried_draw = false;

    static void discard_raster_states(ID3D11RasterizerState *(&states)[2][2][2][3])
    {
        for (auto &depth_mode : states)
            for (auto &scissored : depth_mode)
                for (auto &winding : scissored)
                    for (auto *&state : winding)
                        if (auto *object = std::exchange(state, nullptr)) object->Release();
    }

    void discard_biased_raster()
    {
        discard_raster_states(biased_raster);
    }

    void discard_blend()
    {
        if (blend_state) blend_state->Release();
        blend_state = nullptr;
    }

    bool native_logic_op_supported()
    {
        if (logic_support_checked)
            return logic_op_native;
        logic_support_checked = true;
        ID3D11Device1 *device1 = nullptr;
        if (!device || FAILED(device->QueryInterface(__uuidof(ID3D11Device1),
                reinterpret_cast<void **>(&device1))))
            return false;
        D3D11_FEATURE_DATA_D3D11_OPTIONS options = {};
        D3D11_FEATURE_DATA_FORMAT_SUPPORT2 support = {};
        support.InFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        const HRESULT options_hr = device1->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS,
            &options, sizeof(options));
        const HRESULT format_hr = device1->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2,
            &support, sizeof(support));
        logic_op_native = SUCCEEDED(options_hr) && SUCCEEDED(format_hr) &&
            options.OutputMergerLogicOp &&
            (support.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_OUTPUT_MERGER_LOGIC_OP);
        device1->Release();
        return logic_op_native;
    }

    HRESULT acquire_logic_snapshot()
    {
        if (!target)
            return E_FAIL;
        D3D11_TEXTURE2D_DESC target_desc = {};
        target->GetDesc(&target_desc);
        if (target_desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM || target_desc.SampleDesc.Count != 1)
            return DXGI_ERROR_UNSUPPORTED;
        UINT uint_format_support = 0;
        const HRESULT support_hr = device->CheckFormatSupport(DXGI_FORMAT_R8G8B8A8_UINT,
            &uint_format_support);
        if (FAILED(support_hr) || !(uint_format_support & D3D11_FORMAT_SUPPORT_SHADER_LOAD))
            return DXGI_ERROR_UNSUPPORTED;
        if (logic_snapshot && logic_snapshot_width == target_desc.Width &&
            logic_snapshot_height == target_desc.Height)
            return S_OK;
        if (logic_snapshot_view) logic_snapshot_view->Release();
        if (logic_snapshot) logic_snapshot->Release();
        logic_snapshot_view = nullptr;
        logic_snapshot = nullptr;
        D3D11_TEXTURE2D_DESC snapshot_desc = target_desc;
        snapshot_desc.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
        snapshot_desc.Usage = D3D11_USAGE_DEFAULT;
        snapshot_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        snapshot_desc.CPUAccessFlags = 0;
        snapshot_desc.MiscFlags = 0;
        HRESULT hr = device->CreateTexture2D(&snapshot_desc, nullptr, &logic_snapshot);
        if (FAILED(hr))
            return hr;
        D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
        view_desc.Format = DXGI_FORMAT_R8G8B8A8_UINT;
        view_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        view_desc.Texture2D.MostDetailedMip = 0;
        view_desc.Texture2D.MipLevels = 1;
        hr = device->CreateShaderResourceView(logic_snapshot, &view_desc, &logic_snapshot_view);
        if (FAILED(hr)) {
            logic_snapshot->Release();
            logic_snapshot = nullptr;
            return hr;
        }
        logic_snapshot_width = target_desc.Width;
        logic_snapshot_height = target_desc.Height;
        return S_OK;
    }

    void discard_depth()
    {
        if (depth_state) depth_state->Release();
        depth_state = nullptr;
    }

    void discard_stencil_write()
    {
        if (stencil_write_state) stencil_write_state->Release();
        stencil_write_state = nullptr;
        stencil_write_state_mask = 0;
    }

    void reset_device()
    {
        if (immediate) immediate->Release();
        if (device) device->Release();
        if (factory) factory->Release();
        immediate = nullptr;
        device = nullptr;
        factory = nullptr;
        tried_device = false;
        device_error = ERROR_SUCCESS;
    }

    void release_buffers()
    {
        if (logic_snapshot_view) logic_snapshot_view->Release();
        if (logic_snapshot) logic_snapshot->Release();
        logic_snapshot_view = nullptr;
        logic_snapshot = nullptr;
        logic_snapshot_width = logic_snapshot_height = 0;
        if (depth_view) depth_view->Release();
        if (stencil_readback) stencil_readback->Release();
        if (srgb_view) srgb_view->Release();
        if (view) view->Release();
        if (readback) readback->Release();
        if (front_readback) front_readback->Release();
        if (front_pending) front_pending->Release();
        if (front) front->Release();
        if (target) target->Release();
        depth_view = nullptr;
        stencil_readback = nullptr;
        srgb_view = nullptr;
        view = nullptr;
        readback = nullptr;
        front_readback = nullptr;
        front_pending = nullptr;
        front = nullptr;
        target = nullptr;
        has_pixels = false;
        has_front_pixels = false;
    }

    void release_device_storage()
    {
        if (auto *object = std::exchange(compute_queue, nullptr)) object->Release();
        if (auto *object = std::exchange(compute_device, nullptr)) object->Release();
        if (immediate) immediate->ClearState();
        release_buffers();
        if (auto *object = std::exchange(swap, nullptr)) object->Release();
        discard_depth();
        discard_stencil_write();
        discard_blend();
        discard_biased_raster();
        if (auto *object = std::exchange(vertex_buffer, nullptr)) object->Release();
        discard_raster_states(raster);
        if (auto *object = std::exchange(layout, nullptr)) object->Release();
        for (auto *&state : core_output_shaders)
            if (auto *object = std::exchange(state, nullptr)) object->Release();
        if (auto *object = std::exchange(core_output_buffer, nullptr)) object->Release();
        if (auto *object = std::exchange(core_integer_texture_buffer, nullptr)) object->Release();
        for (auto &stipple_variants : pixel_shaders)
            for (auto &alpha : stipple_variants)
                for (auto &facing : alpha)
                    for (auto &variants : facing)
                        for (auto &logic_variants : variants)
                            for (auto &texture_dimensions : logic_variants)
                            for (auto &clamp_s : texture_dimensions)
                                for (auto &clamp_t : clamp_s)
                                    for (auto &minification : clamp_t)
                                        for (auto &magnification : minification)
                                            for (auto *&shader : magnification)
                                                if (auto *object = std::exchange(shader, nullptr)) object->Release();
        if (auto *object = std::exchange(fragment_buffer, nullptr)) object->Release();
        if (auto *object = std::exchange(logic_buffer, nullptr)) object->Release();
        logic_support_checked = false;
        logic_op_native = false;
        for (auto *&view : sample_view) if (auto *object = std::exchange(view, nullptr)) object->Release();
        for (auto *&sampler : samplers)
            if (auto *object = std::exchange(sampler, nullptr)) object->Release();
        if (auto *object = std::exchange(vs, nullptr)) object->Release();
        reset_device();
    }

};

// An HWND property survives device replacement, but Windows discards it
// when the window dies. Old contexts keep their drawable generation.
struct Drawable : DrawableStorage {
    const HWND window;
    const HANDLE generation;
    HMONITOR initial_fallback = nullptr;
    Drawable *next = nullptr;
    Drawable *reserved_next = nullptr;
    bool reserved_retirement = false;
    UINT width = 0, height = 0;
    bool presenting = false;
    bool recreating = false;
    bool configuring = false;
    bool initialized = false;
    DWORD loss_error = ERROR_SUCCESS;

    Drawable(HWND window, HANDLE generation) : window(window), generation(generation) {}

    bool live_window() const
    {
        return generation && GetPropW(window, window_generation_property) == generation;
    }

    // The first terminal result stays with this drawable generation. The
    // backend and other HWNDs can still use the same adapter LUID.
    DWORD observe_status(DWORD status)
    {
        switch (static_cast<HRESULT>(status)) {
        case DXGI_ERROR_DEVICE_REMOVED:
        case DXGI_ERROR_DEVICE_RESET:
        case DXGI_ERROR_DEVICE_HUNG:
        case DXGI_ERROR_DRIVER_INTERNAL_ERROR:
            if (loss_error == ERROR_SUCCESS)
                loss_error = status;
            break;
        }
        return status;
    }

    ~Drawable() { release_device_storage(); }
};

struct Backend {
    unsigned refs = 0; // Context associations and recreation pins under contexts_lock.
    Backend *retired_next = nullptr;
    Drawable *drawables = nullptr;
    CRITICAL_SECTION lock;
    const int pixel_format;
    const LUID adapter_luid;
    const DWORD adapter_error;

    Backend(int format, LUID luid, DWORD error)
        : pixel_format(format), adapter_luid(luid), adapter_error(error)
    {
        InitializeCriticalSection(&lock);
    }

    Drawable *find(HWND window) const
    {
        for (auto *d = drawables; d; d = d->next)
            if (d->window == window && d->live_window() && GetPropW(window, drawable_property) == d)
                return d;
        return nullptr;
    }

    ~Backend()
    {
        DeleteCriticalSection(&lock);
    }
};

// Compound immediate-context operations must not interleave with submission,
// mapping or resize from another GL context sharing this backend.
struct BackendLock {
    Backend *backend;

    explicit BackendLock(Backend *backend, Drawable *drawable = nullptr,
                         osvgpu_gl_context_handle owner = 0) : backend(backend)
    {
        if (!backend) return;
        EnterCriticalSection(&backend->lock);
        if (owner && !drawable->presenting && !drawable->recreating && !drawable->configuring && drawable->loss_error == ERROR_SUCCESS &&
            drawable->active != owner) {
            if (drawable->immediate) drawable->immediate->ClearState();
            drawable->discard_depth();
            drawable->discard_blend();
            drawable->discard_biased_raster();
            drawable->active = owner;
        }
    }
    ~BackendLock() { if (backend) LeaveCriticalSection(&backend->lock); }
};

// A bound context pins its association while the issuing thread is in DXGI.
// Other threads cannot release its TLS or destroy/rebind the bound context.
thread_local bool in_surface_setup = false;
SRWLOCK surface_slots_lock = SRWLOCK_INIT;

struct SurfaceSetup {
    static SurfaceSetup *slots;
    SurfaceSetup *next = nullptr;
    Backend &backend;
    Drawable &drawable;
    bool reserved = false;

    // Called with exactly one acquisition of backend.lock and no registry lock.
    SurfaceSetup(Backend &backend, Drawable &drawable) : backend(backend), drawable(drawable)
    {
        AcquireSRWLockExclusive(&surface_slots_lock);
        auto *slot = slots;
        while (slot && slot->drawable.window != drawable.window)
            slot = slot->next;
        if (!slot && !in_surface_setup) {
            next = slots;
            slots = this;
            reserved = true;
            drawable.configuring = true;
            in_surface_setup = true;
        }
        ReleaseSRWLockExclusive(&surface_slots_lock);
    }

    ~SurfaceSetup()
    {
        if (!reserved)
            return;
        AcquireSRWLockExclusive(&surface_slots_lock);
        auto **link = &slots;
        while (*link != this)
            link = &(*link)->next;
        *link = next;
        drawable.configuring = false;
        in_surface_setup = false;
        ReleaseSRWLockExclusive(&surface_slots_lock);
    }

    template<typename Call>
    auto unlocked(Call call)
    {
        LeaveCriticalSection(&backend.lock);
        auto result = call();
        EnterCriticalSection(&backend.lock);
        return result;
    }
};

SurfaceSetup *SurfaceSetup::slots = nullptr;

struct CoreInstanceTransform {
    GLfloat x_scale = 1, x_bias = 0;
    bool enabled = false;
};

struct CoreInstanceColor {
    std::array<float, 4> matched{}, unmatched{};
    GLint value = 0;
    bool enabled = false;
};

enum class CoreSampleMode { none, implicit, lod, texel, size };

struct CoreIntegerComparison {
    unsigned component;
    int64_t value;
};

struct CoreTextureExpression {
    std::string sampler, direction_uniform;
    CoreSampleMode mode = CoreSampleMode::none;
    GLenum target = GL_TEXTURE_2D;
    bool interpolated = false;
    GLenum integer_type = GL_NONE;
    std::array<GLint, 3> texel{};
    GLint level = 0;
    std::vector<CoreIntegerComparison> comparisons;
    std::array<float, 4> matched{}, unmatched{};
    float s = 0, t = 0, r = 0, lod = 0, divisor = 1;
};

constexpr unsigned core_color_slots = 8;

struct CoreFragmentOutputs {
    std::array<std::array<float, 4>, core_color_slots> colors{};
    unsigned mask = 0;
};

constexpr GLuint core_vertex_slots = 16;

struct CoreShader {
    GLenum stage = 0;
    std::shared_ptr<osvgpu_gl_compute::Module> compute;
    std::string source, log, varying, fragment_uniform, fragment_block, instance_varying;
    std::map<std::string, int> active_inputs;
    std::array<GLenum, core_vertex_slots> input_types{};
    int position = -1, color = -1, varying_components = 0;
    bool position_xy_only = false;
    std::array<float, 2> position_zw{0, 1};
    CoreInstanceTransform instance_transform;
    CoreInstanceColor instance_color;
    CoreTextureExpression texture_expression;
    CoreFragmentOutputs outputs;
    std::array<float, 4> fragment_color{};
    bool compiled = false, delete_pending = false;
};
struct CoreProgram {
    GLuint vertex = 0, fragment = 0, compute_shader = 0;
    std::shared_ptr<const osvgpu_gl_compute::Module> compute;
    std::array<GLuint, osvgpu_gl_compute::binding_count> compute_bindings{};
    std::string feedback_varying;
    int feedback_attribute = -1, feedback_components = 0;
    std::string fragment_uniform, fragment_block;
    std::map<std::string, int> active_inputs;
    std::array<GLenum, core_vertex_slots> input_types{};
    GLuint block_binding = 0;
    int position = -1, color = -1, texcoord = -1;
    bool position_xy_only = false;
    std::array<float, 2> position_zw{0, 1};
    CoreInstanceTransform instance_transform;
    CoreInstanceColor instance_color;
    CoreTextureExpression texture_expression;
    std::shared_ptr<ID3D11PixelShader> integer_texture_shader;
    CoreFragmentOutputs outputs;
    std::array<float, 3> texture_direction{};
    std::array<float, 4> fragment_color{};
    bool linked = false, link_attempted = false, delete_pending = false;
};
constexpr GLuint core_relative_offset_limit = 2047;
constexpr GLsizei core_vertex_stride_limit = 2048;

struct CoreAttribute {
    GLint components = 4;
    GLuint binding = 0, relative_offset = 0;
    GLenum type = GL_FLOAT;
    GLsizei pointer_stride = 0;
    const void *pointer = nullptr;
    bool enabled = false, normalized = false, integer = false;
};

struct CoreVertexBinding {
    BufferBinding buffer;
    size_t offset = 0, stride = 16;
    GLuint divisor = 0;
};

struct CoreVertexArray {
    std::array<CoreAttribute, core_vertex_slots> attributes{};
    std::array<CoreVertexBinding, core_vertex_slots> bindings{};
    BufferBinding elements;
    bool created = false;

    CoreVertexArray()
    {
        for (GLuint i = 0; i < core_vertex_slots; ++i) attributes[i].binding = i;
    }
};

constexpr GLuint core_uniform_bindings = 36;
constexpr GLuint core_uniform_offset_alignment = 16;

struct CoreGpuQuery {
    GLenum target = 0;
    CoreQueryPtr result, start, end;
    ID3D11DeviceContext *queue = nullptr;
    bool active = false, deleted = false;
};

struct CoreSampler {
    GLenum min_filter = GL_NEAREST_MIPMAP_LINEAR, mag_filter = GL_LINEAR;
    GLenum wrap_s = GL_REPEAT, wrap_t = GL_REPEAT, wrap_r = GL_REPEAT;
    GLenum compare_mode = GL_NONE, compare_func = GL_LEQUAL;
    GLfloat min_lod = -1000.0f, max_lod = 1000.0f, lod_bias = 0.0f;
    GLfloat border_color[4]{};
    double border_values[4]{};
    bool integer_border = false;
};

struct CoreReleaseResource {
    void operator()(IUnknown *object) const { object->Release(); }
};
template<class T> using CoreResource = std::unique_ptr<T, CoreReleaseResource>;

struct CoreColorAttachment {
    Texture *texture = nullptr;
    GLint level = 0;
    LONG64 revision = 0;
    ID3D11Device *device = nullptr;
    CoreResource<ID3D11Texture2D> target, staging;
    CoreResource<ID3D11RenderTargetView> view;
};

struct CoreRenderbuffer {
#if OSVGPU_INTERNAL_INTEROP_BACKING
    Texture *dx_color = nullptr; // Owned by its WGL registration.
#endif
    UINT width = 0, height = 0;
    GLenum internal_format = GL_RGBA;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ID3D11Device *device = nullptr;
    CoreResource<ID3D11DepthStencilView> depth_view;
};

struct CoreFramebuffer {
    std::array<CoreColorAttachment, core_color_slots> colors;
    GLuint depth = 0;
    GLint default_width = 0, default_height = 0, default_layers = 0;
    bool fixed_sample_locations = false;
    GLenum read = GL_COLOR_ATTACHMENT0;
    std::array<GLenum, core_color_slots> draw{GL_COLOR_ATTACHMENT0};
};

struct CoreTransformFeedback {
    BufferBinding binding;
    GLenum mode = GL_POINTS;
    GLuint program = 0;
    size_t offset = 0;
    bool created = false, active = false, paused = false;
};

struct CoreIndexedBufferBinding {
    BufferBinding buffer;
    size_t offset = 0, size = 0; // Zero denotes the entire current buffer store.
};

struct CoreImageBinding {
    Texture *texture = nullptr;
    GLuint level = 0;
    GLenum access = GL_READ_WRITE;
};

struct CoreState {
    GLuint next = 1, program = 0, vao = 0;
    BufferBinding buffer, element_buffer, copy_read_buffer, copy_write_buffer;
    BufferBinding draw_indirect_buffer, parameter_buffer, dispatch_indirect_buffer;
    BufferBinding storage_buffer;
    std::array<CoreIndexedBufferBinding, osvgpu_gl_compute::binding_count> storage_buffers{};
    std::array<CoreImageBinding, osvgpu_gl_compute::binding_count> images{};
    BufferBinding feedback_buffer;
    GLuint feedback_id = 0;
    CoreTransformFeedback default_feedback;
    std::map<GLuint, CoreTransformFeedback> feedback_objects;
    CoreTransformFeedback &feedback() { return feedback_id ? feedback_objects.at(feedback_id) : default_feedback; }
    const CoreTransformFeedback &feedback() const
    {
        return feedback_id ? feedback_objects.at(feedback_id) : default_feedback;
    }
    BufferBinding uniform_buffer;
    std::array<CoreIndexedBufferBinding, core_uniform_bindings> uniform_buffers{};
    std::map<GLuint, CoreGpuQuery> queries;
    GLuint active_occlusion = 0, active_timer = 0;
    GLuint sampler = 0;
    std::map<GLuint, CoreSampler> samplers;
    GLuint read_framebuffer = 0, draw_framebuffer = 0, renderbuffer = 0;
    std::map<GLuint, CoreFramebuffer> framebuffers;
    std::map<GLuint, CoreRenderbuffer> renderbuffers;
    std::map<GLuint, CoreShader> shaders;
    std::map<GLuint, CoreProgram> programs;
    std::map<GLuint, CoreVertexArray> arrays;
    bool primitive_restart = false;
    GLuint restart_index = 0;
    std::map<GLuint, std::shared_ptr<CoreBuffer>> buffers;
};
thread_local bool creating_core = false;
thread_local bool creating_forward_context = false;
thread_local bool creating_debug_context = false;

#if OSVGPU_INTERNAL_INTEROP_BACKING
struct Context;
void destroy_dx_registrations(Context &context);
#endif

constexpr GLsizei core_debug_message_length = 1024;
constexpr GLsizei core_debug_log_limit = 64;
constexpr GLsizei core_debug_group_limit = 64;
constexpr GLsizei core_debug_label_length = 256;

struct CoreDebugMessage {
    GLenum source, type;
    GLuint id;
    GLenum severity;
    std::string text;
};

struct CoreDebugFilter {
    GLenum source, type, severity;
    bool enabled;
    std::vector<GLuint> ids;
};

struct CoreDebugGroup {
    GLenum source = GL_DEBUG_SOURCE_APPLICATION;
    GLuint id = 0;
    std::string text;
    std::vector<CoreDebugFilter> filters;
};

struct CoreDebugState {
    bool output = creating_debug_context, synchronous = false;
    GLDEBUGPROC callback = nullptr;
    const void *user = nullptr;
    std::deque<CoreDebugMessage> log, pending;
    std::vector<CoreDebugGroup> groups{1};
    std::map<std::pair<GLenum, GLuint>, std::string> labels;
};

struct Context {
    bool core = creating_core;
    const bool forward_compatible = creating_forward_context, debug_context = creating_debug_context;
    bool depth_clamp = false, rasterizer_discard = false;
    bool multisample = true, dither = true;
    CoreState programmable;
    CoreDebugState debug;
    GLfloat color_index = 1;
    GLfloat point_size = 1;
    GLuint index_write_mask = ~GLuint(0);
    bool auto_normal = false;
    EvaluatorGrid grid1, grid2[2];
    std::array<EvaluatorMap1, ARRAYSIZE(map1_components)> maps1 = initial_maps1();
    std::array<EvaluatorMap2, ARRAYSIZE(map2_components)> maps2 = initial_maps2();
    HDC dc;
    const int pixel_format;
    osvgpu_gl_context_handle handle = 0;
    Context *next = nullptr;
    bool bound = false;
    bool blend_dirty = false, depth_dirty = false, biased_raster_dirty = false;
    bool swapping = false; // Pins this association under contexts_lock.
    bool framebuffer_srgb = false, blend = false;
    bool color_logic_op = false, index_logic_op = false;
    GLenum logic_op = GL_COPY;
    bool stipple_enabled = false, line_stipple_enabled = false;
    unsigned line_counter = 0;
    GLint line_stipple_factor = 1;
    GLushort line_stipple_pattern = 0xffff;
    GLfloat line_width = 1.0f;
    StipplePattern stipple = [] {
        StipplePattern pattern;
        pattern.fill(~0u);
        return pattern;
    }();
    AlphaTest alpha_test;
    GLenum blend_src = GL_ONE, blend_dst = GL_ZERO;
    bool depth_test = false;
    bool depth_write = true;
    GLenum depth_func = GL_LESS;
    GLclampd depth_clear_value = 1.0;
    GLfloat accum_clear_value[4] = {};
    StencilState stencil;
    UINT8 color_write_mask = D3D11_COLOR_WRITE_ENABLE_ALL;
    GLenum draw_buffer = GL_BACK, read_buffer = GL_BACK;
    ScissorState scissor;
    Backend *backend = nullptr;
    Backend *binding_backend = nullptr; // Pins the context and exposes its backend during rundown.
    Drawable *drawable = nullptr;
    FogState fog;
    bool fog_enabled = false;
    GLfloat fog_index = 0, fog_coord = 0;
    RasterPosition raster_position;
    ServerAttrib attribs[max_attrib_depth];
    unsigned attrib_depth = 0;
    std::array<GLenum, 5> hints = {GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE};
    bool texture_enabled = false;
    bool texture_1d_enabled = false;
    GLenum texture_env = GL_MODULATE;
    GLfloat texture_env_color[4] = {};
    TexGen texgen[4] = {
        {false, GL_EYE_LINEAR, {1,0,0,0}, {1,0,0,0}},
        {false, GL_EYE_LINEAR, {0,1,0,0}, {0,1,0,0}}, {}, {},
    };
    Texture default_texture, default_texture_1d, *bound_texture = nullptr, *bound_texture_1d = nullptr;
    Texture default_texture_array, *bound_texture_array = nullptr;
    Texture default_texture_cube, *bound_texture_cube = nullptr;
    Texture default_texture_3d, *bound_texture_3d = nullptr;
    bool seamless_cube = false;
    GLfloat uv[4] = {0, 0, 0, 1};
    PixelStoreState pack, unpack;
    PixelTransferState pixel_transfer;
    SelectionState selection;
    FeedbackState feedback;
    std::array<PixelMapTable, pixel_map_names.size()> pixel_maps;
    // Client-owned storage, read only during array draws.
    ClientArrays arrays;
    ClientAttrib client_attribs[max_client_attrib_depth];
    unsigned client_attrib_depth = 0;

    TextureExtent proxy_texture[max_texture_levels] = {};
    TextureExtent proxy_texture_1d[max_texture_levels] = {};

    Texture &texture() { return bound_texture ? *bound_texture : default_texture; }
    Texture &texture(GLenum target)
    {
        if (target == GL_TEXTURE_1D) return bound_texture_1d ? *bound_texture_1d : default_texture_1d;
        if (target == GL_TEXTURE_2D_ARRAY) return bound_texture_array ? *bound_texture_array : default_texture_array;
        if (target == GL_TEXTURE_CUBE_MAP) return bound_texture_cube ? *bound_texture_cube : default_texture_cube;
        if (target == GL_TEXTURE_3D) return bound_texture_3d ? *bound_texture_3d : default_texture_3d;
        return texture();
    }
    HRESULT acquire_texture(ID3D11ShaderResourceView **srv, ID3D11SamplerState **sampler, GLenum &format,
                            GLenum &target, bool shader_texture, bool texture_locked);
    PolygonOffset polygon_offset;
    bool lighting = false, normalize = false, cull = false;
    GLenum polygon_mode[2] = {GL_FILL, GL_FILL};
    bool edge = true;
    GLenum shade = GL_SMOOTH, cull_face = GL_BACK, front_face = GL_CCW;
    Light lights[light_count] = {};
    Material front_material{}, back_material{};
    bool color_material = false, two_sided = false, local_viewer = false;
    GLfloat scene_ambient[4] = {.2f, .2f, .2f, 1};
    GLenum color_material_face = GL_FRONT_AND_BACK, color_material_mode = GL_AMBIENT_AND_DIFFUSE;
    Vec3 normal = {0, 0, 1};
    ListSpace *list_space = nullptr;
    GLuint list_base = 0;
    GLuint compiling = 0;
    DisplayList pending_list{0};
    bool compile_execute = false, compile_drawing = false, compile_failed = false;
    unsigned list_depth = 0;

    Context(HDC dc, int format) : dc(dc), pixel_format(format)
    {
        for (unsigned i = 0; i < 3; ++i)
            lights[0].diffuse[i] = lights[0].specular[i] = 1;
    }

    void flush_binding()
    {
        BackendLock lock(backend);
        if (drawable && drawable->immediate && !drawable->presenting && !drawable->configuring &&
            drawable->loss_error == ERROR_SUCCESS)
            drawable->immediate->Flush();
    }

    bool *capability(GLenum cap)
    {
        if (core) {
            switch (cap) {
            case GL_DEBUG_OUTPUT: return &debug.output;
            case GL_DEBUG_OUTPUT_SYNCHRONOUS: return &debug.synchronous;
            case GL_TEXTURE_CUBE_MAP_SEAMLESS: return &seamless_cube;
            case GL_PRIMITIVE_RESTART: return &programmable.primitive_restart;
            case GL_DEPTH_CLAMP: return &depth_clamp;
            case GL_RASTERIZER_DISCARD: return &rasterizer_discard;
            case GL_DITHER: return &dither;
            case GL_MULTISAMPLE: return &multisample;
            case GL_DEPTH_TEST: case GL_SCISSOR_TEST: case GL_FRAMEBUFFER_SRGB: case GL_BLEND:
            case GL_COLOR_LOGIC_OP: case GL_POLYGON_OFFSET_FILL: case GL_CULL_FACE: case GL_STENCIL_TEST:
                break;
            default:
                return nullptr;
            }
        }

        if (const int index = map1_index(cap); index >= 0)
            return &maps1[index].enabled;
        if (const int index = map2_index(cap); index >= 0)
            return &maps2[index].enabled;
        switch (cap) {
        case GL_TEXTURE_1D: return &texture_1d_enabled;
        case GL_TEXTURE_2D: return &texture_enabled;
        case GL_TEXTURE_GEN_S: return &texgen[0].enabled;
        case GL_TEXTURE_GEN_T: return &texgen[1].enabled;
        case GL_TEXTURE_GEN_R: return &texgen[2].enabled;
        case GL_TEXTURE_GEN_Q: return &texgen[3].enabled;
        case GL_DEPTH_TEST: return &depth_test;
        case GL_SCISSOR_TEST: return &scissor.enabled;
        case GL_FRAMEBUFFER_SRGB: return &framebuffer_srgb;
        case GL_BLEND: return &blend;
        case GL_COLOR_LOGIC_OP: return &color_logic_op;
        case GL_INDEX_LOGIC_OP: return &index_logic_op;
        case GL_POLYGON_STIPPLE: return &stipple_enabled;
        case GL_LINE_STIPPLE: return &line_stipple_enabled;
        case GL_POLYGON_OFFSET_FILL: return &polygon_offset.enabled;
        case GL_ALPHA_TEST: return &alpha_test.enabled;
        case GL_FOG: return &fog_enabled;
        case GL_LIGHTING: return &lighting;
        case GL_COLOR_MATERIAL: return &color_material;
        case GL_NORMALIZE: return &normalize;
        case GL_AUTO_NORMAL: return &auto_normal;
        case GL_CULL_FACE: return &cull;
        case GL_STENCIL_TEST: return &stencil.enabled;
        default:
            if (cap >= GL_CLIP_PLANE0 && cap < GL_CLIP_PLANE0 + user_clip_planes)
                return &clip_plane_enabled[cap - GL_CLIP_PLANE0];
            return cap >= GL_LIGHT0 && cap < GL_LIGHT0 + light_count ?
                &lights[cap - GL_LIGHT0].enabled : nullptr;
        }
    }

    void invalidate_biased_raster()
    {
        biased_raster_dirty = true;
    }

    void set_polygon_offset(GLfloat factor, GLfloat units, GLfloat clamp = 0)
    {
        if (factor == polygon_offset.factor && units == polygon_offset.units && clamp == polygon_offset.clamp)
            return;
        polygon_offset.factor = factor;
        polygon_offset.units = units;
        polygon_offset.clamp = clamp;
        invalidate_biased_raster();
    }

    HRESULT acquire_raster(ID3D11RasterizerState **out, GLenum culled_face, bool filled_polygon)
    {
        const unsigned winding = front_face == GL_CCW;
        const auto mode = culled_face == GL_NONE ? D3D11_CULL_NONE :
            culled_face == GL_FRONT ? D3D11_CULL_FRONT : D3D11_CULL_BACK;
        const bool biased = filled_polygon && has_depth() && polygon_offset.enabled &&
            (polygon_offset.factor != 0 || polygon_offset.units != 0);
        if (biased_raster_dirty) {
            drawable->discard_biased_raster();
            biased_raster_dirty = false;
        }
        auto &states = biased ? drawable->biased_raster : drawable->raster;
        auto &state = states[depth_clamp][scissor.enabled][winding][mode - D3D11_CULL_NONE];
        if (!state) {
            D3D11_RASTERIZER_DESC desc = {};
            desc.FillMode = D3D11_FILL_SOLID;
            desc.CullMode = mode;
            desc.FrontCounterClockwise = winding;
            desc.DepthClipEnable = !depth_clamp;
            desc.ScissorEnable = scissor.enabled;
            if (biased) {
                // D3D exposes constant bias as integer depth-format steps.
                const double units = polygon_offset.units;
                if (!std::isnan(units))
                    desc.DepthBias = static_cast<INT>(std::clamp(std::round(units),
                        static_cast<double>(INT_MIN), static_cast<double>(INT_MAX)));
                if (std::isfinite(polygon_offset.factor))
                    desc.SlopeScaledDepthBias = polygon_offset.factor;
                if (std::isfinite(polygon_offset.clamp))
                    desc.DepthBiasClamp = polygon_offset.clamp;
            }
            const HRESULT hr = drawable->device->CreateRasterizerState(&desc, &state);
            if (FAILED(hr))
                return hr;
        }
        *out = state;
        return S_OK;
    }
    std::array<GLclampd, 2> depth_range = {0, 1};
    GLfloat clear_index = 0;
    bool viewport_set = false;
    GLint viewport_x = 0, viewport_y = 0;
    GLsizei viewport_width = 0, viewport_height = 0;
    Vertex vertices[max_vertices] = {};
    bool edges[max_vertices];
    std::unique_ptr<BoundaryVertex[]> polygon;
    size_t polygon_count = 0, polygon_capacity = 0;
    UINT vertex_count = 0;
    Vertex loop_start = {};
    bool draw_failed = false;
    GLenum primitive = GL_TRIANGLES;
    UINT strip_parity = 0;
    GLenum matrix_mode = GL_MODELVIEW;
    MatrixStack modelview{}, projection{}, texture_matrix{};
    Matrix clip_transform = identity_matrix;
    GLdouble eye_plane[user_clip_planes][4] = {}, object_plane[user_clip_planes][4] = {};
    bool clip_plane_enabled[user_clip_planes] = {};
    GLfloat vertex_color[4] = {1, 1, 1, 1};
    bool drawing = false;
    GLfloat color[4] = {};
    GLenum error = GL_NO_ERROR;

    ID3D11RenderTargetView *color_view() const
    {
        return framebuffer_srgb && drawable->srgb_view ? drawable->srgb_view : drawable->view;
    }

    void invalidate_blend_state()
    {
        blend_dirty = true;
    }

    HRESULT acquire_blend_state();

    ~Context()
    {
#if OSVGPU_INTERNAL_INTEROP_BACKING
        destroy_dx_registrations(*this);
#endif
        if (bound_texture || bound_texture_1d || bound_texture_array || bound_texture_cube || bound_texture_3d ||
            list_space) {
            ListLock<true> lock(list_space->texture_lock);
            if (bound_texture) bound_texture->release();
            if (bound_texture_1d) bound_texture_1d->release();
            if (bound_texture_array) bound_texture_array->release();
            if (bound_texture_cube) bound_texture_cube->release();
            if (bound_texture_3d) bound_texture_3d->release();
            for (auto &image : programmable.images)
                if (image.texture) image.texture->release();
            for (auto &entry : programmable.framebuffers)
                for (auto &color : entry.second.colors)
                    if (color.texture) color.texture->release();
        }
        if (list_space)
            list_space->release();
    }

    bool has_depth() const
    {
        if (programmable.draw_framebuffer)
            return programmable.framebuffers.at(programmable.draw_framebuffer).depth != 0;
        return depth_format(pixel_format).bits != 0;
    }

    bool has_stencil() const
    {
        return !programmable.draw_framebuffer && depth_format(pixel_format).stencil_bits != 0;
    }

    D3D11_RECT surface_scissor(UINT width, UINT height) const
    {
        const auto clamp_x = [&](INT64 x) { return static_cast<LONG>(std::clamp<INT64>(x, 0, width)); };
        const auto clamp_y = [&](INT64 y) { return static_cast<LONG>(std::clamp<INT64>(y, 0, height)); };
        const INT64 top = static_cast<INT64>(height) - scissor.y;
        return {clamp_x(scissor.x), clamp_y(top - scissor.height),
                clamp_x(static_cast<INT64>(scissor.x) + scissor.width), clamp_y(top)};
    }

    D3D11_RECT drawable_scissor() const { return surface_scissor(drawable->width, drawable->height); }

    bool prepare_draw_shaders()
    {
        if (!drawable->tried_draw) {
            drawable->tried_draw = true;
            initialize_draw();
        }
        return drawable->vertex_buffer != nullptr;
    }

    HRESULT draw_clear(const D3D11_RECT &rect, ID3D11RenderTargetView *color_target,
                       ID3D11DepthStencilView *depth_target, UINT aspects, UINT8 stencil_mask);

    void invalidate_depth_state()
    {
        depth_dirty = true;
    }

    HRESULT acquire_depth_state()
    {
        if (depth_dirty) {
            drawable->discard_depth();
            depth_dirty = false;
        }
        if (drawable->depth_state)
            return S_OK;
        // GL_NEVER through GL_ALWAYS have the same order as D3D11's comparisons.
        D3D11_DEPTH_STENCIL_DESC desc = {};
        desc.DepthEnable = depth_test;
        desc.DepthWriteMask = depth_test && depth_write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        desc.DepthFunc = static_cast<D3D11_COMPARISON_FUNC>(
            D3D11_COMPARISON_NEVER + depth_func - GL_NEVER);
        desc.StencilEnable = stencil.enabled && has_stencil();
        desc.StencilReadMask = static_cast<UINT8>(stencil.read_mask);
        desc.StencilWriteMask = static_cast<UINT8>(stencil.write_mask);
        desc.FrontFace = {stencil_operation(stencil.fail), stencil_operation(stencil.depth_fail),
                          stencil_operation(stencil.pass), static_cast<D3D11_COMPARISON_FUNC>(
                              D3D11_COMPARISON_NEVER + stencil.func - GL_NEVER)};
        // GL 1.1 applies the same stencil function and operations to both faces.
        desc.BackFace = desc.FrontFace;
        return drawable->device->CreateDepthStencilState(&desc, &drawable->depth_state);
    }

    DWORD initialize_device()
    {
        HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1),
                                        reinterpret_cast<void **>(&drawable->factory));
        if (FAILED(hr))
            return static_cast<DWORD>(hr);
        LUID luid = {};
        bool attached = false;
        auto *selected = select_adapter(drawable->factory, nullptr, &backend->adapter_luid, luid, attached);
        if (!selected)
            return static_cast<DWORD>(DXGI_ERROR_NOT_FOUND);
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
        hr = D3D11CreateDevice(selected, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION,
            &drawable->device, nullptr, &drawable->immediate);
        selected->Release();
        if (FAILED(hr))
            return static_cast<DWORD>(hr);
        if (has_stencil()) {
            UINT support = 0;
            hr = drawable->device->CheckFormatSupport(depth_format(pixel_format).storage, &support);
            if (FAILED(hr))
                return static_cast<DWORD>(hr);
            if (!(support & D3D11_FORMAT_SUPPORT_DEPTH_STENCIL))
                return static_cast<DWORD>(DXGI_ERROR_UNSUPPORTED);
        }
        return ERROR_SUCCESS;
    }

    void release_buffers()
    {
        if (drawable->immediate && drawable->view)
            drawable->immediate->OMSetRenderTargets(0, nullptr, nullptr);
        drawable->release_buffers();
    }

    DWORD verify_surface_target(UINT width, UINT height) const
    {
        const HWND window = drawable->window;
        DWORD owner = 0;
        if (!drawable->live_window() || GetPropW(window, drawable_property) != drawable ||
            WindowFromDC(dc) != window || !GetWindowThreadProcessId(window, &owner) ||
            owner != GetCurrentProcessId())
            return ERROR_INVALID_WINDOW_HANDLE;
        if (GetPixelFormat(dc) != pixel_format)
            return ERROR_INVALID_PIXEL_FORMAT;
        RECT client = {};
        if (!GetClientRect(window, &client))
            return ERROR_INVALID_WINDOW_HANDLE;
        return client.right == static_cast<LONG>(width) && client.bottom == static_cast<LONG>(height) ?
            ERROR_SUCCESS : ERROR_RETRY;
    }

    DWORD initialize_swap_chain(UINT width, UINT height)
    {
        // Draw directly into the window's DXGI back buffer.
        DXGI_SWAP_CHAIN_DESC swap_desc = {};
        swap_desc.BufferDesc.Width = width;
        swap_desc.BufferDesc.Height = height;
        swap_desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        swap_desc.SampleDesc.Count = 1;
        swap_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        swap_desc.BufferCount = 1;
        swap_desc.OutputWindow = drawable->window;
        swap_desc.Windowed = TRUE;
        swap_desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        SurfaceSetup operation(*backend, *drawable);
        if (!operation.reserved)
            return ERROR_BUSY;
        IDXGISwapChain *created = nullptr;
        const HRESULT hr = operation.unlocked([&] {
            return drawable->factory->CreateSwapChain(drawable->device, &swap_desc, &created);
        });
        DWORD status = verify_surface_target(width, height);
        if (SUCCEEDED(hr) && status == ERROR_SUCCESS) {
            operation.unlocked([&] {
                return drawable->factory->MakeWindowAssociation(swap_desc.OutputWindow, DXGI_MWA_NO_ALT_ENTER);
            });
            status = verify_surface_target(width, height);
        }
        if (FAILED(hr) || status != ERROR_SUCCESS) {
            drawable->observe_status(static_cast<DWORD>(hr));
            if (created)
                operation.unlocked([&] { return created->Release(); });
            return status != ERROR_SUCCESS ? status : static_cast<DWORD>(hr);
        }
        drawable->swap = created;
        drawable->width = width;
        drawable->height = height;
        return ERROR_SUCCESS;
    }

    DWORD acquire_buffers()
    {
        HRESULT hr = drawable->swap->GetBuffer(0, __uuidof(ID3D11Texture2D),
                             reinterpret_cast<void **>(&drawable->target));
        if (FAILED(hr))
            return static_cast<DWORD>(hr);
        hr = drawable->device->CreateRenderTargetView(drawable->target, nullptr, &drawable->view);
        if (FAILED(hr)) {
            release_buffers();
            return static_cast<DWORD>(hr);
        }
        if (srgb_capable(pixel_format)) {
            // Both views alias the UNORM swap buffer. Its stored bytes go directly to Present.
            D3D11_RENDER_TARGET_VIEW_DESC srgb_desc = {};
            srgb_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            srgb_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            hr = drawable->device->CreateRenderTargetView(drawable->target, &srgb_desc, &drawable->srgb_view);
            if (FAILED(hr)) {
                release_buffers();
                return static_cast<DWORD>(hr);
            }
        }
        D3D11_TEXTURE2D_DESC desc = {};
        drawable->target->GetDesc(&desc);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.MiscFlags = 0;
        hr = drawable->device->CreateTexture2D(&desc, nullptr, &drawable->readback);
        if (FAILED(hr)) {
            release_buffers();
            return static_cast<DWORD>(hr);
        }
        // Keep the last successfully presented image independently of DXGI's
        // discard-model back buffer. front_pending is captured before Present
        // and published only after Present succeeds.
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        desc.CPUAccessFlags = 0;
        hr = drawable->device->CreateTexture2D(&desc, nullptr, &drawable->front);
        ID3D11RenderTargetView *initial_front_view = nullptr;
        if (SUCCEEDED(hr))
            hr = drawable->device->CreateRenderTargetView(drawable->front, nullptr, &initial_front_view);
        if (SUCCEEDED(hr)) {
            const FLOAT initial_front[4] = {};
            drawable->immediate->ClearRenderTargetView(initial_front_view, initial_front);
            initial_front_view->Release();
            initial_front_view = nullptr;
            drawable->has_front_pixels = true; // Valid, initialized front image before first Present.
        }
        if (initial_front_view)
            initial_front_view->Release();
        desc.BindFlags = 0;
        if (SUCCEEDED(hr))
            hr = drawable->device->CreateTexture2D(&desc, nullptr, &drawable->front_pending);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (SUCCEEDED(hr))
            hr = drawable->device->CreateTexture2D(&desc, nullptr, &drawable->front_readback);
        if (FAILED(hr)) {
            release_buffers();
            return static_cast<DWORD>(hr);
        }
        if (depth_format(pixel_format).bits) {
            desc.Format = depth_format(pixel_format).storage;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
            desc.CPUAccessFlags = 0;
            ID3D11Texture2D *depth = nullptr;
            hr = drawable->device->CreateTexture2D(&desc, nullptr, &depth);
            if (SUCCEEDED(hr)) {
                hr = drawable->device->CreateDepthStencilView(depth, nullptr, &drawable->depth_view);
                depth->Release();
            }
            if (FAILED(hr)) {
                release_buffers();
                return static_cast<DWORD>(hr);
            }
        }
        return ERROR_SUCCESS;
    }

    DWORD resize_buffers(UINT new_width, UINT new_height)
    {
        if (new_width == drawable->width && new_height == drawable->height)
            return drawable->readback ? ERROR_SUCCESS : acquire_buffers();
        SurfaceSetup operation(*backend, *drawable);
        if (!operation.reserved)
            return ERROR_BUSY;
        if (!viewport_set) {
            viewport_set = true;
            viewport_width = drawable->width;
            viewport_height = drawable->height;
        }
        release_buffers();
        const HRESULT hr = operation.unlocked([&] {
            return drawable->swap->ResizeBuffers(0, new_width, new_height, DXGI_FORMAT_UNKNOWN, 0);
        });
        const DWORD status = verify_surface_target(new_width, new_height);
        drawable->observe_status(static_cast<DWORD>(hr));
        if (SUCCEEDED(hr)) {
            // ResizeBuffers has already changed this chain, even if a newer
            // client extent requires another attempt before publishing views.
            drawable->width = new_width;
            drawable->height = new_height;
        }
        if (status != ERROR_SUCCESS)
            return status;
        if (FAILED(hr))
            return static_cast<DWORD>(hr);
        return acquire_buffers();
    }

    bool initialize_draw(ID3D11PixelShader **shader = nullptr, TextureMode texture_mode = TextureMode::none, bool two_sided_draw = false, bool use_fog = true, bool alpha_test_draw = false, bool stippled = false, bool line_stippled = false, bool texture_1d = false, bool clamp_s = false, bool clamp_t = false, unsigned min_linear = 0, bool mag_linear = false, bool logic_fallback_draw = false)
    {
        HMODULE compiler = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr,
                                          LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!compiler)
            return false;
        const auto compile = reinterpret_cast<decltype(&D3DCompile)>(
            GetProcAddress(compiler, "D3DCompile"));
        const char source[] =
            "struct V { float4 p : SV_Position; float4 c : COLOR; float4 uv : TEXCOORD0;"
            " float fogCoord : TEXCOORD1; float4 back : COLOR1; noperspective float2 lineOrigin : TEXCOORD2; noperspective float2 lineDirection : TEXCOORD3; nointerpolation uint linePhase : TEXCOORD4; };"
            "V vs(float4 p : POSITION, float4 c : COLOR, float4 uv : TEXCOORD0,"
            " float fogCoord : TEXCOORD1, float4 back : COLOR1, float2 lineOrigin : TEXCOORD2,"
            " float2 lineDirection : TEXCOORD3, uint linePhase : TEXCOORD4) {"
            " V o; o.p = p; o.c = c; o.uv = uv; o.fogCoord = fogCoord; o.back = back; o.lineOrigin = lineOrigin; o.lineDirection = lineDirection; o.linePhase = linePhase; return o; }"
            "cbuffer Fragment : register(b0) { float4 fogColor; float scale, offset, density, mode;"
            " float explicitCoord, alphaFunc, alphaRef; uint height; uint4 pattern[8]; float4 envColor;"
            " uint linePattern, lineFactor, lineEnabled, textureFormat; };"
            "Texture2D<uint4> previousColor : register(t1);"
            "cbuffer Logic : register(b1) { uint logicOperation; uint3 logicPadding; };"
            "float4 shade(float4 c, float fogCoord, float2 position, float2 lineOrigin, float2 lineDirection, uint linePhase) {\n"
            "#if STIPPLE\n"
            " uint y = (height - 1u - (uint)position.y) & 31u;"
            " uint bits = pattern[y >> 2][y & 3u];"
            " if (((bits >> ((uint)position.x & 31u)) & 1u) == 0u) discard;\n"
            "#endif\n"
            "#if LINE_STIPPLE\n"
            // SV_Position has a top-left origin; the legacy GL line direction
            // is expressed in bottom-left window coordinates.
            " float2 delta = float2(position.x - lineOrigin.x, height - position.y - lineOrigin.y);"
            " float along = dot(delta, lineDirection);"
            " uint step = linePhase + (uint)max(0.0, floor(along));"
            " uint bit = (step / max(lineFactor, 1u)) & 15u;"
            " if (lineEnabled != 0u && ((linePattern >> bit) & 1u) == 0u) discard;\n"
            "#endif\n"

            "#if ALPHA_TEST\n"
            // The ICD exposes eight alpha bits. Compare in the drawable's
            // fixed-point precision, before blending or depth/stencil writes.
            " float a = round(saturate(c.a) * 255.0);"
            " float ref = round(alphaRef * 255.0);"
            // The comparison enums are contiguous from GL_NEVER through GL_ALWAYS.
            " bool accepted = alphaFunc == 7 || (alphaFunc == 1 && a < ref) ||"
            " (alphaFunc == 2 && a == ref) || (alphaFunc == 3 && a <= ref) ||"
            " (alphaFunc == 4 && a > ref) || (alphaFunc == 5 && a != ref) ||"
            " (alphaFunc == 6 && a >= ref);"
            " clip(accepted ? 1.0 : -1.0);\n"
            "#endif\n"
            "#if USE_FOG\n"
            // The depth source uses the magnitude of eye-space Z. Explicit coordinates retain their sign.
            " float z = explicitCoord ? fogCoord : abs(fogCoord);"
            " float d = density * z;"
            // GL_LINEAR = 9729 and GL_EXP = 2048. GL_EXP2 is the remaining mode.
            " float f = mode == 9729 ? z * scale + offset"
            "   : exp(mode == 2048 ? -d : -d*d);"
            " c.rgb = lerp(fogColor.rgb, c.rgb, saturate(f));\n"
            "#endif\n"
            "#if LOGIC_FALLBACK\n"
            // The canonical GL operation indices are the four-bit truth table
            // in (source,destination) order 11,10,01,00. A straight-line Boolean
            // form also avoids compiler SSA failures after stipple discard.
            " uint4 logicSource = (uint4)floor(saturate(c) * 255.0 + 0.5);"
            " uint4 logicDestination = previousColor.Load(int3((int2)position, 0));"
            " uint4 invertedSource=~logicSource&255u, invertedDestination=~logicDestination&255u;"
            " uint4 logicResult=(logicSource&logicDestination&(0u-(logicOperation&1u)))"
            " |(logicSource&invertedDestination&(0u-((logicOperation>>1)&1u)))"
            " |(invertedSource&logicDestination&(0u-((logicOperation>>2)&1u)))"
            " |(invertedSource&invertedDestination&(0u-((logicOperation>>3)&1u)));"
            " c=(float4)logicResult * (1.0/255.0);\n"
            "#endif\n"
            " return c; }\n"
            "#if TWO_SIDED\n"
            "#define FACING , bool front : SV_IsFrontFace\n"
            "#define PRIMARY (front ? i.c : i.back)\n"
            "#else\n"
            "#define FACING\n"
            "#define PRIMARY i.c\n"
            "#endif\n"
            "float4 ps(V i FACING) : SV_Target {"
            " return shade(PRIMARY, i.fogCoord, i.p.xy, i.lineOrigin, i.lineDirection, i.linePhase); }"
            "SamplerState pointOrLinear : register(s0);"
            "float4 logicalTexel(float4 t) {"
            " if(textureFormat==6406u) return float4(1,1,1,t.a);"
            " if(textureFormat==6407u) return float4(t.rgb,1);"
            " if(textureFormat==6409u) return float4(t.rrr,1);"
            " if(textureFormat==6410u) return float4(t.rrr,t.a);"
            " if(textureFormat==32841u) return t.rrrr; return t; }"

            "\n#if TEXTURE_1D\n"
            "Texture1D image : register(t0);"
            "float4 sampleImage(float2 uv) { float gx=ddx(uv.x), gy=ddy(uv.x); float s=uv.x;\n"
            "#if CLAMP_S || HALF_CROSSOVER\n"
            " uint width,levels; image.GetDimensions(0,width,levels); float rho=max(abs(gx),abs(gy))*width; bool nearest=(rho>(HALF_CROSSOVER?1.41421356237:1.0))?(!MIN_LINEAR):(!MAG_LINEAR);\n"
            "#endif\n"
            "#if CLAMP_S\n"
            " s=saturate(s); if(nearest && s>=1.0) s=1.0-0.5/width;\n"
            "#endif\n"
            "#if HALF_CROSSOVER\n"
            " if(rho<=1.41421356237) return logicalTexel(image.SampleLevel(pointOrLinear,s,0.0)); return logicalTexel(image.SampleLevel(pointOrLinear,s,log2(rho)));\n"
            "#endif\n"
            " return logicalTexel(image.SampleGrad(pointOrLinear,s,gx,gy)); }\n"
            "#else\n"
            "Texture2D image : register(t0);"
            "float4 sampleImage(float2 uv) { float2 gx=ddx(uv), gy=ddy(uv), coord=uv;\n"
            "#if CLAMP_S || CLAMP_T || HALF_CROSSOVER\n"
            " uint width,height,levels; image.GetDimensions(0,width,height,levels); float2 texSize=float2(width,height); float rho=max(length(gx*texSize),length(gy*texSize)); bool nearest=(rho>(HALF_CROSSOVER?1.41421356237:1.0))?(!MIN_LINEAR):(!MAG_LINEAR);\n"
            "#endif\n"
            "#if CLAMP_S\n"
            " coord.x=saturate(coord.x); if(nearest && coord.x>=1.0) coord.x=1.0-0.5/width;\n"
            "#endif\n"
            "#if CLAMP_T\n"
            " coord.y=saturate(coord.y); if(nearest && coord.y>=1.0) coord.y=1.0-0.5/height;\n"
            "#endif\n"
            "#if HALF_CROSSOVER\n"
            " if(rho<=1.41421356237) return logicalTexel(image.SampleLevel(pointOrLinear,coord,0.0)); return logicalTexel(image.SampleLevel(pointOrLinear,coord,log2(rho)));\n"
            "#endif\n"
            " return logicalTexel(image.SampleGrad(pointOrLinear,coord,gx,gy)); }\n"
            "#endif\n"
            "float4 sample_ps(V i FACING) : SV_Target {"
            " return shade(PRIMARY * sampleImage(i.uv.xy / i.uv.w), i.fogCoord, i.p.xy, i.lineOrigin, i.lineDirection, i.linePhase); }"
            "float4 decal_ps(V i FACING) : SV_Target {"
            " float4 c = PRIMARY; float4 texel = sampleImage(i.uv.xy / i.uv.w);"
            " return shade(float4(lerp(c.rgb, texel.rgb, texel.a), c.a), i.fogCoord, i.p.xy, i.lineOrigin, i.lineDirection, i.linePhase); }"
            "float4 replace_rgba_ps(V i FACING) : SV_Target {"
            " return shade(sampleImage(i.uv.xy / i.uv.w), i.fogCoord, i.p.xy, i.lineOrigin, i.lineDirection, i.linePhase); }"
            "float4 replace_rgb_ps(V i FACING) : SV_Target {"
            " return shade(float4(sampleImage(i.uv.xy / i.uv.w).rgb, PRIMARY.a), i.fogCoord, i.p.xy, i.lineOrigin, i.lineDirection, i.linePhase); }"
            "float4 blend_rgb_ps(V i FACING) : SV_Target {"
            " float4 t=sampleImage(i.uv.xy/i.uv.w); return shade(float4(lerp(PRIMARY.rgb,envColor.rgb,t.rgb),PRIMARY.a),i.fogCoord,i.p.xy,i.lineOrigin,i.lineDirection,i.linePhase); }"
            "float4 blend_rgba_ps(V i FACING) : SV_Target {"
            " float4 t=sampleImage(i.uv.xy/i.uv.w); return shade(float4(lerp(PRIMARY.rgb,envColor.rgb,t.rgb),PRIMARY.a*t.a),i.fogCoord,i.p.xy,i.lineOrigin,i.lineDirection,i.linePhase); }"
            "float4 replace_alpha_ps(V i FACING) : SV_Target {"
            " return shade(float4(PRIMARY.rgb,sampleImage(i.uv.xy/i.uv.w).a),i.fogCoord,i.p.xy,i.lineOrigin,i.lineDirection,i.linePhase); }"
            "float4 blend_intensity_ps(V i FACING) : SV_Target {"
            " float t=sampleImage(i.uv.xy/i.uv.w).r; return shade(lerp(PRIMARY,envColor,t),i.fogCoord,i.p.xy,i.lineOrigin,i.lineDirection,i.linePhase); }";
        if (shader) {
            const char *entries[] = {"ps", "sample_ps", "decal_ps", "replace_rgba_ps", "replace_rgb_ps", "blend_rgb_ps", "blend_rgba_ps", "replace_alpha_ps", "blend_intensity_ps"};
            static_assert(ARRAYSIZE(entries) == static_cast<unsigned>(TextureMode::count));
            const D3D_SHADER_MACRO macros[] = {
                {"STIPPLE", stippled ? "1" : "0"},
                {"LINE_STIPPLE", line_stippled ? "1" : "0"},
                {"USE_FOG", use_fog && fog_enabled ? "1" : "0"},
                {"ALPHA_TEST", alpha_test_draw ? "1" : "0"},
                {"TWO_SIDED", two_sided_draw ? "1" : "0"},
                {"TEXTURE_1D", texture_1d ? "1" : "0"},
                {"CLAMP_S", clamp_s ? "1" : "0"},
                {"CLAMP_T", clamp_t ? "1" : "0"},
                {"MIN_LINEAR", min_linear == 1 ? "1" : "0"},
                {"HALF_CROSSOVER", min_linear == 2 && mag_linear ? "1" : "0"},
                {"MAG_LINEAR", mag_linear ? "1" : "0"}, {"LOGIC_FALLBACK", logic_fallback_draw ? "1" : "0"}, {nullptr, nullptr}
            };
            ID3DBlob *pixel = nullptr;
            HRESULT pixel_hr = compile ? compile(source, sizeof(source) - 1, nullptr, macros, nullptr,
                entries[static_cast<unsigned>(texture_mode)], "ps_4_0", 0, 0, &pixel, nullptr) : E_FAIL;
            if (SUCCEEDED(pixel_hr))
                pixel_hr = drawable->device->CreatePixelShader(pixel->GetBufferPointer(),
                    pixel->GetBufferSize(), nullptr, shader);
            const bool ok = SUCCEEDED(pixel_hr);
            if (!ok) SetLastError(static_cast<DWORD>(pixel_hr));
            if (pixel) pixel->Release();
            FreeLibrary(compiler);
            return ok;
        }
        const D3D11_INPUT_ELEMENT_DESC elements[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32_FLOAT, 0, offsetof(Vertex, fog_coord), D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, back_color), D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, line_origin), D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 3, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, line_direction), D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 4, DXGI_FORMAT_R32_UINT, 0, offsetof(Vertex, line_phase), D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        ID3DBlob *vertex = nullptr;
        D3D11_BUFFER_DESC vertices_desc = {};
        // A triangle clipped by the user plane and both Z planes can
        // produce six vertices, then four triangles in the upload.
        vertices_desc.ByteWidth = 6 * sizeof(vertices);
        vertices_desc.Usage = D3D11_USAGE_DYNAMIC;
        vertices_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        vertices_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        const HRESULT vertex_hr = compile ? compile(source, sizeof(source) - 1, nullptr, nullptr, nullptr,
                              "vs", "vs_4_0", 0, 0, &vertex, nullptr) : E_FAIL;
        const bool ok = SUCCEEDED(vertex_hr) &&
            SUCCEEDED(drawable->device->CreateVertexShader(vertex->GetBufferPointer(),
                      vertex->GetBufferSize(), nullptr, &drawable->vs)) &&
            SUCCEEDED(drawable->device->CreateInputLayout(elements, ARRAYSIZE(elements),
                      vertex->GetBufferPointer(), vertex->GetBufferSize(), &drawable->layout)) &&
            SUCCEEDED(drawable->device->CreateBuffer(&vertices_desc, nullptr, &drawable->vertex_buffer));
        if (vertex) vertex->Release();
        FreeLibrary(compiler);
        return ok;
    }
};

HRESULT Context::draw_clear(const D3D11_RECT &rect, ID3D11RenderTargetView *color_target,
                            ID3D11DepthStencilView *depth_target, UINT aspects, UINT8 stencil_mask)
{
    const bool color_clear = color_target != nullptr;
    if (!prepare_draw_shaders())
        return E_FAIL;
    // Use the untextured, unfogged color shader for a scissored color clear.
    auto *&shader = drawable->pixel_shaders[0][0][0][0][0][0][0][0][0][0][0];
    if (color_clear && !shader && !initialize_draw(&shader, TextureMode::none, false, false))
        return E_FAIL;

    D3D11_DEPTH_STENCIL_DESC desc = {};
    desc.DepthEnable = !!(aspects & D3D11_CLEAR_DEPTH);
    desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    desc.DepthFunc = D3D11_COMPARISON_ALWAYS;
    desc.StencilEnable = !!(aspects & D3D11_CLEAR_STENCIL);
    desc.StencilReadMask = D3D11_DEFAULT_STENCIL_READ_MASK;
    desc.StencilWriteMask = stencil_mask;
    desc.FrontFace = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP,
                      D3D11_STENCIL_OP_REPLACE, D3D11_COMPARISON_ALWAYS};
    desc.BackFace = desc.FrontFace;
    ID3D11DepthStencilState *state = nullptr;
    HRESULT hr = drawable->device->CreateDepthStencilState(&desc, &state);
    if (FAILED(hr))
        return hr;
    ID3D11BlendState *write_mask_state = nullptr;
    if (color_clear && color_write_mask != D3D11_COLOR_WRITE_ENABLE_ALL) {
        D3D11_BLEND_DESC blend_desc = {};
        blend_desc.RenderTarget[0] = {FALSE, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD,
            D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, color_write_mask};
        hr = drawable->device->CreateBlendState(&blend_desc, &write_mask_state);
        if (FAILED(hr)) {
            state->Release();
            return hr;
        }
    }
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    hr = drawable->immediate->Map(drawable->vertex_buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (SUCCEEDED(hr)) {
        const FLOAT z = static_cast<FLOAT>(depth_clear_value);
        Vertex vertices[4] = {};
        const GLfloat corners[4][2] = {{-1, -1}, {-1, 1}, {1, -1}, {1, 1}};
        for (unsigned i = 0; i < ARRAYSIZE(vertices); ++i) {
            std::copy_n(corners[i], 2, vertices[i].position);
            vertices[i].position[2] = z;
            vertices[i].position[3] = 1;
            std::copy_n(color, 4, vertices[i].color);
        }
        memcpy(mapped.pData, vertices, sizeof(vertices));
        drawable->immediate->Unmap(drawable->vertex_buffer, 0);

        // The viewport defines the clear region independently of GL's draw viewport.
        const D3D11_VIEWPORT viewport = {static_cast<FLOAT>(rect.left), static_cast<FLOAT>(rect.top),
            static_cast<FLOAT>(rect.right - rect.left), static_cast<FLOAT>(rect.bottom - rect.top), 0, 1};
        const UINT stride = sizeof(Vertex), offset = 0;
        drawable->immediate->IASetInputLayout(drawable->layout);
        drawable->immediate->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        drawable->immediate->IASetVertexBuffers(0, 1, &drawable->vertex_buffer, &stride, &offset);
        drawable->immediate->VSSetShader(drawable->vs, nullptr, 0);
        drawable->immediate->PSSetShader(color_clear ? shader : nullptr, nullptr, 0);
        drawable->immediate->RSSetState(nullptr);
        drawable->immediate->RSSetViewports(1, &viewport);
        drawable->immediate->OMSetBlendState(write_mask_state, nullptr, UINT_MAX);
        drawable->immediate->OMSetDepthStencilState(state, static_cast<UINT8>(stencil.clear_value));
        drawable->immediate->OMSetRenderTargets(color_clear ? 1 : 0, color_clear ? &color_target : nullptr,
                                      aspects ? depth_target : nullptr);
        drawable->immediate->Draw(ARRAYSIZE(vertices), 0);
    }
    if (write_mask_state) write_mask_state->Release();
    state->Release();
    return hr;
}

D3D11_TEXTURE_ADDRESS_MODE texture_address_mode(GLenum wrap)
{
    switch (wrap) {
    case GL_CLAMP:
    case GL_CLAMP_TO_BORDER: return D3D11_TEXTURE_ADDRESS_BORDER;
    case GL_CLAMP_TO_EDGE: return D3D11_TEXTURE_ADDRESS_CLAMP;
    case GL_MIRRORED_REPEAT: return D3D11_TEXTURE_ADDRESS_MIRROR;
    default: return D3D11_TEXTURE_ADDRESS_WRAP;
    }
}

bool texture_wrap_mode(GLfloat value)
{
    return value == GL_REPEAT || value == GL_CLAMP || value == GL_CLAMP_TO_EDGE ||
        value == GL_CLAMP_TO_BORDER || value == GL_MIRRORED_REPEAT;
}

bool core_is_integer_format(GLenum internal);

HRESULT Context::acquire_texture(ID3D11ShaderResourceView **srv, ID3D11SamplerState **sampler, GLenum &format, GLenum &selected_target, bool shader_texture, bool texture_locked)
{
    const GLenum target = shader_texture || texture_enabled ? GL_TEXTURE_2D :
        texture_1d_enabled ? GL_TEXTURE_1D : GL_NONE;
    selected_target = target;
    if (target == GL_NONE) return S_OK;
    std::optional<ListLock<false>> texture_lock;
    if (!texture_locked) texture_lock.emplace(list_space->texture_lock);
    const Texture &image = texture(target);
    const unsigned target_index = target == GL_TEXTURE_1D ? 1u : 0u;
    auto *&sample_view = drawable->sample_view[target_index];
    const auto &base = image.levels[0];
    if (!base.rgba() || (shader_texture && core_is_integer_format(base.requested_format))) return S_OK;

    const auto *sampler_object = shader_texture && programmable.sampler ?
        &programmable.samplers.at(programmable.sampler) : nullptr;
    const GLenum filter = sampler_object ? sampler_object->min_filter : image.min_filter;
    const auto *border = sampler_object ? sampler_object->border_color : image.border_color;
    const bool mipmapped = filter != GL_NEAREST && filter != GL_LINEAR;
    D3D11_SUBRESOURCE_DATA data[max_texture_levels] = {};
    data[0] = {base.rgba(), base.width * 4, 0};
    UINT levels = 1;
    LONG64 revision = texture_level_revision(image, base);
    UINT width = base.width, height = base.height;
    while (mipmapped && (width > 1 || height > 1) &&
           (!image.immutable_levels || levels < image.immutable_levels)) {
        width = width > 1 ? width / 2 : 1;
        height = height > 1 ? height / 2 : 1;
        const auto &level = image.levels[levels];
        if (!level.rgba() || level.width != width || level.height != height ||
            level.format != base.format || texture_internal_format(level) != texture_internal_format(base))
            return S_OK;
        revision = std::max(revision, texture_level_revision(image, level));
        data[levels++] = {level.rgba(), width * 4, 0};
    }

    // A non-mipmapped filter needs a view restricted to level zero.
    if (drawable->sample_revision[target_index] != revision || drawable->sample_levels[target_index] != levels) {
        ID3D11ShaderResourceView *view = nullptr;
        HRESULT hr;
        if (target == GL_TEXTURE_1D) {
            D3D11_TEXTURE1D_DESC desc = {};
            desc.Width = base.width;
            desc.MipLevels = levels;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.Usage = D3D11_USAGE_IMMUTABLE;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            ID3D11Texture1D *texture = nullptr;
            hr = drawable->device->CreateTexture1D(&desc, data, &texture);
            if (FAILED(hr))
                return hr;
            hr = drawable->device->CreateShaderResourceView(texture, nullptr, &view);
            texture->Release();
        } else {
            D3D11_TEXTURE2D_DESC desc = {};
            desc.Width = base.width;
            desc.Height = base.height;
            desc.MipLevels = levels;
            desc.ArraySize = desc.SampleDesc.Count = 1;
            desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            desc.Usage = D3D11_USAGE_IMMUTABLE;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            ID3D11Texture2D *texture = nullptr;
            hr = drawable->device->CreateTexture2D(&desc, data, &texture);
            if (FAILED(hr))
                return hr;
            hr = drawable->device->CreateShaderResourceView(texture, nullptr, &view);
            texture->Release();
        }
        if (FAILED(hr))
            return hr;
        if (sample_view) sample_view->Release();
        sample_view = view;
        drawable->sample_revision[target_index] = revision;
        drawable->sample_levels[target_index] = levels;
    }
    const unsigned min_linear = filter == GL_LINEAR || filter == GL_LINEAR_MIPMAP_NEAREST ||
                                filter == GL_LINEAR_MIPMAP_LINEAR;
    const unsigned mip_linear = filter == GL_NEAREST_MIPMAP_LINEAR ||
                                filter == GL_LINEAR_MIPMAP_LINEAR;
    const unsigned mag_linear = (sampler_object ? sampler_object->mag_filter : image.mag_filter) == GL_LINEAR;
    const auto address_u = texture_address_mode(sampler_object ? sampler_object->wrap_s : image.wrap_s);
    const auto address_v = texture_address_mode(sampler_object ? sampler_object->wrap_t : image.wrap_t);
    const auto address_w = texture_address_mode(sampler_object ? sampler_object->wrap_r : image.wrap_r);
    const unsigned wrap_key = (address_u == D3D11_TEXTURE_ADDRESS_BORDER ? 1u : 0u) |
        (address_v == D3D11_TEXTURE_ADDRESS_BORDER ? 2u : 0u) |
        (address_w == D3D11_TEXTURE_ADDRESS_BORDER ? 4u : 0u);
    const unsigned address_key = address_u | (address_v << 3) | (address_w << 6);
    const unsigned sampler_index = 64 * target_index + 8 * wrap_key + 4 * min_linear + 2 * mag_linear + mip_linear;
    const GLfloat max_lod = sampler_object ? sampler_object->max_lod : D3D11_FLOAT32_MAX;
    const std::array<GLfloat, 3> lod = sampler_object ?
        std::array<GLfloat, 3>{std::min(sampler_object->min_lod, max_lod), max_lod,
            std::clamp(sampler_object->lod_bias, -16.0f, 15.99f)} :
        std::array<GLfloat, 3>{0.0f, max_lod, 0.0f};
    auto &state = drawable->samplers[sampler_index];
    if (state && (drawable->sampler_addresses[sampler_index] != address_key ||
        drawable->sampler_lod[sampler_index] != lod ||
        (wrap_key && memcmp(drawable->sampler_borders[sampler_index], border, sizeof(image.border_color))))) {
        state->Release();
        state = nullptr;
    }
    if (!state) {
        D3D11_SAMPLER_DESC desc = {};
        desc.Filter = D3D11_ENCODE_BASIC_FILTER(min_linear, mag_linear,
            mip_linear, D3D11_FILTER_REDUCTION_TYPE_STANDARD);
        desc.AddressU = address_u;
        desc.AddressV = address_v;
        desc.AddressW = address_w;
        memcpy(desc.BorderColor, border, sizeof(desc.BorderColor));
        desc.MaxAnisotropy = 1;
        desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
        desc.MinLOD = lod[0];
        desc.MaxLOD = lod[1];
        desc.MipLODBias = lod[2];
        const HRESULT hr = drawable->device->CreateSamplerState(&desc, &state);
        if (FAILED(hr))
            return hr;
        drawable->sampler_addresses[sampler_index] = address_key;
        drawable->sampler_lod[sampler_index] = lod;
        memcpy(drawable->sampler_borders[sampler_index], border, sizeof(image.border_color));
    }
    format = texture_logical_format(base);
    *srv = sample_view;
    *sampler = state;
    return S_OK;
}

thread_local Context *current = nullptr;
thread_local UINT_PTR binding_serial = 0;
SRWLOCK contexts_lock = SRWLOCK_INIT;
Context *contexts = nullptr;
osvgpu_gl_context_handle next_handle = 1;
UINT_PTR next_window_generation = 1;
Drawable *reserved_drawables = nullptr;

// The caller holds contexts_lock. Returning the link also lets deletion unlink it.
Context **find_context(osvgpu_gl_context_handle handle)
{
    Context **link = &contexts;
    while (*link && (*link)->handle != handle)
        link = &(*link)->next;
    return link;
}

// Accessed only with contexts_lock held. A reservation stays discoverable
// even if every ordinary context reference to the backend is deleted.
void reserve_window(Drawable *d)
{
    d->reserved_next = reserved_drawables;
    reserved_drawables = d;
}

void unreserve_window(Drawable *d)
{
    auto **link = &reserved_drawables;
    while (*link != d)
        link = &(*link)->reserved_next;
    *link = d->reserved_next;
    d->reserved_next = nullptr;
}

// Unlink under the registry/backend locks and destroy GPU storage once
// the caller has released both. The queues themselves need no allocation.
struct RetiredDrawables {
    Drawable *drawables = nullptr;
    Backend *backends = nullptr;

    void add(Drawable *d)
    {
        // A recycled HWND must not start a new swap chain until the old
        // chain's final driver-owned release, even across generations.
        if (d->swap || d->device || (d->live_window() && d->generation)) {
            d->reserved_retirement = true;
            reserve_window(d);
        }
        d->next = drawables;
        drawables = d;
    }

    void drain()
    {
        while (drawables) {
            auto *d = drawables;
            drawables = d->next;
            d->release_device_storage();
            if (d->reserved_retirement) {
                AcquireSRWLockExclusive(&contexts_lock);
                unreserve_window(d);
                ReleaseSRWLockExclusive(&contexts_lock);
            }
            delete d;
        }
        while (backends) {
            auto *backend = backends;
            backends = backend->retired_next;
            delete backend;
        }
    }

    ~RetiredDrawables() { drain(); }
};

// Ownership of detached work is transferred only while holding contexts_lock.
Drawable *pending_drawables = nullptr;
Backend *pending_backends = nullptr;

void defer_retirement(RetiredDrawables &work)
{
    while (work.drawables) {
        auto *drawable = work.drawables;
        work.drawables = drawable->next;
        drawable->next = pending_drawables;
        pending_drawables = drawable;
    }
    while (work.backends) {
        auto *backend = work.backends;
        work.backends = backend->retired_next;
        backend->retired_next = pending_backends;
        pending_backends = backend;
    }
}

void drain_pending_retirement()
{
    RetiredDrawables work;
    AcquireSRWLockExclusive(&contexts_lock);
    work.drawables = std::exchange(pending_drawables, nullptr);
    work.backends = std::exchange(pending_backends, nullptr);
    ReleaseSRWLockExclusive(&contexts_lock);
    work.drain();
}

void release_backend(Backend *backend, RetiredDrawables &retired)
{
    if (--backend->refs)
        return;
    while (backend->drawables) {
        auto *d = backend->drawables;
        backend->drawables = d->next;
        const bool registered = d->live_window() && GetPropW(d->window, drawable_property) == d;
        if (registered)
            RemovePropW(d->window, drawable_property);
        retired.add(d);
    }
    backend->retired_next = retired.backends;
    retired.backends = backend;
}

struct DrawableRundown {
    Backend *backend = nullptr;
    Drawable *drawable = nullptr;
    DrawableStorage storage;
};

// Context association and the drawable registry are protected by contexts_lock.
DWORD select_drawable(Context &context, HWND window, DrawableRundown &rundown,
                      RetiredDrawables &retired)
{
    for (auto *d = reserved_drawables; d; d = d->reserved_next)
        if (d != rundown.drawable && d->window == window)
            return ERROR_BUSY;
    auto *previous = context.backend;
    auto *backend = rundown.backend;
    auto *drawable = rundown.drawable;
    if (!drawable) {
        backend = previous && previous->adapter_error == ERROR_SUCCESS ? previous : nullptr;
        for (auto *peer = contexts; peer; peer = peer->next) {
            auto *owner = peer->binding_backend ? peer->binding_backend : peer->backend;
            if (!owner) continue;
            if (auto *found = owner->find(window)) {
                if (backend && backend != owner)
                    return ERROR_BUSY; // D3D objects belong to their original device.
                backend = owner;
                drawable = found;
                break;
            }
        }
    }

    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    bool owned_output = false;
    bool initial_window = false;
    std::unique_ptr<Backend> fresh;
    if (!backend) {
        LUID luid = {};
        const DWORD error = discover_adapter(monitor, luid, owned_output);
        if (error == ERROR_SUCCESS) {
            initial_window = true;
            for (auto *peer = contexts; peer; peer = peer->next) {
                auto *candidate = peer->binding_backend ? peer->binding_backend : peer->backend;
                if (candidate && candidate->adapter_error == ERROR_SUCCESS &&
                    candidate->pixel_format == context.pixel_format &&
                    same_adapter(candidate->adapter_luid, luid)) {
                    backend = candidate;
                    break;
                }
            }
        }
        if (!backend) {
            fresh.reset(new (std::nothrow) Backend(context.pixel_format, luid, error));
            if (!fresh) return ERROR_OUTOFMEMORY;
            backend = fresh.get();
        }
    }

    {
        BackendLock lock(backend);
        if (rundown.drawable && (!drawable->live_window() || GetPropW(window, drawable_property) != drawable))
            return ERROR_INVALID_WINDOW_HANDLE;
        const bool same_live_window = context.drawable && context.drawable->window == window &&
            context.drawable->live_window();
        if (backend->adapter_error == ERROR_SUCCESS && !initial_window) {
            const auto *origin = same_live_window ? context.drawable : drawable;
            const bool initial_fallback = origin &&
                (!context.drawable || same_live_window ||
                 (previous && previous->adapter_error != ERROR_SUCCESS)) &&
                origin->initial_fallback && origin->initial_fallback == monitor;
            owned_output = adapter_owns_current_output(backend->adapter_luid, monitor);
            if (!owned_output && !initial_fallback)
                return ERROR_INVALID_PIXEL_FORMAT;
        }
        if (same_live_window && context.drawable->loss_error != ERROR_SUCCESS)
            return ERROR_SUCCESS;

        if (drawable && drawable->configuring)
            return ERROR_BUSY;
        if (drawable && drawable->recreating && drawable != rundown.drawable)
            return ERROR_BUSY;
        auto *lost = drawable && drawable->loss_error != ERROR_SUCCESS ? drawable : nullptr;
        if (drawable && !drawable->recreating &&
            ((lost && drawable->tried_device) || drawable->device_error != ERROR_SUCCESS)) {
            // Keep the registered slot and backend alive during COM rundown.
            // No caller can initialize its replacement until rundown ends.
            drawable->recreating = true;
            reserve_window(drawable);
            context.binding_backend = backend;
            ++backend->refs;
            rundown.backend = backend;
            rundown.drawable = drawable;
            rundown.storage = std::exchange(static_cast<DrawableStorage &>(*drawable), {});
            return ERROR_SUCCESS;
        }
        if (!drawable || lost) {
            HANDLE generation = GetPropW(window, window_generation_property);
            if (!generation && backend->adapter_error == ERROR_SUCCESS) {
                if (!next_window_generation)
                    return ERROR_OUTOFMEMORY;
                generation = reinterpret_cast<HANDLE>(next_window_generation++);
                if (!SetPropW(window, window_generation_property, generation))
                    return GetLastError();
            }
            drawable = new (std::nothrow) Drawable{window, generation};
            if (!drawable) return ERROR_OUTOFMEMORY;
            // Failed discovery has no registered surface. Retry at next bind.
            if (backend->adapter_error == ERROR_SUCCESS &&
                !SetPropW(window, drawable_property, drawable)) {
                const DWORD status = GetLastError();
                delete drawable;
                return status;
            }
            if (lost)
                drawable->initial_fallback = lost->initial_fallback;
            else if (initial_window && !owned_output)
                drawable->initial_fallback = monitor;
            drawable->next = backend->drawables;
            backend->drawables = drawable;
        }
        if (owned_output)
            drawable->initial_fallback = nullptr;
        if (previous != backend) {
            ++backend->refs;
            context.backend = backend;
            fresh.release();
        }
        // A successful rebinding must flush the old immediate context, not
        // the destination (which may not have initialized its device yet).
        if (previous == backend && context.drawable && context.drawable != drawable) {
            context.flush_binding();
            // This GL state can change before the context next uses this device.
            if (context.drawable->active == context.handle)
                context.drawable->active = 0;
        }
        context.drawable = drawable;
    }
    if (previous && previous != backend)
        release_backend(previous, retired); // Only private failed discovery can be replaced.
    return ERROR_SUCCESS;
}

// Called with contexts_lock held. Reservation inspection and device teardown
// share the backend lock, and a presenting context remains in the list.
void retire_drawables(Backend *backend, RetiredDrawables &retired)
{
    BackendLock lock(backend);
    for (auto **link = &backend->drawables; *link;) {
        auto *d = *link;
        bool retained = false;
        for (auto *context = contexts; context; context = context->next)
            if (context->drawable == d) {
                retained = true;
                break;
            }
        const bool registered = d->live_window() && GetPropW(d->window, drawable_property) == d;
        if (!retained && !d->presenting && !d->recreating && !d->configuring &&
            (!registered || !d->initialized || d->loss_error != ERROR_SUCCESS)) {
            if (registered)
                RemovePropW(d->window, drawable_property);
            *link = d->next;
            retired.add(d);
        } else {
            link = &d->next;
        }
    }
}

// The caller holds contexts_lock and does not hold the backend lock.
void delete_context_storage(Context *context, RetiredDrawables &retired)
{
    auto *backend = context->backend;
    delete context;
    if (backend) {
        retire_drawables(backend, retired);
        release_backend(backend, retired);
    }
}

void queue_core_debug(Context &context, GLenum source, GLenum type, GLuint id, GLenum severity,
                      const char *text, size_t length);

void set_error(GLenum error)
{
    if (!current) return;
    if (current->error == GL_NO_ERROR) current->error = error;
    if (!current->core || !current->debug.output) return;
    const char *message;
    switch (error) {
    case GL_INVALID_ENUM: message = "GL_INVALID_ENUM"; break;
    case GL_INVALID_VALUE: message = "GL_INVALID_VALUE"; break;
    case GL_INVALID_OPERATION: message = "GL_INVALID_OPERATION"; break;
    case GL_INVALID_FRAMEBUFFER_OPERATION: message = "GL_INVALID_FRAMEBUFFER_OPERATION"; break;
    case GL_OUT_OF_MEMORY: message = "GL_OUT_OF_MEMORY"; break;
    case GL_STACK_OVERFLOW: message = "GL_STACK_OVERFLOW"; break;
    case GL_STACK_UNDERFLOW: message = "GL_STACK_UNDERFLOW"; break;
    default: return;
    }
    queue_core_debug(*current, GL_DEBUG_SOURCE_API, GL_DEBUG_TYPE_ERROR, error,
                     GL_DEBUG_SEVERITY_HIGH, message, strlen(message));
}

// D3D11's alpha operands cannot use the color versions of these factors.
struct BlendFactor {
    D3D11_BLEND rgb, alpha;
};

constexpr BlendFactor blend_factor(GLenum factor)
{
    switch (factor) {
    case GL_ZERO: return {D3D11_BLEND_ZERO, D3D11_BLEND_ZERO};
    case GL_ONE: return {D3D11_BLEND_ONE, D3D11_BLEND_ONE};
    case GL_SRC_COLOR: return {D3D11_BLEND_SRC_COLOR, D3D11_BLEND_SRC_ALPHA};
    case GL_ONE_MINUS_SRC_COLOR: return {D3D11_BLEND_INV_SRC_COLOR, D3D11_BLEND_INV_SRC_ALPHA};
    case GL_DST_COLOR: return {D3D11_BLEND_DEST_COLOR, D3D11_BLEND_DEST_ALPHA};
    case GL_ONE_MINUS_DST_COLOR: return {D3D11_BLEND_INV_DEST_COLOR, D3D11_BLEND_INV_DEST_ALPHA};
    case GL_SRC_ALPHA: return {D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_SRC_ALPHA};
    case GL_ONE_MINUS_SRC_ALPHA: return {D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA};
    case GL_DST_ALPHA: return {D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_DEST_ALPHA};
    case GL_ONE_MINUS_DST_ALPHA: return {D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_INV_DEST_ALPHA};
    case GL_SRC_ALPHA_SATURATE: return {D3D11_BLEND_SRC_ALPHA_SAT, D3D11_BLEND_ONE};
    default: return {};
    }
}

GLuint logic_operation_index(GLenum operation)
{
    switch (operation) {
    case GL_CLEAR: return 0; case GL_AND: return 1; case GL_AND_REVERSE: return 2;
    case GL_COPY: return 3; case GL_AND_INVERTED: return 4; case GL_NOOP: return 5;
    case GL_XOR: return 6; case GL_OR: return 7; case GL_NOR: return 8;
    case GL_EQUIV: return 9; case GL_INVERT: return 10; case GL_OR_REVERSE: return 11;
    case GL_COPY_INVERTED: return 12; case GL_OR_INVERTED: return 13; case GL_NAND: return 14;
    default: return 15;
    }
}

D3D11_LOGIC_OP d3d_logic_operation(GLenum operation)
{
    switch (operation) {
    case GL_CLEAR: return D3D11_LOGIC_OP_CLEAR;
    case GL_AND: return D3D11_LOGIC_OP_AND;
    case GL_AND_REVERSE: return D3D11_LOGIC_OP_AND_REVERSE;
    case GL_COPY: return D3D11_LOGIC_OP_COPY;
    case GL_AND_INVERTED: return D3D11_LOGIC_OP_AND_INVERTED;
    case GL_NOOP: return D3D11_LOGIC_OP_NOOP;
    case GL_XOR: return D3D11_LOGIC_OP_XOR;
    case GL_OR: return D3D11_LOGIC_OP_OR;
    case GL_NOR: return D3D11_LOGIC_OP_NOR;
    case GL_EQUIV: return D3D11_LOGIC_OP_EQUIV;
    case GL_INVERT: return D3D11_LOGIC_OP_INVERT;
    case GL_OR_REVERSE: return D3D11_LOGIC_OP_OR_REVERSE;
    case GL_COPY_INVERTED: return D3D11_LOGIC_OP_COPY_INVERTED;
    case GL_OR_INVERTED: return D3D11_LOGIC_OP_OR_INVERTED;
    case GL_NAND: return D3D11_LOGIC_OP_NAND;
    default: return D3D11_LOGIC_OP_SET;
    }
}

HRESULT Context::acquire_blend_state()
{
    if (blend_dirty) {
        drawable->discard_blend();
        blend_dirty = false;
    }
    if (drawable->blend_state)
        return S_OK;
    const bool logic_enabled = color_logic_op &&
        !(framebuffer_srgb && srgb_capable(pixel_format));
    if (logic_enabled && drawable->native_logic_op_supported()) {
        ID3D11Device1 *device1 = nullptr;
        const HRESULT query_hr = drawable->device->QueryInterface(__uuidof(ID3D11Device1),
            reinterpret_cast<void **>(&device1));
        if (FAILED(query_hr))
            return query_hr;
        D3D11_BLEND_DESC1 desc = {};
        desc.RenderTarget[0].LogicOpEnable = TRUE;
        desc.RenderTarget[0].LogicOp = d3d_logic_operation(logic_op);
        desc.RenderTarget[0].RenderTargetWriteMask = color_write_mask;
        ID3D11BlendState1 *state1 = nullptr;
        const HRESULT hr = device1->CreateBlendState1(&desc, &state1);
        device1->Release();
        if (SUCCEEDED(hr))
            drawable->blend_state = state1;
        return hr;
    }
    const auto src = blend_factor(blend_src), dst = blend_factor(blend_dst);
    D3D11_BLEND_DESC desc = {};
    const bool blend_enabled = blend && !color_logic_op;
    desc.RenderTarget[0] = {blend_enabled, src.rgb, dst.rgb, D3D11_BLEND_OP_ADD,
        src.alpha, dst.alpha, D3D11_BLEND_OP_ADD, color_write_mask};
    return drawable->device->CreateBlendState(&desc, &drawable->blend_state);
}

bool record_list_command(ListCommand command)
{
    if (!current->compiling || current->list_depth)
        return false;
    auto &list = current->pending_list;
    if (!current->compile_failed && list.count == list.capacity) {
        if (list.capacity > SIZE_MAX / sizeof(ListCommand) / 2) {
            current->compile_failed = true;
        } else {
            const size_t capacity = list.capacity ? 2 * list.capacity : 64;
            auto *commands = new (std::nothrow) ListCommand[capacity];
            if (commands) {
                if (list.count)
                    std::move(list.commands, list.commands + list.count, commands);
                delete[] list.commands;
                list.commands = commands;
                list.capacity = capacity;
            } else {
                current->compile_failed = true;
            }
        }
        if (current->compile_failed)
            set_error(GL_OUT_OF_MEMORY);
    }
    if (!current->compile_failed)
        list.commands[list.count++] = std::move(command);
    return !current->compile_execute;
}

bool recording_primitive()
{
    return current->compiling && !current->list_depth ?
        current->compile_drawing : current->drawing;
}

DWORD prepare_surface_status()
{
    auto *drawable = current->drawable;
    const HWND window = drawable->window;
    if (WindowFromDC(current->dc) != window || !IsWindow(window))
        return ERROR_INVALID_WINDOW_HANDLE;
    if (current->backend->adapter_error != ERROR_SUCCESS)
        return current->backend->adapter_error;
    if (!drawable->live_window())
        return ERROR_INVALID_WINDOW_HANDLE;
    if (drawable->loss_error != ERROR_SUCCESS)
        return drawable->loss_error;
    if (GetPropW(window, drawable_property) != drawable)
        return ERROR_INVALID_WINDOW_HANDLE;
    if (drawable->presenting || drawable->recreating || drawable->configuring)
        return ERROR_BUSY;
    RECT client = {};
    const BOOL valid_client = GetClientRect(window, &client);
    if (!valid_client || client.right <= 0 || client.bottom <= 0) {
        if (valid_client && current->has_depth())
            current->release_buffers();
        return ERROR_INVALID_WINDOW_HANDLE;
    }
    const UINT width = client.right, height = client.bottom;
    if (current->has_stencil() && (width > max_viewport || height > max_viewport))
        return ERROR_INVALID_WINDOW_HANDLE;
    if (!current->drawable->tried_device) {
        current->drawable->tried_device = true;
        current->drawable->device_error = current->initialize_device();
    }
    if (current->drawable->device_error != ERROR_SUCCESS)
        return current->drawable->device_error;
    if (!drawable->swap) {
        const DWORD status = current->initialize_swap_chain(width, height);
        if (status != ERROR_SUCCESS)
            return drawable->observe_status(status);
    }
    const DWORD status = current->resize_buffers(width, height);
    if (status == ERROR_SUCCESS)
        drawable->initialized = true;
    return drawable->observe_status(status);
}

bool prepare_surface()
{
    const DWORD status = prepare_surface_status();
    if (status == ERROR_SUCCESS)
        return true;
    SetLastError(status);
    set_error(GL_INVALID_OPERATION);
    return false;
}

bool outside_primitive()
{
    if (!recording_primitive())
        return true;
    set_error(GL_INVALID_OPERATION);
    return false;
}

void selection_flush_hit()
{
    auto &s = current->selection;
    if (!s.hit)
        return;
    const size_t count = 3 + s.name_count;
    const size_t room = s.capacity > 0 && s.written < static_cast<size_t>(s.capacity) ?
        static_cast<size_t>(s.capacity) - s.written : 0;
    const size_t copy = std::min(count, room);
    if (copy && s.buffer) {
        size_t at = s.written;
        auto put = [&](GLuint value) { if (at < s.written + copy) s.buffer[at++] = value; };
        put(static_cast<GLuint>(s.name_count));
        const auto depth = [](GLdouble z) {
            return static_cast<GLuint>(std::floor(std::clamp(z, 0.0, 1.0) * 4294967295.0 + 0.5));
        };
        put(depth(s.min_depth)); put(depth(s.max_depth));
        for (unsigned i = 0; i < s.name_count; ++i) put(s.names[i]);
        s.written += copy;
    }
    if (copy != count) s.overflow = true;
    if (s.hits < INT_MAX) ++s.hits;
    s.hit = false;
    s.min_depth = 1; s.max_depth = 0;
}

void selection_names_changed()
{
    auto &s = current->selection;
    if (s.mode == GL_SELECT) selection_flush_hit();
}

void feedback_write(GLfloat value)
{
    auto &f = current->feedback;
    if (f.written >= static_cast<size_t>(f.capacity)) {
        f.overflow = true;
        return;
    }
    if (!f.buffer) {
        f.overflow = true;
        return;
    }
    f.buffer[f.written++] = value;
}

void APIENTRY feedback_buffer(GLsizei size, GLenum type, GLfloat *buffer)
{
    if (!outside_primitive()) return;
    auto &f = current->feedback;
    if (f.buffer_specified && current->selection.mode == GL_FEEDBACK) {
        set_error(GL_INVALID_OPERATION); return;
    }
    if (size < 0) { set_error(GL_INVALID_VALUE); return; }
    if (type != GL_2D && type != GL_3D && type != GL_3D_COLOR &&
        type != GL_3D_COLOR_TEXTURE && type != GL_4D_COLOR_TEXTURE) {
        set_error(GL_INVALID_ENUM); return;
    }
    f.buffer = buffer;
    f.capacity = size;
    f.type = type;
    f.written = 0;
    f.overflow = false;
    f.buffer_specified = true;
}

void APIENTRY select_buffer(GLsizei size, GLuint *buffer)
{
    if (!outside_primitive()) return;
    if (current->selection.mode == GL_SELECT) { set_error(GL_INVALID_OPERATION); return; }
    if (size < 0) { set_error(GL_INVALID_VALUE); return; }
    current->selection.buffer_specified = true;
    current->selection.buffer = buffer;
    current->selection.capacity = size;
    current->selection.written = 0;
    current->selection.buffer_specified = true;
}

GLint APIENTRY render_mode(GLenum mode)
{
    if (!outside_primitive()) return 0;
    auto &s = current->selection;
    auto &f = current->feedback;
    if (mode != GL_RENDER && mode != GL_SELECT && mode != GL_FEEDBACK) {
        set_error(GL_INVALID_ENUM); return 0;
    }
    if (mode == GL_SELECT && !s.buffer_specified) { set_error(GL_INVALID_OPERATION); return 0; }
    if (mode == GL_FEEDBACK && !f.buffer_specified) { set_error(GL_INVALID_OPERATION); return 0; }
    GLint result = 0;
    if (s.mode == GL_SELECT) {
        selection_flush_hit();
        result = s.overflow ? -1 : s.hits;
        s.written = 0; s.hits = 0; s.overflow = false;
    } else if (s.mode == GL_FEEDBACK) {
        result = f.overflow ? -1 : static_cast<GLint>(std::min(f.written, size_t(INT_MAX)));
        f.written = 0; f.overflow = false;
    }
    if (mode == GL_SELECT) {
        s.written = 0; s.hits = 0; s.overflow = false;
    } else if (mode == GL_FEEDBACK) {
        f.written = 0; f.overflow = false; f.line_continuation = false;
    }
    s.name_count = 0;
    s.hit = false;
    s.mode = mode;
    return result;
}

void APIENTRY pass_through(GLfloat token)
{
    if (!outside_primitive()) return;
    if (record_list_command({ListOp::pass_through, 0, 0, {token}})) return;
    if (current->selection.mode == GL_FEEDBACK) {
        feedback_write(static_cast<GLfloat>(GL_PASS_THROUGH_TOKEN));
        feedback_write(token);
    }
}

void APIENTRY init_names()
{
    if (!outside_primitive()) return;
    if (record_list_command({ListOp::init_names})) return;
    if (current->selection.mode != GL_SELECT) return;
    selection_names_changed(); current->selection.name_count = 0;
}
void APIENTRY load_name(GLuint name)
{
    if (!outside_primitive()) return;
    if (record_list_command({ListOp::load_name, name})) return;
    auto &s = current->selection; if (s.mode != GL_SELECT) return;
    if (!s.name_count) { set_error(GL_INVALID_OPERATION); return; }
    selection_names_changed(); s.names[s.name_count - 1] = name;
}
void APIENTRY pop_name()
{
    if (!outside_primitive()) return;
    if (record_list_command({ListOp::pop_name})) return;
    auto &s = current->selection; if (s.mode != GL_SELECT) return;
    if (!s.name_count) { set_error(GL_STACK_UNDERFLOW); return; }
    selection_names_changed(); --s.name_count;
}
void APIENTRY push_name(GLuint name)
{
    if (!outside_primitive()) return;
    if (record_list_command({ListOp::push_name, name})) return;
    auto &s = current->selection; if (s.mode != GL_SELECT) return;
    if (s.name_count == max_name_stack_depth) { set_error(GL_STACK_OVERFLOW); return; }
    selection_names_changed(); s.names[s.name_count++] = name;
}

ULONG_PTR APIENTRY unsupported()
{
    set_error(GL_INVALID_OPERATION);
    return 0;
}

GLenum APIENTRY get_error()
{
    if (!current)
        return GL_NO_ERROR;
    const GLenum error = current->error;
    current->error = GL_NO_ERROR;
    return error;
}

constexpr const char *core_gl_extensions[] = {
    "GL_ARB_depth_clamp",
    "GL_ARB_seamless_cube_map",
    "GL_KHR_debug",
};

const GLubyte *APIENTRY get_string_i(GLenum name, GLuint index)
{
    if (!outside_primitive()) return nullptr;
    if (name != GL_EXTENSIONS) {
        set_error(GL_INVALID_ENUM);
        return nullptr;
    }
    if (index >= std::size(core_gl_extensions)) {
        set_error(GL_INVALID_VALUE);
        return nullptr;
    }
    return reinterpret_cast<const GLubyte *>(core_gl_extensions[index]);
}

const GLubyte *APIENTRY get_string(GLenum name)
{
    if (!outside_primitive())
        return nullptr;
    switch (name) {
    case GL_VENDOR: return reinterpret_cast<const GLubyte *>("Open Source vGPU Project");
    case GL_RENDERER: return reinterpret_cast<const GLubyte *>("OSVGPU hardware ICD (D3D11 triangle)");
    case GL_VERSION: return reinterpret_cast<const GLubyte *>(current->core ? "0.0 OSVGPU experimental core subset" : "1.1 OSVGPU triangle prototype");
    case GL_SHADING_LANGUAGE_VERSION:
        if (current->core) return reinterpret_cast<const GLubyte *>("0.00 OSVGPU experimental GLSL subset");
        set_error(GL_INVALID_ENUM); return nullptr;
    case GL_EXTENSIONS:
        if (current->core) { set_error(GL_INVALID_ENUM); return nullptr; }
        return reinterpret_cast<const GLubyte *>("GL_EXT_framebuffer_sRGB GL_EXT_fog_coord GL_EXT_SWAP_CONTROL");
    default:
        set_error(GL_INVALID_ENUM);
        return nullptr;
    }
}

void APIENTRY get_pointerv(GLenum name, GLvoid **value)
{
    if (!outside_primitive())
        return;
    if (!value) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (current->core) {
        if (name == GL_DEBUG_CALLBACK_FUNCTION)
            *value = reinterpret_cast<void *>(current->debug.callback);
        else if (name == GL_DEBUG_CALLBACK_USER_PARAM)
            *value = const_cast<void *>(current->debug.user);
        else set_error(GL_INVALID_ENUM);
        return;
    }
    const auto &arrays = current->arrays;
    switch (name) {
    case GL_FOG_COORDINATE_ARRAY_POINTER_EXT: *value = reinterpret_cast<GLvoid *>(arrays.fog.base); break;
    case GL_INDEX_ARRAY_POINTER: *value = reinterpret_cast<GLvoid *>(arrays.index_array.base); break;
    case GL_VERTEX_ARRAY_POINTER: *value = reinterpret_cast<GLvoid *>(arrays.vertex.base); break;
    case GL_NORMAL_ARRAY_POINTER: *value = reinterpret_cast<GLvoid *>(arrays.normal.base); break;
    case GL_EDGE_FLAG_ARRAY_POINTER: *value = reinterpret_cast<GLvoid *>(arrays.edge.base); break;
    case GL_COLOR_ARRAY_POINTER: *value = reinterpret_cast<GLvoid *>(arrays.color.base); break;
    case GL_TEXTURE_COORD_ARRAY_POINTER: *value = reinterpret_cast<GLvoid *>(arrays.texcoord.base); break;
    case GL_SELECTION_BUFFER_POINTER: *value = current->selection.buffer; break;
    case GL_FEEDBACK_BUFFER_POINTER: *value = current->feedback.buffer; break;
    default: set_error(GL_INVALID_ENUM); break;
    }
}

GLint signed_color_query(GLfloat value)
{
    const double bounded = std::clamp(static_cast<double>(value), -1.0, 1.0);
    if (std::isnan(bounded))
        return 0;
    // OpenGL 2.0, 6.1.2 and table 4.7: signed integer color state.
    const double converted = (4294967295.0 * bounded - 1.0) / 2.0;
    return static_cast<GLint>(std::clamp(std::round(converted),
        static_cast<double>(INT_MIN), static_cast<double>(INT_MAX)));
}

int pixel_map_index(GLenum name)
{
    for (size_t i = 0; i < pixel_map_names.size(); ++i)
        if (pixel_map_names[i] == name)
            return static_cast<int>(i);
    return -1;
}

bool pixel_map_needs_power_of_two(int index)
{
    return index >= 0 && index < 6;
}

void store_pixel_map(int index, GLsizei size, const GLdouble *values)
{
    auto &table = current->pixel_maps[static_cast<size_t>(index)];
    table.size = size;
    memcpy(table.values.data(), values, static_cast<size_t>(size) * sizeof(*values));
}

template<typename Scalar>
void APIENTRY get_state(GLenum name, Scalar *values)
{
    if (!outside_primitive())
        return;
    if (!values) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    BackendLock backing(current->backend);
    const auto store = [values](unsigned index, auto value) {
        if constexpr (std::is_same_v<Scalar, GLboolean>) {
            values[index] = value != 0 ? GL_TRUE : GL_FALSE;
        } else if constexpr (std::is_same_v<Scalar, GLint> &&
                             std::is_floating_point_v<decltype(value)>) {
            const double bounded = std::clamp(static_cast<double>(value),
                                              double(INT_MIN), double(INT_MAX));
            values[index] = std::isnan(bounded) ? 0 : static_cast<GLint>(std::round(bounded));
        } else {
            values[index] = static_cast<Scalar>(value);
        }
    };
    const auto store_rounded_scalar = [&store](auto value, unsigned index = 0) {
        if constexpr (std::is_same_v<Scalar, GLint>) {
            const double bounded = std::clamp(static_cast<double>(value),
                                              static_cast<double>(INT_MIN),
                                              static_cast<double>(INT_MAX));
            store(index, std::isnan(bounded) ? 0.0 : std::round(bounded));
        } else {
            store(index, value);
        }
    };
    if (const bool *enabled = current->capability(name)) {
        store(0, *enabled);
        return;
    }
    const auto &arrays = current->arrays;
    if (const auto bit = client_array_bit(name)) {
        store(0, (arrays.enabled & bit) != 0);
        return;
    }
    switch (name) {
    case GL_RENDER_MODE: store(0, current->selection.mode); break;
    case GL_NAME_STACK_DEPTH: store(0, current->selection.name_count); break;
    case GL_MAX_NAME_STACK_DEPTH: store(0, max_name_stack_depth); break;
    case GL_SELECTION_BUFFER_SIZE: store(0, current->selection.capacity); break;
    case GL_FEEDBACK_BUFFER_SIZE: store(0, current->feedback.capacity); break;
    case GL_FEEDBACK_BUFFER_TYPE: store(0, current->feedback.type); break;
    case GL_ATTRIB_STACK_DEPTH: store(0, current->attrib_depth); break;
    case GL_MAX_ATTRIB_STACK_DEPTH: store(0, max_attrib_depth); break;
    case GL_FOG_COORDINATE_ARRAY_TYPE_EXT: store(0, arrays.fog.type); break;
    case GL_FOG_COORDINATE_ARRAY_STRIDE_EXT: store(0, arrays.fog.specified_stride); break;
    case GL_MAP1_GRID_SEGMENTS: store(0, current->grid1.segments); break;
    case GL_MAP2_GRID_SEGMENTS:
        store(0, current->grid2[0].segments); store(1, current->grid2[1].segments); break;
    case GL_MAP1_GRID_DOMAIN:
        store_rounded_scalar(current->grid1.first, 0);
        store_rounded_scalar(current->grid1.last, 1); break;
    case GL_MAP2_GRID_DOMAIN:
        store_rounded_scalar(current->grid2[0].first, 0);
        store_rounded_scalar(current->grid2[0].last, 1);
        store_rounded_scalar(current->grid2[1].first, 2);
        store_rounded_scalar(current->grid2[1].last, 3); break;
    case GL_MAX_EVAL_ORDER: store(0, max_eval_order); break;
    case GL_CURRENT_FOG_COORDINATE_EXT: store_rounded_scalar(current->fog_coord); break;
    case GL_FOG_COORDINATE_SOURCE_EXT: store(0, current->fog.source); break;
    case GL_CLIENT_ATTRIB_STACK_DEPTH: store(0, current->client_attrib_depth); break;
    case GL_MAX_CLIENT_ATTRIB_STACK_DEPTH: store(0, max_client_attrib_depth); break;
    case GL_VERTEX_ARRAY_SIZE: store(0, arrays.vertex.components); break;
    case GL_VERTEX_ARRAY_TYPE: store(0, arrays.vertex.type); break;
    case GL_INDEX_ARRAY_TYPE: store(0, arrays.index_array.type); break;
    case GL_INDEX_ARRAY_STRIDE: store(0, arrays.index_array.specified_stride); break;
    case GL_VERTEX_ARRAY_STRIDE: store(0, arrays.vertex.specified_stride); break;
    case GL_NORMAL_ARRAY_TYPE: store(0, arrays.normal.type); break;
    case GL_NORMAL_ARRAY_STRIDE: store(0, arrays.normal.specified_stride); break;
    case GL_EDGE_FLAG_ARRAY_STRIDE: store(0, arrays.edge.specified_stride); break;
    case GL_COLOR_ARRAY_SIZE: store(0, arrays.color.components); break;
    case GL_COLOR_ARRAY_TYPE: store(0, arrays.color.type); break;
    case GL_COLOR_ARRAY_STRIDE: store(0, arrays.color.specified_stride); break;
    case GL_TEXTURE_COORD_ARRAY_SIZE: store(0, arrays.texcoord.components); break;
    case GL_TEXTURE_COORD_ARRAY_TYPE: store(0, arrays.texcoord.type); break;
    case GL_TEXTURE_COORD_ARRAY_STRIDE: store(0, arrays.texcoord.specified_stride); break;
    case GL_FRAMEBUFFER_SRGB_CAPABLE_EXT: store(0, srgb_capable(current->pixel_format)); break;
    // The FL10_0 rasterizer uses this many fractional bits for screen-space vertex positions.
    case GL_SUBPIXEL_BITS: store(0, D3D10_SUBPIXEL_FRACTIONAL_BIT_COUNT); break;
    case GL_NUM_EXTENSIONS:
        if (!current->core) { set_error(GL_INVALID_ENUM); return; }
        store(0, std::size(core_gl_extensions)); break;
    case GL_PRIMITIVE_RESTART_INDEX:
        if (!current->core) { set_error(GL_INVALID_ENUM); return; }
        store(0, current->programmable.restart_index); break;
    case GL_CURRENT_PROGRAM: case GL_VERTEX_ARRAY_BINDING:
    case GL_TRANSFORM_FEEDBACK_BINDING: case GL_TRANSFORM_FEEDBACK_ACTIVE: case GL_TRANSFORM_FEEDBACK_PAUSED:
    case GL_READ_FRAMEBUFFER_BINDING: case GL_DRAW_FRAMEBUFFER_BINDING:
    case GL_RENDERBUFFER_BINDING: case GL_SAMPLER_BINDING:
    case GL_MAX_VERTEX_ATTRIBS: case GL_MAX_VERTEX_ATTRIB_BINDINGS:
    case GL_MAX_VERTEX_ATTRIB_RELATIVE_OFFSET: case GL_MAX_VERTEX_ATTRIB_STRIDE:
    case GL_MAX_COLOR_ATTACHMENTS: case GL_MAX_DRAW_BUFFERS:
    case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS: case GL_MAX_TEXTURE_IMAGE_UNITS:
    case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS: case GL_ACTIVE_TEXTURE: {
        if (!current->core) { set_error(GL_INVALID_ENUM); return; }
        const auto &state = current->programmable;
        switch (name) {
        case GL_CURRENT_PROGRAM: store(0, state.program); break;
        case GL_VERTEX_ARRAY_BINDING: store(0, state.vao); break;
        case GL_TRANSFORM_FEEDBACK_BINDING: store(0, state.feedback_id); break;
        case GL_TRANSFORM_FEEDBACK_ACTIVE: store(0, state.feedback().active); break;
        case GL_TRANSFORM_FEEDBACK_PAUSED: store(0, state.feedback().paused); break;
        case GL_READ_FRAMEBUFFER_BINDING: store(0, state.read_framebuffer); break;
        case GL_DRAW_FRAMEBUFFER_BINDING: store(0, state.draw_framebuffer); break;
        case GL_RENDERBUFFER_BINDING: store(0, state.renderbuffer); break;
        case GL_SAMPLER_BINDING: store(0, state.sampler); break;
        case GL_MAX_VERTEX_ATTRIBS: case GL_MAX_VERTEX_ATTRIB_BINDINGS: store(0, core_vertex_slots); break;
        case GL_MAX_VERTEX_ATTRIB_RELATIVE_OFFSET: store(0, core_relative_offset_limit); break;
        case GL_MAX_VERTEX_ATTRIB_STRIDE: store(0, core_vertex_stride_limit); break;
        case GL_MAX_COLOR_ATTACHMENTS: case GL_MAX_DRAW_BUFFERS: store(0, core_color_slots); break;
        case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS: case GL_MAX_TEXTURE_IMAGE_UNITS: store(0, 1); break;
        case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS: store(0, 0); break;
        case GL_ACTIVE_TEXTURE: store(0, GL_TEXTURE0); break;
        }
        break;
    }
    case GL_UNIFORM_BUFFER_BINDING:
    case GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT:
    case GL_MAX_UNIFORM_BUFFER_BINDINGS:
        if (!current->core) { set_error(GL_INVALID_ENUM); return; }
        if (name == GL_UNIFORM_BUFFER_BINDING) store(0, current->programmable.uniform_buffer.name);
        else if (name == GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT) store(0, core_uniform_offset_alignment);
        else store(0, core_uniform_bindings);
        break;
    case GL_SHADER_STORAGE_BUFFER_BINDING: case GL_DISPATCH_INDIRECT_BUFFER_BINDING:
    case GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS: case GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS:
    case GL_MAX_COMPUTE_IMAGE_UNIFORMS: case GL_MAX_IMAGE_UNITS: case GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS:
    case GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT: {
        if (!current->core) { set_error(GL_INVALID_ENUM); return; }
        const auto &state = current->programmable;
        if (name == GL_SHADER_STORAGE_BUFFER_BINDING) store(0, state.storage_buffer.name);
        else if (name == GL_DISPATCH_INDIRECT_BUFFER_BINDING) store(0, state.dispatch_indirect_buffer.name);
        else if (name == GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT) store(0, 4);
        else if (name == GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS) store(0, osvgpu_gl_compute::max_invocations);
        else store(0, osvgpu_gl_compute::binding_count);
        break;
    }
    case GL_DRAW_INDIRECT_BUFFER_BINDING: case GL_PARAMETER_BUFFER_BINDING: {
        if (!current->core) { set_error(GL_INVALID_ENUM); return; }
        const auto &state = current->programmable;
        store(0, name == GL_DRAW_INDIRECT_BUFFER_BINDING ? state.draw_indirect_buffer.name :
                state.parameter_buffer.name);
        break;
    }
    case GL_ARRAY_BUFFER_BINDING: case GL_ELEMENT_ARRAY_BUFFER_BINDING: {
        const auto &state = current->programmable;
        store(0, name == GL_ARRAY_BUFFER_BINDING ? state.buffer.name :
            current->core && state.vao ? state.arrays.at(state.vao).elements.name : state.element_buffer.name);
        break;
    }
    case GL_MAX_DEBUG_MESSAGE_LENGTH: case GL_MAX_DEBUG_LOGGED_MESSAGES:
    case GL_DEBUG_LOGGED_MESSAGES: case GL_DEBUG_NEXT_LOGGED_MESSAGE_LENGTH:
    case GL_MAX_DEBUG_GROUP_STACK_DEPTH: case GL_DEBUG_GROUP_STACK_DEPTH: case GL_MAX_LABEL_LENGTH: {
        if (!current->core) { set_error(GL_INVALID_ENUM); return; }
        const auto &debug = current->debug;
        switch (name) {
        case GL_MAX_DEBUG_MESSAGE_LENGTH: store(0, core_debug_message_length); break;
        case GL_MAX_DEBUG_LOGGED_MESSAGES: store(0, core_debug_log_limit); break;
        case GL_DEBUG_LOGGED_MESSAGES: store(0, debug.log.size()); break;
        case GL_DEBUG_NEXT_LOGGED_MESSAGE_LENGTH:
            store(0, debug.log.empty() ? 0 : debug.log.front().text.size() + 1); break;
        case GL_MAX_DEBUG_GROUP_STACK_DEPTH: store(0, core_debug_group_limit); break;
        case GL_DEBUG_GROUP_STACK_DEPTH: store(0, debug.groups.size()); break;
        case GL_MAX_LABEL_LENGTH: store(0, core_debug_label_length); break;
        }
        break;
    }
    case GL_CONTEXT_FLAGS:
        if (!current->core) { set_error(GL_INVALID_ENUM); return; }
        store(0, (current->forward_compatible ? GL_CONTEXT_FLAG_FORWARD_COMPATIBLE_BIT : 0) |
                 (current->debug_context ? GL_CONTEXT_FLAG_DEBUG_BIT : 0)); break;
    case GL_MAJOR_VERSION: case GL_MINOR_VERSION: case GL_CONTEXT_PROFILE_MASK:
        if (!current->core) { set_error(GL_INVALID_ENUM); return; }
        store(0, name == GL_CONTEXT_PROFILE_MASK ? GL_CONTEXT_CORE_PROFILE_BIT : 0); break;
    case GL_MAX_FRAMEBUFFER_WIDTH: case GL_MAX_FRAMEBUFFER_HEIGHT:
        if (!current->core) { set_error(GL_INVALID_ENUM); return; }
        store(0, max_texture_size); break;
    case GL_MAX_FRAMEBUFFER_LAYERS:
        if (!current->core) { set_error(GL_INVALID_ENUM); return; }
        store(0, 1); break;
    case GL_MAX_FRAMEBUFFER_SAMPLES:
    case GL_MAX_SAMPLES: case GL_MAX_COLOR_TEXTURE_SAMPLES: case GL_MAX_DEPTH_TEXTURE_SAMPLES:
    case GL_MAX_INTEGER_SAMPLES: case GL_SAMPLE_BUFFERS: case GL_SAMPLES:
    case GL_MAX_SERVER_WAIT_TIMEOUT:
        if (!current->core) { set_error(GL_INVALID_ENUM); return; }
        store(0, 0); break;
    case GL_MIN_MAP_BUFFER_ALIGNMENT:
        if (!current->core) { set_error(GL_INVALID_ENUM); return; }
        store(0, core_map_alignment); break;
    case GL_MAX_TEXTURE_SIZE: store(0, max_texture_size); break;
    case GL_ZOOM_X: store(0, current->pixel_transfer.zoom_x); break;
    case GL_ZOOM_Y: store(0, current->pixel_transfer.zoom_y); break;
    case GL_MAX_PIXEL_MAP_TABLE: store(0, max_pixel_map_table); break;
    case GL_PIXEL_MAP_I_TO_I_SIZE: case GL_PIXEL_MAP_S_TO_S_SIZE:
    case GL_PIXEL_MAP_I_TO_R_SIZE: case GL_PIXEL_MAP_I_TO_G_SIZE:
    case GL_PIXEL_MAP_I_TO_B_SIZE: case GL_PIXEL_MAP_I_TO_A_SIZE:
    case GL_PIXEL_MAP_R_TO_R_SIZE: case GL_PIXEL_MAP_G_TO_G_SIZE:
    case GL_PIXEL_MAP_B_TO_B_SIZE: case GL_PIXEL_MAP_A_TO_A_SIZE: {
        const GLenum map_name = name == GL_PIXEL_MAP_I_TO_I_SIZE ? GL_PIXEL_MAP_I_TO_I :
            name == GL_PIXEL_MAP_S_TO_S_SIZE ? GL_PIXEL_MAP_S_TO_S :
            name == GL_PIXEL_MAP_I_TO_R_SIZE ? GL_PIXEL_MAP_I_TO_R :
            name == GL_PIXEL_MAP_I_TO_G_SIZE ? GL_PIXEL_MAP_I_TO_G :
            name == GL_PIXEL_MAP_I_TO_B_SIZE ? GL_PIXEL_MAP_I_TO_B :
            name == GL_PIXEL_MAP_I_TO_A_SIZE ? GL_PIXEL_MAP_I_TO_A :
            name == GL_PIXEL_MAP_R_TO_R_SIZE ? GL_PIXEL_MAP_R_TO_R :
            name == GL_PIXEL_MAP_G_TO_G_SIZE ? GL_PIXEL_MAP_G_TO_G :
            name == GL_PIXEL_MAP_B_TO_B_SIZE ? GL_PIXEL_MAP_B_TO_B :
                                               GL_PIXEL_MAP_A_TO_A;
        store(0, current->pixel_maps[static_cast<size_t>(pixel_map_index(map_name))].size);
        break;
    }
    case GL_MAX_CLIP_PLANES: store(0, user_clip_planes); break;
    case GL_TEXTURE_BINDING_1D:
        store(0, current->texture(GL_TEXTURE_1D).name);
        break;
    case GL_TEXTURE_BINDING_2D:
        store(0, current->texture().name);
        break;
    case GL_PACK_SWAP_BYTES: store(0, current->pack.swap_bytes); break;
    case GL_PACK_LSB_FIRST: store(0, current->pack.lsb_first); break;
    case GL_UNPACK_SWAP_BYTES: store(0, current->unpack.swap_bytes); break;
    case GL_UNPACK_LSB_FIRST: store(0, current->unpack.lsb_first); break;
    case GL_UNPACK_ALIGNMENT: store(0, current->unpack.alignment); break;
    case GL_UNPACK_ROW_LENGTH: store(0, current->unpack.row_length); break;
    case GL_UNPACK_SKIP_ROWS: store(0, current->unpack.skip_rows); break;
    case GL_UNPACK_SKIP_PIXELS: store(0, current->unpack.skip_pixels); break;
    case GL_RED_SCALE: store(0, current->pixel_transfer.red_scale); break;
    case GL_GREEN_SCALE: store(0, current->pixel_transfer.green_scale); break;
    case GL_BLUE_SCALE: store(0, current->pixel_transfer.blue_scale); break;
    case GL_ALPHA_SCALE: store(0, current->pixel_transfer.alpha_scale); break;
    case GL_RED_BIAS: store(0, current->pixel_transfer.red_bias); break;
    case GL_GREEN_BIAS: store(0, current->pixel_transfer.green_bias); break;
    case GL_BLUE_BIAS: store(0, current->pixel_transfer.blue_bias); break;
    case GL_ALPHA_BIAS: store(0, current->pixel_transfer.alpha_bias); break;
    case GL_DEPTH_SCALE: store(0, current->pixel_transfer.depth_scale); break;
    case GL_DEPTH_BIAS: store(0, current->pixel_transfer.depth_bias); break;
    case GL_INDEX_SHIFT: store(0, current->pixel_transfer.index_shift); break;
    case GL_INDEX_OFFSET: store(0, current->pixel_transfer.index_offset); break;
    case GL_MAP_COLOR: store(0, current->pixel_transfer.map_color); break;
    case GL_MAP_STENCIL: store(0, current->pixel_transfer.map_stencil); break;
    case GL_CURRENT_TEXTURE_COORDS:
    case GL_CURRENT_RASTER_TEXTURE_COORDS: {
        const auto *uv = name == GL_CURRENT_TEXTURE_COORDS ? current->uv : current->raster_position.uv;
        for (unsigned i = 0; i < 4; ++i) store_rounded_scalar(uv[i], i);
        break;
    }
    case GL_FOG_MODE: store(0, current->fog.mode); break;
    case GL_FOG_START: store_rounded_scalar(current->fog.start); break;
    case GL_FOG_END: store_rounded_scalar(current->fog.end); break;
    case GL_FOG_DENSITY: store_rounded_scalar(current->fog.density); break;
    case GL_FOG_INDEX: store_rounded_scalar(current->fog_index); break;
    case GL_FOG_HINT: store(0, current->hints[0]); break;
    case GL_PERSPECTIVE_CORRECTION_HINT: store(0, current->hints[1]); break;
    case GL_POINT_SMOOTH_HINT: store(0, current->hints[2]); break;
    case GL_LINE_SMOOTH_HINT: store(0, current->hints[3]); break;
    case GL_POLYGON_SMOOTH_HINT: store(0, current->hints[4]); break;
    case GL_FOG_COLOR:
        for (unsigned i = 0; i < 4; ++i) {
            if constexpr (std::is_same_v<Scalar, GLint>)
                store(i, signed_color_query(current->fog.color[i]));
            else
                store(i, current->fog.color[i]);
        }
        break;
    case GL_ALPHA_TEST_FUNC: store(0, current->alpha_test.func); break;
    case GL_ALPHA_TEST_REF:
        if constexpr (std::is_same_v<Scalar, GLint>)
            store(0, std::round(static_cast<double>(current->alpha_test.ref) * INT_MAX));
        else
            store(0, current->alpha_test.ref);
        break;
    case GL_BLEND_SRC: store(0, current->blend_src); break;
    case GL_LOGIC_OP_MODE: store(0, current->logic_op); break;
    case GL_BLEND_DST: store(0, current->blend_dst); break;
    case GL_LIST_BASE: store(0, current->list_base); break;
    case GL_LIST_INDEX: store(0, current->compiling); break;
    case GL_LIST_MODE:
        store(0, current->compiling ?
            (current->compile_execute ? GL_COMPILE_AND_EXECUTE : GL_COMPILE) : 0);
        break;
    case GL_MAX_LIST_NESTING: store(0, max_list_nesting); break;
    case GL_SHADE_MODEL: store(0, current->shade); break;
    case GL_CULL_FACE_MODE: store(0, current->cull_face); break;
    case GL_FRONT_FACE: store(0, current->front_face); break;
    case GL_POINT_SIZE: store(0, current->point_size); break;
    case GL_POINT_SIZE_RANGE: store(0, 1.0f); store(1, 64.0f); break;
    case GL_POINT_SIZE_GRANULARITY: store(0, 1.0f); break;
    case GL_POLYGON_OFFSET_FACTOR:
        store_rounded_scalar(current->polygon_offset.factor);
        break;
    case GL_POLYGON_OFFSET_CLAMP:
        if (!current->core) { set_error(GL_INVALID_ENUM); return; }
        store_rounded_scalar(current->polygon_offset.clamp); break;
    case GL_POLYGON_OFFSET_UNITS:
        store_rounded_scalar(current->polygon_offset.units);
        break;
    case GL_LINE_STIPPLE_PATTERN: store(0, current->line_stipple_pattern); break;
    case GL_LINE_STIPPLE_REPEAT: store(0, current->line_stipple_factor); break;
    case GL_POLYGON_MODE:
        store(0, current->polygon_mode[0]);
        store(1, current->polygon_mode[1]);
        break;
    case GL_LINE_WIDTH:
        store_rounded_scalar(current->line_width);
        break;
    case GL_EDGE_FLAG: store(0, current->edge); break;
    case GL_MAX_LIGHTS: store(0, light_count); break;
    case GL_LIGHT_MODEL_TWO_SIDE: store(0, current->two_sided); break;
    case GL_LIGHT_MODEL_LOCAL_VIEWER: store(0, current->local_viewer); break;
    case GL_CURRENT_RASTER_COLOR:
    case GL_LIGHT_MODEL_AMBIENT:
        for (unsigned i = 0; i < 4; ++i) {
            const auto value = name == GL_CURRENT_RASTER_COLOR
                ? current->raster_position.color[i] : current->scene_ambient[i];
            if constexpr (std::is_same_v<Scalar, GLint>) {
                store(i, signed_color_query(value));
            } else {
                store(i, value);
            }
        }
        break;
    case GL_COLOR_MATERIAL_FACE: store(0, current->color_material_face); break;
    case GL_COLOR_MATERIAL_PARAMETER: store(0, current->color_material_mode); break;
    case GL_CURRENT_NORMAL: {
        const auto n = current->normal;
        if constexpr (std::is_same_v<Scalar, GLint>) {
            // Signed normalized conversion with asymmetric integer endpoints.
            const auto integer = [](GLfloat v) {
                if (std::isnan(v))
                    return 0LL;
                return std::llround((2.0 * (v < -1 ? -1 : v > 1 ? 1 : v) *
                                     2147483647.5 - 1) / 2);
            };
            store(0, integer(n.x)); store(1, integer(n.y)); store(2, integer(n.z));
        } else {
            store(0, n.x); store(1, n.y); store(2, n.z);
        }
        break;
    }
    case GL_CURRENT_RASTER_POSITION_VALID: store(0, current->raster_position.valid); break;
    case GL_CURRENT_RASTER_POSITION:
        for (unsigned i = 0; i < 4; ++i)
            store_rounded_scalar(current->raster_position.window[i], i);
        break;
    case GL_INDEX_BITS: store(0, 0); break;
    case GL_CURRENT_INDEX: store_rounded_scalar(current->color_index); break;
    case GL_CURRENT_RASTER_INDEX: store(0, 1); break; // All exposed pixel formats are RGBA.
    case GL_INDEX_CLEAR_VALUE: store_rounded_scalar(current->clear_index); break;
    case GL_DEPTH_RANGE:
        for (unsigned i = 0; i < current->depth_range.size(); ++i) {
            const GLclampd value = current->depth_range[i];
            if constexpr (std::is_same_v<Scalar, GLint>)
                store(i, std::lround(value * INT_MAX));
            else
                store(i, value);
        }
        break;
    case GL_VIEWPORT:
        store(0, current->viewport_x);
        store(1, current->viewport_y);
        store(2, current->viewport_set ? current->viewport_width : static_cast<GLint>(current->drawable->width));
        store(3, current->viewport_set ? current->viewport_height : static_cast<GLint>(current->drawable->height));
        break;
    case GL_MAX_VIEWPORT_DIMS:
        store(0, max_viewport);
        store(1, max_viewport);
        break;
    case GL_MODELVIEW_MATRIX:
    case GL_PROJECTION_MATRIX:
    case GL_TEXTURE_MATRIX: {
        const Matrix &matrix = name == GL_MODELVIEW_MATRIX ?
            current->modelview.top : name == GL_PROJECTION_MATRIX ?
            current->projection.top : current->texture_matrix.top;
        for (unsigned i = 0; i < 16; ++i)
            store(i, matrix.values[i]);
        break;
    }
    case GL_CURRENT_COLOR:
    case GL_ACCUM_CLEAR_VALUE:
    case GL_COLOR_CLEAR_VALUE: {
        const GLfloat *color = name == GL_CURRENT_COLOR ? current->vertex_color :
            name == GL_ACCUM_CLEAR_VALUE ? current->accum_clear_value : current->color;
        for (unsigned i = 0; i < 4; ++i) {
            if constexpr (std::is_same_v<Scalar, GLint>)
                store(i, signed_color_query(color[i]));
            else
                store(i, color[i]);
        }
        break;
    }
    case GL_PACK_ALIGNMENT:
        store(0, current->pack.alignment);
        break;
    case GL_PACK_ROW_LENGTH:
        store(0, current->pack.row_length);
        break;
    case GL_PACK_SKIP_ROWS:
        store(0, current->pack.skip_rows);
        break;
    case GL_PACK_SKIP_PIXELS:
        store(0, current->pack.skip_pixels);
        break;
    case GL_MATRIX_MODE:
        store(0, current->matrix_mode);
        break;
    case GL_MODELVIEW_STACK_DEPTH:
        store(0, current->modelview.depth);
        break;
    case GL_PROJECTION_STACK_DEPTH:
        store(0, current->projection.depth);
        break;
    case GL_TEXTURE_STACK_DEPTH:
        store(0, current->texture_matrix.depth);
        break;
    case GL_MAX_MODELVIEW_STACK_DEPTH:
        store(0, modelview_depth);
        break;
    case GL_MAX_PROJECTION_STACK_DEPTH:
        store(0, projection_depth);
        break;
    case GL_MAX_TEXTURE_STACK_DEPTH:
        store(0, texture_depth);
        break;
    case GL_RED_BITS:
    case GL_GREEN_BITS:
    case GL_BLUE_BITS:
    case GL_ALPHA_BITS:
        store(0, 8);
        break;
    case GL_DEPTH_BITS:
        store(0, depth_format(current->pixel_format).bits);
        break;
    case GL_DEPTH_WRITEMASK:
        store(0, current->depth_write);
        break;
    case GL_DEPTH_FUNC:
        store(0, current->depth_func);
        break;
    case GL_DEPTH_CLEAR_VALUE:
        if constexpr (std::is_same_v<Scalar, GLint>)
            store(0, std::lround(current->depth_clear_value * 2147483647.0));
        else
            store(0, current->depth_clear_value);
        break;
    case GL_DRAW_BUFFER: store(0, current->draw_buffer); break;
    case GL_READ_BUFFER: store(0, current->read_buffer); break;
    case GL_COLOR_WRITEMASK:
        for (unsigned i = 0; i < 4; ++i)
            store(i, !!(current->color_write_mask & (1u << i)));
        break;
    case GL_STENCIL_FUNC: store(0, current->stencil.func); break;
    case GL_STENCIL_REF: store(0, current->stencil.ref); break;
    case GL_STENCIL_VALUE_MASK: store(0, current->stencil.read_mask); break;
    case GL_STENCIL_FAIL: store(0, current->stencil.fail); break;
    case GL_STENCIL_PASS_DEPTH_FAIL: store(0, current->stencil.depth_fail); break;
    case GL_STENCIL_PASS_DEPTH_PASS: store(0, current->stencil.pass); break;
    case GL_STENCIL_BITS:
        store(0, depth_format(current->pixel_format).stencil_bits);
        break;
    case GL_INDEX_WRITEMASK: store(0, static_cast<GLint>(current->index_write_mask)); break;
    case GL_STENCIL_WRITEMASK:
        store(0, static_cast<GLint>(current->stencil.write_mask));
        break;
    case GL_STENCIL_CLEAR_VALUE:
        store(0, current->stencil.clear_value);
        break;
    case GL_SCISSOR_TEST:
        store(0, current->scissor.enabled);
        break;
    case GL_SCISSOR_BOX:
        store(0, current->scissor.x);
        store(1, current->scissor.y);
        store(2, current->scissor.width);
        store(3, current->scissor.height);
        break;
    case GL_DOUBLEBUFFER:
    case GL_RGBA_MODE:
        store(0, GL_TRUE);
        break;
    default:
        set_error(GL_INVALID_ENUM);
    }
}

GLfloat clamp_color(GLfloat value)
{
    return !(value > 0.0f) ? 0.0f : value > 1.0f ? 1.0f : value;
}

GLfloat *light_parameter(Light &light, GLenum pname)
{
    switch (pname) {
    case GL_AMBIENT: return light.ambient;
    case GL_DIFFUSE: return light.diffuse;
    case GL_SPECULAR: return light.specular;
    case GL_POSITION: return light.position;
    case GL_SPOT_DIRECTION: return light.spot_direction;
    case GL_SPOT_EXPONENT: return &light.spot_exponent;
    case GL_SPOT_CUTOFF: return &light.spot_cutoff;
    case GL_CONSTANT_ATTENUATION:
    case GL_LINEAR_ATTENUATION:
    case GL_QUADRATIC_ATTENUATION:
        return &light.attenuation[pname - GL_CONSTANT_ATTENUATION];
    default: return nullptr;
    }
}

bool is_attenuation(GLenum pname)
{
    return pname >= GL_CONSTANT_ATTENUATION && pname <= GL_QUADRATIC_ATTENUATION;
}

GLfloat *light_parameter_for_access(GLenum name, GLenum pname, const GLfloat *value)
{
    if (!outside_primitive())
        return nullptr;
    GLfloat *stored = name >= GL_LIGHT0 && name < GL_LIGHT0 + light_count ?
        light_parameter(current->lights[name - GL_LIGHT0], pname) : nullptr;
    if (!stored)
        set_error(GL_INVALID_ENUM);
    else if (!value)
        set_error(GL_INVALID_VALUE);
    return value ? stored : nullptr;
}

void APIENTRY lightfv(GLenum name, GLenum pname, const GLfloat *value)
{
    auto *dst = light_parameter_for_access(name, pname, value);
    if (!dst)
        return;
    if ((pname == GL_SPOT_EXPONENT && !(*value >= 0 && *value <= 128)) ||
        (pname == GL_SPOT_CUTOFF && !(*value >= 0 && (*value <= 90 || *value == 180))) ||
        (is_attenuation(pname) && !(*value >= 0))) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    ListCommand command{ListOp::light, name, pname};
    memcpy(command.values, value, (pname == GL_POSITION || pname == GL_AMBIENT ||
        pname == GL_DIFFUSE || pname == GL_SPECULAR ? 4 :
        pname == GL_SPOT_DIRECTION ? 3 : 1) * sizeof(*value));
    if (record_list_command(std::move(command)))
        return;
    if (pname == GL_POSITION) {
        transform(current->modelview.top, value, dst);
    } else if (pname == GL_SPOT_DIRECTION) {
        const Vec3 transformed = transform_normal(current->modelview.top,
            {value[0], value[1], value[2]});
        dst[0] = transformed.x; dst[1] = transformed.y; dst[2] = transformed.z;
    } else if (is_attenuation(pname)) {
        *dst = *value;
    } else {
        memcpy(dst, value, (pname == GL_SPOT_EXPONENT || pname == GL_SPOT_CUTOFF ? 1 : 4) * sizeof(*dst));
    }
}

void APIENTRY lightiv(GLenum name, GLenum pname, const GLint *value)
{
    if (!outside_primitive())
        return;
    if (name < GL_LIGHT0 || name >= GL_LIGHT0 + light_count ||
        !light_parameter(current->lights[name - GL_LIGHT0], pname)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!value) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    const unsigned count = pname == GL_POSITION || pname == GL_AMBIENT ||
        pname == GL_DIFFUSE || pname == GL_SPECULAR ? 4 :
        pname == GL_SPOT_DIRECTION ? 3 : 1;
    GLfloat converted[4] = {};
    for (unsigned i = 0; i < count; ++i)
        converted[i] = pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR ?
            normalized_component(value[i]) : static_cast<GLfloat>(value[i]);
    lightfv(name, pname, converted);
}

void APIENTRY lighti(GLenum name, GLenum pname, GLint value)
{
    if (is_attenuation(pname) || pname == GL_SPOT_EXPONENT || pname == GL_SPOT_CUTOFF)
        lightiv(name, pname, &value);
    else if (outside_primitive())
        set_error(GL_INVALID_ENUM);
}

void APIENTRY get_lightfv(GLenum name, GLenum pname, GLfloat *value)
{
    if (const auto *stored = light_parameter_for_access(name, pname, value))
        memcpy(value, stored, (is_attenuation(pname) || pname == GL_SPOT_EXPONENT ||
            pname == GL_SPOT_CUTOFF ? 1 : pname == GL_SPOT_DIRECTION ? 3 : 4) * sizeof(*value));
}

void APIENTRY get_lightiv(GLenum name, GLenum pname, GLint *value)
{
    const auto *stored = light_parameter_for_access(name, pname,
        reinterpret_cast<const GLfloat *>(value));
    if (!stored)
        return;
    const unsigned count = is_attenuation(pname) || pname == GL_SPOT_EXPONENT ||
        pname == GL_SPOT_CUTOFF ? 1 : pname == GL_SPOT_DIRECTION ? 3 : 4;
    const bool color = pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR;
    for (unsigned i = 0; i < count; ++i) {
        const double v = stored[i];
        const double bounded = color ? std::clamp(v, -1.0, 1.0) :
            std::clamp(v, static_cast<double>(INT_MIN), static_cast<double>(INT_MAX));
        const double converted = color ? (4294967295.0 * bounded - 1.0) / 2.0 : bounded;
        value[i] = std::isnan(converted) ? 0 : static_cast<GLint>(std::clamp(
            std::round(converted), static_cast<double>(INT_MIN), static_cast<double>(INT_MAX)));
    }
}

void APIENTRY lightf(GLenum light, GLenum pname, GLfloat value)
{
    if (is_attenuation(pname) || pname == GL_SPOT_EXPONENT || pname == GL_SPOT_CUTOFF)
        lightfv(light, pname, &value);
    else if (outside_primitive())
        set_error(GL_INVALID_ENUM);
}

void apply_material(Material &material, GLenum pname, const GLfloat *value)
{
    if (pname == GL_SHININESS) {
        material.shininess = *value;
        return;
    }
    if (pname == GL_COLOR_INDEXES) {
        memcpy(material.color_indexes, value, sizeof(material.color_indexes));
        return;
    }
    if (pname == GL_AMBIENT || pname == GL_AMBIENT_AND_DIFFUSE)
        memcpy(material.ambient, value, sizeof(material.ambient));
    if (pname == GL_DIFFUSE || pname == GL_AMBIENT_AND_DIFFUSE)
        memcpy(material.diffuse, value, sizeof(material.diffuse));
    if (pname == GL_SPECULAR)
        memcpy(material.specular, value, sizeof(material.specular));
    if (pname == GL_EMISSION)
        memcpy(material.emission, value, sizeof(material.emission));
}

void update_color_material()
{
    if (!current->color_material)
        return;
    if (current->color_material_face != GL_BACK)
        apply_material(current->front_material, current->color_material_mode, current->vertex_color);
    if (current->color_material_face != GL_FRONT)
        apply_material(current->back_material, current->color_material_mode, current->vertex_color);
}

void APIENTRY color_material(GLenum face, GLenum mode)
{
    if (!outside_primitive())
        return;
    if ((face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) ||
        (mode != GL_AMBIENT && mode != GL_DIFFUSE && mode != GL_AMBIENT_AND_DIFFUSE &&
         mode != GL_SPECULAR && mode != GL_EMISSION)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (record_list_command({ListOp::color_material, face, mode}))
        return;
    if (current->color_material_face == face && current->color_material_mode == mode)
        return;
    current->color_material_face = face;
    current->color_material_mode = mode;
    update_color_material();
}

bool material_tracks_color(GLenum face, GLenum pname)
{
    if (!current->color_material ||
        (current->color_material_face != face && current->color_material_face != GL_FRONT_AND_BACK))
        return false;
    const GLenum mode = current->color_material_mode;
    return mode == pname || (mode == GL_AMBIENT_AND_DIFFUSE &&
                             (pname == GL_AMBIENT || pname == GL_DIFFUSE));
}

void apply_untracked_material(Material &material, GLenum face, GLenum pname, const GLfloat *value)
{
    if (pname == GL_AMBIENT_AND_DIFFUSE) {
        if (!material_tracks_color(face, GL_AMBIENT))
            apply_material(material, GL_AMBIENT, value);
        if (!material_tracks_color(face, GL_DIFFUSE))
            apply_material(material, GL_DIFFUSE, value);
    } else if (!material_tracks_color(face, pname)) {
        apply_material(material, pname, value);
    }
}

void APIENTRY materialfv(GLenum face, GLenum pname, const GLfloat *value)
{
    // Material updates are also legal between glBegin and glEnd.
    if ((face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) ||
        (pname != GL_AMBIENT && pname != GL_DIFFUSE && pname != GL_AMBIENT_AND_DIFFUSE &&
         pname != GL_SPECULAR && pname != GL_EMISSION && pname != GL_SHININESS &&
         pname != GL_COLOR_INDEXES)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!value || (pname == GL_SHININESS && !(*value >= 0 && *value <= 128))) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    ListCommand command{ListOp::material, face, pname};
    memcpy(command.values, value, (pname == GL_SHININESS ? 1 :
        pname == GL_COLOR_INDEXES ? 3 : 4) * sizeof(*value));
    if (record_list_command(std::move(command)))
        return;
    if (face != GL_BACK)
        apply_untracked_material(current->front_material, GL_FRONT, pname, value);
    if (face != GL_FRONT)
        apply_untracked_material(current->back_material, GL_BACK, pname, value);
}

void APIENTRY materialf(GLenum face, GLenum pname, GLfloat value)
{
    if (pname == GL_SHININESS)
        materialfv(face, pname, &value);
    else
        set_error(GL_INVALID_ENUM);
}

void APIENTRY materiali(GLenum face, GLenum pname, GLint value)
{
    if (pname == GL_SHININESS)
        materialf(face, pname, static_cast<GLfloat>(value));
    else
        set_error(GL_INVALID_ENUM);
}

void APIENTRY materialiv(GLenum face, GLenum pname, const GLint *value)
{
    if ((face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) ||
        (pname != GL_AMBIENT && pname != GL_DIFFUSE && pname != GL_AMBIENT_AND_DIFFUSE &&
         pname != GL_SPECULAR && pname != GL_EMISSION && pname != GL_SHININESS &&
         pname != GL_COLOR_INDEXES)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!value) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    const unsigned count = pname == GL_SHININESS ? 1 : pname == GL_COLOR_INDEXES ? 3 : 4;
    GLfloat converted[4] = {};
    for (unsigned i = 0; i < count; ++i)
        converted[i] = pname == GL_SHININESS || pname == GL_COLOR_INDEXES ?
            static_cast<GLfloat>(value[i]) : normalized_component(value[i]);
    materialfv(face, pname, converted);
}

const GLfloat *material_query_parameter(GLenum face, GLenum pname, const void *value)
{
    if (!outside_primitive())
        return nullptr;
    if (face != GL_FRONT && face != GL_BACK) {
        set_error(GL_INVALID_ENUM);
        return nullptr;
    }
    const auto &material = face == GL_FRONT ? current->front_material : current->back_material;
    const GLfloat *stored;
    switch (pname) {
    case GL_AMBIENT: stored = material.ambient; break;
    case GL_DIFFUSE: stored = material.diffuse; break;
    case GL_SPECULAR: stored = material.specular; break;
    case GL_EMISSION: stored = material.emission; break;
    case GL_SHININESS: stored = &material.shininess; break;
    case GL_COLOR_INDEXES: stored = material.color_indexes; break;
    default: set_error(GL_INVALID_ENUM); return nullptr;
    }
    if (!value) {
        set_error(GL_INVALID_VALUE);
        return nullptr;
    }
    return stored;
}

void APIENTRY get_materialfv(GLenum face, GLenum pname, GLfloat *value)
{
    if (const auto *stored = material_query_parameter(face, pname, value))
        memcpy(value, stored, (pname == GL_SHININESS ? 1 :
            pname == GL_COLOR_INDEXES ? 3 : 4) * sizeof(*value));
}

void APIENTRY get_materialiv(GLenum face, GLenum pname, GLint *value)
{
    const auto *stored = material_query_parameter(face, pname, value);
    if (!stored)
        return;
    const unsigned count = pname == GL_SHININESS ? 1 : pname == GL_COLOR_INDEXES ? 3 : 4;
    for (unsigned i = 0; i < count; ++i) {
        if (pname == GL_SHININESS || pname == GL_COLOR_INDEXES) {
            const double bounded = std::clamp(static_cast<double>(stored[i]),
                static_cast<double>(INT_MIN), static_cast<double>(INT_MAX));
            value[i] = std::isnan(bounded) ? 0 : static_cast<GLint>(std::llround(bounded));
        } else {
            const double bounded = std::clamp(static_cast<double>(stored[i]), -1.0, 1.0);
            // GL signed color conversion: round(((2^32 - 1) * f - 1) / 2).
            value[i] = std::isnan(bounded) ? 0 :
                static_cast<GLint>(std::llround((4294967295.0 * bounded - 1.0) / 2.0));
        }
    }
}

template<typename Scalar>
void APIENTRY normal3(Scalar x, Scalar y, Scalar z)
{
    const auto convert = [](Scalar value) -> GLfloat {
        if constexpr (std::is_integral_v<Scalar>) {
            // OpenGL 1.1 Table 2.6 specifies an affine conversion for signed normals.
            return static_cast<GLfloat>((2.0 * value + 1.0) /
                (2.0 * std::numeric_limits<Scalar>::max() + 1.0));
        } else {
            return static_cast<GLfloat>(value);
        }
    };
    const GLfloat nx = convert(x), ny = convert(y), nz = convert(z);
    if (!record_list_command({ListOp::normal, 0, 0, {nx, ny, nz}}))
        current->normal = {nx, ny, nz};
}

template<typename Scalar>
void APIENTRY normal3v(const Scalar *value)
{
    if (value)
        normal3(value[0], value[1], value[2]);
    else
        set_error(GL_INVALID_VALUE);
}

void APIENTRY map_grid1d(GLint count, GLdouble first, GLdouble last)
{
    if (!outside_primitive()) return;
    if (count <= 0) { set_error(GL_INVALID_VALUE); return; }
    ListCommand command{ListOp::map_grid1, static_cast<GLenum>(count)};
    command.plane[0] = first; command.plane[1] = last;
    if (!record_list_command(std::move(command)))
        current->grid1 = {count, first, last};
}

void APIENTRY map_grid1f(GLint count, GLfloat first, GLfloat last)
{
    map_grid1d(count, first, last);
}

void APIENTRY map_grid2d(GLint ucount, GLdouble ufirst, GLdouble ulast,
                        GLint vcount, GLdouble vfirst, GLdouble vlast)
{
    if (!outside_primitive()) return;
    if (ucount <= 0 || vcount <= 0) { set_error(GL_INVALID_VALUE); return; }
    ListCommand command{ListOp::map_grid2, static_cast<GLenum>(ucount), static_cast<GLenum>(vcount)};
    command.plane[0] = ufirst; command.plane[1] = ulast;
    command.plane[2] = vfirst; command.plane[3] = vlast;
    if (!record_list_command(std::move(command))) {
        current->grid2[0] = {ucount, ufirst, ulast};
        current->grid2[1] = {vcount, vfirst, vlast};
    }
}

void APIENTRY map_grid2f(GLint ucount, GLfloat ufirst, GLfloat ulast,
                        GLint vcount, GLfloat vfirst, GLfloat vlast)
{
    map_grid2d(ucount, ufirst, ulast, vcount, vfirst, vlast);
}

void APIENTRY shade_model(GLenum mode)
{
    if (recording_primitive())
        set_error(GL_INVALID_OPERATION);
    else if (mode != GL_FLAT && mode != GL_SMOOTH)
        set_error(GL_INVALID_ENUM);
    else if (!record_list_command({ListOp::shade, mode}))
        current->shade = mode;
}

void APIENTRY polygon_mode(GLenum face, GLenum mode)
{
    if (!outside_primitive())
        return;
    if ((face != GL_FRONT && face != GL_BACK && face != GL_FRONT_AND_BACK) ||
        (mode != GL_POINT && mode != GL_LINE && mode != GL_FILL)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (record_list_command({ListOp::polygon_mode, face, mode}))
        return;
    if (face != GL_BACK)
        current->polygon_mode[0] = mode;
    if (face != GL_FRONT)
        current->polygon_mode[1] = mode;
}

void APIENTRY line_width(GLfloat width)
{
    if (!outside_primitive())
        return;
    if (current->forward_compatible && width > 1) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (std::isnan(width) || width <= 0.0f) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (record_list_command({ListOp::line_width, 0, 0, {width}}))
        return;
    current->line_width = width;
}

void APIENTRY edge_flag(GLboolean enabled)
{
    if (!record_list_command({ListOp::edge_flag, enabled}))
        current->edge = enabled != GL_FALSE;
}

void APIENTRY edge_flag_vector(const GLboolean *enabled)
{
    if (enabled)
        edge_flag(*enabled);
}

void APIENTRY cull_face(GLenum mode)
{
    if (!outside_primitive())
        return;
    if (mode == GL_FRONT || mode == GL_BACK || mode == GL_FRONT_AND_BACK)
        current->cull_face = mode;
    else
        set_error(GL_INVALID_ENUM);
}

void APIENTRY front_face(GLenum mode)
{
    if (!outside_primitive())
        return;
    if (mode != GL_CW && mode != GL_CCW) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!record_list_command({ListOp::front_face, mode}))
        current->front_face = mode;
}

void apply_light_model(GLenum pname, const GLfloat *value)
{
    ListCommand command{ListOp::light_model, pname};
    const unsigned count = pname == GL_LIGHT_MODEL_AMBIENT ? 4 : 1;
    std::copy_n(value, count, command.values);
    if (record_list_command(std::move(command)))
        return;
    if (pname == GL_LIGHT_MODEL_AMBIENT)
        std::copy_n(value, count, current->scene_ambient);
    else if (pname == GL_LIGHT_MODEL_LOCAL_VIEWER)
        current->local_viewer = value[0] != 0;
    else
        current->two_sided = value[0] != 0;
}

template<typename Scalar>
void APIENTRY light_model(GLenum pname, Scalar value)
{
    if (!outside_primitive())
        return;
    if (pname != GL_LIGHT_MODEL_TWO_SIDE && pname != GL_LIGHT_MODEL_LOCAL_VIEWER) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    const GLfloat enabled = value != 0;
    apply_light_model(pname, &enabled);
}

template<typename Scalar>
void APIENTRY light_model_vector(GLenum pname, const Scalar *value)
{
    if (!outside_primitive())
        return;
    if (pname != GL_LIGHT_MODEL_AMBIENT && pname != GL_LIGHT_MODEL_TWO_SIDE &&
        pname != GL_LIGHT_MODEL_LOCAL_VIEWER) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!value) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (pname != GL_LIGHT_MODEL_AMBIENT) {
        const GLfloat enabled = *value != 0;
        apply_light_model(pname, &enabled);
        return;
    }
    GLfloat ambient[4];
    for (unsigned i = 0; i < 4; ++i)
        ambient[i] = normalized_component(value[i]);
    apply_light_model(pname, ambient);
}

void shade_vertex(const GLfloat *input, GLenum face, GLfloat *color)
{
    const auto &material = face == GL_FRONT ? current->front_material : current->back_material;
    // The tracked inputs come from the vertex color, even when GL_CURRENT_BIT
    // restored that color without restoring the material queried by glGetMaterial.
    const auto *ambient = material_tracks_color(face, GL_AMBIENT) ?
        current->vertex_color : material.ambient;
    const auto *diffuse_color = material_tracks_color(face, GL_DIFFUSE) ?
        current->vertex_color : material.diffuse;
    const auto *specular_color = material_tracks_color(face, GL_SPECULAR) ?
        current->vertex_color : material.specular;
    const auto *emission = material_tracks_color(face, GL_EMISSION) ?
        current->vertex_color : material.emission;
    const auto &modelview = current->modelview.top;
    Vec3 n = transform_normal(modelview, current->normal);
    if (current->normalize)
        n = normalized(n);
    if (face == GL_BACK)
        n = {-n.x, -n.y, -n.z};
    GLfloat eye[4];
    transform(modelview, input, eye);
    Vec3 viewer = {0, 0, 1};
    if (current->local_viewer) {
        const GLfloat sign = eye[3] < 0 ? 1.0f : -1.0f;
        viewer = normalized({sign * eye[0], sign * eye[1], sign * eye[2]});
    }
    for (unsigned i = 0; i < 3; ++i)
        color[i] = emission[i] + current->scene_ambient[i] * ambient[i];

    for (const auto &light : current->lights) {
        if (!light.enabled)
            continue;
        const auto *p = light.position;
        Vec3 direction = {p[0], p[1], p[2]};
        GLfloat attenuation = 1;
        if (p[3] != 0) {
            const GLfloat w = eye[3] != 0 ? eye[3] : 1;
            direction = {p[0]/p[3] - eye[0]/w, p[1]/p[3] - eye[1]/w, p[2]/p[3] - eye[2]/w};
            const auto distance = std::hypot(direction.x, direction.y, direction.z);
            const auto *k = light.attenuation;
            attenuation = 1 / (k[0] + distance * (k[1] + distance * k[2]));
        }
        if (light.spot_cutoff != 180) {
            const Vec3 spot = normalized({light.spot_direction[0],
                light.spot_direction[1], light.spot_direction[2]});
            const Vec3 toward_vertex = normalized({-direction.x, -direction.y, -direction.z});
            const GLfloat cosine = dot(spot, toward_vertex);
            const GLfloat limit = light.spot_cutoff == 90 ? 0 :
                std::cos(light.spot_cutoff * 3.14159265358979323846f / 180);
            attenuation *= cosine >= limit ?
                std::pow(std::max(cosine, 0.0f), light.spot_exponent) : 0;
        }
        direction = normalized(direction);
        const auto diffuse = dot(n, direction);
        GLfloat specular = 0;
        if (diffuse > 0) {
            const auto half = normalized({direction.x + viewer.x, direction.y + viewer.y, direction.z + viewer.z});
            const auto cosine = dot(n, half);
            specular = std::pow(cosine > 0 ? cosine : 0, material.shininess);
        }
        for (unsigned i = 0; i < 3; ++i) {
            const GLfloat contribution = light.ambient[i] * ambient[i] +
                (diffuse > 0 ? diffuse : 0) * light.diffuse[i] * diffuse_color[i] +
                specular * light.specular[i] * specular_color[i];
            if (contribution != 0)
                color[i] += attenuation * contribution;
        }
    }
    for (unsigned i = 0; i < 3; ++i)
        color[i] = clamp_color(color[i]);
    color[3] = clamp_color(diffuse_color[3]);
}

MatrixStack *matrix_stack_for_update()
{
    if (!outside_primitive())
        return nullptr;
    return current->matrix_mode == GL_PROJECTION ? &current->projection :
        current->matrix_mode == GL_TEXTURE ? &current->texture_matrix : &current->modelview;
}

Matrix *matrix_for_update()
{
    auto *stack = matrix_stack_for_update();
    return stack ? &stack->top : nullptr;
}

void APIENTRY matrix_mode(GLenum mode)
{
    if (!matrix_for_update())
        return;
    if (mode != GL_MODELVIEW && mode != GL_PROJECTION && mode != GL_TEXTURE) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!record_list_command({ListOp::matrix_mode, mode}))
        current->matrix_mode = mode;
}

void APIENTRY load_identity()
{
    if (auto *matrix = matrix_for_update()) {
        if (!record_list_command({ListOp::load_identity}))
            *matrix = identity_matrix;
    }
}

template<typename Scalar>
void APIENTRY load_matrix(const Scalar *values)
{
    if (auto *matrix = matrix_for_update()) {
        if (!values) {
            set_error(GL_INVALID_VALUE);
            return;
        }
        Matrix incoming;
        for (unsigned i = 0; i < 16; ++i)
            incoming.values[i] = static_cast<GLfloat>(values[i]);
        ListCommand command{ListOp::load_matrix};
        command.matrix = incoming;
        if (!record_list_command(std::move(command)))
            *matrix = incoming;
    }
}

template<typename Scalar>
void APIENTRY mult_matrix(const Scalar *values)
{
    if (auto *matrix = matrix_for_update()) {
        if (!values) {
            set_error(GL_INVALID_VALUE);
            return;
        }
        Matrix right;
        for (unsigned i = 0; i < 16; ++i)
            right.values[i] = static_cast<GLfloat>(values[i]);
        ListCommand command{ListOp::mult_matrix};
        command.matrix = right;
        if (!record_list_command(std::move(command)))
            *matrix = multiply(*matrix, right);
    }
}

void generate_texture_coordinates(const GLfloat *position, GLfloat *uv);

// Record object coordinates so a display list uses the caller's transforms.
void raster_position(GLdouble x, GLdouble y, GLdouble z, GLdouble homogeneous_w)
{
    if (!outside_primitive())
        return;
    const GLfloat input[] = {static_cast<GLfloat>(x), static_cast<GLfloat>(y), static_cast<GLfloat>(z), static_cast<GLfloat>(homogeneous_w)};
    ListCommand command{ListOp::raster_position};
    command.plane[0] = x;
    command.plane[1] = y;
    command.plane[2] = z;
    command.plane[3] = homogeneous_w;
    if (record_list_command(std::move(command)))
        return;

    // Keep intermediate precision near pixel boundaries used by glBitmap.
    const GLdouble position[] = {x, y, z, homogeneous_w};
    GLdouble eye[4], clip[4];
    transform(current->modelview.top, position, eye);
    transform(current->projection.top, eye, clip);
    auto &raster = current->raster_position;
    const GLdouble w = clip[3];
    raster.valid = w > 0 &&
        std::abs(clip[0]) <= w && std::abs(clip[1]) <= w && std::abs(clip[2]) <= w;
    if (raster.valid) {
        for (unsigned plane = 0; plane < user_clip_planes; ++plane) {
            if (!current->clip_plane_enabled[plane])
                continue;
            GLdouble distance = 0;
            for (unsigned i = 0; i < 4; ++i)
                distance += current->eye_plane[plane][i] * eye[i];
            if (distance < 0) {
                raster.valid = false;
                break;
            }
        }
    }
    if (!raster.valid)
        return;

    BackendLock backing(current->selection.mode != GL_RENDER ? nullptr : current->backend);
    const auto width = current->viewport_set ? current->viewport_width :
        current->drawable ? current->drawable->width : 0;
    const auto height = current->viewport_set ? current->viewport_height :
        current->drawable ? current->drawable->height : 0;
    // Apply the viewport scale and bias in window-coordinate precision.
    // Keeping the scale product in double can place integral positions just
    // below a pixel boundary, which shifts the subsequent bitmap by one.
    const GLfloat half_width = width * 0.5f, half_height = height * 0.5f;
    const GLfloat scaled_x = static_cast<GLfloat>(clip[0] / w) * half_width;
    const GLfloat scaled_y = static_cast<GLfloat>(clip[1] / w) * half_height;
    raster.window[0] = scaled_x + (current->viewport_x + half_width);
    raster.window[1] = scaled_y + (current->viewport_y + half_height);
    const auto [near_z, far_z] = current->depth_range;
    raster.window[2] = near_z + (clip[2] / w + 1) / 2 * (far_z - near_z);
    raster.window[3] = w;
    if (current->selection.mode == GL_SELECT) {
        auto &selection = current->selection;
        selection.hit = true;
        selection.min_depth = std::min(selection.min_depth, GLdouble(raster.window[2]));
        selection.max_depth = std::max(selection.max_depth, GLdouble(raster.window[2]));
    }
    if (current->lighting)
        shade_vertex(input, GL_FRONT, raster.color);
    else
        for (unsigned i = 0; i < 4; ++i)
            raster.color[i] = clamp_color(current->vertex_color[i]);
    memcpy(raster.uv, current->uv, sizeof(raster.uv));
    generate_texture_coordinates(input, raster.uv);
    GLfloat transformed_uv[4];
    transform(current->texture_matrix.top, raster.uv, transformed_uv);
    memcpy(raster.uv, transformed_uv, sizeof(raster.uv));
    raster.fog_coord = current->fog.source == GL_FOG_COORDINATE_EXT ? current->fog_coord : eye[2];
}

void APIENTRY raster_pos2d(GLdouble x, GLdouble y) { raster_position(x, y, 0, 1); }
void APIENTRY raster_pos2dv(const GLdouble *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    raster_position(v[0], v[1], 0, 1);
}
void APIENTRY raster_pos2f(GLfloat x, GLfloat y) { raster_position(x, y, 0, 1); }
void APIENTRY raster_pos2fv(const GLfloat *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    raster_position(v[0], v[1], 0, 1);
}
void APIENTRY raster_pos2i(GLint x, GLint y) { raster_position(x, y, 0, 1); }
void APIENTRY raster_pos2iv(const GLint *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    raster_position(v[0], v[1], 0, 1);
}
void APIENTRY raster_pos2s(GLshort x, GLshort y) { raster_position(x, y, 0, 1); }
void APIENTRY raster_pos2sv(const GLshort *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    raster_position(v[0], v[1], 0, 1);
}
void APIENTRY raster_pos3d(GLdouble x, GLdouble y, GLdouble z) { raster_position(x, y, z, 1); }
void APIENTRY raster_pos3dv(const GLdouble *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    raster_position(v[0], v[1], v[2], 1);
}
void APIENTRY raster_pos3f(GLfloat x, GLfloat y, GLfloat z) { raster_position(x, y, z, 1); }
void APIENTRY raster_pos3fv(const GLfloat *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    raster_position(v[0], v[1], v[2], 1);
}
void APIENTRY raster_pos3i(GLint x, GLint y, GLint z) { raster_position(x, y, z, 1); }
void APIENTRY raster_pos3iv(const GLint *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    raster_position(v[0], v[1], v[2], 1);
}
void APIENTRY raster_pos3s(GLshort x, GLshort y, GLshort z) { raster_position(x, y, z, 1); }
void APIENTRY raster_pos3sv(const GLshort *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    raster_position(v[0], v[1], v[2], 1);
}
void APIENTRY raster_pos4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w) { raster_position(x, y, z, w); }
void APIENTRY raster_pos4dv(const GLdouble *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    raster_position(v[0], v[1], v[2], v[3]);
}
void APIENTRY raster_pos4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) { raster_position(x, y, z, w); }
void APIENTRY raster_pos4fv(const GLfloat *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    raster_position(v[0], v[1], v[2], v[3]);
}
void APIENTRY raster_pos4i(GLint x, GLint y, GLint z, GLint w) { raster_position(x, y, z, w); }
void APIENTRY raster_pos4iv(const GLint *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    raster_position(v[0], v[1], v[2], v[3]);
}
void APIENTRY raster_pos4s(GLshort x, GLshort y, GLshort z, GLshort w) { raster_position(x, y, z, w); }
void APIENTRY raster_pos4sv(const GLshort *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    raster_position(v[0], v[1], v[2], v[3]);
}

void APIENTRY ortho(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top,
                   GLdouble near_z, GLdouble far_z)
{
    auto *matrix = matrix_for_update();
    if (!matrix)
        return;
    if (left == right || bottom == top || near_z == far_z) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    Matrix transform = identity_matrix;
    transform.values[0] = static_cast<GLfloat>(2 / (right - left));
    transform.values[5] = static_cast<GLfloat>(2 / (top - bottom));
    transform.values[10] = static_cast<GLfloat>(-2 / (far_z - near_z));
    transform.values[12] = static_cast<GLfloat>(-(right + left) / (right - left));
    transform.values[13] = static_cast<GLfloat>(-(top + bottom) / (top - bottom));
    transform.values[14] = static_cast<GLfloat>(-(far_z + near_z) / (far_z - near_z));
    mult_matrix(transform.values);
}

void APIENTRY frustum(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top,
                     GLdouble near_z, GLdouble far_z)
{
    auto *matrix = matrix_for_update();
    if (!matrix)
        return;
    if (left == right || bottom == top || near_z <= 0 || far_z <= 0 || near_z == far_z) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    Matrix transform = {};
    transform.values[0] = static_cast<GLfloat>(2 * near_z / (right - left));
    transform.values[5] = static_cast<GLfloat>(2 * near_z / (top - bottom));
    transform.values[8] = static_cast<GLfloat>((right + left) / (right - left));
    transform.values[9] = static_cast<GLfloat>((top + bottom) / (top - bottom));
    transform.values[10] = static_cast<GLfloat>(-(far_z + near_z) / (far_z - near_z));
    transform.values[11] = -1;
    transform.values[14] = static_cast<GLfloat>(-2 * far_z * near_z / (far_z - near_z));
    mult_matrix(transform.values);
}

template<typename Scalar>
void APIENTRY rotate(Scalar angle, Scalar x, Scalar y, Scalar z)
{
    auto *matrix = matrix_for_update();
    if (!matrix)
        return;
    const double length = std::hypot(static_cast<double>(x), static_cast<double>(y),
                                     static_cast<double>(z));
    if (length == 0)
        return;
    const double u = x / length, v = y / length, w = z / length;
    constexpr double radians_per_degree = 0.017453292519943295;
    const double c = std::cos(angle * radians_per_degree);
    const double s = std::sin(angle * radians_per_degree), t = 1 - c;
    const Matrix transform = {{
        static_cast<GLfloat>(t*u*u+c), static_cast<GLfloat>(t*u*v+s*w), static_cast<GLfloat>(t*u*w-s*v), 0,
        static_cast<GLfloat>(t*u*v-s*w), static_cast<GLfloat>(t*v*v+c), static_cast<GLfloat>(t*v*w+s*u), 0,
        static_cast<GLfloat>(t*u*w+s*v), static_cast<GLfloat>(t*v*w-s*u), static_cast<GLfloat>(t*w*w+c), 0,
        0, 0, 0, 1
    }};
    mult_matrix(transform.values);
}

template<typename Scalar>
void APIENTRY translate(Scalar x, Scalar y, Scalar z)
{
    auto *matrix = matrix_for_update();
    if (!matrix)
        return;
    const auto tx = static_cast<GLfloat>(x);
    const auto ty = static_cast<GLfloat>(y);
    const auto tz = static_cast<GLfloat>(z);
    if (record_list_command({ListOp::translate, 0, 0, {tx, ty, tz}}))
        return;
    Matrix transform = identity_matrix;
    transform.values[12] = tx;
    transform.values[13] = ty;
    transform.values[14] = tz;
    *matrix = multiply(*matrix, transform);
}

template<typename Scalar>
void APIENTRY scale(Scalar x, Scalar y, Scalar z)
{
    auto *matrix = matrix_for_update();
    if (!matrix)
        return;
    const auto sx = static_cast<GLfloat>(x);
    const auto sy = static_cast<GLfloat>(y);
    const auto sz = static_cast<GLfloat>(z);
    if (record_list_command({ListOp::scale, 0, 0, {sx, sy, sz}}))
        return;
    Matrix transform = identity_matrix;
    transform.values[0] = sx;
    transform.values[5] = sy;
    transform.values[10] = sz;
    *matrix = multiply(*matrix, transform);
}

void APIENTRY push_matrix()
{
    auto *stack = matrix_stack_for_update();
    if (!stack || record_list_command({ListOp::push_matrix}))
        return;
    const UINT limit = current->matrix_mode == GL_PROJECTION ? projection_depth :
        current->matrix_mode == GL_TEXTURE ? texture_depth : modelview_depth;
    if (stack->depth == limit) {
        set_error(GL_STACK_OVERFLOW);
        return;
    }
    stack->saved[stack->depth - 1] = stack->top;
    ++stack->depth;
}

void APIENTRY pop_matrix()
{
    auto *stack = matrix_stack_for_update();
    if (!stack || record_list_command({ListOp::pop_matrix}))
        return;
    if (stack->depth == 1) {
        set_error(GL_STACK_UNDERFLOW);
        return;
    }
    --stack->depth;
    stack->top = stack->saved[stack->depth - 1];
}

void APIENTRY clip_plane(GLenum plane, const GLdouble *equation)
{
    if (!outside_primitive())
        return;
    if (plane < GL_CLIP_PLANE0 || plane >= GL_CLIP_PLANE0 + user_clip_planes) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!equation) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (current->compiling && !current->list_depth) {
        ListCommand command{ListOp::clip_plane, plane};
        std::copy_n(equation, 4, command.plane);
        if (record_list_command(std::move(command)))
            return;
    }
    transform_plane(current->modelview.top, equation, current->eye_plane[plane - GL_CLIP_PLANE0]);
}

void APIENTRY get_clip_plane(GLenum plane, GLdouble *equation)
{
    if (!outside_primitive())
        return;
    if (plane < GL_CLIP_PLANE0 || plane >= GL_CLIP_PLANE0 + user_clip_planes) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!equation) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    std::copy_n(current->eye_plane[plane - GL_CLIP_PLANE0], 4, equation);
}

void begin_draw(GLenum mode)
{
    current->drawing = true;
    current->primitive = mode;
    current->strip_parity = 0;
    current->line_counter = 0;
    current->feedback.line_continuation = false;
    current->clip_transform = multiply(current->projection.top, current->modelview.top);
    // Move each enabled eye-space plane into this draw's object coordinates.
    const auto &matrix = current->modelview.top.values;
    for (unsigned plane = 0; plane < user_clip_planes; ++plane) {
        if (!current->clip_plane_enabled[plane])
            continue;
        for (unsigned col = 0; col < 4; ++col) {
            current->object_plane[plane][col] = 0;
            for (unsigned row = 0; row < 4; ++row)
                current->object_plane[plane][col] +=
                    matrix[col * 4 + row] * current->eye_plane[plane][row];
        }
    }
    current->vertex_count = 0;
    current->draw_failed = false;
}

void APIENTRY begin(GLenum mode)
{
    if (recording_primitive()) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    if (mode != GL_POINTS && mode != GL_LINES && mode != GL_LINE_STRIP &&
        mode != GL_LINE_LOOP && mode != GL_TRIANGLES && mode != GL_TRIANGLE_STRIP &&
        mode != GL_TRIANGLE_FAN && mode != GL_QUADS &&
        mode != GL_QUAD_STRIP && mode != GL_POLYGON) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (current->compiling && !current->list_depth)
        current->compile_drawing = true;
    if (record_list_command({ListOp::begin, mode}))
        return;
    begin_draw(mode);
}

void APIENTRY color4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    if (record_list_command({ListOp::color, 0, 0, {r, g, b, a}}))
        return;
    const GLfloat color[] = {r, g, b, a};
    memcpy(current->vertex_color, color, sizeof(color));
    update_color_material();
}

void APIENTRY color4fv(const GLfloat *color)
{
    color4f(color[0], color[1], color[2], color[3]);
}

void APIENTRY color3f(GLfloat r, GLfloat g, GLfloat b)
{
    color4f(r, g, b, 1.0f);
}

void APIENTRY color3fv(const GLfloat *color)
{
    color3f(color[0], color[1], color[2]);
}

void APIENTRY color4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a)
{
    color4f(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
}

void APIENTRY color4ubv(const GLubyte *color)
{
    color4ub(color[0], color[1], color[2], color[3]);
}

void APIENTRY color3ub(GLubyte r, GLubyte g, GLubyte b)
{
    color4ub(r, g, b, 255);
}

template<typename T>
GLfloat color_component(T value)
{
    if constexpr (std::is_floating_point_v<T>)
        return static_cast<GLfloat>(value);
    else if constexpr (std::is_signed_v<T>) {
        constexpr double maximum = static_cast<double>(std::numeric_limits<T>::max());
        return static_cast<GLfloat>((static_cast<double>(value) + 0.5) / (maximum + 0.5));
    } else
        return static_cast<GLfloat>(static_cast<double>(value) /
                                     static_cast<double>(std::numeric_limits<T>::max()));
}

template<typename T, unsigned N>
void color_values(const T *v)
{
    color4f(color_component(v[0]), color_component(v[1]),
            color_component(v[2]), N == 4 ? color_component(v[N - 1]) : 1.0f);
}

template<typename T, unsigned N>
void APIENTRY color_scalar(T r, T g, T b, T a)
{
    const T values[] = {r, g, b, a};
    color_values<T, N>(values);
}

template<typename T>
void APIENTRY color3_scalar(T r, T g, T b)
{
    const T values[] = {r, g, b};
    color_values<T, 3>(values);
}

template<typename T, unsigned N>
void APIENTRY color_vector(const T *v)
{
    color_values<T, N>(v);
}

template<typename Scalar>
void APIENTRY fog_coord_scalar(Scalar coordinate)
{
    if (!current)
        return;
    const GLfloat value = static_cast<GLfloat>(coordinate);
    if (!record_list_command({ListOp::fog_coord, 0, 0, {value}}))
        current->fog_coord = value;
}

template<typename Scalar>
void APIENTRY fog_coord_vector(const Scalar *coordinate)
{
    if (current && coordinate)
        fog_coord_scalar(*coordinate);
}

void APIENTRY tex_coord4f(GLfloat s, GLfloat t, GLfloat r, GLfloat q)
{
    if (record_list_command({ListOp::tex_coord, 0, 0, {s, t, r, q}}))
        return;
    current->uv[0] = s;
    current->uv[1] = t;
    current->uv[2] = r;
    current->uv[3] = q;
}

void APIENTRY tex_coord1d(GLdouble s) { tex_coord4f(s, 0, 0, 1); }
void APIENTRY tex_coord1dv(const GLdouble *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    tex_coord1d(v[0]);
}
void APIENTRY tex_coord1f(GLfloat s) { tex_coord4f(s, 0, 0, 1); }
void APIENTRY tex_coord1fv(const GLfloat *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    tex_coord1f(v[0]);
}
void APIENTRY tex_coord1i(GLint s) { tex_coord4f(s, 0, 0, 1); }
void APIENTRY tex_coord1iv(const GLint *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    tex_coord1i(v[0]);
}
void APIENTRY tex_coord1s(GLshort s) { tex_coord4f(s, 0, 0, 1); }
void APIENTRY tex_coord1sv(const GLshort *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    tex_coord1s(v[0]);
}
void APIENTRY tex_coord2d(GLdouble s, GLdouble t) { tex_coord4f(s, t, 0, 1); }
void APIENTRY tex_coord2dv(const GLdouble *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    tex_coord2d(v[0], v[1]);
}
void APIENTRY tex_coord2f(GLfloat s, GLfloat t) { tex_coord4f(s, t, 0, 1); }
void APIENTRY tex_coord2fv(const GLfloat *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    tex_coord2f(v[0], v[1]);
}
void APIENTRY tex_coord2i(GLint s, GLint t) { tex_coord4f(s, t, 0, 1); }
void APIENTRY tex_coord2iv(const GLint *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    tex_coord2i(v[0], v[1]);
}
void APIENTRY tex_coord2s(GLshort s, GLshort t) { tex_coord4f(s, t, 0, 1); }
void APIENTRY tex_coord2sv(const GLshort *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    tex_coord2s(v[0], v[1]);
}
void APIENTRY tex_coord3d(GLdouble s, GLdouble t, GLdouble r) { tex_coord4f(s, t, r, 1); }
void APIENTRY tex_coord3dv(const GLdouble *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    tex_coord3d(v[0], v[1], v[2]);
}
void APIENTRY tex_coord3f(GLfloat s, GLfloat t, GLfloat r) { tex_coord4f(s, t, r, 1); }
void APIENTRY tex_coord3fv(const GLfloat *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    tex_coord3f(v[0], v[1], v[2]);
}
void APIENTRY tex_coord3i(GLint s, GLint t, GLint r) { tex_coord4f(s, t, r, 1); }
void APIENTRY tex_coord3iv(const GLint *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    tex_coord3i(v[0], v[1], v[2]);
}
void APIENTRY tex_coord3s(GLshort s, GLshort t, GLshort r) { tex_coord4f(s, t, r, 1); }
void APIENTRY tex_coord3sv(const GLshort *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    tex_coord3s(v[0], v[1], v[2]);
}
void APIENTRY tex_coord4d(GLdouble s, GLdouble t, GLdouble r, GLdouble q) { tex_coord4f(s, t, r, q); }
void APIENTRY tex_coord4dv(const GLdouble *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    tex_coord4d(v[0], v[1], v[2], v[3]);
}
void APIENTRY tex_coord4fv(const GLfloat *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    tex_coord4f(v[0], v[1], v[2], v[3]);
}
void APIENTRY tex_coord4i(GLint s, GLint t, GLint r, GLint q) { tex_coord4f(s, t, r, q); }
void APIENTRY tex_coord4iv(const GLint *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    tex_coord4i(v[0], v[1], v[2], v[3]);
}
void APIENTRY tex_coord4s(GLshort s, GLshort t, GLshort r, GLshort q) { tex_coord4f(s, t, r, q); }
void APIENTRY tex_coord4sv(const GLshort *v)
{
    if (!v) { set_error(GL_INVALID_VALUE); return; }
    tex_coord4s(v[0], v[1], v[2], v[3]);
}

// The caller holds texture_lock and only inserts through the returned link.
Texture **find_texture(GLuint name)
{
    auto **link = &current->list_space->textures;
    while (*link && (*link)->name != name)
        link = &(*link)->next;
    return link;
}

void bind_texture_object(Texture *texture)
{
    if (texture)
        ++texture->refs;
    if (current->bound_texture)
        current->bound_texture->release();
    current->bound_texture = texture;
}

bool supported_texture_target(GLenum target)
{
    return target == GL_TEXTURE_1D || target == GL_TEXTURE_2D ||
           (current->core && (target == GL_TEXTURE_2D_ARRAY || target == GL_TEXTURE_CUBE_MAP || target == GL_TEXTURE_3D));
}

void APIENTRY bind_texture(GLenum target, GLuint name)
{
    if (!outside_primitive())
        return;
    if (!supported_texture_target(target)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (record_list_command({ListOp::bind_texture, target, name}))
        return;
    ListLock<true> lock(current->list_space->texture_lock);
    Texture *texture = nullptr;
    if (name) {
        auto **link = find_texture(name);
        if (!*link)
            *link = new (std::nothrow) Texture{name};
        texture = *link;
        if (!texture) {
            set_error(GL_OUT_OF_MEMORY);
            return;
        }
        if (texture->target != GL_NONE && texture->target != target) {
            set_error(GL_INVALID_OPERATION);
            return;
        }
        texture->target = target;
        texture->defined = true;
    }
    if (target == GL_TEXTURE_2D) bind_texture_object(texture);
    else {
        auto &binding = target == GL_TEXTURE_1D ? current->bound_texture_1d :
            target == GL_TEXTURE_2D_ARRAY ? current->bound_texture_array :
            target == GL_TEXTURE_3D ? current->bound_texture_3d : current->bound_texture_cube;
        if (texture) ++texture->refs;
        if (binding) binding->release();
        binding = texture;
    }
}

void APIENTRY gen_textures(GLsizei count, GLuint *names)
{
    if (!outside_primitive())
        return;
    if (count < 0 || (count && !names)) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    auto &space = *current->list_space;
    ListLock<true> lock(space.texture_lock);
    Texture *pending = nullptr;
    GLuint name = space.next_texture;
    for (GLsizei i = 0; i < count; ++i) {
        while (name && *find_texture(name))
            ++name;
        auto *texture = name ? new (std::nothrow) Texture{name} : nullptr;
        if (!texture) {
            while (pending) {
                auto *next = pending->next;
                pending->release();
                pending = next;
            }
            set_error(GL_OUT_OF_MEMORY);
            return;
        }
        texture->next = pending;
        pending = texture;
        ++name;
    }
    for (GLsizei i = count; i > 0; --i) {
        auto *texture = pending;
        pending = pending->next;
        names[i - 1] = texture->name;
        texture->next = space.textures;
        space.textures = texture;
    }
    space.next_texture = name;
}

void APIENTRY delete_textures(GLsizei count, const GLuint *names)
{
    if (!outside_primitive())
        return;
    if (count < 0 || (count && !names)) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    ListLock<true> lock(current->list_space->texture_lock);
    for (GLsizei i = 0; i < count; ++i) {
        auto **link = find_texture(names[i]);
        if (auto *texture = *link) {
            *link = texture->next;
            texture->next = nullptr;
            if (texture == current->bound_texture)
                bind_texture_object(nullptr);
            if (texture == current->bound_texture_1d) {
                current->bound_texture_1d->release();
                current->bound_texture_1d = nullptr;
            }
            if (texture == current->bound_texture_array) {
                current->bound_texture_array->release();
                current->bound_texture_array = nullptr;
            }
            if (texture == current->bound_texture_cube) {
                current->bound_texture_cube->release();
                current->bound_texture_cube = nullptr;
            }
            if (texture == current->bound_texture_3d) {
                current->bound_texture_3d->release();
                current->bound_texture_3d = nullptr;
            }
            texture->release();
        }
    }
}

void APIENTRY prioritize_textures(GLsizei count, const GLuint *names, const GLclampf *priorities)
{
    if (!outside_primitive()) return;
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    if (count && (!names || !priorities)) { set_error(GL_INVALID_VALUE); return; }
    if (!count) return;
    if (current->compiling && !current->list_depth) {
        const size_t item_bytes = sizeof(GLuint) + sizeof(GLfloat);
        if (size_t(count) > SIZE_MAX / item_bytes) { current->compile_failed = true; set_error(GL_OUT_OF_MEMORY); return; }
        const size_t bytes = size_t(count) * item_bytes;
        if (bytes > max_list_payload_bytes - current->pending_list.payload_bytes) { current->compile_failed = true; set_error(GL_OUT_OF_MEMORY); return; }
        ListCommand command{ListOp::prioritize_textures};
        command.first = static_cast<GLenum>(count);
        command.bitmap.reset(new (std::nothrow) GLubyte[bytes]);
        if (!command.bitmap) { current->compile_failed = true; set_error(GL_OUT_OF_MEMORY); return; }
        memcpy(command.bitmap.get(), names, size_t(count) * sizeof(GLuint));
        memcpy(command.bitmap.get() + size_t(count) * sizeof(GLuint), priorities, size_t(count) * sizeof(GLfloat));
        current->pending_list.payload_bytes += bytes;
        const bool execute = current->compile_execute;
        if (record_list_command(std::move(command)) && !execute) return;
    }
    ListLock<true> lock(current->list_space->texture_lock);
    for (GLsizei i = 0; i < count; ++i) {
        auto *texture = *find_texture(names[i]);
        if (texture && texture->defined) texture->priority = std::clamp(priorities[i], 0.0f, 1.0f);
    }
}

GLboolean APIENTRY are_textures_resident(GLsizei count, const GLuint *names, GLboolean *residences)
{
    if (!outside_primitive()) return GL_FALSE;
    if (count < 0) { set_error(GL_INVALID_VALUE); return GL_FALSE; }
    if (count && !names) { set_error(GL_INVALID_VALUE); return GL_FALSE; }
    if (!count) return GL_TRUE;
    if (count && !residences) { set_error(GL_INVALID_VALUE); return GL_FALSE; }
    ListLock<false> lock(current->list_space->texture_lock);
    // Virtual-memory textures are always resident. Validate the whole list
    // first so an invalid name never partially changes the caller's array.
    for (GLsizei i = 0; i < count; ++i) {
        auto *texture = *find_texture(names[i]);
        if (!names[i] || !texture || !texture->defined) {
            set_error(GL_INVALID_VALUE);
            return GL_FALSE;
        }
    }
    return GL_TRUE;
}

GLboolean APIENTRY is_texture(GLuint name)
{
    if (!outside_primitive())
        return GL_FALSE;
    ListLock<false> lock(current->list_space->texture_lock);
    auto *texture = *find_texture(name);
    return texture && texture->defined ? GL_TRUE : GL_FALSE;
}

void APIENTRY tex_parameter_f(GLenum target, GLenum parameter, GLfloat value)
{
    if (!outside_primitive()) return;
    if (!supported_texture_target(target)) { set_error(GL_INVALID_ENUM); return; }
    if (parameter == GL_TEXTURE_PRIORITY) {
        if (!std::isfinite(value)) { set_error(GL_INVALID_VALUE); return; }
        value = std::clamp(value, 0.0f, 1.0f);
    } else {
        bool valid = false;
        switch (parameter) {
        case GL_TEXTURE_MIN_FILTER:
            valid = value == GL_NEAREST || value == GL_LINEAR ||
                (value >= GL_NEAREST_MIPMAP_NEAREST && value <= GL_LINEAR_MIPMAP_LINEAR &&
                 value == static_cast<GLint>(value)); break;
        case GL_TEXTURE_MAG_FILTER: valid = value == GL_NEAREST || value == GL_LINEAR; break;
        case GL_TEXTURE_WRAP_S: case GL_TEXTURE_WRAP_T:
            valid = texture_wrap_mode(value); break;
        case GL_TEXTURE_WRAP_R:
            valid = target != GL_TEXTURE_1D && texture_wrap_mode(value); break;
        }
        if (!valid) { set_error(GL_INVALID_ENUM); return; }
    }
    ListCommand command{ListOp::tex_parameter, target, parameter};
    command.values[0] = value;
    if (record_list_command(std::move(command))) return;
    ListLock<true> lock(current->list_space->texture_lock);
    auto &texture = current->texture(target);
    if (parameter == GL_TEXTURE_PRIORITY) texture.priority = value;
    else if (parameter == GL_TEXTURE_MIN_FILTER) texture.min_filter = static_cast<GLenum>(value);
    else if (parameter == GL_TEXTURE_MAG_FILTER) texture.mag_filter = static_cast<GLenum>(value);
    else if (parameter == GL_TEXTURE_WRAP_S) texture.wrap_s = static_cast<GLenum>(value);
    else if (parameter == GL_TEXTURE_WRAP_T) texture.wrap_t = static_cast<GLenum>(value);
    else if (parameter == GL_TEXTURE_WRAP_R) texture.wrap_r = static_cast<GLenum>(value);
}

void APIENTRY tex_parameter_i(GLenum target, GLenum parameter, GLint value)
{
    tex_parameter_f(target, parameter, static_cast<GLfloat>(value));
}

template<typename Scalar>
void APIENTRY tex_parameter_vector(GLenum target, GLenum parameter, const Scalar *values)
{
    if (!outside_primitive()) return;
    if (target != GL_TEXTURE_1D && target != GL_TEXTURE_2D) { set_error(GL_INVALID_ENUM); return; }
    if (!values) { set_error(GL_INVALID_VALUE); return; }
    if (target == GL_TEXTURE_1D && parameter == GL_TEXTURE_WRAP_R) {
        set_error(GL_INVALID_ENUM); return;
    }
    if (parameter != GL_TEXTURE_BORDER_COLOR) {
        tex_parameter_f(target, parameter, static_cast<GLfloat>(values[0]));
        return;
    }
    ListCommand command{ListOp::tex_border, target};
    for (unsigned c = 0; c < 4; ++c) {
        double value;
        if constexpr (std::is_same_v<Scalar, GLint>)
            value = (2.0 * static_cast<double>(values[c]) + 1.0) / 4294967295.0;
        else value = values[c];
        command.values[c] = static_cast<GLfloat>(std::isnan(value) ? 0.0 : std::clamp(value, 0.0, 1.0));
    }
    if (record_list_command(std::move(command))) return;
    ListLock<true> lock(current->list_space->texture_lock);
    std::copy_n(command.values, 4, current->texture(target).border_color);
}

void APIENTRY get_tex_parameter_fv(GLenum target, GLenum parameter, GLfloat *value)
{
    if (!outside_primitive())
        return;
    if (current->core && supported_texture_target(target)) {
        ListLock<false> lock(current->list_space->texture_lock);
        const auto &texture = current->texture(target);
        switch (parameter) {
        case GL_TEXTURE_IMMUTABLE_FORMAT: *value = texture.immutable_levels != 0; return;
        case GL_TEXTURE_IMMUTABLE_LEVELS: case GL_TEXTURE_VIEW_NUM_LEVELS:
            *value = texture.immutable_levels; return;
        case GL_TEXTURE_VIEW_MIN_LEVEL: *value = texture.view_min_level; return;
        case GL_TEXTURE_VIEW_MIN_LAYER: *value = 0; return;
        case GL_TEXTURE_VIEW_NUM_LAYERS:
            *value = target == GL_TEXTURE_CUBE_MAP ? 6 : texture.levels[0].depth; return;
        }
    }
    if (target != GL_TEXTURE_1D && target != GL_TEXTURE_2D) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if ((target == GL_TEXTURE_1D && parameter == GL_TEXTURE_WRAP_R) ||
        (parameter != GL_TEXTURE_BORDER_COLOR &&
        parameter != GL_TEXTURE_MIN_FILTER && parameter != GL_TEXTURE_MAG_FILTER &&
        parameter != GL_TEXTURE_WRAP_S && parameter != GL_TEXTURE_WRAP_T &&
        parameter != GL_TEXTURE_PRIORITY && parameter != GL_TEXTURE_RESIDENT)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!value) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    ListLock<false> lock(current->list_space->texture_lock);
    const auto &texture = current->texture(target);
    if (parameter == GL_TEXTURE_BORDER_COLOR) {
        std::copy_n(texture.border_color, 4, value);
        return;
    }
    if (parameter == GL_TEXTURE_PRIORITY) *value = texture.priority;
    else if (parameter == GL_TEXTURE_RESIDENT) *value = GL_TRUE;
    else if (parameter == GL_TEXTURE_MIN_FILTER) *value = static_cast<GLfloat>(texture.min_filter);
    else if (parameter == GL_TEXTURE_MAG_FILTER) *value = static_cast<GLfloat>(texture.mag_filter);
    else if (parameter == GL_TEXTURE_WRAP_S) *value = static_cast<GLfloat>(texture.wrap_s);
    else if (parameter == GL_TEXTURE_WRAP_T) *value = static_cast<GLfloat>(texture.wrap_t);
    else *value = static_cast<GLfloat>(texture.wrap_r);
}

void APIENTRY get_tex_parameter_iv(GLenum target, GLenum parameter, GLint *value)
{
    if (!outside_primitive())
        return;
    if (current->core && supported_texture_target(target)) {
        ListLock<false> lock(current->list_space->texture_lock);
        const auto &texture = current->texture(target);
        switch (parameter) {
        case GL_TEXTURE_IMMUTABLE_FORMAT: *value = texture.immutable_levels != 0; return;
        case GL_TEXTURE_IMMUTABLE_LEVELS: case GL_TEXTURE_VIEW_NUM_LEVELS:
            *value = texture.immutable_levels; return;
        case GL_TEXTURE_VIEW_MIN_LEVEL: *value = texture.view_min_level; return;
        case GL_TEXTURE_VIEW_MIN_LAYER: *value = 0; return;
        case GL_TEXTURE_VIEW_NUM_LAYERS:
            *value = target == GL_TEXTURE_CUBE_MAP ? 6 : texture.levels[0].depth; return;
        }
    }
    if (target != GL_TEXTURE_1D && target != GL_TEXTURE_2D) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if ((target == GL_TEXTURE_1D && parameter == GL_TEXTURE_WRAP_R) ||
        (parameter != GL_TEXTURE_BORDER_COLOR &&
        parameter != GL_TEXTURE_MIN_FILTER && parameter != GL_TEXTURE_MAG_FILTER &&
        parameter != GL_TEXTURE_WRAP_S && parameter != GL_TEXTURE_WRAP_T &&
        parameter != GL_TEXTURE_PRIORITY && parameter != GL_TEXTURE_RESIDENT)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!value) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    ListLock<false> lock(current->list_space->texture_lock);
    const auto &texture = current->texture(target);
    if (parameter == GL_TEXTURE_BORDER_COLOR) {
        for (unsigned c = 0; c < 4; ++c) value[c] = signed_color_query(texture.border_color[c]);
        return;
    }
    if (parameter == GL_TEXTURE_PRIORITY) *value = static_cast<GLint>(std::lround(texture.priority));
    else if (parameter == GL_TEXTURE_RESIDENT) *value = GL_TRUE;
    else if (parameter == GL_TEXTURE_MIN_FILTER) *value = texture.min_filter;
    else if (parameter == GL_TEXTURE_MAG_FILTER) *value = texture.mag_filter;
    else if (parameter == GL_TEXTURE_WRAP_S) *value = texture.wrap_s;
    else if (parameter == GL_TEXTURE_WRAP_T) *value = texture.wrap_t;
    else *value = texture.wrap_r;
}

template<typename Scalar>
void APIENTRY tex_env_vector(GLenum target, GLenum parameter, const Scalar *values)
{
    if (!outside_primitive())
        return;
    if (target != GL_TEXTURE_ENV ||
        (parameter != GL_TEXTURE_ENV_MODE && parameter != GL_TEXTURE_ENV_COLOR)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!values) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (parameter == GL_TEXTURE_ENV_MODE) {
        if constexpr (std::is_floating_point_v<Scalar>) {
            if (!std::isfinite(values[0]) || values[0] < 0 ||
                static_cast<double>(values[0]) >
                    static_cast<double>(std::numeric_limits<GLenum>::max())) {
                set_error(GL_INVALID_ENUM);
                return;
            }
        }
        const auto mode = static_cast<GLenum>(values[0]);
        if (static_cast<Scalar>(mode) != values[0] ||
            (mode != GL_MODULATE && mode != GL_DECAL && mode != GL_REPLACE && mode != GL_BLEND)) {
            set_error(GL_INVALID_ENUM);
            return;
        }
        if (!record_list_command({ListOp::tex_env, mode}))
            current->texture_env = mode;
        return;
    }
    ListCommand command{ListOp::tex_env, GL_TEXTURE_ENV_COLOR};
    for (unsigned i = 0; i < 4; ++i)
        if constexpr (std::is_same_v<Scalar, GLint>)
            command.values[i] = values[i] <= 0 ? 0.0f :
                static_cast<GLfloat>(static_cast<double>(values[i]) / INT_MAX);
        else
            command.values[i] = std::clamp(values[i], 0.0f, 1.0f);
    if (!record_list_command(std::move(command)))
        std::copy_n(command.values, 4, current->texture_env_color);
}

void APIENTRY tex_env_f(GLenum target, GLenum parameter, GLfloat value)
{
    if (parameter == GL_TEXTURE_ENV_COLOR && outside_primitive()) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    tex_env_vector(target, parameter, &value);
}

void APIENTRY tex_env_i(GLenum target, GLenum parameter, GLint value)
{
    if (parameter == GL_TEXTURE_ENV_COLOR && outside_primitive()) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    tex_env_vector(target, parameter, &value);
}

template<typename Scalar>
void APIENTRY get_tex_env(GLenum target, GLenum parameter, Scalar *values)
{
    if (!outside_primitive())
        return;
    if (target != GL_TEXTURE_ENV ||
        (parameter != GL_TEXTURE_ENV_MODE && parameter != GL_TEXTURE_ENV_COLOR)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!values) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (parameter == GL_TEXTURE_ENV_MODE) {
        values[0] = static_cast<Scalar>(current->texture_env);
        return;
    }
    for (unsigned i = 0; i < 4; ++i) {
        if constexpr (std::is_same_v<Scalar, GLint>)
            values[i] = static_cast<GLint>(std::round(std::clamp(static_cast<double>(current->texture_env_color[i]), 0.0, 1.0) * 2147483647.0));
        else
            values[i] = current->texture_env_color[i];
    }
}


void apply_color_index_transfer(GLubyte *rgba, uint64_t input_index,
                                const PixelTransferState &transfer,
                                bool index_is_float = false, float float_index = 0.0f);

void apply_color_pixel_transfer(GLubyte *rgba, size_t count, const PixelTransferState &transfer, bool rgb_storage = false)
{
    const GLfloat scales[4] = {transfer.red_scale, transfer.green_scale,
                               transfer.blue_scale, transfer.alpha_scale};
    const GLfloat biases[4] = {transfer.red_bias, transfer.green_bias,
                               transfer.blue_bias, transfer.alpha_bias};
    for (size_t i = 0; i < count; ++i) {
        auto *pixel = rgba + i * 4;
        for (unsigned channel = 0; channel < 4; ++channel) {
            const double transformed = static_cast<double>(pixel[channel]) / 255.0 *
                scales[channel] + biases[channel];
            double value = std::clamp(std::isnan(transformed) ? 0.0 : transformed, 0.0, 1.0);
            if (transfer.map_color) {
                const auto &map = current->pixel_maps[6 + channel];
                const size_t address = static_cast<size_t>(std::floor(
                    value * (map.size - 1) + 0.5));
                value = map.values[address];
            }
            pixel[channel] = static_cast<GLubyte>(std::lround(
                std::clamp(std::isnan(value) ? 0.0 : value, 0.0, 1.0) * 255.0));
        }
        if (rgb_storage) pixel[3] = 255; // RGB internal storage has implicit alpha one.
    }
}

uint64_t shifted_pixel_index(uint64_t input, const PixelTransferState &transfer);
using UploadPixel = TextureUpload::Pixel;

size_t upload_components(GLenum format)
{
    switch (format) {
    case GL_COLOR_INDEX: case GL_RED: case GL_GREEN: case GL_BLUE:
    case GL_ALPHA: case GL_LUMINANCE: return 1;
    case GL_LUMINANCE_ALPHA: return 2;
    case GL_RGB: return 3;
    case GL_RGBA: return 4;
    default: return 0;
    }
}

size_t upload_scalar_size(GLenum type)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: return 1;
    case GL_UNSIGNED_SHORT: case GL_SHORT: return 2;
    case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT: return 4;
    default: return 0;
    }
}

uint32_t swap_upload_u32(uint32_t value)
{
    return ((value & 0x000000ffu) << 24) | ((value & 0x0000ff00u) << 8) |
           ((value & 0x00ff0000u) >> 8) | ((value & 0xff000000u) >> 24);
}

double upload_component(const GLubyte *bytes, GLenum type, bool swap_bytes)
{
    switch (type) {
    case GL_UNSIGNED_BYTE:
        return bytes[0] / 255.0;
    case GL_BYTE: {
        int8_t value;
        memcpy(&value, bytes, sizeof(value));
        return std::max(-1.0, (2.0 * value + 1.0) / 255.0);
    }
    case GL_UNSIGNED_SHORT: {
        uint16_t value;
        memcpy(&value, bytes, sizeof(value));
        if (swap_bytes) value = static_cast<uint16_t>((value >> 8) | (value << 8));
        return value / 65535.0;
    }
    case GL_SHORT: {
        int16_t value;
        memcpy(&value, bytes, sizeof(value));
        if (swap_bytes) {
            const uint16_t bits = static_cast<uint16_t>(value);
            value = static_cast<int16_t>((bits >> 8) | (bits << 8));
        }
        return std::max(-1.0, (2.0 * value + 1.0) / 65535.0);
    }
    case GL_UNSIGNED_INT: {
        uint32_t value;
        memcpy(&value, bytes, sizeof(value));
        if (swap_bytes) value = swap_upload_u32(value);
        return value / 4294967295.0;
    }
    case GL_INT: {
        int32_t value;
        memcpy(&value, bytes, sizeof(value));
        if (swap_bytes) value = static_cast<int32_t>(swap_upload_u32(static_cast<uint32_t>(value)));
        return std::max(-1.0, (2.0 * static_cast<double>(value) + 1.0) / 4294967295.0);
    }
    case GL_FLOAT: {
        float value;
        memcpy(&value, bytes, sizeof(value));
        if (swap_bytes) {
            uint32_t bits;
            memcpy(&bits, &value, sizeof(bits));
            bits = swap_upload_u32(bits);
            memcpy(&value, &bits, sizeof(value));
        }
        return std::isnan(value) ? 0.0 : static_cast<double>(value);
    }
    default:
        return 0.0;
    }
}

uint64_t upload_color_index(const GLubyte *bytes, GLenum type, bool swap_bytes,
                            float *float_index)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: return bytes[0];
    case GL_BYTE: {
        int8_t value;
        memcpy(&value, bytes, sizeof(value));
        return static_cast<uint32_t>(static_cast<int32_t>(value));
    }
    case GL_UNSIGNED_SHORT: {
        uint16_t value;
        memcpy(&value, bytes, sizeof(value));
        if (swap_bytes) value = static_cast<uint16_t>((value >> 8) | (value << 8));
        return value;
    }
    case GL_SHORT: {
        int16_t value;
        memcpy(&value, bytes, sizeof(value));
        if (swap_bytes) {
            const uint16_t bits = static_cast<uint16_t>(value);
            value = static_cast<int16_t>((bits >> 8) | (bits << 8));
        }
        return static_cast<uint32_t>(static_cast<int32_t>(value));
    }
    case GL_UNSIGNED_INT: {
        uint32_t value;
        memcpy(&value, bytes, sizeof(value));
        return swap_bytes ? swap_upload_u32(value) : value;
    }
    case GL_INT: {
        int32_t value;
        memcpy(&value, bytes, sizeof(value));
        if (swap_bytes) value = static_cast<int32_t>(swap_upload_u32(static_cast<uint32_t>(value)));
        return static_cast<uint32_t>(value);
    }
    case GL_FLOAT: {
        float value;
        memcpy(&value, bytes, sizeof(value));
        if (swap_bytes) {
            uint32_t bits;
            memcpy(&bits, &value, sizeof(bits));
            bits = swap_upload_u32(bits);
            memcpy(&value, &bits, sizeof(value));
        }
        if (float_index) *float_index = value;
        return 0;
    }
    default:
        return 0;
    }
}

bool decode_texture_upload(UploadPixel *output, GLsizei width, GLsizei height,
                           GLenum format, GLenum type, const GLvoid *pixels,
                           PixelStoreState state, bool one_d)
{
    if (!pixels || !width || !height) return true;
    if (one_d) {
        state.row_length = 0;
        state.skip_rows = 0;
    }
    const bool bitmap = type == GL_BITMAP;
    const size_t components = upload_components(format);
    const size_t scalar_size = upload_scalar_size(type);
    if (!components || (!bitmap && !scalar_size) || (bitmap && format != GL_COLOR_INDEX)) {
        set_error(GL_INVALID_ENUM);
        return false;
    }

    const size_t row_pixels = state.row_length ? static_cast<size_t>(state.row_length) :
                                                  static_cast<size_t>(width);
    // GL_UNPACK_ROW_LENGTH is a stride selector, not a minimum row width;
    // when shorter than width, consecutive source rows may overlap.
    if (!bitmap && row_pixels > SIZE_MAX / (components * scalar_size)) {
        set_error(GL_INVALID_OPERATION);
        return false;
    }
    const size_t raw_row_bytes = bitmap ? (row_pixels + 7) / 8 :
                                          row_pixels * components * scalar_size;
    const size_t alignment = static_cast<size_t>(state.alignment);
    if (raw_row_bytes > SIZE_MAX - (alignment - 1)) {
        set_error(GL_INVALID_OPERATION);
        return false;
    }
    const size_t pitch = (raw_row_bytes + alignment - 1) & ~(alignment - 1);
    const size_t bit_offset = bitmap ? static_cast<size_t>(state.skip_pixels) & 7u : 0;
    if (!bitmap && static_cast<size_t>(state.skip_pixels) > SIZE_MAX / (components * scalar_size)) {
        set_error(GL_INVALID_OPERATION);
        return false;
    }
    const size_t skip_bytes = bitmap ? static_cast<size_t>(state.skip_pixels) / 8 :
        static_cast<size_t>(state.skip_pixels) * components * scalar_size;
    const size_t used_bytes = bitmap ? (bit_offset + static_cast<size_t>(width) + 7) / 8 :
        static_cast<size_t>(width) * components * scalar_size;
    const size_t last_row = static_cast<size_t>(state.skip_rows) +
                            static_cast<size_t>(height) - 1;
    if (skip_bytes > SIZE_MAX - used_bytes ||
        (last_row && pitch > (SIZE_MAX - skip_bytes - used_bytes) / last_row)) {
        set_error(GL_INVALID_OPERATION);
        return false;
    }
    const size_t extent = last_row * pitch + skip_bytes + used_bytes;
    const uintptr_t address = reinterpret_cast<uintptr_t>(pixels);
    if (extent > UINTPTR_MAX - address) {
        set_error(GL_INVALID_OPERATION);
        return false;
    }

    const auto *base = static_cast<const GLubyte *>(pixels);
    for (GLsizei y = 0; y < height; ++y) {
        const auto *row = base + (static_cast<size_t>(state.skip_rows) + y) * pitch;
        for (GLsizei x = 0; x < width; ++x) {
            auto &pixel = output[static_cast<size_t>(y) * width + x];
            pixel.rgba[0] = pixel.rgba[1] = pixel.rgba[2] = 0.0;
            pixel.rgba[3] = 1.0;
            pixel.index = 0;
            pixel.float_index = 0.0f;
            pixel.index_is_float = false;
            if (bitmap) {
                const size_t bit = bit_offset + static_cast<size_t>(x);
                const unsigned shift = state.lsb_first ? static_cast<unsigned>(bit & 7) :
                    7u - static_cast<unsigned>(bit & 7);
                pixel.index = (row[skip_bytes + (bit >> 3)] >> shift) & 1u;
                continue;
            }

            const auto *source = row + skip_bytes + static_cast<size_t>(x) * components * scalar_size;
            if (format == GL_COLOR_INDEX) {
                pixel.index = upload_color_index(source, type, state.swap_bytes != GL_FALSE,
                                                 &pixel.float_index);
                pixel.index_is_float = type == GL_FLOAT;
                continue;
            }

            double values[4] = {0.0, 0.0, 0.0, 1.0};
            for (size_t component = 0; component < components; ++component)
                values[component] = upload_component(source + component * scalar_size, type,
                                                      state.swap_bytes != GL_FALSE);
            switch (format) {
            case GL_RED: pixel.rgba[0] = values[0]; break;
            case GL_GREEN: pixel.rgba[1] = values[0]; break;
            case GL_BLUE: pixel.rgba[2] = values[0]; break;
            case GL_ALPHA: pixel.rgba[3] = values[0]; break;
            case GL_LUMINANCE:
                pixel.rgba[0] = pixel.rgba[1] = pixel.rgba[2] = values[0];
                break;
            case GL_LUMINANCE_ALPHA:
                pixel.rgba[0] = pixel.rgba[1] = pixel.rgba[2] = values[0];
                pixel.rgba[3] = values[1];
                break;
            case GL_RGB:
                memcpy(pixel.rgba, values, 3 * sizeof(double));
                break;
            case GL_RGBA:
                memcpy(pixel.rgba, values, 4 * sizeof(double));
                break;
            default:
                break;
            }
        }
    }
    return true;
}

void apply_decoded_texture_upload(const TextureUpload &upload, const UploadPixel *decoded,
                                  bool transferred, GLenum source_format = GL_NONE)
{
    const GLint level = upload.level, x = upload.x, y = upload.y;
    const GLsizei width = upload.width, height = upload.height;
    const size_t count = static_cast<size_t>(width) * height;
    GLenum storage = upload.internal_format;
    if (storage == 1) storage = GL_LUMINANCE;
    else if (storage == 2) storage = GL_LUMINANCE_ALPHA;
    else if (storage == 3) storage = GL_RGB;
    else if (storage == 4) storage = GL_RGBA;
    const bool defining = upload.internal_format != GL_NONE;
    if (source_format == GL_NONE) source_format = upload.source_format;

    if (!defining) {
        ListLock<false> lock(current->list_space->texture_lock);
        const auto &texture = current->texture(upload.target);
        const auto &image = texture.levels[level];
        if (!image.rgba()) {
            set_error(GL_INVALID_OPERATION);
            return;
        }
        if ((texture.target == GL_TEXTURE_1D && (y != 0 || height != 1)) ||
            width > static_cast<GLsizei>(image.width) || height > static_cast<GLsizei>(image.height) ||
            x > static_cast<GLint>(image.width) - width || y > static_cast<GLint>(image.height) - height) {
            set_error(GL_INVALID_VALUE);
            return;
        }
        storage = image.format;
    }

    if (defining && !decoded) {
        std::unique_ptr<GLubyte[]> rgba(new (std::nothrow) GLubyte[count * 4]);
        if (!rgba) {
            set_error(GL_OUT_OF_MEMORY);
            return;
        }
        memset(rgba.get(), 0, count * 4);
        if (storage == GL_RGB)
            for (size_t i = 3; i < count * 4; i += 4) rgba[i] = 255;
        ListLock<true> lock(current->list_space->texture_lock);
        auto &texture = current->texture(upload.target);
        if (texture.immutable_levels) { set_error(GL_INVALID_OPERATION); return; }
        auto &image = texture.levels[level];
        image.replace(std::move(rgba));
        image.width = width;
        image.height = height;
        image.format = storage;
        image.requested_format = upload.requested_format;
        mark_texture_level(texture, image);
        return;
    }
    if (!count) return;

    std::unique_ptr<UploadPixel[]> converted(new (std::nothrow) UploadPixel[count]);
    std::unique_ptr<GLubyte[]> bytes(new (std::nothrow) GLubyte[count * 4]);
    if (!converted || !bytes) {
        set_error(GL_OUT_OF_MEMORY);
        return;
    }
    memcpy(converted.get(), decoded, count * sizeof(UploadPixel));
    for (size_t i = 0; i < count; ++i) {
        auto &pixel = converted[i];
        if (source_format == GL_COLOR_INDEX && !transferred) {
            GLubyte mapped[4] = {};
            apply_color_index_transfer(mapped, pixel.index, current->pixel_transfer,
                                       pixel.index_is_float, pixel.float_index);
            for (unsigned channel = 0; channel < 4; ++channel)
                pixel.rgba[channel] = mapped[channel] / 255.0;
        } else if (source_format != GL_COLOR_INDEX && !transferred) {
            const double scales[4] = {current->pixel_transfer.red_scale,
                current->pixel_transfer.green_scale, current->pixel_transfer.blue_scale,
                current->pixel_transfer.alpha_scale};
            const double biases[4] = {current->pixel_transfer.red_bias,
                current->pixel_transfer.green_bias, current->pixel_transfer.blue_bias,
                current->pixel_transfer.alpha_bias};
            for (unsigned channel = 0; channel < 4; ++channel) {
                double value = pixel.rgba[channel] * scales[channel] + biases[channel];
                value = std::clamp(std::isnan(value) ? 0.0 : value, 0.0, 1.0);
                if (current->pixel_transfer.map_color) {
                    const auto &map = current->pixel_maps[6 + channel];
                    const size_t address = static_cast<size_t>(std::floor(value * (map.size - 1) + 0.5));
                    value = map.values[address];
                }
                pixel.rgba[channel] = std::clamp(std::isnan(value) ? 0.0 : value, 0.0, 1.0);
            }
        }

        double r = pixel.rgba[0], g = pixel.rgba[1], b = pixel.rgba[2], a = pixel.rgba[3];
        switch (storage) {
        case GL_ALPHA: r = g = b = 0.0; break;
        case GL_LUMINANCE: g = b = r; a = 1.0; break;
        case GL_LUMINANCE_ALPHA: g = b = r; break;
        case GL_INTENSITY: g = b = a = r; break;
        case GL_RGB: a = 1.0; break;
        default: break;
        }
        const double result[4] = {r, g, b, a};
        for (unsigned channel = 0; channel < 4; ++channel) {
            const double value = std::clamp(std::isnan(result[channel]) ? 0.0 : result[channel], 0.0, 1.0);
            bytes[i * 4 + channel] = static_cast<GLubyte>(std::lround(value * 255.0));
        }
    }

    ListLock<true> lock(current->list_space->texture_lock);
    auto &texture = current->texture(upload.target);
#if OSVGPU_INTERNAL_INTEROP_BACKING
    if (texture.dx_registered && (defining || !texture.dx_locked)) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
#endif
    auto &image = texture.levels[level];
    if (defining) {
        if (texture.immutable_levels) { set_error(GL_INVALID_OPERATION); return; }
        image.replace(std::move(bytes));
        image.width = width;
        image.height = height;
        image.format = storage;
        image.requested_format = upload.requested_format;
        mark_texture_level(texture, image);
        return;
    }
    if (!image.rgba()) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    if ((texture.target == GL_TEXTURE_1D && (y != 0 || height != 1)) ||
        width > static_cast<GLsizei>(image.width) || height > static_cast<GLsizei>(image.height) ||
        x > static_cast<GLint>(image.width) - width || y > static_cast<GLint>(image.height) - height) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    for (GLsizei row = 0; row < height; ++row)
        memcpy(image.rgba() + (y + row) * image.width * 4 + x * 4,
               bytes.get() + row * width * 4, width * 4);
    mark_texture_level(texture, image);
}

void apply_texture_upload(const TextureUpload &upload, GLenum format, GLenum type,
                          const GLvoid *pixels, const PixelStoreState &unpack,
                          bool transfer_already_applied = false)
{
    if (!pixels) {
        apply_decoded_texture_upload(upload, nullptr, transfer_already_applied);
        return;
    }
    const size_t count = static_cast<size_t>(upload.width) * upload.height;
    std::unique_ptr<UploadPixel[]> decoded(new (std::nothrow) UploadPixel[count]);
    if (!decoded) {
        set_error(GL_OUT_OF_MEMORY);
        return;
    }
    if (!decode_texture_upload(decoded.get(), upload.width, upload.height, format, type, pixels,
                               unpack, upload.target == GL_TEXTURE_1D))
        return;
    apply_decoded_texture_upload(upload, decoded.get(), transfer_already_applied, format);
}

void submit_texture_upload(TextureUpload upload, GLenum format, GLenum type, const GLvoid *pixels)
{
    upload.source_format = format;
    if (!current->compiling || current->list_depth) {
        apply_texture_upload(upload, format, type, pixels, current->unpack);
        return;
    }

    auto &list = current->pending_list;
    const size_t count = static_cast<size_t>(upload.width) * upload.height;
    const size_t decoded_bytes = pixels ? count * sizeof(UploadPixel) : 0;
    std::unique_ptr<TextureUpload> snapshot;
    if (!current->compile_failed && decoded_bytes <= max_list_payload_bytes - list.payload_bytes &&
        sizeof(TextureUpload) <= max_list_payload_bytes - list.payload_bytes - decoded_bytes) {
        snapshot.reset(new (std::nothrow) TextureUpload(std::move(upload)));
        if (snapshot && decoded_bytes) {
            snapshot->decoded.reset(new (std::nothrow) UploadPixel[count]);
            if (!snapshot->decoded) {
                snapshot.reset();
            } else if (!decode_texture_upload(snapshot->decoded.get(), snapshot->width,
                       snapshot->height, format, type, pixels, current->unpack,
                       snapshot->target == GL_TEXTURE_1D)) {
                return;
            }
        }
    }
    if (!snapshot) {
        if (!current->compile_failed) set_error(GL_OUT_OF_MEMORY);
        current->compile_failed = true;
        if (current->compile_execute)
            apply_texture_upload(upload, format, type, pixels, current->unpack);
        return;
    }
    if (current->compile_execute)
        apply_decoded_texture_upload(*snapshot, snapshot->decoded.get(), false);
    list.payload_bytes += decoded_bytes + sizeof(TextureUpload);
    record_list_command({ListOp::texture_upload, 0, 0, {}, std::move(snapshot)});
}

void apply_texture_upload(const TextureUpload &upload, GLenum format, const GLvoid *pixels,
                          const PixelStoreState &unpack, bool transfer_already_applied = false)
{
    apply_texture_upload(upload, format, GL_UNSIGNED_BYTE, pixels, unpack, transfer_already_applied);
}

bool read_framebuffer_rgba(GLint x, GLint y, GLsizei w, GLsizei h, GLubyte *pixels);
void copy_texture_image(GLenum target, GLint level, GLint internal_format, GLint x, GLint y, GLsizei width, GLsizei height, GLint border);
void copy_texture_subimage(GLenum target, GLint level, GLint xo, GLint yo, GLint x, GLint y, GLsizei width, GLsizei height);
void copy_texture_image1d(GLenum target, GLint level, GLint internal_format, GLint x, GLint y, GLsizei width, GLint border);
void copy_texture_subimage1d(GLenum target, GLint level, GLint xo, GLint x, GLint y, GLsizei width);
void copy_texture_image_target(GLenum target, GLint level, GLint internal_format, GLint x, GLint y, GLsizei width, GLsizei height, GLint border);
void copy_texture_subimage_target(GLenum target, GLint level, GLint xo, GLint yo, GLint x, GLint y, GLsizei width, GLsizei height);

GLenum copy_texture_base_format(GLint internal_format)
{
    switch (internal_format) {
    case GL_ALPHA: case GL_ALPHA4: case GL_ALPHA8: case GL_ALPHA12: case GL_ALPHA16: return GL_ALPHA;
    case GL_LUMINANCE: case GL_LUMINANCE4: case GL_LUMINANCE8: case GL_LUMINANCE12: case GL_LUMINANCE16: return GL_LUMINANCE;
    case GL_LUMINANCE_ALPHA: case GL_LUMINANCE4_ALPHA4: case GL_LUMINANCE6_ALPHA2:
    case GL_LUMINANCE8_ALPHA8: case GL_LUMINANCE12_ALPHA4: case GL_LUMINANCE12_ALPHA12:
    case GL_LUMINANCE16_ALPHA16: return GL_LUMINANCE_ALPHA;
    case GL_INTENSITY: case GL_INTENSITY4: case GL_INTENSITY8: case GL_INTENSITY12: case GL_INTENSITY16: return GL_INTENSITY;
    case GL_RGB: case GL_R3_G3_B2: case GL_RGB4: case GL_RGB5: case GL_RGB8:
    case GL_RGB10: case GL_RGB12: case GL_RGB16: return GL_RGB;
    case GL_RGBA: case GL_RGBA2: case GL_RGBA4: case GL_RGB5_A1: case GL_RGBA8:
    case GL_RGB10_A2: case GL_RGBA12: case GL_RGBA16: return GL_RGBA;
    default: return GL_NONE;
    }
}

void convert_copy_texels(GLubyte *pixels, size_t count, GLenum base_format)
{
    for (size_t i = 0; i < count; ++i) {
        auto *p = pixels + i * 4;
        switch (base_format) {
        case GL_RGB: p[3] = 255; break;
        case GL_RGBA: break;
        case GL_ALPHA: p[0] = p[1] = p[2] = 255; break;
        case GL_LUMINANCE: p[1] = p[2] = p[0]; p[3] = 255; break;
        case GL_LUMINANCE_ALPHA: p[1] = p[2] = p[0]; break;
        case GL_INTENSITY: p[1] = p[2] = p[3] = p[0]; break;
        default: break;
        }
    }
}

bool copy_texture_args_valid(GLenum target, GLint level, GLsizei width, GLsizei height)
{
    if (target != GL_TEXTURE_1D && target != GL_TEXTURE_2D) { set_error(GL_INVALID_ENUM); return false; }
    if (level < 0 || level >= static_cast<GLint>(max_texture_levels) || width < 0 || height < 0) {
        set_error(GL_INVALID_VALUE); return false;
    }
    if (target == GL_TEXTURE_1D && height != 1) { set_error(GL_INVALID_VALUE); return false; }
    return true;
}

void copy_texture_image_target(GLenum target, GLint level, GLint internal_format, GLint x, GLint y,
                               GLsizei width, GLsizei height, GLint border)
{
    if (!outside_primitive() || !copy_texture_args_valid(target, level, width, height)) return;
    const GLenum base_format = copy_texture_base_format(internal_format);
    if (base_format == GL_NONE) { set_error(GL_INVALID_VALUE); return; }
    const bool rgb = base_format == GL_RGB;
    // GL 1.1 allows border 1, but TextureLevel/SRV has no border representation.
    // Preserve the known architecture limitation and reject it without mutating storage.
    const bool bad_dimensions = target == GL_TEXTURE_1D
        ? (width && (width & (width - 1)))
        : ((width && (width & (width - 1))) || (height && (height & (height - 1))));
    if (border != 0 || bad_dimensions || width > (max_texture_size >> level) ||
        (target == GL_TEXTURE_2D && height > (max_texture_size >> level)) ||
        static_cast<size_t>(width) > SIZE_MAX / 4 / static_cast<size_t>(height ? height : 1)) {
        set_error(GL_INVALID_VALUE); return;
    }
    if (current->compiling && !current->list_depth) {
        ListCommand c{ListOp::copy_texture_image}; c.first = target; c.second = internal_format;
        c.args[0] = level; c.args[1] = x; c.args[2] = y; c.args[3] = width; c.args[4] = height; c.args[5] = border;
        if (record_list_command(std::move(c)) && !current->compile_execute) return;
    }
    if (!outside_primitive()) return;
    const GLenum storage = rgb ? GL_RGB : GL_RGBA;
    if (!width || !height) {
        ListLock<true> lock(current->list_space->texture_lock);
        auto &texture = current->texture(target);
#if OSVGPU_INTERNAL_INTEROP_BACKING
    if (texture.dx_registered) { set_error(GL_INVALID_OPERATION); return; }
#endif
        auto &image = texture.levels[level];
        image.pixels.reset(); image.width = width; image.height = height;
        image.format = storage; image.requested_format = GLenum(internal_format);
        texture.revision = InterlockedIncrement64(&image_revision);
        return;
    }
    std::unique_ptr<GLubyte[]> pixels(new (std::nothrow) GLubyte[static_cast<size_t>(width) * height * 4]);
    if (!pixels) { set_error(GL_OUT_OF_MEMORY); return; }
    // CopyTex reads one selected color-buffer row for 1D and ignores PACK/UNPACK state.
    if (!read_framebuffer_rgba(x, y, width, height, pixels.get())) return;
    apply_color_pixel_transfer(pixels.get(), static_cast<size_t>(width) * height, current->pixel_transfer);
    convert_copy_texels(pixels.get(), static_cast<size_t>(width) * height, base_format);
    TextureUpload upload{target, level, 0, 0, width, height, storage, GLenum(internal_format), std::move(pixels)};
    apply_texture_upload(upload, GL_RGBA, upload.pixels.get(), {1}, true);
}

void copy_texture_subimage_target(GLenum target, GLint level, GLint xo, GLint yo, GLint x, GLint y,
                                  GLsizei width, GLsizei height)
{
    if (!outside_primitive() || !copy_texture_args_valid(target, level, width, height)) return;
    if (xo < 0 || yo < 0 || (target == GL_TEXTURE_1D && yo != 0)) { set_error(GL_INVALID_VALUE); return; }
    if (current->compiling && !current->list_depth) {
        ListCommand c{ListOp::copy_texture_subimage}; c.first = target; c.args[0] = level;
        c.args[1] = xo; c.args[2] = yo; c.args[3] = x; c.args[4] = y; c.args[5] = width; c.args[6] = height;
        if (record_list_command(std::move(c)) && !current->compile_execute) return;
    }
    if (!outside_primitive()) return;
    // Destination validation takes only the texture lock. Release before drawable readback.
    GLenum internal_format = GL_NONE;
    {
        ListLock<false> lock(current->list_space->texture_lock);
        const auto &image = current->texture(target).levels[level];
        internal_format = static_cast<GLenum>(image.requested_format);
        if (!image.rgba()) { set_error(GL_INVALID_OPERATION); return; }
        if (xo > static_cast<GLint>(image.width) || yo > static_cast<GLint>(image.height) ||
            width > static_cast<GLint>(image.width) - xo || height > static_cast<GLint>(image.height) - yo) {
            set_error(GL_INVALID_VALUE); return;
        }
    }
    if (!width || !height) return;
    if (static_cast<size_t>(width) > SIZE_MAX / 4 / static_cast<size_t>(height)) { set_error(GL_INVALID_VALUE); return; }
    std::unique_ptr<GLubyte[]> pixels(new (std::nothrow) GLubyte[static_cast<size_t>(width) * height * 4]);
    if (!pixels) { set_error(GL_OUT_OF_MEMORY); return; }
    if (!read_framebuffer_rgba(x, y, width, height, pixels.get())) return;
    apply_color_pixel_transfer(pixels.get(), static_cast<size_t>(width) * height, current->pixel_transfer);
    GLenum base_format = copy_texture_base_format(static_cast<GLint>(internal_format));
    if (base_format == GL_NONE && internal_format == 3) base_format = GL_RGB;
    if (base_format == GL_NONE && internal_format == 4) base_format = GL_RGBA;
    convert_copy_texels(pixels.get(), static_cast<size_t>(width) * height, base_format);
    TextureUpload upload{target, level, xo, yo, width, height, GL_NONE, GL_NONE, std::move(pixels)};
    apply_texture_upload(upload, GL_RGBA, upload.pixels.get(), {1}, true);
}

void copy_texture_image(GLenum target, GLint level, GLint internal_format, GLint x, GLint y,
                        GLsizei width, GLsizei height, GLint border)
{
    if (!outside_primitive()) return;
    if (target != GL_TEXTURE_2D) { set_error(GL_INVALID_ENUM); return; }
    copy_texture_image_target(target, level, internal_format, x, y, width, height, border);
}

void copy_texture_subimage(GLenum target, GLint level, GLint xo, GLint yo, GLint x, GLint y,
                           GLsizei width, GLsizei height)
{
    if (!outside_primitive()) return;
    if (target != GL_TEXTURE_2D) { set_error(GL_INVALID_ENUM); return; }
    copy_texture_subimage_target(target, level, xo, yo, x, y, width, height);
}

void copy_texture_image1d(GLenum target, GLint level, GLint internal_format, GLint x, GLint y,
                          GLsizei width, GLint border)
{
    if (!outside_primitive()) return;
    if (target != GL_TEXTURE_1D) { set_error(GL_INVALID_ENUM); return; }
    copy_texture_image_target(target, level, internal_format, x, y, width, 1, border);
}

void copy_texture_subimage1d(GLenum target, GLint level, GLint xo, GLint x, GLint y, GLsizei width)
{
    if (!outside_primitive()) return;
    if (target != GL_TEXTURE_1D) { set_error(GL_INVALID_ENUM); return; }
    copy_texture_subimage_target(target, level, xo, 0, x, y, width, 1);
}

struct CoreIntegerFormat {
    GLenum format, type, sampler_type;
    DXGI_FORMAT dxgi;
};

CoreIntegerFormat core_integer_format(GLenum internal)
{
    switch (internal) {
    case GL_R32UI: return {GL_RED_INTEGER, GL_UNSIGNED_INT, GL_UNSIGNED_INT, DXGI_FORMAT_R32_UINT};
    case GL_R32I: return {GL_RED_INTEGER, GL_INT, GL_INT, DXGI_FORMAT_R32_SINT};
    case GL_RGBA8UI: return {GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, GL_UNSIGNED_INT, DXGI_FORMAT_R8G8B8A8_UINT};
    case GL_RGBA8I: return {GL_RGBA_INTEGER, GL_BYTE, GL_INT, DXGI_FORMAT_R8G8B8A8_SINT};
    default: return {};
    }
}

bool core_is_integer_format(GLenum internal)
{
    return core_integer_format(internal).type != GL_NONE;
}

bool core_upload_rgba8(TextureLevel &image, GLsizei width, GLsizei height, GLsizei depth,
                       const void *pixels, bool layered);

bool core_upload_integer(TextureLevel &image, GLsizei width, GLsizei height, GLsizei depth,
                         GLenum internal, const void *pixels, bool layered);

bool core_define_integer_image(GLenum target, GLint level, GLenum internal, GLsizei width,
                               GLsizei height, GLint border, GLenum format, GLenum type, const void *pixels)
{
    const auto typed = core_integer_format(internal);
    if (!current->core || !typed.type) return false;
    const bool cube = target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
    if (!cube && target != GL_TEXTURE_1D && target != GL_TEXTURE_2D) {
        set_error(GL_INVALID_ENUM);
        return true;
    }
    if (format != typed.format || type != typed.type) {
        set_error(GL_INVALID_OPERATION);
        return true;
    }
    if (level < 0 || level >= GLint(max_texture_levels) || border || width <= 0 || height <= 0 ||
        width > GLsizei(max_texture_size >> level) || height > GLsizei(max_texture_size >> level) ||
        (cube && width != height)) {
        set_error(GL_INVALID_VALUE);
        return true;
    }
    ListLock<true> lock(current->list_space->texture_lock);
    auto &texture = current->texture(cube ? GL_TEXTURE_CUBE_MAP : target);
    if (texture.immutable_levels) {
        set_error(GL_INVALID_OPERATION);
        return true;
    }
    if (cube && !texture.cube_levels) {
        texture.cube_levels.reset(new (std::nothrow) Texture::CubeLevels{});
        if (!texture.cube_levels) {
            set_error(GL_OUT_OF_MEMORY);
            return true;
        }
    }
    auto &image = cube ? (*texture.cube_levels)[target - GL_TEXTURE_CUBE_MAP_POSITIVE_X][level] : texture.levels[level];
    if (core_upload_integer(image, width, height, 1, internal, pixels, false))
        mark_texture_level(texture, image);
    return true;
}

void APIENTRY tex_image2d(GLenum target, GLint level, GLint internal_format, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid *pixels)
{
    if (!outside_primitive()) return;
    if (target != GL_TEXTURE_1D && core_define_integer_image(target, level, internal_format, width, height, border, format, type, pixels)) return;
    if (current->core && target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X &&
        target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) {
        if (internal_format != GL_RGBA8 || format != GL_RGBA || type != GL_UNSIGNED_BYTE) {
            set_error(GL_INVALID_ENUM); return;
        }
        if (level < 0 || level >= GLint(max_texture_levels) || border != 0 ||
            width != height || width <= 0 || width > GLsizei(max_texture_size >> level)) {
            set_error(GL_INVALID_VALUE); return;
        }
        ListLock<true> lock(current->list_space->texture_lock);
        auto &texture = current->texture(GL_TEXTURE_CUBE_MAP);
        if (texture.immutable_levels) { set_error(GL_INVALID_OPERATION); return; }
        if (!texture.cube_levels) texture.cube_levels.reset(new (std::nothrow) Texture::CubeLevels{});
        if (!texture.cube_levels) { set_error(GL_OUT_OF_MEMORY); return; }
        auto &image = (*texture.cube_levels)[target - GL_TEXTURE_CUBE_MAP_POSITIVE_X][level];
        if (core_upload_rgba8(image, width, height, 1, pixels, false))
            mark_texture_level(texture, image);
        return;
    }
    bool proxy=target==GL_PROXY_TEXTURE_2D;
    if((target!=GL_TEXTURE_2D&&!proxy)||!upload_components(format)||(!upload_scalar_size(type)&&type!=GL_BITMAP)||(type==GL_BITMAP&&format!=GL_COLOR_INDEX)){set_error(GL_INVALID_ENUM);return;}
    GLenum base=internal_format>=1&&internal_format<=4?(internal_format==1?GL_LUMINANCE:internal_format==2?GL_LUMINANCE_ALPHA:internal_format==3?GL_RGB:GL_RGBA):copy_texture_base_format(internal_format);
    if(level<0||level>=static_cast<GLint>(max_texture_levels)||border!=0||base==GL_NONE||width<0||height<0){set_error(GL_INVALID_VALUE);return;}
    const auto limit=max_texture_size>>level;bool fits=width>0&&height>0&&width<=limit&&height<=limit&&!(width&(width-1))&&!(height&(height-1));
    if(proxy){current->proxy_texture[level]=fits?TextureExtent{width,height,static_cast<GLenum>(internal_format)}:TextureExtent{};return;} if(!fits){set_error(GL_INVALID_VALUE);return;}
    TextureUpload upload{GL_TEXTURE_2D,level,0,0,width,height,base,static_cast<GLenum>(internal_format),{}};submit_texture_upload(std::move(upload),format,type,pixels);
}
void APIENTRY tex_image1d(GLenum target, GLint level, GLint internal_format, GLsizei width, GLint border, GLenum format, GLenum type, const GLvoid *pixels)
{
    if (!outside_primitive()) return;
    if (target == GL_TEXTURE_1D && core_define_integer_image(target, level, internal_format, width, 1, border, format, type, pixels)) return;
    bool proxy=target==GL_PROXY_TEXTURE_1D;
    if((target!=GL_TEXTURE_1D&&!proxy)||!upload_components(format)||(!upload_scalar_size(type)&&type!=GL_BITMAP)||(type==GL_BITMAP&&format!=GL_COLOR_INDEX)){set_error(GL_INVALID_ENUM);return;}
    GLenum base=internal_format>=1&&internal_format<=4?(internal_format==1?GL_LUMINANCE:internal_format==2?GL_LUMINANCE_ALPHA:internal_format==3?GL_RGB:GL_RGBA):copy_texture_base_format(internal_format);
    if(level<0||level>=static_cast<GLint>(max_texture_levels)||border!=0||base==GL_NONE||width<0){set_error(GL_INVALID_VALUE);return;}
    const auto limit=max_texture_size>>level;bool fits=width>0&&width<=limit&&!(width&(width-1));if(proxy){current->proxy_texture_1d[level]=fits?TextureExtent{width,1,static_cast<GLenum>(internal_format)}:TextureExtent{};return;}if(!fits){set_error(GL_INVALID_VALUE);return;}
    TextureUpload upload{GL_TEXTURE_1D,level,0,0,width,1,base,static_cast<GLenum>(internal_format),{}};submit_texture_upload(std::move(upload),format,type,pixels);
}

bool tex_level_parameter(GLenum target, GLint level, GLenum name, GLint &result)
{
    if (!outside_primitive())
        return false;
    if (target != GL_TEXTURE_1D && target != GL_TEXTURE_2D &&
        target != GL_PROXY_TEXTURE_1D && target != GL_PROXY_TEXTURE_2D) {
        set_error(GL_INVALID_ENUM);
        return false;
    }
    if (level < 0 || level >= static_cast<GLint>(max_texture_levels)) {
        set_error(GL_INVALID_VALUE);
        return false;
    }
    switch (name) {
    case GL_TEXTURE_WIDTH: case GL_TEXTURE_HEIGHT: case GL_TEXTURE_INTERNAL_FORMAT:
    case GL_TEXTURE_BORDER: case GL_TEXTURE_RED_SIZE: case GL_TEXTURE_GREEN_SIZE:
    case GL_TEXTURE_LUMINANCE_SIZE: case GL_TEXTURE_INTENSITY_SIZE:
    case GL_TEXTURE_BLUE_SIZE: case GL_TEXTURE_ALPHA_SIZE:
        break;
    default:
        set_error(GL_INVALID_ENUM);
        return false;
    }
    TextureExtent extent;
    if (target == GL_PROXY_TEXTURE_1D) {
        extent = current->proxy_texture_1d[level];
    } else if (target == GL_PROXY_TEXTURE_2D) {
        extent = current->proxy_texture[level];
    } else {
        ListLock<false> lock(current->list_space->texture_lock);
        const auto &image = current->texture(target).levels[level];
        extent = {static_cast<GLsizei>(image.width), static_cast<GLsizei>(image.height), image.requested_format};
    }
    switch (name) {
    case GL_TEXTURE_WIDTH: result = extent.width; break;
    case GL_TEXTURE_HEIGHT: result = extent.height; break;
    case GL_TEXTURE_INTERNAL_FORMAT: result = extent.format; break;
    case GL_TEXTURE_BORDER: result = 0; break;
    default: {
        GLenum logical = extent.format == 1 ? GL_LUMINANCE : extent.format == 2 ? GL_LUMINANCE_ALPHA :
            extent.format == 3 ? GL_RGB : extent.format == 4 ? GL_RGBA :
            copy_texture_base_format(static_cast<GLint>(extent.format));
        const bool component =
            ((name == GL_TEXTURE_RED_SIZE || name == GL_TEXTURE_GREEN_SIZE || name == GL_TEXTURE_BLUE_SIZE) &&
             (logical == GL_RGB || logical == GL_RGBA)) ||
            (name == GL_TEXTURE_ALPHA_SIZE && (logical == GL_ALPHA || logical == GL_LUMINANCE_ALPHA || logical == GL_RGBA)) ||
            (name == GL_TEXTURE_LUMINANCE_SIZE && (logical == GL_LUMINANCE || logical == GL_LUMINANCE_ALPHA)) ||
            (name == GL_TEXTURE_INTENSITY_SIZE && logical == GL_INTENSITY);
        // The current storage provides eight bits for each logical component.
        result = extent.width && component ? 8 : 0;
        break;
    }
    }
    return true;
}

template<typename T>
void APIENTRY get_tex_level_parameter(GLenum target, GLint level, GLenum name, T *value)
{
    if (!outside_primitive()) return;
    if (!value) { set_error(GL_INVALID_VALUE); return; }
    GLint result;
    if (tex_level_parameter(target, level, name, result))
        *value = static_cast<T>(result);
}

bool core_update_integer_image(GLenum target, GLint level, GLint x, GLint y, GLint z,
                               GLsizei width, GLsizei height, GLsizei depth, GLenum format,
                               GLenum type, const void *pixels)
{
    if (!current->core || (format != GL_RED_INTEGER && format != GL_RGBA_INTEGER)) return false;
    const bool cube = target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
    if (!cube && !supported_texture_target(target)) {
        set_error(GL_INVALID_ENUM);
        return true;
    }
    if (level < 0 || level >= GLint(max_texture_levels) || x < 0 || y < 0 || z < 0 ||
        width < 0 || height < 0 || depth < 0) {
        set_error(GL_INVALID_VALUE);
        return true;
    }
    ListLock<true> lock(current->list_space->texture_lock);
    auto &texture = current->texture(cube ? GL_TEXTURE_CUBE_MAP : target);
    if (cube && !texture.cube_levels) {
        set_error(GL_INVALID_OPERATION);
        return true;
    }
    auto &image = cube ? (*texture.cube_levels)[target - GL_TEXTURE_CUBE_MAP_POSITIVE_X][level] : texture.levels[level];
    const auto typed = core_integer_format(image.requested_format);
    if (!image.rgba() || format != typed.format || type != typed.type) {
        set_error(GL_INVALID_OPERATION);
        return true;
    }
    if (INT64(x) + width > image.width || INT64(y) + height > image.height || INT64(z) + depth > image.depth) {
        set_error(GL_INVALID_VALUE);
        return true;
    }
    if (!width || !height || !depth) return true;
    if (!pixels) {
        set_error(GL_INVALID_VALUE);
        return true;
    }
    TextureLevel upload;
    const bool layered = target == GL_TEXTURE_3D || target == GL_TEXTURE_2D_ARRAY;
    if (!core_upload_integer(upload, width, height, depth, image.requested_format, pixels, layered))
        return true;
    for (GLsizei slice = 0; slice < depth; ++slice)
        for (GLsizei row = 0; row < height; ++row)
            memcpy(image.rgba() + ((size_t(z + slice) * image.height + y + row) * image.width + x) * 4,
                   upload.rgba() + (size_t(slice) * height + row) * width * 4, size_t(width) * 4);
    mark_texture_level(texture, image);
    return true;
}

void APIENTRY tex_sub_image2d(GLenum target, GLint level, GLint x, GLint y,
                              GLsizei width, GLsizei height, GLenum format,
                              GLenum type, const GLvoid *pixels)
{
    if (!outside_primitive())
        return;
    if (target != GL_TEXTURE_1D && target != GL_TEXTURE_3D && target != GL_TEXTURE_2D_ARRAY &&
        core_update_integer_image(target, level, x, y, 0, width, height, 1, format, type, pixels)) return;
    if (target != GL_TEXTURE_2D || !upload_components(format) || (!upload_scalar_size(type) && type != GL_BITMAP) || (type == GL_BITMAP && format != GL_COLOR_INDEX)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (level < 0 || level >= static_cast<GLint>(max_texture_levels) ||
        x < 0 || y < 0 || width < 0 || height < 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    // A compiled update is checked against the replay-time destination.
    // No supported image at this level can contain a larger nonempty update.
    {
        const auto limit = max_texture_size >> level;
        if (width > limit || height > limit || ((current->compiling && !current->list_depth) && width && height && !pixels)) {
            set_error(GL_INVALID_VALUE);
            return;
        }
    }
    if(width&&height&&!pixels){set_error(GL_INVALID_VALUE);return;}
    TextureUpload upload{GL_TEXTURE_2D, level, x, y, width, height, GL_NONE, GL_NONE, {}};
    submit_texture_upload(std::move(upload), format, type, pixels);
}

void APIENTRY tex_sub_image1d(GLenum target, GLint level, GLint x, GLsizei width,
                              GLenum format, GLenum type, const GLvoid *pixels)
{
    if (!outside_primitive()) return;
    if (target == GL_TEXTURE_1D &&
        core_update_integer_image(target, level, x, 0, 0, width, 1, 1, format, type, pixels)) return;
    if (target != GL_TEXTURE_1D ||
        !upload_components(format) || (!upload_scalar_size(type) && type != GL_BITMAP) || (type == GL_BITMAP && format != GL_COLOR_INDEX)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (level < 0 || level >= static_cast<GLint>(max_texture_levels) || x < 0 || width < 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (width > (max_texture_size >> level) ||
        (current->compiling && !current->list_depth && width && !pixels)) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if(width&&!pixels){set_error(GL_INVALID_VALUE);return;}
    TextureUpload upload{GL_TEXTURE_1D, level, x, 0, width, 1, GL_NONE, GL_NONE, {}};
    submit_texture_upload(std::move(upload), format, type, pixels);
}

constexpr UINT polygon_clip_planes = user_clip_planes + 6;

bool polygon_outline(GLenum primitive)
{
    return primitive >= GL_TRIANGLES &&
        (current->polygon_mode[0] != GL_FILL || current->polygon_mode[1] != GL_FILL);
}

UINT primitive_vertex_limit(GLenum primitive)
{
    if (polygon_outline(primitive)) {
        // Mixed modes submit one polygon at a time to preserve blending and depth order.
        if (current->polygon_mode[0] != current->polygon_mode[1]) {
            return primitive == GL_QUADS || primitive == GL_QUAD_STRIP ? 4 : 3;
        }
        constexpr UINT triangles = max_vertices / (3 + polygon_clip_planes);
        constexpr UINT quads = max_vertices / (4 + polygon_clip_planes);
        switch (primitive) {
        case GL_TRIANGLES: return triangles * 3;
        case GL_QUADS: return quads * 4;
        case GL_QUAD_STRIP: return quads * 2 + 2;
        default: return triangles + 2;
        }
    }
    return primitive == GL_LINE_LOOP ? max_vertices - 1 :
        primitive <= GL_TRIANGLES ? max_vertices :
        primitive == GL_QUADS ? max_vertices / 6 * 4 :
        primitive == GL_QUAD_STRIP ? max_vertices / 6 * 2 + 2 : max_vertices / 3 + 2;
}

UINT primitive_batch_limit(GLenum primitive)
{
    UINT limit = primitive_vertex_limit(primitive);
    // Split independent lines on pairs and strips at even winding parity.
    if (primitive == GL_LINES || (primitive == GL_TRIANGLE_STRIP && limit > 3))
        limit &= ~1u;
    return limit;
}

template<typename Scalar>
void APIENTRY tex_gen_mode(GLenum coord, GLenum pname, Scalar mode)
{
    if (!outside_primitive()) return;
    if (coord < GL_S || coord > GL_Q || pname != GL_TEXTURE_GEN_MODE ||
        (mode != GL_SPHERE_MAP && mode != GL_EYE_LINEAR && mode != GL_OBJECT_LINEAR) ||
        (mode == GL_SPHERE_MAP && coord != GL_S && coord != GL_T)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    const auto value = static_cast<GLenum>(mode);
    if (!record_list_command({ListOp::tex_gen_mode, coord, value}))
        current->texgen[coord - GL_S].mode = value;
}

template<typename Scalar>
void APIENTRY tex_gen_mode_vector(GLenum coord, GLenum pname, const Scalar *value)
{
    if (!outside_primitive()) return;
    if (coord < GL_S || coord > GL_Q ||
        (pname != GL_TEXTURE_GEN_MODE && pname != GL_OBJECT_PLANE && pname != GL_EYE_PLANE)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!value) { set_error(GL_INVALID_VALUE); return; }
    if (pname == GL_TEXTURE_GEN_MODE) {
        tex_gen_mode(coord, pname, *value);
        return;
    }
    ListCommand command{ListOp::tex_gen_plane, coord, pname};
    for (unsigned i = 0; i < 4; ++i) command.plane[i] = static_cast<GLdouble>(value[i]);
    GLdouble plane[4]; std::copy_n(command.plane, 4, plane);
    if (record_list_command(std::move(command))) return;
    auto &gen = current->texgen[coord - GL_S];
    if (pname == GL_OBJECT_PLANE)
        std::copy_n(plane, 4, gen.object_plane);
    else
        transform_plane(current->modelview.top, plane, gen.eye_plane);
}

template<typename Scalar>
void APIENTRY get_tex_gen(GLenum coord, GLenum pname, Scalar *value)
{
    if (!outside_primitive()) return;
    if (coord < GL_S || coord > GL_Q ||
        (pname != GL_TEXTURE_GEN_MODE && pname != GL_OBJECT_PLANE && pname != GL_EYE_PLANE)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!value) { set_error(GL_INVALID_VALUE); return; }
    const auto &gen = current->texgen[coord - GL_S];
    if (pname == GL_TEXTURE_GEN_MODE) {
        *value = static_cast<Scalar>(gen.mode);
        return;
    }
    const auto *plane = pname == GL_OBJECT_PLANE ? gen.object_plane : gen.eye_plane;
    for (unsigned i = 0; i < 4; ++i) {
        if constexpr (std::is_integral_v<Scalar>) {
            const double rounded = std::round(plane[i]);
            value[i] = std::isnan(rounded) ? 0 : static_cast<Scalar>(std::clamp(rounded,
                double(std::numeric_limits<Scalar>::min()), double(std::numeric_limits<Scalar>::max())));
        } else value[i] = static_cast<Scalar>(plane[i]);
    }
}

void generate_texture_coordinates(const GLfloat *position, GLfloat *uv)
{
    const auto &s = current->texgen[0], &t = current->texgen[1];
    if (std::none_of(std::begin(current->texgen), std::end(current->texgen),
            [](const TexGen &gen) { return gen.enabled; }))
        return;
    GLfloat eye[4];
    const auto &modelview = current->modelview.top;
    transform(modelview, position, eye);
    GLfloat sphere[2] = {0.5f, 0.5f};
    if ((s.enabled && s.mode == GL_SPHERE_MAP) || (t.enabled && t.mode == GL_SPHERE_MAP)) {
        const auto direction = normalized({eye[0], eye[1], eye[2]});
        auto normal = transform_normal(modelview, current->normal);
        if (current->normalize)
            normal = normalized(normal);
        const auto twice_dot = 2 * dot(normal, direction);
        const Vec3 reflection = {direction.x - twice_dot * normal.x,
                                 direction.y - twice_dot * normal.y,
                                 direction.z - twice_dot * normal.z};
        const auto denominator = 2 * std::hypot(reflection.x, reflection.y, reflection.z + 1);
        if (denominator > 0) {
            sphere[0] += reflection.x / denominator;
            sphere[1] += reflection.y / denominator;
        }
    }
    for (unsigned i = 0; i < 4; ++i) {
        const auto &gen = current->texgen[i];
        if (!gen.enabled) continue;
        if (i < 2 && gen.mode == GL_SPHERE_MAP) uv[i] = sphere[i];
        else {
            const auto *plane = gen.mode == GL_OBJECT_LINEAR ? gen.object_plane : gen.eye_plane;
            const auto *point = gen.mode == GL_OBJECT_LINEAR ? position : eye;
            GLdouble generated = 0;
            for (unsigned j = 0; j < 4; ++j) generated += plane[j] * point[j];
            uv[i] = static_cast<GLfloat>(generated);
        }
    }
}

BoundaryVertex *append_polygon_vertex()
{
    auto &capacity = current->polygon_capacity;
    const size_t count = current->polygon_count;
    if (count == capacity) {
        constexpr size_t max_capacity = SIZE_MAX / sizeof(BoundaryVertex);
        const size_t next = !capacity ? 16 : capacity + std::min(capacity, max_capacity - capacity);
        std::unique_ptr<BoundaryVertex[]> grown;
        if (next > capacity)
            grown.reset(new (std::nothrow) BoundaryVertex[next]);
        if (!grown) {
            set_error(GL_OUT_OF_MEMORY);
            current->draw_failed = true;
            return nullptr;
        }
        if (count)
            std::copy_n(current->polygon.get(), count, grown.get());
        current->polygon = std::move(grown);
        capacity = next;
    }
    return &current->polygon[current->polygon_count++];
}

void emit_vertex(GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    const bool collect = current->primitive == GL_POLYGON && polygon_outline(GL_POLYGON);
    auto *entry = collect ? append_polygon_vertex() : nullptr;
    if (collect && !entry)
        return;
    const UINT index = current->vertex_count;
    if (!collect)
        ++current->vertex_count;
    auto &vertex = entry ? entry->vertex : current->vertices[index];
    (entry ? entry->edge : current->edges[index]) = current->edge;
    memcpy(vertex.uv, current->uv, sizeof(vertex.uv));
    const GLfloat input[] = {x, y, z, w};
    generate_texture_coordinates(input, vertex.uv);
    GLfloat transformed_uv[4];
    transform(current->texture_matrix.top, vertex.uv, transformed_uv);
    memcpy(vertex.uv, transformed_uv, sizeof(vertex.uv));
    transform(current->clip_transform, input, vertex.position);
    for (unsigned plane = 0; plane < user_clip_planes; ++plane) {
        GLdouble distance = 0;
        if (current->clip_plane_enabled[plane])
            for (unsigned i = 0; i < 4; ++i)
                distance += current->object_plane[plane][i] * input[i];
        vertex.user_distance[plane] = distance;
    }
    if (current->fog.source == GL_FOG_COORDINATE_EXT) {
        vertex.fog_coord = current->fog_coord;
    } else if (current->fog_enabled) {
        const auto *m = current->modelview.top.values;
        vertex.fog_coord = m[2] * x + m[6] * y + m[10] * z + m[14] * w;
    } else {
        vertex.fog_coord = 0;
    }
    if (current->lighting)
        shade_vertex(input, GL_FRONT, vertex.color);
    else
        for (unsigned i = 0; i < 4; ++i)
            vertex.color[i] = clamp_color(current->vertex_color[i]);
    // Point and line lighting always uses the front color.
    if (current->lighting && current->two_sided && current->primitive >= GL_TRIANGLES)
        shade_vertex(input, GL_BACK, vertex.back_color);
    else
        memcpy(vertex.back_color, vertex.color, sizeof(vertex.back_color));
    if (current->primitive == GL_LINE_LOOP && !index) {
        current->loop_start = vertex;
    }
}

enum class DrawKind { primitive, bitmap, stencil_pixels, rectangle };

bool submit_vertex_batch(DrawKind kind = DrawKind::primitive);

bool continue_primitive()
{
    if (!submit_vertex_batch())
        return false;

    // Carry already shaded and transformed vertices, including their clip
    // distances. Only the carried vertices participate in the next batch.
    const UINT count = current->vertex_count;
    const auto retain = [](UINT target, UINT source) {
        current->vertices[target] = current->vertices[source];
        current->edges[target] = current->edges[source];
    };
    switch (current->primitive) {
    case GL_LINE_STRIP:
    case GL_LINE_LOOP:
        retain(0, count - 1);
        current->vertex_count = 1;
        break;
    case GL_TRIANGLE_STRIP:
        current->strip_parity ^= (count - 2) & 1u;
        [[fallthrough]];
    case GL_QUAD_STRIP:
        retain(0, count - 2);
        retain(1, count - 1);
        current->vertex_count = 2;
        break;
    case GL_TRIANGLE_FAN:
    case GL_POLYGON:
        retain(1, count - 1);
        current->vertex_count = 2;
        break;
    default:
        current->vertex_count = 0;
        break;
    }
    return true;
}

void emit_immediate_vertex(GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    if (!current->drawing) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    if (current->draw_failed)
        return;

    if (current->vertex_count == primitive_batch_limit(current->primitive) &&
        !continue_primitive()) {
        current->draw_failed = true;
        return;
    }
    emit_vertex(x, y, z, w);
}

void APIENTRY vertex4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    if (!record_list_command({ListOp::vertex, 0, 0, {x, y, z, w}}))
        emit_immediate_vertex(x, y, z, w);
}

template<typename Scalar>
void APIENTRY map1(GLenum target, GLdouble first, GLdouble last,
                  GLint stride, GLint order, const Scalar *points)
{
    if (!outside_primitive()) return;
    const int index = map1_index(target);
    if (index < 0) { set_error(GL_INVALID_ENUM); return; }
    const unsigned components = map1_components[index];
    if (first == last || stride < static_cast<GLint>(components) || order < 1 ||
        order > static_cast<GLint>(max_eval_order) || !points) {
        set_error(GL_INVALID_VALUE); return;
    }
    const uint64_t bytes = (uint64_t(order - 1) * stride + components) * sizeof(Scalar);
    if (bytes - 1 > UINTPTR_MAX - reinterpret_cast<uintptr_t>(points)) {
        set_error(GL_INVALID_VALUE); return;
    }
    EvaluatorMap1 map;
    map.order = order; map.first = first; map.last = last;
    map.enabled = current->maps1[index].enabled;
    for (GLint i = 0; i < order; ++i)
        for (unsigned c = 0; c < components; ++c) {
            Scalar value;
            memcpy(&value, reinterpret_cast<const GLubyte *>(points) +
                (uint64_t(i) * stride + c) * sizeof(Scalar), sizeof(value));
            map.coefficients[i][c] = value;
        }
    if (current->compiling && !current->list_depth) {
        const size_t payload = size_t(order) * sizeof(map.coefficients[0]);
        if (payload > max_list_payload_bytes - current->pending_list.payload_bytes) {
            current->compile_failed = true; set_error(GL_OUT_OF_MEMORY); return;
        }
        ListCommand command{ListOp::map1, target, static_cast<GLenum>(order)};
        command.plane[0] = first; command.plane[1] = last;
        command.bitmap.reset(new (std::nothrow) GLubyte[payload]);
        if (!command.bitmap) { current->compile_failed = true; set_error(GL_OUT_OF_MEMORY); return; }
        memcpy(command.bitmap.get(), map.coefficients, payload);
        current->pending_list.payload_bytes += payload;
        if (record_list_command(std::move(command))) return;
    }
    current->maps1[index] = map;
}

void APIENTRY map1f(GLenum target, GLfloat first, GLfloat last,
                   GLint stride, GLint order, const GLfloat *points)
{
    map1(target, first, last, stride, order, points);
}

template<typename Scalar>
void APIENTRY map2(GLenum target, GLdouble ufirst, GLdouble ulast, GLint ustride,
                  GLint uorder, GLdouble vfirst, GLdouble vlast, GLint vstride,
                  GLint vorder, const Scalar *points)
{
    if (!outside_primitive()) return;
    const int index = map2_index(target);
    if (index < 0) { set_error(GL_INVALID_ENUM); return; }
    const unsigned components = map2_components[index];
    if (ufirst == ulast || vfirst == vlast || ustride < static_cast<GLint>(components) ||
        vstride < static_cast<GLint>(components) || uorder < 1 || uorder > static_cast<GLint>(max_eval_order) ||
        vorder < 1 || vorder > static_cast<GLint>(max_eval_order) || !points) {
        set_error(GL_INVALID_VALUE); return;
    }
    const uint64_t last = uint64_t(uorder - 1) * uint64_t(ustride) +
        uint64_t(vorder - 1) * uint64_t(vstride) + components;
    if (last > UINT64_MAX / sizeof(Scalar) ||
        last * sizeof(Scalar) - 1 > UINTPTR_MAX - reinterpret_cast<uintptr_t>(points)) {
        set_error(GL_INVALID_VALUE); return;
    }
    EvaluatorMap2 map;
    map.uorder = uorder; map.vorder = vorder;
    map.ufirst = ufirst; map.ulast = ulast; map.vfirst = vfirst; map.vlast = vlast;
    map.enabled = current->maps2[index].enabled;
    for (GLint u = 0; u < uorder; ++u)
        for (GLint v = 0; v < vorder; ++v)
            for (unsigned c = 0; c < components; ++c) {
                Scalar value;
                const uint64_t element = uint64_t(u) * uint64_t(ustride) +
                    uint64_t(v) * uint64_t(vstride) + c;
                memcpy(&value, reinterpret_cast<const GLubyte *>(points) + element * sizeof(Scalar), sizeof(value));
                map.coefficients[u][v][c] = value;
            }
    if (current->compiling && !current->list_depth) {
        const size_t payload = size_t(uorder) * vorder * sizeof(map.coefficients[0][0]);
        if (payload > max_list_payload_bytes - current->pending_list.payload_bytes) {
            current->compile_failed = true; set_error(GL_OUT_OF_MEMORY); return;
        }
        ListCommand command{ListOp::map2, target,
            static_cast<GLenum>((uorder << 4) | vorder)};
        command.plane[0] = ufirst; command.plane[1] = ulast;
        command.plane[2] = vfirst; command.plane[3] = vlast;
        command.bitmap.reset(new (std::nothrow) GLubyte[payload]);
        if (!command.bitmap) { current->compile_failed = true; set_error(GL_OUT_OF_MEMORY); return; }
        for (GLint u = 0; u < uorder; ++u)
            for (GLint v = 0; v < vorder; ++v)
                memcpy(command.bitmap.get() + (size_t(u) * vorder + v) * sizeof(map.coefficients[0][0]),
                    map.coefficients[u][v], sizeof(map.coefficients[0][0]));
        current->pending_list.payload_bytes += payload;
        if (record_list_command(std::move(command))) return;
    }
    current->maps2[index] = map;
}

void APIENTRY map2d(GLenum target, GLdouble ufirst, GLdouble ulast, GLint ustride,
                   GLint uorder, GLdouble vfirst, GLdouble vlast, GLint vstride,
                   GLint vorder, const GLdouble *points)
{ map2(target, ufirst, ulast, ustride, uorder, vfirst, vlast, vstride, vorder, points); }

void APIENTRY map2f(GLenum target, GLfloat ufirst, GLfloat ulast, GLint ustride,
                   GLint uorder, GLfloat vfirst, GLfloat vlast, GLint vstride,
                   GLint vorder, const GLfloat *points)
{ map2(target, ufirst, ulast, ustride, uorder, vfirst, vlast, vstride, vorder, points); }

template<typename Scalar>
void APIENTRY get_map(GLenum target, GLenum query, Scalar *values)
{
    if (!outside_primitive()) return;
    int index = map1_index(target);
    const bool is_map2 = index < 0;
    if (is_map2) index = map2_index(target);
    if (index < 0 || (query != GL_COEFF && query != GL_ORDER && query != GL_DOMAIN)) {
        set_error(GL_INVALID_ENUM); return;
    }
    if (!values) { set_error(GL_INVALID_VALUE); return; }
    const auto store = [values](size_t offset, GLdouble value) {
        if constexpr (std::is_same_v<Scalar, GLint>)
            values[offset] = std::isnan(value) ? 0 : static_cast<GLint>(std::clamp(
                std::round(value), double(INT_MIN), double(INT_MAX)));
        else values[offset] = static_cast<Scalar>(value);
    };
    if (is_map2) {
        const auto &map = current->maps2[index];
        if (query == GL_ORDER) { store(0, map.uorder); store(1, map.vorder); return; }
        if (query == GL_DOMAIN) {
            store(0, map.ufirst); store(1, map.ulast); store(2, map.vfirst); store(3, map.vlast); return;
        }
        const unsigned components = map2_components[index];
        for (GLint u = 0; u < map.uorder; ++u)
            for (GLint v = 0; v < map.vorder; ++v)
                for (unsigned c = 0; c < components; ++c)
                    store((size_t(u) * map.vorder + v) * components + c,
                          map.coefficients[u][v][c]);
        return;
    }
    const auto &map = current->maps1[index];
    if (query == GL_ORDER) { store(0, map.order); return; }
    if (query == GL_DOMAIN) { store(0, map.first); store(1, map.last); return; }
    const unsigned components = map1_components[index];
    for (GLint i = 0; i < map.order; ++i)
        for (unsigned c = 0; c < components; ++c)
            store(size_t(i) * components + c, map.coefficients[i][c]);
}

void evaluate_map1(const EvaluatorMap1 &map, unsigned components, GLdouble u, GLfloat out[4])
{
    GLdouble work[max_eval_order][4];
    memcpy(work, map.coefficients, sizeof(work));
    const GLdouble numerator = u - map.first, denominator = map.last - map.first;
    // Halving preserves the ratio when subtracting finite endpoints overflows.
    const GLdouble t = std::isfinite(numerator) && std::isfinite(denominator) ?
        numerator / denominator :
        (u / 2 - map.first / 2) / (map.last / 2 - map.first / 2);
    // de Casteljau evaluates the Bernstein basis, including extrapolation.
    for (GLint level = map.order - 1; level > 0; --level)
        for (GLint i = 0; i < level; ++i)
            for (unsigned c = 0; c < components; ++c)
                work[i][c] = (1 - t) * work[i][c] + t * work[i + 1][c];
    for (unsigned c = 0; c < components; ++c) out[c] = static_cast<GLfloat>(work[0][c]);
}

void APIENTRY eval_coord1d(GLdouble u)
{
    ListCommand command{ListOp::eval1}; command.plane[0] = u;
    if (record_list_command(std::move(command))) return;
    const auto &maps = current->maps1;
    const int vertex_index = maps[8].enabled ? 8 : maps[7].enabled ? 7 : -1;
    if (vertex_index < 0) return;
    if (!current->drawing) { set_error(GL_INVALID_OPERATION); return; }
    GLfloat vertex[4] = {0, 0, 0, 1};
    evaluate_map1(maps[vertex_index], map1_components[vertex_index], u, vertex);
    const auto saved_normal = current->normal;
    const auto saved_front = current->front_material, saved_back = current->back_material;
    GLfloat saved_color[4], saved_uv[4];
    memcpy(saved_color, current->vertex_color, sizeof(saved_color));
    memcpy(saved_uv, current->uv, sizeof(saved_uv));
    if (maps[0].enabled) {
        evaluate_map1(maps[0], 4, u, current->vertex_color);
        update_color_material();
    }
    if (maps[2].enabled) {
        GLfloat normal[4]; evaluate_map1(maps[2], 3, u, normal);
        current->normal = {normal[0], normal[1], normal[2]};
    }
    for (int index = 6; index >= 3; --index)
        if (maps[index].enabled) {
            const GLfloat defaults[4] = {0, 0, 0, 1};
            memcpy(current->uv, defaults, sizeof(defaults));
            evaluate_map1(maps[index], map1_components[index], u, current->uv);
            break;
        }
    // MAP1_INDEX has no visible effect in this ICD's RGBA-only pixel formats.
    emit_immediate_vertex(vertex[0], vertex[1], vertex[2], vertex[3]);
    current->normal = saved_normal;
    current->front_material = saved_front; current->back_material = saved_back;
    memcpy(current->vertex_color, saved_color, sizeof(saved_color));
    memcpy(current->uv, saved_uv, sizeof(saved_uv));
}

void APIENTRY eval_coord1f(GLfloat u) { eval_coord1d(u); }
template<typename Scalar>
void APIENTRY eval_coord1v(const Scalar *u)
{
    if (u) eval_coord1d(*u);
    else set_error(GL_INVALID_VALUE);
}

GLdouble evaluator_parameter(GLdouble value, GLdouble first, GLdouble last)
{
    if (value == first) return 0;
    if (value == last) return 1;
    const auto a = value - first, b = last - first;
    return std::isfinite(a) && std::isfinite(b) ? a / b :
        (value * .5 - first * .5) / (last * .5 - first * .5);
}

void evaluate_map2(const EvaluatorMap2 &map, unsigned components,
                   GLdouble u, GLdouble v, GLdouble out[4])
{
    const auto tu = evaluator_parameter(u, map.ufirst, map.ulast);
    const auto tv = evaluator_parameter(v, map.vfirst, map.vlast);
    GLdouble rows[max_eval_order][4] = {};
    for (GLint i = 0; i < map.uorder; ++i) {
        GLdouble work[max_eval_order][4];
        memcpy(work, map.coefficients[i], sizeof(work));
        for (GLint n = map.vorder - 1; n > 0; --n)
            for (GLint j = 0; j < n; ++j)
                for (unsigned c = 0; c < components; ++c)
                    work[j][c] = (1-tv)*work[j][c] + tv*work[j+1][c];
        std::copy_n(work[0], components, rows[i]);
    }
    for (GLint n = map.uorder - 1; n > 0; --n)
        for (GLint i = 0; i < n; ++i)
            for (unsigned c = 0; c < components; ++c)
                rows[i][c] = (1-tu)*rows[i][c] + tu*rows[i+1][c];
    std::copy_n(rows[0], components, out);
}

Vec3 map2_auto_normal(const EvaluatorMap2 &map, unsigned components, GLdouble u, GLdouble v)
{
    if (map.uorder < 2 || map.vorder < 2) return {0,0,0};
    // A common positive control scale cancels during final normalization.
    EvaluatorMap2 scaled = map;
    GLdouble scale = 0;
    for (GLint i=0;i<map.uorder;++i) for (GLint j=0;j<map.vorder;++j)
        for (unsigned c=0;c<components;++c) {
            if (!std::isfinite(map.coefficients[i][j][c])) return {0,0,0};
            scale=std::max(scale,std::abs(map.coefficients[i][j][c]));
        }
    if (!scale) return {0,0,0};
    for (GLint i=0;i<map.uorder;++i) for (GLint j=0;j<map.vorder;++j)
        for (unsigned c=0;c<components;++c) scaled.coefficients[i][j][c]/=scale;
    auto umap=scaled, vmap=scaled;
    --umap.uorder; --vmap.vorder;
    for (GLint i=0;i<umap.uorder;++i) for (GLint j=0;j<map.vorder;++j)
        for (unsigned c=0;c<components;++c)
            umap.coefficients[i][j][c]=scaled.coefficients[i+1][j][c]-scaled.coefficients[i][j][c];
    for (GLint i=0;i<map.uorder;++i) for (GLint j=0;j<vmap.vorder;++j)
        for (unsigned c=0;c<components;++c)
            vmap.coefficients[i][j][c]=scaled.coefficients[i][j+1][c]-scaled.coefficients[i][j][c];
    GLdouble h[4]={0,0,0,1},du[4]={},dv[4]={};
    evaluate_map2(scaled,components,u,v,h);
    evaluate_map2(umap,components,u,v,du);evaluate_map2(vmap,components,u,v,dv);
    if (components==4) {
        if (!std::isfinite(h[3]) || h[3]==0) return {0,0,0};
        for (unsigned c=0;c<3;++c) {du[c]=h[3]*du[c]-h[c]*du[3];dv[c]=h[3]*dv[c]-h[c]*dv[3];}
    }
    // Degree factors and |domain spans| are positive and cancel in normalization.
    GLdouble su=0,sv=0;
    for(unsigned c=0;c<3;++c) {su=std::max(su,std::abs(du[c]));sv=std::max(sv,std::abs(dv[c]));}
    if (!(su>0) || !(sv>0) || !std::isfinite(su) || !std::isfinite(sv)) return {0,0,0};
    const GLdouble usign=map.ulast>map.ufirst?1:-1, vsign=map.vlast>map.vfirst?1:-1;
    for(unsigned c=0;c<3;++c) {du[c]=du[c]/su*usign;dv[c]=dv[c]/sv*vsign;}
    const GLdouble x=du[1]*dv[2]-du[2]*dv[1],y=du[2]*dv[0]-du[0]*dv[2],z=du[0]*dv[1]-du[1]*dv[0];
    const auto length=std::hypot(x,y,z);
    if (!(length>0) || !std::isfinite(length)) return {0,0,0};
    return {static_cast<GLfloat>(x/length),static_cast<GLfloat>(y/length),static_cast<GLfloat>(z/length)};
}

void APIENTRY eval_coord2d(GLdouble u, GLdouble v)
{
    ListCommand command{ListOp::eval2};command.plane[0]=u;command.plane[1]=v;
    if (record_list_command(std::move(command))) return;
    const auto &maps=current->maps2;
    const int vi=maps[8].enabled?8:maps[7].enabled?7:-1;
    if(vi<0) return;
    if(!current->drawing) {set_error(GL_INVALID_OPERATION);return;}
    GLdouble vertex[4]={0,0,0,1};evaluate_map2(maps[vi],map2_components[vi],u,v,vertex);
    const auto saved_normal=current->normal;
    const auto saved_front=current->front_material,saved_back=current->back_material;
    GLfloat saved_color[4],saved_uv[4];memcpy(saved_color,current->vertex_color,sizeof(saved_color));memcpy(saved_uv,current->uv,sizeof(saved_uv));
    if(maps[0].enabled) {GLdouble c[4];evaluate_map2(maps[0],4,u,v,c);for(unsigned j=0;j<4;++j)current->vertex_color[j]=static_cast<GLfloat>(c[j]);update_color_material();}
    if(current->auto_normal) current->normal=map2_auto_normal(maps[vi],map2_components[vi],u,v);
    else if(maps[2].enabled) {GLdouble n[4];evaluate_map2(maps[2],3,u,v,n);current->normal={static_cast<GLfloat>(n[0]),static_cast<GLfloat>(n[1]),static_cast<GLfloat>(n[2])};}
    for(int ti=6;ti>=3;--ti)if(maps[ti].enabled){GLdouble t[4]={0,0,0,1};evaluate_map2(maps[ti],map2_components[ti],u,v,t);for(unsigned j=0;j<4;++j)current->uv[j]=static_cast<GLfloat>(t[j]);break;}
    // MAP2_INDEX is not visible in the ICD's RGBA-only pixel formats.
    emit_immediate_vertex(static_cast<GLfloat>(vertex[0]),static_cast<GLfloat>(vertex[1]),static_cast<GLfloat>(vertex[2]),static_cast<GLfloat>(vertex[3]));
    current->normal=saved_normal;current->front_material=saved_front;current->back_material=saved_back;
    memcpy(current->vertex_color,saved_color,sizeof(saved_color));memcpy(current->uv,saved_uv,sizeof(saved_uv));
}
void APIENTRY eval_coord2f(GLfloat u, GLfloat v) {eval_coord2d(u,v);}
template<typename Scalar> void APIENTRY eval_coord2v(const Scalar *uv)
{if(uv)eval_coord2d(uv[0],uv[1]);else set_error(GL_INVALID_VALUE);}

void APIENTRY vertex3f(GLfloat x, GLfloat y, GLfloat z)
{
    vertex4f(x, y, z, 1.0f);
}

void APIENTRY vertex2f(GLfloat x, GLfloat y)
{
    vertex4f(x, y, 0.0f, 1.0f);
}

void APIENTRY vertex2i(GLint x, GLint y)
{
    vertex2f(static_cast<GLfloat>(x), static_cast<GLfloat>(y));
}

void APIENTRY vertex3i(GLint x, GLint y, GLint z)
{
    vertex4f(static_cast<GLfloat>(x), static_cast<GLfloat>(y),
             static_cast<GLfloat>(z), 1.0f);
}

void APIENTRY vertex4i(GLint x, GLint y, GLint z, GLint w)
{
    vertex4f(static_cast<GLfloat>(x), static_cast<GLfloat>(y),
             static_cast<GLfloat>(z), static_cast<GLfloat>(w));
}

void APIENTRY vertex2s(GLshort x, GLshort y)
{
    vertex2f(static_cast<GLfloat>(x), static_cast<GLfloat>(y));
}

void APIENTRY vertex3s(GLshort x, GLshort y, GLshort z)
{
    vertex3f(static_cast<GLfloat>(x), static_cast<GLfloat>(y),
             static_cast<GLfloat>(z));
}

void APIENTRY vertex4s(GLshort x, GLshort y, GLshort z, GLshort w)
{
    vertex4f(static_cast<GLfloat>(x), static_cast<GLfloat>(y),
             static_cast<GLfloat>(z), static_cast<GLfloat>(w));
}

void APIENTRY vertex2d(GLdouble x, GLdouble y)
{
    vertex2f(static_cast<GLfloat>(x), static_cast<GLfloat>(y));
}

void APIENTRY vertex3d(GLdouble x, GLdouble y, GLdouble z)
{
    vertex3f(static_cast<GLfloat>(x), static_cast<GLfloat>(y), static_cast<GLfloat>(z));
}

void APIENTRY vertex4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w)
{
    vertex4f(static_cast<GLfloat>(x), static_cast<GLfloat>(y),
             static_cast<GLfloat>(z), static_cast<GLfloat>(w));
}

template<typename Scalar, unsigned Dimensions>
void APIENTRY vertex_vector(const Scalar *values)
{
    if (!recording_primitive()) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    if (!values) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    vertex4f(static_cast<GLfloat>(values[0]), static_cast<GLfloat>(values[1]),
             Dimensions >= 3 ? static_cast<GLfloat>(values[2]) : 0.0f,
             Dimensions == 4 ? static_cast<GLfloat>(values[3]) : 1.0f);
}

void APIENTRY depth_range(GLclampd near_z, GLclampd far_z)
{
    if (!outside_primitive())
        return;
    ListCommand command{ListOp::depth_range};
    command.plane[0] = near_z;
    command.plane[1] = far_z;
    if (record_list_command(std::move(command)))
        return;
    const auto clamp_depth = [](GLclampd value) {
        return !(value > 0) ? 0.0 : std::min(value, 1.0);
    };
    current->depth_range = {clamp_depth(near_z), clamp_depth(far_z)};
}

void APIENTRY viewport(GLint x, GLint y, GLsizei width, GLsizei height)
{
    if (!outside_primitive())
        return;
    if (width < 0 || height < 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    ListCommand command{ListOp::viewport};
    command.plane[0] = x; command.plane[1] = y;
    command.plane[2] = width; command.plane[3] = height;
    if (record_list_command(std::move(command)))
        return;
    current->viewport_set = true;
    current->viewport_x = x;
    current->viewport_y = y;
    current->viewport_width = width > max_viewport ? max_viewport : width;
    current->viewport_height = height > max_viewport ? max_viewport : height;
}

Vertex intersect_plane(const Vertex &a, const Vertex &b, GLdouble da, GLdouble db)
{
    // Compute both endpoint weights directly. Deriving one as 1 - t
    // can erase the smaller weight when the clipped distances differ greatly.
    const GLdouble distance = da - db;
    const GLdouble weight_a = -db / distance;
    const GLdouble weight_b = da / distance;
    const auto interpolate = [weight_a, weight_b](GLfloat x, GLfloat y) {
        return static_cast<GLfloat>(weight_a * x + weight_b * y);
    };
    Vertex result = {};
    for (unsigned i = 0; i < 4; ++i) {
        result.position[i] = interpolate(a.position[i], b.position[i]);
        result.color[i] = interpolate(a.color[i], b.color[i]);
        result.back_color[i] = interpolate(a.back_color[i], b.back_color[i]);
    }
    for (unsigned i = 0; i < 4; ++i)
        result.uv[i] = interpolate(a.uv[i], b.uv[i]);
    result.fog_coord = interpolate(a.fog_coord, b.fog_coord);
    for (unsigned plane = 0; plane < user_clip_planes; ++plane)
        result.user_distance[plane] = weight_a * a.user_distance[plane] +
                                      weight_b * b.user_distance[plane];
    return result;
}

GLdouble boundary_distance(const BoundaryVertex &v, UINT plane)
{
    const auto *p = v.vertex.position;
    if (plane < user_clip_planes)
        return v.vertex.user_distance[plane];
    switch (plane - user_clip_planes) {
    case 0: return double(p[3]) + p[0];
    case 1: return double(p[3]) - p[0];
    case 2: return double(p[3]) + p[1];
    case 3: return double(p[3]) - p[1];
    case 4: return double(p[3]) + p[2];
    default: return double(p[3]) - p[2];
    }
}

constexpr UINT near_clip_plane = user_clip_planes + 4;
constexpr UINT far_clip_plane = user_clip_planes + 5;

Vertex boundary_intersection(const BoundaryVertex &a, const BoundaryVertex &b,
                             double da, double db, UINT plane)
{
    Vertex vertex = intersect_plane(a.vertex, b.vertex, da, db);
    if (plane == near_clip_plane)
        vertex.position[2] = -vertex.position[3];
    else if (plane == far_clip_plane)
        vertex.position[2] = vertex.position[3];
    return vertex;
}

bool clip_segment(BoundaryVertex *vertices, UINT count, bool user_clip, bool depth_clip, bool full_volume = false)
{
    for (UINT plane = user_clip ? 0 : full_volume ? user_clip_planes : near_clip_plane; plane <= far_clip_plane; ++plane) {
        if (plane < user_clip_planes && !current->clip_plane_enabled[plane])
            continue;
        if (plane >= user_clip_planes && !depth_clip)
            break;
        auto &a = vertices[0];
        auto &b = vertices[count - 1];
        const double da = boundary_distance(a, plane), db = boundary_distance(b, plane);
        if (da < 0 && db < 0)
            return false;
        if (da < 0 || db < 0)
            (da < 0 ? a : b).vertex = boundary_intersection(a, b, da, db, plane);
    }
    return true;
}

bool clip_boundary(BoundaryVertex *&in, BoundaryVertex *&out, size_t &size,
                   size_t capacity, UINT first_plane, UINT end_plane)
{
    for (UINT plane = first_plane; plane < end_plane && size; ++plane) {
        if (plane < user_clip_planes && !current->clip_plane_enabled[plane])
            continue;
        size_t next_size = 0;
        for (size_t j = 0; j < size; ++j) {
            const auto &a = in[j ? j - 1 : size - 1];
            const auto &b = in[j];
            const double da = boundary_distance(a, plane), db = boundary_distance(b, plane);
            // An outgoing intersection starts a visible clip edge.
            if ((da < 0 && db > 0) || (da > 0 && db < 0)) {
                if (next_size == capacity) {
                    set_error(GL_INVALID_OPERATION);
                    return false;
                }
                out[next_size++] = {boundary_intersection(a, b, da, db, plane),
                                    da > 0 || a.edge};
            }
            if (db >= 0) {
                if (next_size == capacity) {
                    set_error(GL_INVALID_OPERATION);
                    return false;
                }
                out[next_size] = b;
                if (db == 0 && boundary_distance(in[(j + 1) % size], plane) < 0)
                    out[next_size].edge = true;
                ++next_size;
            }
        }
        size = next_size;
        std::swap(in, out);
    }
    return true;
}

void selection_include_depth(const Vertex &v)
{
    if (v.position[3] == 0) return;
    const auto [near_z, far_z] = current->depth_range;
    const GLdouble z = near_z + (GLdouble(v.position[2]) / v.position[3] + 1.0) * 0.5 * (far_z - near_z);
    auto &s = current->selection;
    s.min_depth = std::min(s.min_depth, z); s.max_depth = std::max(s.max_depth, z); s.hit = true;
}

void selection_point(const Vertex &v)
{
    for (unsigned i = 0; i < user_clip_planes; ++i)
        if (current->clip_plane_enabled[i] && v.user_distance[i] < 0) return;
    const auto *p = v.position;
    if (p[3] <= 0 || p[0] < -p[3] || p[0] > p[3] || p[1] < -p[3] || p[1] > p[3] ||
        p[2] < -p[3] || p[2] > p[3]) return;
    selection_include_depth(v);
}

void selection_line(const Vertex &a, const Vertex &b)
{
    BoundaryVertex line[2] = {{a, true}, {b, true}};
    if (clip_segment(line, 2, true, true)) {
        selection_include_depth(line[0].vertex); selection_include_depth(line[1].vertex);
    }
}

double boundary_area(const BoundaryVertex *in, size_t size);
bool boundary_front(double area);

void selection_polygon(const Vertex *vertices, size_t count)
{
    if (count < 3) return;
    const bool user = std::any_of(std::begin(current->clip_plane_enabled), std::end(current->clip_plane_enabled),
                                  [](bool enabled) { return enabled; });
    const size_t capacity = count + polygon_clip_planes;
    std::unique_ptr<BoundaryVertex[]> storage_a(new (std::nothrow) BoundaryVertex[capacity]);
    std::unique_ptr<BoundaryVertex[]> storage_b(new (std::nothrow) BoundaryVertex[capacity]);
    if (!storage_a || !storage_b) { set_error(GL_OUT_OF_MEMORY); return; }
    BoundaryVertex *in = storage_a.get(), *out = storage_b.get();
    for (size_t i = 0; i < count; ++i) in[i] = {vertices[i], true};
    size_t size = count;
    if (!clip_boundary(in, out, size, capacity, user ? 0 : user_clip_planes, far_clip_plane + 1)) return;
    // Facing is defined after clipping; projecting a vertex behind the eye
    // before clipping can reverse the visible polygon's winding.
    if (current->cull) {
        const double area = boundary_area(in, size);
        if (!std::isfinite(area)) return;
        const bool front = boundary_front(area);
        if (current->cull_face == GL_FRONT_AND_BACK ||
            (current->cull_face == GL_FRONT && front) ||
            (current->cull_face == GL_BACK && !front)) return;
    }
    for (size_t i = 0; i < size; ++i) selection_include_depth(in[i].vertex);
}

void selection_process_batch(bool close_loop = false)
{
    auto &s = current->selection;
    if (s.mode != GL_SELECT || !current->vertex_count || current->draw_failed) return;
    const auto *v = current->vertices; const UINT n = current->vertex_count;
    const auto line = [&](UINT a, UINT b) { selection_line(v[a], v[b]); };
    const auto poly = [&](std::initializer_list<UINT> ids) {
        std::array<Vertex, 4> p{}; size_t count = 0;
        for (UINT id : ids)
            p[count++] = v[id];
        selection_polygon(p.data(), count);
    };
    switch (current->primitive) {
    case GL_POINTS: for (UINT i=0;i<n;++i) selection_point(v[i]); break;
    case GL_LINES: for (UINT i=0;i+1<n;i+=2) line(i,i+1); break;
    case GL_LINE_STRIP: case GL_LINE_LOOP:
        for (UINT i=0;i+1<n;++i) line(i,i+1);
        if (close_loop && current->primitive == GL_LINE_LOOP && n > 1)
            selection_line(v[n - 1], current->loop_start);
        break;
    case GL_TRIANGLES: for (UINT i=0;i+2<n;i+=3) poly({i,i+1,i+2}); break;
    case GL_TRIANGLE_STRIP:
        for (UINT i = 0; i + 2 < n; ++i) {
            if ((current->strip_parity ^ i) & 1u) poly({i + 1, i, i + 2});
            else poly({i, i + 1, i + 2});
        }
        break;
    case GL_TRIANGLE_FAN: case GL_POLYGON:
        if (current->primitive == GL_POLYGON) selection_polygon(v,n);
        else for (UINT i=1;i+1<n;++i) poly({0,i,i+1});
        break;
    case GL_QUADS: for (UINT i=0;i+3<n;i+=4) poly({i,i+1,i+2,i+3}); break;
    case GL_QUAD_STRIP: for (UINT i=0;i+3<n;i+=2) poly({i,i+1,i+3,i+2}); break;
    default: break;
    }
}

double boundary_area(const BoundaryVertex *in, size_t size);

#ifdef OSVGPU_GL_CLIP_PROBE
bool clip_segment_probe(const GLfloat *pairs, GLfloat *output, UINT *count)
{
    if (!current || !pairs || !output || !count)
        return false;
    BoundaryVertex segment[2] = {};
    for (unsigned vertex = 0; vertex < 2; ++vertex) {
        auto &value = segment[vertex].vertex;
        value.position[0] = pairs[3 * vertex];
        value.position[1] = pairs[3 * vertex + 1];
        value.position[3] = 1;
        value.uv[0] = pairs[3 * vertex + 2];
        for (unsigned plane = 0; plane < user_clip_planes; ++plane)
            if (current->clip_plane_enabled[plane])
                for (unsigned component = 0; component < 4; ++component)
                    value.user_distance[plane] += current->eye_plane[plane][component] *
                        value.position[component];
    }
    const bool visible = clip_segment(segment, 2, true, false);
    *count = visible ? 2 : 0;
    if (visible)
        for (unsigned vertex = 0; vertex < 2; ++vertex) {
            output[3 * vertex] = segment[vertex].vertex.position[0];
            output[3 * vertex + 1] = segment[vertex].vertex.position[1];
            output[3 * vertex + 2] = segment[vertex].vertex.uv[0];
        }
    return true;
}

bool clip_probe(const GLfloat *triples, GLfloat *output, UINT capacity,
                UINT *count, GLdouble *area)
{
    if (!current || !triples || !output || !count || !area || capacity < 3)
        return false;
    constexpr size_t buffer_size = 3 + user_clip_planes;
    BoundaryVertex first[buffer_size] = {}, second[buffer_size] = {};
    for (unsigned vertex = 0; vertex < 3; ++vertex) {
        auto &value = first[vertex].vertex;
        value.position[0] = triples[3 * vertex];
        value.position[1] = triples[3 * vertex + 1];
        value.position[3] = 1;
        value.uv[0] = triples[3 * vertex + 2];
        for (unsigned plane = 0; plane < user_clip_planes; ++plane)
            if (current->clip_plane_enabled[plane])
                for (unsigned component = 0; component < 4; ++component)
                    value.user_distance[plane] += current->eye_plane[plane][component] *
                        value.position[component];
    }
    auto *in = first;
    auto *out = second;
    size_t size = 3;
    if (!clip_boundary(in, out, size, buffer_size, 0, user_clip_planes) || size > capacity)
        return false;
    *count = static_cast<UINT>(size);
    *area = boundary_area(in, size);
    for (unsigned vertex = 0; vertex < size; ++vertex) {
        output[3 * vertex] = in[vertex].vertex.position[0];
        output[3 * vertex + 1] = in[vertex].vertex.position[1];
        output[3 * vertex + 2] = in[vertex].vertex.uv[0];
    }
    return true;
}
#endif

double boundary_area(const BoundaryVertex *in, size_t size)
{
    double area = 0;
    for (size_t j = 0; j < size; ++j) {
        const auto *a = in[j].vertex.position;
        const auto *b = in[(j + 1) % size].vertex.position;
        if (a[3] > 0 && b[3] > 0)
            area += (double(a[0]) * b[1] - double(b[0]) * a[1]) / (double(a[3]) * b[3]);
    }
    return area;
}

bool boundary_front(double area)
{
    // Zero-area strip connectors can still have nonzero boundary edges.
    return current->front_face == GL_CCW ? area > 0 : area < 0;
}


void feedback_emit_vertex(const Vertex &vertex, bool back_face = false)
{
    const GLfloat *p = vertex.position;
    const GLfloat w = p[3];
    if (!(w > 0)) return;
    const auto width = current->viewport_set ? current->viewport_width :
        current->drawable ? current->drawable->width : 0;
    const auto height = current->viewport_set ? current->viewport_height :
        current->drawable ? current->drawable->height : 0;
    const auto [near_z, far_z] = current->depth_range;
    const GLfloat x = current->viewport_x + (p[0] / w + 1) * (width * 0.5f);
    const GLfloat y = current->viewport_y + (p[1] / w + 1) * (height * 0.5f);
    const GLfloat z = near_z + (p[2] / w + 1) * 0.5f * (far_z - near_z);
    const GLenum type = current->feedback.type;
    feedback_write(x); feedback_write(y);
    if (type == GL_2D) return;
    feedback_write(z);
    if (type == GL_3D) return;
    if (type == GL_4D_COLOR_TEXTURE) feedback_write(w);
    const GLfloat *color = back_face && current->lighting && current->two_sided ?
        vertex.back_color : vertex.color;
    for (unsigned i = 0; i < 4; ++i) feedback_write(color[i]);
    if (type == GL_3D_COLOR_TEXTURE || type == GL_4D_COLOR_TEXTURE)
        for (unsigned i = 0; i < 4; ++i) feedback_write(vertex.uv[i]);
}

bool feedback_point_visible(const Vertex &v)
{
    const auto *p = v.position;
    if (!(p[3] > 0) || p[0] < -p[3] || p[0] > p[3] || p[1] < -p[3] ||
        p[1] > p[3] || p[2] < -p[3] || p[2] > p[3]) return false;
    for (unsigned i = 0; i < user_clip_planes; ++i)
        if (current->clip_plane_enabled[i] && v.user_distance[i] < 0) return false;
    return true;
}

void feedback_emit_point(const Vertex &v)
{
    if (!feedback_point_visible(v)) return;
    feedback_write(static_cast<GLfloat>(GL_POINT_TOKEN));
    feedback_emit_vertex(v);
}

void feedback_emit_line(const Vertex &a, const Vertex &b, bool reset)
{
    BoundaryVertex segment[2] = {{a, true}, {b, true}};
    if (!clip_segment(segment, 2, true, true)) return;
    Vertex first = segment[0].vertex, second = segment[1].vertex;
    if (current->shade == GL_FLAT) {
        std::copy_n(second.color, 4, first.color);
        std::copy_n(second.back_color, 4, first.back_color);
    }
    feedback_write(static_cast<GLfloat>(reset ? GL_LINE_RESET_TOKEN : GL_LINE_TOKEN));
    feedback_emit_vertex(first);
    feedback_emit_vertex(second);
}

void feedback_emit_polygon(const Vertex *vertices, size_t count,
                           const bool *edge_flags = nullptr)
{
    if (count < 3) return;
    if (count > SIZE_MAX - polygon_clip_planes) { set_error(GL_OUT_OF_MEMORY); return; }
    const size_t capacity = count + polygon_clip_planes;
    std::unique_ptr<BoundaryVertex[]> a(new (std::nothrow) BoundaryVertex[capacity]);
    std::unique_ptr<BoundaryVertex[]> b(new (std::nothrow) BoundaryVertex[capacity]);
    if (!a || !b) { set_error(GL_OUT_OF_MEMORY); return; }
    Vertex provoking = vertices[count - 1];
    for (size_t i = 0; i < count; ++i) {
        a[i].vertex = vertices[i];
        a[i].edge = edge_flags ? edge_flags[i] : true;
        if (current->shade == GL_FLAT) {
            std::copy_n(provoking.color, 4, a[i].vertex.color);
            std::copy_n(provoking.back_color, 4, a[i].vertex.back_color);
        }
    }
    BoundaryVertex *in = a.get(), *out = b.get();
    size_t n = count;
    const bool user_clip = std::any_of(std::begin(current->clip_plane_enabled),
        std::end(current->clip_plane_enabled), [](bool enabled) { return enabled; });
    if (!clip_boundary(in, out, n, capacity, user_clip ? 0 : user_clip_planes,
                       far_clip_plane + 1) || n < 3) return;
    const double area = boundary_area(in, n);
    if (!std::isfinite(area) || !area) return;
    const bool front = boundary_front(area);
    if (current->cull && (current->cull_face == GL_FRONT_AND_BACK ||
        (current->cull_face == GL_FRONT && front) ||
        (current->cull_face == GL_BACK && !front))) return;
    const GLenum mode = current->polygon_mode[front ? 0 : 1];
    if (mode == GL_FILL) {
        feedback_write(static_cast<GLfloat>(GL_POLYGON_TOKEN));
        feedback_write(static_cast<GLfloat>(n));
        for (size_t i = 0; i < n; ++i) feedback_emit_vertex(in[i].vertex, !front);
    } else if (mode == GL_POINT) {
        for (size_t i = 0; i < n; ++i) feedback_emit_point(in[i].vertex);
    } else {
        for (size_t i = 0; i < n; ++i)
            if (in[i].edge) feedback_emit_line(in[i].vertex, in[(i + 1) % n].vertex, true);
    }
}

void feedback_process_batch(bool close_loop = false)
{
    if (current->selection.mode != GL_FEEDBACK || !current->vertex_count || current->draw_failed)
        return;
    const auto *v = current->vertices;
    const UINT n = current->vertex_count;
    const auto polygon = [&](std::initializer_list<UINT> indices) {
        std::array<Vertex, 4> vertices{};
        std::array<bool, 4> edges{};
        size_t count = 0;
        for (UINT index : indices) {
            vertices[count] = v[index];
            edges[count] = current->edges[index];
            ++count;
        }
        feedback_emit_polygon(vertices.data(), count, edges.data());
    };
    switch (current->primitive) {
    case GL_POINTS:
        for (UINT i = 0; i < n; ++i) feedback_emit_point(v[i]);
        break;
    case GL_LINES:
        for (UINT i = 0; i + 1 < n; i += 2) feedback_emit_line(v[i], v[i + 1], true);
        break;
    case GL_LINE_STRIP:
    case GL_LINE_LOOP:
        for (UINT i = 0; i + 1 < n; ++i) {
            const bool reset = !current->feedback.line_continuation;
            feedback_emit_line(v[i], v[i + 1], reset);
            current->feedback.line_continuation = true;
        }
        if (close_loop && current->primitive == GL_LINE_LOOP && n > 1) {
            feedback_emit_line(v[n - 1], current->loop_start, false);
            current->feedback.line_continuation = false;
        }
        break;
    case GL_TRIANGLES:
        for (UINT i = 0; i + 2 < n; i += 3) polygon({i, i + 1, i + 2});
        break;
    case GL_TRIANGLE_STRIP:
        for (UINT i = 0; i + 2 < n; ++i) {
            if ((current->strip_parity ^ i) & 1u) polygon({i + 1, i, i + 2});
            else polygon({i, i + 1, i + 2});
        }
        break;
    case GL_TRIANGLE_FAN:
        for (UINT i = 1; i + 1 < n; ++i) polygon({0, i, i + 1});
        break;
    case GL_QUADS:
        for (UINT i = 0; i + 3 < n; i += 4) polygon({i, i + 1, i + 2, i + 3});
        break;
    case GL_QUAD_STRIP:
        for (UINT i = 0; i + 3 < n; i += 2) polygon({i, i + 1, i + 3, i + 2});
        break;
    case GL_POLYGON:
        feedback_emit_polygon(v, n, current->edges);
        break;
    default: break;
    }
}

template <typename Emit>
bool emit_polygon_boundaries(GLenum primitive, GLenum mode, Emit emit)
{
    // Assemble original GL polygons before clipping so triangulation edges never enter the line list.
    const UINT count = current->vertex_count;
    constexpr UINT capacity = 4 + polygon_clip_planes;
    BoundaryVertex first[capacity], second[capacity];
    const bool user_clip = std::any_of(std::begin(current->clip_plane_enabled),
        std::end(current->clip_plane_enabled), [](bool enabled) { return enabled; });
    const UINT group = primitive == GL_QUADS || primitive == GL_QUAD_STRIP ? 4 : 3;
    const UINT step = primitive == GL_QUAD_STRIP ? 2 :
        primitive == GL_TRIANGLE_STRIP || primitive == GL_TRIANGLE_FAN ? 1 : group;
    for (UINT i = 0; i + group <= count; i += step) {
        const bool implicit_edges = primitive == GL_TRIANGLE_STRIP ||
            primitive == GL_TRIANGLE_FAN || primitive == GL_QUAD_STRIP;
        for (UINT j = 0; j < group; ++j) {
            UINT index = i + j;
            if (primitive == GL_TRIANGLE_STRIP && j < 2)
                index = i + (j ^ ((i + current->strip_parity) & 1));
            else if (primitive == GL_TRIANGLE_FAN && j == 0)
                index = 0;
            else if (primitive == GL_QUAD_STRIP && j >= 2)
                index = i + (j ^ 1);
            first[j] = {current->vertices[index], implicit_edges || current->edges[index]};
        }
        auto *in = first;
        auto *out = second;
        size_t size = group;
        if (!clip_boundary(in, out, size, capacity, user_clip ? 0 : user_clip_planes, polygon_clip_planes))
            return false;
        if (size < (mode == GL_LINE ? 2u : 1u))
            continue;
        const double area = boundary_area(in, size);
        if (!std::isfinite(area))
            continue;
        const bool front = boundary_front(area);
        if (current->polygon_mode[!front] != mode ||
            (current->cull && current->cull_face == (front ? GL_FRONT : GL_BACK)))
            continue;
        const UINT provoking = i + group - 1;
        bool first_edge = true;
        for (UINT j = 0; j < size; ++j) {
            if (!in[j].edge)
                continue;
            auto a = in[j].vertex;
            auto b = in[(j + 1) % size].vertex;
            a.line_phase = b.line_phase = first_edge ? 0 : 1;
            first_edge = false;
            emit(a, mode == GL_LINE ? b : a, provoking, front);
        }
    }
    return true;
}

bool screen_aligned_rectangle(const Vertex *corners)
{
    for (unsigned i = 0; i < 4; ++i)
        if (!(corners[i].position[3] > 0))
            return false;

    const auto same_coordinate = [&](unsigned a, unsigned b, unsigned axis) {
        const auto *p = corners[a].position;
        const auto *q = corners[b].position;
        return double(p[axis]) * q[3] == double(q[axis]) * p[3];
    };
    const auto aligned = [&](unsigned horizontal_axis, unsigned vertical_axis) {
        return same_coordinate(0, 1, vertical_axis) && same_coordinate(2, 3, vertical_axis) &&
            same_coordinate(1, 2, horizontal_axis) && same_coordinate(3, 0, horizontal_axis);
    };
    return aligned(0, 1) || aligned(1, 0);
}

struct CoreColorSurface {
    CoreColorAttachment *attachment = nullptr;
    ID3D11RenderTargetView *view = nullptr;
    ID3D11Texture2D *target = nullptr, *staging = nullptr;
};

struct CoreSurface : CoreColorSurface {
    UINT width = 0, height = 0;
    ID3D11DepthStencilView *depth = nullptr;
    std::array<CoreColorSurface, core_color_slots> draw_colors{};
};

GLenum core_framebuffer_status(const CoreFramebuffer &framebuffer);
bool prepare_core_surface(GLuint framebuffer, bool reading, CoreSurface &surface);
bool store_core_color(const CoreColorSurface &surface, UINT width, UINT height);
bool bind_core_output_shader(const CoreFragmentOutputs &outputs);
bool bind_core_integer_texture(CoreProgram &program, bool texture_locked);

bool submit_vertex_pass(DrawKind kind, GLenum mode, GLenum culled_face, bool assembled = false,
                        UINT8 stencil_reference = 0)
{
    const bool stencil_pixels = kind == DrawKind::stencil_pixels;
    const bool bitmap = kind == DrawKind::bitmap || stencil_pixels;
    const UINT vertices = current->vertex_count;
    const GLenum primitive = bitmap ? GL_POINTS : current->primitive == GL_LINE_LOOP ?
        GL_LINE_STRIP : current->primitive;
    const bool flat = current->shade == GL_FLAT;
    const bool user_clip = !bitmap && std::any_of(std::begin(current->clip_plane_enabled),
        std::end(current->clip_plane_enabled), [](bool enabled) { return enabled; });
    const bool polygons = primitive >= GL_TRIANGLES;
    const bool outline = polygons && mode != GL_FILL;
    const auto *source = current->vertices;
    const bool depth_clip = !current->depth_clamp && !bitmap && !outline &&
        std::any_of(source, source + vertices, [](const Vertex &v) {
            const auto *p = v.position;
            return p[2] < -p[3] || p[2] > p[3];
        });
    const bool clipped = user_clip || depth_clip;
    UINT count;
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    switch (primitive) {
    case GL_POINTS:
        topology = D3D11_PRIMITIVE_TOPOLOGY_POINTLIST;
        count = vertices;
        break;
    case GL_LINES:
        topology = D3D11_PRIMITIVE_TOPOLOGY_LINELIST;
        count = vertices / 2 * 2;
        break;
    case GL_LINE_STRIP:
        topology = flat || clipped || current->line_stipple_enabled ? D3D11_PRIMITIVE_TOPOLOGY_LINELIST :
                                    D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP;
        count = vertices < 2 ? 0 : flat || clipped || current->line_stipple_enabled ?
            2 * (vertices - 1) : vertices;
        break;
    case GL_TRIANGLES: count = vertices / 3 * 3; break;
    case GL_QUADS: count = vertices / 4 * 6; break;
    case GL_QUAD_STRIP: count = vertices >= 4 ? (vertices / 2 - 1) * 6 : 0; break;
    default: count = vertices >= 3 ? (vertices - 2) * 3 : 0; break;
    }
    if (assembled)
        count = vertices;
    if (!count)
        return true;
    const double rounded_line_width = std::floor(double(current->line_width) + 0.5);
    const bool wide_line_draw = !bitmap && rounded_line_width > 1.0 &&
        (primitive == GL_LINES || primitive == GL_LINE_STRIP || primitive == GL_LINE_LOOP ||
         (outline && mode == GL_LINE));
    const UINT raster_width = wide_line_draw ? static_cast<UINT>(std::clamp(
        rounded_line_width, 2.0, 4.0)) : 1;
    const UINT segment_bound = outline ? max_vertices :
        primitive == GL_LINES ? count / 2 : std::max<UINT>(1, vertices - 1);
    const UINT expanded_capacity = wide_line_draw ? std::max<UINT>(6, 6 * segment_bound) :
        4 * max_vertices;
    std::unique_ptr<Vertex[]> expanded;
    if (wide_line_draw)
        expanded.reset(new (std::nothrow) Vertex[expanded_capacity]);
    Vertex *const vertex_output = expanded.get();
    if (wide_line_draw && !vertex_output) {
        set_error(GL_OUT_OF_MEMORY);
        return false;
    }
    if (wide_line_draw)
        topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    else if (outline)
        topology = mode == GL_LINE ? D3D11_PRIMITIVE_TOPOLOGY_LINELIST :
                                     D3D11_PRIMITIVE_TOPOLOGY_POINTLIST;
    BackendLock backing(current->backend, current->drawable, current->handle);
    // draw_bitmap owns the outer lock and has already prepared its surface.
    if (!bitmap && !prepare_surface())
        return false;
    const GLuint framebuffer = current->programmable.draw_framebuffer;
    std::optional<ListLock<true>> framebuffer_lock;
    if (framebuffer) framebuffer_lock.emplace(current->list_space->texture_lock);
    CoreSurface surface;
    if (!prepare_core_surface(framebuffer, false, surface)) return false;
    const bool use_viewport = !bitmap && current->viewport_set;
    const INT64 width = use_viewport ? current->viewport_width : surface.width;
    const INT64 height = use_viewport ? current->viewport_height : surface.height;
    const INT64 x = bitmap ? 0 : current->viewport_x;
    const INT64 y = bitmap ? 0 : static_cast<INT64>(surface.height) - current->viewport_y - height;
    if (!width || !height || x + width <= 0 || y + height <= 0 ||
        x >= surface.width || y >= surface.height)
        return true;
    // Preserve the horizontal-edge tie adjustment for screen-aligned
    // rectangles. A viewport shift also moves oblique edges, which should
    // follow the same rasterization as the equivalent explicit quad.
    const bool aligned_rectangle = kind == DrawKind::rectangle && screen_aligned_rectangle(source);
    constexpr FLOAT rectangle_y_bias = 1.0f / (1u << D3D10_SUBPIXEL_FRACTIONAL_BIT_COUNT);
    const FLOAT draw_y = static_cast<FLOAT>(y) + (aligned_rectangle ? rectangle_y_bias : 0);
    const auto [near_z, far_z] = current->depth_range;
    // Bitmap vertices already carry the window depth captured by glRasterPos.
    const bool reverse_depth = !bitmap && near_z > far_z;
    const D3D11_VIEWPORT draw_viewport = {
        static_cast<FLOAT>(x), draw_y,
        static_cast<FLOAT>(width), static_cast<FLOAT>(height),
        bitmap ? 0.0f : static_cast<FLOAT>(std::min(near_z, far_z)),
        bitmap ? 1.0f : static_cast<FLOAT>(std::max(near_z, far_z))
    };
    if (!current->prepare_draw_shaders()) {
        set_error(GL_INVALID_OPERATION);
        return false;
    }

    ID3D11ShaderResourceView *srv = nullptr;
    ID3D11SamplerState *sampler = nullptr;
    GLenum texture_format = GL_RGBA;
    GLenum texture_target = GL_NONE;
    const auto &state = current->programmable;
    const bool shader_texture = current->core && state.program &&
        state.programs.at(state.program).texture_expression.interpolated;
    const HRESULT texture_hr = bitmap || (framebuffer && !shader_texture) ? S_OK :
        current->acquire_texture(&srv, &sampler, texture_format, texture_target, shader_texture, framebuffer != 0);
    if (FAILED(texture_hr)) {
        SetLastError(static_cast<DWORD>(texture_hr));
        set_error(texture_hr == E_OUTOFMEMORY ? GL_OUT_OF_MEMORY : GL_INVALID_OPERATION);
        return false;
    }

    ID3D11RasterizerState *raster = nullptr;
    const HRESULT raster_hr = current->acquire_raster(&raster,
        polygons ? culled_face : GL_NONE, polygons && !outline);
    if (FAILED(raster_hr)) {
        SetLastError(static_cast<DWORD>(raster_hr));
        set_error(GL_INVALID_OPERATION);
        return false;
    }

    auto *dc = current->drawable->immediate;
    TextureMode texture_mode = TextureMode::none;
    if (srv && shader_texture) texture_mode = TextureMode::replace_rgba;
    else if (srv && !bitmap) {
        switch (current->texture_env) {
        case GL_DECAL: texture_mode = TextureMode::decal; break;
        case GL_REPLACE:
            texture_mode = texture_format == GL_ALPHA ? TextureMode::replace_alpha :
                (texture_format == GL_RGB || texture_format == GL_LUMINANCE) ? TextureMode::replace_rgb : TextureMode::replace_rgba;
            break;
        case GL_BLEND:
            texture_mode = texture_format == GL_ALPHA ? TextureMode::modulate :
                texture_format == GL_INTENSITY ? TextureMode::blend_intensity :
                (texture_format == GL_RGB || texture_format == GL_LUMINANCE) ? TextureMode::blend_rgb : TextureMode::blend_rgba;
            break;
        default: texture_mode = TextureMode::modulate; break;
        }
    }
    const bool two_sided = polygons && !outline && current->lighting && current->two_sided;
    const auto &alpha = current->alpha_test;
    const bool polygon_stippled = polygons && !outline && !bitmap && current->stipple_enabled;
    const bool line_stippled = !bitmap && current->line_stipple_enabled &&
        ((outline && mode == GL_LINE) || (!polygons && primitive != GL_POINTS));
    const bool stippled = polygon_stippled || line_stippled;
    const unsigned stipple_kind = line_stippled ? 2 : polygon_stippled ? 1 : 0;
    const bool logic_fallback = !framebuffer && !stencil_pixels && current->color_logic_op && current->draw_buffer != GL_NONE &&
        current->color_write_mask && !(current->framebuffer_srgb && srgb_capable(current->pixel_format)) &&
        !current->drawable->native_logic_op_supported();
    const bool texture_1d = texture_target == GL_TEXTURE_1D;
    const auto &selected_texture = texture_target == GL_NONE ? current->texture(GL_TEXTURE_2D) : current->texture(texture_target);
    const auto *sampler_object = shader_texture && state.sampler ? &state.samplers.at(state.sampler) : nullptr;
    const GLenum min_filter = sampler_object ? sampler_object->min_filter : selected_texture.min_filter;
    const GLenum mag_filter = sampler_object ? sampler_object->mag_filter : selected_texture.mag_filter;
    const bool clamp_s = srv && (sampler_object ? sampler_object->wrap_s : selected_texture.wrap_s) == GL_CLAMP;
    const bool clamp_t = srv && !texture_1d &&
        (sampler_object ? sampler_object->wrap_t : selected_texture.wrap_t) == GL_CLAMP;
    const unsigned sample_min_linear = !srv ? 0u :
        (min_filter == GL_LINEAR || min_filter == GL_LINEAR_MIPMAP_NEAREST || min_filter == GL_LINEAR_MIPMAP_LINEAR) ? 1u :
        (min_filter == GL_NEAREST_MIPMAP_NEAREST || min_filter == GL_NEAREST_MIPMAP_LINEAR) ? 2u : 0u;
    const bool sample_mag_linear = srv && mag_filter == GL_LINEAR;
    const bool alpha_enabled = alpha.enabled && !stencil_pixels;
    const bool fog_enabled = current->fog_enabled && !stencil_pixels;
    auto &shader = current->drawable->pixel_shaders[stipple_kind][alpha_enabled][two_sided][fog_enabled][logic_fallback][texture_1d][clamp_s][clamp_t][sample_min_linear][sample_mag_linear][static_cast<unsigned>(texture_mode)];
    if (!shader && !current->initialize_draw(&shader, texture_mode, two_sided, fog_enabled, alpha_enabled, polygon_stippled, line_stippled, texture_1d, clamp_s, clamp_t, sample_min_linear, sample_mag_linear, logic_fallback)) {
        set_error(GL_INVALID_OPERATION);
        return false;
    }
    if (logic_fallback) {
        const HRESULT snapshot_hr = current->drawable->acquire_logic_snapshot();
        if (FAILED(snapshot_hr)) {
            SetLastError(static_cast<DWORD>(snapshot_hr));
            set_error(snapshot_hr == E_OUTOFMEMORY ? GL_OUT_OF_MEMORY : GL_INVALID_OPERATION);
            return false;
        }
        if (!current->drawable->logic_buffer) {
            D3D11_BUFFER_DESC desc = {};
            desc.ByteWidth = sizeof(LogicConstants);
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            const HRESULT buffer_hr = current->drawable->device->CreateBuffer(&desc, nullptr,
                &current->drawable->logic_buffer);
            if (FAILED(buffer_hr)) {
                SetLastError(static_cast<DWORD>(buffer_hr));
                set_error(buffer_hr == E_OUTOFMEMORY ? GL_OUT_OF_MEMORY : GL_INVALID_OPERATION);
                return false;
            }
        }
    }
    const bool fragment_constants_needed = srv || fog_enabled || alpha_enabled || stippled ||
        texture_mode == TextureMode::blend_rgb || texture_mode == TextureMode::blend_rgba ||
        texture_mode == TextureMode::blend_intensity;
    if (fragment_constants_needed) {
        if (!current->drawable->fragment_buffer) {
            D3D11_BUFFER_DESC desc = {};
            desc.ByteWidth = sizeof(FragmentConstants);
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            const HRESULT result = current->drawable->device->CreateBuffer(&desc, nullptr, &current->drawable->fragment_buffer);
            if (FAILED(result)) {
                SetLastError(static_cast<DWORD>(result));
                set_error(GL_INVALID_OPERATION);
                return false;
            }
        }
        const auto &fog = current->fog;
        // Match Mesa's finite linear coefficients when the start and end coincide.
        const GLfloat scale = fog.start == fog.end ? 1.0f : -1.0f / (fog.end - fog.start);
        FragmentConstants constants = {};
        constants.linear_scale = scale;
        constants.linear_offset = -fog.end * scale;
        constants.density = fog.density;
        constants.mode = fog.mode;
        constants.explicit_coord = fog.source == GL_FOG_COORDINATE_EXT ? 1.0f : 0.0f;
        constants.alpha_func = static_cast<GLfloat>(alpha.func - GL_NEVER);
        constants.alpha_ref = alpha.ref;
        constants.drawable_height = surface.height;
        if (polygons && current->stipple_enabled)
            std::copy(current->stipple.begin(), current->stipple.end(), constants.stipple_rows);
        // Line stipple mask fields occupy the tail after the polygon pattern and env color.
        constants.line_pattern = current->line_stipple_pattern;
        constants.line_factor = current->line_stipple_factor;
        constants.line_enabled = line_stippled;
        constants.texture_format = texture_format;
        memcpy(constants.color, fog.color, sizeof(constants.color));
        memcpy(constants.env_color, current->texture_env_color, sizeof(constants.env_color));
        dc->UpdateSubresource(current->drawable->fragment_buffer, 0, nullptr, &constants, 0, 0);
    }
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (!wide_line_draw) {
        const HRESULT map_hr = dc->Map(current->drawable->vertex_buffer, 0,
            D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(map_hr)) {
            SetLastError(static_cast<DWORD>(map_hr));
            set_error(GL_INVALID_OPERATION);
            return false;
        }
    }
    auto *const first_vertex = wide_line_draw ? vertex_output :
        static_cast<Vertex *>(mapped.pData);
    auto *target = first_vertex;
    const auto write = [&](const Vertex &vertex, UINT provoking) {
        *target = vertex;
        if (flat) {
            memcpy(target->color, source[provoking].color, sizeof(target->color));
            memcpy(target->back_color, source[provoking].back_color, sizeof(target->back_color));
        }
        ++target;
    };
    bool clip_ok = true;
    const auto expand_line = [&](const Vertex &a, const Vertex &b, UINT provoking) {
        const double ax = double(a.position[0]) / a.position[3];
        const double ay = double(a.position[1]) / a.position[3];
        const double bx = double(b.position[0]) / b.position[3];
        const double by = double(b.position[1]) / b.position[3];
        const double dx = (bx - ax) * double(width) * 0.5;
        const double dy = (by - ay) * double(height) * 0.5;
        const double length = std::hypot(dx, dy);
        if (!(length > 0) || !std::isfinite(length))
            return;
        const double half = double(raster_width) * 0.5;
        // Aliased GL lines replicate fragments along the minor axis, rather
        // than using the perpendicular rectangle required for smooth lines.
        const double ox = std::abs(dx) < std::abs(dy) ? half * 2.0 / double(width) : 0.0;
        const double oy = std::abs(dx) >= std::abs(dy) ? half * 2.0 / double(height) : 0.0;
        if (static_cast<UINT>(target - first_vertex) + 6 > expanded_capacity) {
            clip_ok = false;
            set_error(GL_OUT_OF_MEMORY);
            return;
        }
        Vertex quad[4] = {a, a, b, b};
        quad[0].position[0] -= static_cast<GLfloat>(ox * a.position[3]);
        quad[0].position[1] -= static_cast<GLfloat>(oy * a.position[3]);
        quad[1].position[0] += static_cast<GLfloat>(ox * a.position[3]);
        quad[1].position[1] += static_cast<GLfloat>(oy * a.position[3]);
        quad[2].position[0] -= static_cast<GLfloat>(ox * b.position[3]);
        quad[2].position[1] -= static_cast<GLfloat>(oy * b.position[3]);
        quad[3].position[0] += static_cast<GLfloat>(ox * b.position[3]);
        quad[3].position[1] += static_cast<GLfloat>(oy * b.position[3]);
        write(quad[0], provoking); write(quad[1], provoking); write(quad[2], provoking);
        write(quad[2], provoking); write(quad[1], provoking); write(quad[3], provoking);
    };
    const auto emit_line = [&](Vertex a, Vertex b, UINT provoking, bool front = true) {
        if (!front && current->lighting && current->two_sided) {
            std::copy_n(a.back_color, 4, a.color);
            std::copy_n(b.back_color, 4, b.color);
        }
        {
            // Clip the original center segment before expansion, including X/Y.
            // Clipping the expanded triangles alone can resurrect a fully
            // rejected line just outside a clip plane.
            BoundaryVertex segment[2] = {{a, true}, {b, true}};
            if (!clip_segment(segment, 2, user_clip, true, true))
                return;
            a = segment[0].vertex;
            b = segment[1].vertex;
        }
        if (outline && line_stippled) {
            uint64_t phase = current->line_counter;
        if (!a.line_phase) phase = 0;
        const double ax = (double(a.position[0]) / a.position[3] + 1) * width * .5 + x;
        const double ay = (double(a.position[1]) / a.position[3] + 1) * height * .5 + current->viewport_y;
        const double bx = (double(b.position[0]) / b.position[3] + 1) * width * .5 + x;
        const double by = (double(b.position[1]) / b.position[3] + 1) * height * .5 + current->viewport_y;
        const double dx = bx - ax, dy = by - ay;
        for (auto *v : {&a, &b}) {
            v->line_origin[0] = static_cast<GLfloat>(ax);
            v->line_origin[1] = static_cast<GLfloat>(ay);
            v->line_direction[0] = std::abs(dx) >= std::abs(dy) ? (dx < 0 ? -1.f : 1.f) : 0.f;
            v->line_direction[1] = std::abs(dy) > std::abs(dx) ? (dy < 0 ? -1.f : 1.f) : 0.f;
            v->line_phase = static_cast<unsigned>(phase);
        }
        phase += static_cast<uint64_t>(std::floor(std::max(std::abs(dx), std::abs(dy)) + .5));
            current->line_counter = static_cast<unsigned>(phase);
        }
        expand_line(a, b, provoking);
    };
    // Classify and interpolate in the original OpenGL clip volume so an
    // outside endpoint cannot round onto a D3D plane before clipping.
    const UINT vertices_per_primitive = polygons ? 3 : primitive == GL_POINTS ? 1 : 2;
    constexpr UINT clip_capacity = 3 + polygon_clip_planes;
    BoundaryVertex input[clip_capacity], output[clip_capacity];
    UINT num_pending = 0;
    const auto emit = [&](UINT index, UINT provoking) {
        const bool stippled_line = current->line_stipple_enabled && !polygons && primitive != GL_POINTS;
        if (!clipped && !stippled_line && !wide_line_draw) {
            write(source[index], provoking);
            return;
        }
        if (!clip_ok)
            return;
        input[num_pending++] = {source[index], true};
        if (num_pending != vertices_per_primitive)
            return;
        num_pending = 0;
        if (vertices_per_primitive < 3) {
            Vertex original[2] = {input[0].vertex, input[vertices_per_primitive - 1].vertex};
            const auto window = [&](const Vertex &v, unsigned axis) {
                const double ndc = double(v.position[axis]) / v.position[3];
                return (ndc + 1.0) * (axis == 0 ? width : height) * 0.5 + (axis == 0 ? x : current->viewport_y);
            };
            const double original_ax = window(original[0], 0), original_ay = window(original[0], 1);
            const double original_bx = window(original[1], 0), original_by = window(original[1], 1);
            const double original_dx = original_bx - original_ax, original_dy = original_by - original_ay;
            const double original_major = std::max(std::abs(original_dx), std::abs(original_dy));
            const unsigned phase = current->primitive == GL_LINES ? 0 : current->line_counter;
            if (!clip_segment(input, vertices_per_primitive, user_clip, depth_clip || wide_line_draw, wide_line_draw))
                return;
            if (vertices_per_primitive == 2 && current->line_stipple_enabled &&
                (primitive == GL_LINES || primitive == GL_LINE_STRIP || primitive == GL_LINE_LOOP)) {
                auto &a = input[0].vertex;
                auto &b = input[1].vertex;
                const double ax = window(a, 0), ay = window(a, 1);
                const bool was_clipped = ax != original_ax || ay != original_ay ||
                    window(b, 0) != original_bx || window(b, 1) != original_by;
                // GL 1.1 leaves the starting counter indeterminate for a clipped
                // segment; do not advance it by an invented clipped-prefix length.
                // For un-clipped segments use a conservative major-axis fragment
                // count, rounded to the nearest pixel-column/row count.
                const unsigned segment_phase = was_clipped ? 0 : phase;
                for (auto *v : {&a, &b}) {
                    v->line_origin[0] = static_cast<GLfloat>(ax);
                    v->line_origin[1] = static_cast<GLfloat>(ay);
                    // Stipple advances once per major-axis fragment. A dot
                    // product with both normalized components would advance
                    // twice as fast on a 45-degree line.
                    v->line_direction[0] = static_cast<GLfloat>(std::abs(original_dx) >= std::abs(original_dy) ? (original_dx < 0 ? -1 : 1) : 0);
                    v->line_direction[1] = static_cast<GLfloat>(std::abs(original_dy) > std::abs(original_dx) ? (original_dy < 0 ? -1 : 1) : 0);
                    v->line_phase = segment_phase;
                }
                if (current->primitive != GL_LINES && !was_clipped)
                    current->line_counter += static_cast<unsigned>(std::floor(original_major + 0.5));
            }
            if (wide_line_draw)
                expand_line(input[0].vertex, input[1].vertex, provoking);
            else
                for (UINT i = 0; i < vertices_per_primitive; ++i)
                    write(input[i].vertex, provoking);
            return;
        }

        auto *in = input;
        auto *out = output;
        size_t size = 3;
        clip_ok = (!user_clip || clip_boundary(in, out, size, clip_capacity, 0, user_clip_planes)) &&
            (!depth_clip || clip_boundary(in, out, size, clip_capacity, near_clip_plane, far_clip_plane + 1));
        if (!clip_ok)
            return;
        for (size_t i = 2; i < size; ++i) {
            write(in[0].vertex, provoking);
            write(in[i - 1].vertex, provoking);
            write(in[i].vertex, provoking);
        }
    };
    bool emitted = true;
    if (assembled) {
        if (wide_line_draw) {
            for (UINT i = 0; i + 1 < count; i += 2)
                emit_line(source[i], source[i + 1], i + 1);
            count = static_cast<UINT>(target - first_vertex);
        } else {
            memcpy(target, source, count * sizeof(Vertex));
        }
    } else if (outline) {
        emitted = emit_polygon_boundaries(primitive, mode, [&](const Vertex &vertex,
                                                               const Vertex &next,
                                                               UINT provoking, bool front) {
            if (mode != GL_LINE || !wide_line_draw) {
                write(vertex, provoking);
                if (mode == GL_LINE)
                    write(next, provoking);
                if (!front && current->lighting && current->two_sided)
                    std::copy_n((target - 1)->back_color, 4, (target - 1)->color);
                return;
            }
            emit_line(vertex, next, provoking, front);
        });
    } else if (wide_line_draw && primitive < GL_TRIANGLES) {
        const UINT step = primitive == GL_LINES ? 2 : 1;
        const UINT segment_count = primitive == GL_LINES ? count / 2 : vertices - 1;
        for (UINT i = 0; i < segment_count; ++i) {
            const UINT first = i * step, last = first + 1;
            emit(first, last);
            emit(last, last);
        }
    } else if ((flat || clipped || current->line_stipple_enabled) && topology == D3D11_PRIMITIVE_TOPOLOGY_LINELIST) {
        const UINT step = primitive == GL_LINES ? 2 : 1;
        for (UINT i = 0; i < count / 2; ++i) {
            const UINT first = i * step, last = first + 1;
            emit(first, last);
            emit(last, last);
        }
    } else if ((flat || clipped) && primitive == GL_TRIANGLES) {
        for (UINT i = 0; i < count; ++i)
            emit(i, i / 3 * 3 + 2);
    } else if (clipped && primitive == GL_POINTS) {
        for (UINT i = 0; i < count; ++i)
            emit(i, i);
    } else if (topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST ||
               primitive == GL_TRIANGLES) {
        memcpy(target, source, count * sizeof(Vertex));
    } else if (primitive == GL_QUADS || primitive == GL_QUAD_STRIP) {
        const bool strip = primitive == GL_QUAD_STRIP;
        const UINT step = strip ? 2 : 4;
        const UINT third = strip ? 3 : 2;
        const UINT fourth = strip ? 2 : 3;
        for (UINT first = 0; first + 3 < vertices; first += step) {
            // Both triangles of the GL quad use the fourth submitted vertex.
            const UINT last = first + 3;
            emit(first, last);
            emit(first + 1, last);
            emit(first + third, last);
            emit(first, last);
            emit(first + third, last);
            emit(first + fourth, last);
        }
    } else {
        for (UINT i = 0; i < vertices - 2; ++i) {
            const UINT provoking = primitive == GL_POLYGON ? 0 : i + 2;
            if (primitive == GL_TRIANGLE_STRIP) {
                const UINT parity = (i + current->strip_parity) & 1;
                emit(i + parity, provoking);
                emit(i + 1 - parity, provoking);
            } else {
                emit(0, provoking);
                emit(i + 1, provoking);
            }
            emit(i + 2, provoking);
        }
    }
    if (!assembled && (clipped || outline || wide_line_draw ||
                       (current->line_stipple_enabled && !polygons && primitive != GL_POINTS)))
        count = static_cast<UINT>(target - first_vertex);
    if (emitted && clip_ok && outline && line_stippled && !wide_line_draw) {
        // Reset once per polygon, preserve progress across its emitted edges
        // and across an assembled GL_POLYGON batch boundary.
        uint64_t phase = current->line_counter;
        for (UINT i = 0; i + 1 < count; i += 2) {
            auto &a = first_vertex[i];
            auto &b = first_vertex[i + 1];
            if (!a.line_phase) phase = 0;
            const double ax = (double(a.position[0]) / a.position[3] + 1) * width * .5 + x;
            const double ay = (double(a.position[1]) / a.position[3] + 1) * height * .5 + current->viewport_y;
            const double bx = (double(b.position[0]) / b.position[3] + 1) * width * .5 + x;
            const double by = (double(b.position[1]) / b.position[3] + 1) * height * .5 + current->viewport_y;
            const double dx = bx - ax, dy = by - ay;
            for (auto *v : {&a, &b}) {
                v->line_origin[0] = static_cast<GLfloat>(ax);
                v->line_origin[1] = static_cast<GLfloat>(ay);
                v->line_direction[0] = std::abs(dx) >= std::abs(dy) ? (dx < 0 ? -1.f : 1.f) : 0.f;
                v->line_direction[1] = std::abs(dy) > std::abs(dx) ? (dy < 0 ? -1.f : 1.f) : 0.f;
                v->line_phase = static_cast<unsigned>(phase);
            }
            phase += static_cast<uint64_t>(std::floor(std::max(std::abs(dx), std::abs(dy)) + .5));
        }
        current->line_counter = static_cast<unsigned>(phase);
    }
    if (emitted && clip_ok && !bitmap && primitive == GL_POINTS && !outline) {
        // D3D11 point primitives are always one pixel. Expand each GL point
        // in homogeneous clip space so its square remains constant-sized in
        // window coordinates and keeps the center's depth and varyings.
        UINT point_count = 0;
        for (UINT i = 0; i < count; ++i) {
            const Vertex &point = first_vertex[i];
            const auto *p = point.position;
            bool inside = p[3] > 0 && p[0] >= -p[3] && p[0] <= p[3] &&
                p[1] >= -p[3] && p[1] <= p[3] && p[2] >= -p[3] && p[2] <= p[3];
            for (unsigned plane = 0; inside && plane < user_clip_planes; ++plane)
                if (current->clip_plane_enabled[plane])
                    inside = point.user_distance[plane] >= 0;
            if (inside)
                first_vertex[point_count++] = point;
        }
        const FLOAT raster_width = aliased_point_width(current->point_size);
        const FLOAT half_width = aliased_point_clip_half_extent(raster_width, static_cast<GLsizei>(width));
        const FLOAT half_height = aliased_point_clip_half_extent(raster_width, static_cast<GLsizei>(height));
        for (UINT i = point_count; i-- > 0;) {
            Vertex center = first_vertex[i];
            const FLOAT w = center.position[3];
            const FLOAT window_x = static_cast<FLOAT>(x) +
                (center.position[0] / w + 1.0f) * static_cast<FLOAT>(width) * 0.5f;
            const FLOAT window_y = static_cast<FLOAT>(current->viewport_y) +
                (center.position[1] / w + 1.0f) * static_cast<FLOAT>(height) * 0.5f;
            const FLOAT aligned_x = aliased_point_center(window_x, raster_width);
            const FLOAT aligned_y = aliased_point_center(window_y, raster_width);
            center.position[0] += (aligned_x - window_x) * 2.0f /
                static_cast<FLOAT>(width) * w;
            center.position[1] += (aligned_y - window_y) * 2.0f /
                static_cast<FLOAT>(height) * w;
            const FLOAT dx = half_width * w;
            const FLOAT dy = half_height * w;
            const FLOAT offsets[6][2] = {{-dx,-dy},{-dx,dy},{dx,dy},
                                           {-dx,-dy},{dx,dy},{dx,-dy}};
            for (UINT corner = 0; corner < 6; ++corner) {
                Vertex expanded = center;
                expanded.position[0] += offsets[corner][0];
                expanded.position[1] += offsets[corner][1];
                first_vertex[i * 6 + corner] = expanded;
            }
        }
        count = point_count * 6;
        topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    }
    if (emitted && clip_ok && !bitmap) {
        // Map the surviving GL clip Z directly to the D3D clip volume.
        // Evaluate the sum in double before rounding to the vertex format.
        for (UINT i = 0; i < count; ++i) {
            auto &position = first_vertex[i].position;
            const double z = reverse_depth ? -double(position[2]) : double(position[2]);
            position[2] = static_cast<GLfloat>((double(position[3]) + z) * 0.5);
        }
    }
    ID3D11Buffer *draw_buffer = current->drawable->vertex_buffer;
    std::unique_ptr<ID3D11Buffer, void (*)(ID3D11Buffer *)> owned_draw_buffer(
        nullptr, [](ID3D11Buffer *buffer) { if (buffer) buffer->Release(); });
    if (wide_line_draw) {
        D3D11_BUFFER_DESC desc = {};
        desc.ByteWidth = std::max<UINT>(sizeof(Vertex) * 6, count * sizeof(Vertex));
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        const HRESULT create_hr = current->drawable->device->CreateBuffer(&desc, nullptr, &draw_buffer);
        if (FAILED(create_hr)) {
            set_error(GL_OUT_OF_MEMORY);
            return false;
        }
        owned_draw_buffer.reset(draw_buffer);
        D3D11_MAPPED_SUBRESOURCE line_mapped = {};
        const HRESULT map_hr = dc->Map(draw_buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &line_mapped);
        if (FAILED(map_hr)) {
            set_error(GL_INVALID_OPERATION);
            return false;
        }
        memcpy(line_mapped.pData, first_vertex, count * sizeof(Vertex));
        dc->Unmap(draw_buffer, 0);
    } else {
        dc->Unmap(current->drawable->vertex_buffer, 0);
    }
    if (!emitted || !clip_ok)
        return false;
    if (!count)
        return true;

    const UINT stride = sizeof(Vertex), offset = 0;
    dc->IASetInputLayout(current->drawable->layout);
    dc->IASetPrimitiveTopology(topology);
    dc->IASetVertexBuffers(0, 1, &draw_buffer, &stride, &offset);
    dc->VSSetShader(current->drawable->vs, nullptr, 0);
    dc->PSSetShader(shader, nullptr, 0);
    ID3D11Buffer *fragment_buffer = fragment_constants_needed ? current->drawable->fragment_buffer : nullptr;
    dc->PSSetConstantBuffers(0, 1, &fragment_buffer);
    dc->PSSetShaderResources(0, 1, &srv);
    dc->PSSetSamplers(0, 1, &sampler);
    dc->RSSetState(raster);
    dc->RSSetViewports(1, &draw_viewport);
    if (current->scissor.enabled) {
        const auto rect = current->surface_scissor(surface.width, surface.height);
        dc->RSSetScissorRects(1, &rect);
    }
    const bool custom_blend = !stencil_pixels &&
        (current->blend || current->color_logic_op || current->color_write_mask != D3D11_COLOR_WRITE_ENABLE_ALL);
    if (custom_blend) {
        const HRESULT hr = current->acquire_blend_state();
        if (FAILED(hr)) {
            SetLastError(static_cast<DWORD>(hr));
            set_error(GL_INVALID_OPERATION);
            return false;
        }
    }
    dc->OMSetBlendState(custom_blend ? current->drawable->blend_state : nullptr, nullptr, UINT_MAX);
    if (stencil_pixels) {
        if (!current->drawable->depth_view || !current->has_stencil()) {
            set_error(GL_INVALID_OPERATION);
            return false;
        }
        const UINT8 write_mask = static_cast<UINT8>(current->stencil.write_mask);
        if (current->drawable->stencil_write_state &&
            current->drawable->stencil_write_state_mask != write_mask)
            current->drawable->discard_stencil_write();
        if (!current->drawable->stencil_write_state) {
            D3D11_DEPTH_STENCIL_DESC desc = {};
            desc.DepthEnable = FALSE;
            desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
            desc.DepthFunc = D3D11_COMPARISON_ALWAYS;
            desc.StencilEnable = TRUE;
            desc.StencilReadMask = 0xff;
            desc.StencilWriteMask = write_mask;
            desc.FrontFace = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP,
                              D3D11_STENCIL_OP_REPLACE, D3D11_COMPARISON_ALWAYS};
            desc.BackFace = desc.FrontFace;
            const HRESULT hr = current->drawable->device->CreateDepthStencilState(
                &desc, &current->drawable->stencil_write_state);
            if (FAILED(hr)) {
                SetLastError(static_cast<DWORD>(hr));
                set_error(GL_INVALID_OPERATION);
                return false;
            }
            current->drawable->stencil_write_state_mask = write_mask;
        }
        // GL_STENCIL_INDEX DrawPixels bypasses alpha, stencil/depth tests,
        // blending and color writes; only scissor and StencilMask apply.
        dc->OMSetDepthStencilState(current->drawable->stencil_write_state, stencil_reference);
        dc->OMSetRenderTargets(0, nullptr, current->drawable->depth_view);
        dc->Draw(count, 0);
        return true;
    }
    auto *view = surface.view;
    std::array<ID3D11RenderTargetView *, core_color_slots> render_views{};
    UINT render_count = view ? 1 : 0;
    render_views[0] = view;
    if (framebuffer) {
        for (unsigned i = 0; i < core_color_slots; ++i) {
            render_views[i] = surface.draw_colors[i].view;
            if (render_views[i]) render_count = i + 1;
        }
    }
    const bool stencil_active = current->stencil.enabled && current->has_stencil();
    auto *depth_view = (current->depth_test || stencil_active) ? surface.depth : nullptr;
    if (depth_view) {
        const HRESULT hr = current->acquire_depth_state();
        if (FAILED(hr)) {
            SetLastError(static_cast<DWORD>(hr));
            set_error(GL_INVALID_OPERATION);
            return false;
        }
        dc->OMSetDepthStencilState(current->drawable->depth_state, current->stencil.ref);
    } else if (current->has_depth()) {
        dc->OMSetDepthStencilState(nullptr, 0);
    }
    dc->OMSetRenderTargets(render_count, render_views.data(), depth_view);
    ID3D11Buffer *logic_buffer = logic_fallback ? current->drawable->logic_buffer : nullptr;
    dc->PSSetConstantBuffers(1, 1, &logic_buffer);
    if (current->core && current->programmable.program) {
        auto &program = current->programmable.programs.at(current->programmable.program);
        if (program.outputs.mask && !bind_core_output_shader(program.outputs)) return false;
        const auto &sample = program.texture_expression;
        if (sample.integer_type && sample.mode != CoreSampleMode::size &&
            !bind_core_integer_texture(program, framebuffer != 0)) return false;
    }
    if (logic_fallback) {
        const LogicConstants constants = {logic_operation_index(current->logic_op), {0, 0, 0}};
        dc->UpdateSubresource(current->drawable->logic_buffer, 0, nullptr, &constants, 0, 0);
        ID3D11ShaderResourceView *previous_view = current->drawable->logic_snapshot_view;
        ID3D11ShaderResourceView *null_view = nullptr;
        dc->PSSetShaderResources(1, 1, &null_view);
        // Select the smallest independent raster unit. GL_LINE_STRIP is emitted
        // as ordered half-open segments so the shared endpoint has one owner.
        UINT group = 0, step = 0;
        D3D11_PRIMITIVE_TOPOLOGY fallback_topology = topology;
        if (kind == DrawKind::rectangle || (primitive == GL_POLYGON && mode == GL_FILL)) {
            group = step = count;
        } else if (wide_line_draw || (primitive == GL_POINTS && count > vertices)) {
            group = step = 6;
        } else {
            switch (topology) {
            case D3D11_PRIMITIVE_TOPOLOGY_POINTLIST: group = step = 1; break;
            case D3D11_PRIMITIVE_TOPOLOGY_LINELIST: group = step = 2; break;
            case D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP:
                group = 2; step = 1; fallback_topology = D3D11_PRIMITIVE_TOPOLOGY_LINELIST; break;
            case D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST: group = step = 3; break;
            default:
                set_error(GL_INVALID_OPERATION);
                return false;
            }
        }
        if (!group || !step || count < group ||
            (fallback_topology != D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP && count % step)) {
            set_error(GL_INVALID_OPERATION);
            return false;
        }
        dc->IASetPrimitiveTopology(fallback_topology);
        ID3D11ShaderResourceView *previous = previous_view;
        dc->PSSetShaderResources(1, 1, &previous);
        for (UINT first = 0; first + group <= count; first += step) {
            // Immediate-context ordering guarantees the preceding draw's color
            // and depth/stencil writes complete before this destination snapshot.
            dc->PSSetShaderResources(1, 1, &null_view);
            dc->OMSetRenderTargets(0, nullptr, nullptr);
            dc->CopyResource(current->drawable->logic_snapshot, current->drawable->target);
            dc->OMSetRenderTargets(render_count, render_views.data(), depth_view);
            dc->PSSetShaderResources(1, 1, &previous);
            dc->Draw(group, first);
        }
        dc->PSSetShaderResources(1, 1, &null_view);
    } else {
        dc->Draw(count, 0);
    }
    if (current->color_write_mask) {
        if (framebuffer) {
            for (const auto &color : surface.draw_colors)
                if (color.attachment && !store_core_color(color, surface.width, surface.height)) return false;
        } else if (view) current->drawable->has_pixels = true;
    }
    return true;
}

bool submit_polygon(const BoundaryVertex *polygon, size_t count)
{
    if (count < 3)
        return true;

    constexpr size_t max_capacity = SIZE_MAX / sizeof(BoundaryVertex) / 2;
    if (count > max_capacity - polygon_clip_planes) {
        set_error(GL_OUT_OF_MEMORY);
        return false;
    }
    const size_t capacity = count + polygon_clip_planes;
    std::unique_ptr<BoundaryVertex[]> scratch(new (std::nothrow) BoundaryVertex[2 * capacity]);
    if (!scratch) {
        set_error(GL_OUT_OF_MEMORY);
        return false;
    }
    auto *in = scratch.get();
    auto *out = in + capacity;
    std::copy_n(polygon, count, in);
    size_t size = count;
    const bool clipped = std::any_of(std::begin(current->clip_plane_enabled),
        std::end(current->clip_plane_enabled), [](bool enabled) { return enabled; });
    if (!clip_boundary(in, out, size, capacity, clipped ? 0 : user_clip_planes, polygon_clip_planes))
        return false;
    const double area = boundary_area(in, size);
    if (!size || !std::isfinite(area))
        return true;
    const bool front = boundary_front(area);
    const GLenum face = front ? GL_FRONT : GL_BACK;
    if (current->cull && (current->cull_face == face || current->cull_face == GL_FRONT_AND_BACK))
        return true;
    const GLenum mode = current->polygon_mode[!front];
    if (mode == GL_FILL) {
        if (!area)
            return true;
        // Continue the original fill fan at the previous rim vertex. Its
        // anchor retains the provoking attributes and user clip distance.
        constexpr UINT limit = max_vertices / 3 + 2;
        current->vertices[0] = polygon[0].vertex;
        for (size_t first = 1; first + 1 < count;) {
            const UINT rim = static_cast<UINT>(std::min(count - first, size_t(limit - 1)));
            for (UINT i = 0; i < rim; ++i) {
                current->vertices[i + 1] = polygon[first + i].vertex;
            }
            current->vertex_count = rim + 1;
            if (!submit_vertex_pass(DrawKind::primitive, GL_FILL, GL_NONE))
                return false;
            first += rim - 1;
        }
        return true;
    }

    const UINT step = mode == GL_LINE ? 2 : 1;
    if (size < step)
        return true;
    const auto write = [&](const Vertex &vertex) {
        auto &target = current->vertices[current->vertex_count++];
        target = vertex;
        const auto &color = current->shade == GL_FLAT ? polygon[0].vertex : vertex;
        const auto *selected = !front && current->lighting && current->two_sided ?
            color.back_color : color.color;
        std::copy_n(selected, 4, target.color);
    };
    bool first_edge = true;
    for (size_t i = 0; i < size; ++i) {
        if (!in[i].edge)
            continue;
        if (current->vertex_count + step > max_vertices) {
            if (!submit_vertex_pass(DrawKind::primitive, mode, GL_NONE, true))
                return false;
            current->vertex_count = 0;
        }
        auto a = in[i].vertex;
        auto b = in[(i + 1) % size].vertex;
        a.line_phase = b.line_phase = first_edge ? 0 : 1;
        first_edge = false;
        write(a);
        if (mode == GL_LINE)
            write(b);
    }
    return !current->vertex_count || submit_vertex_pass(DrawKind::primitive, mode, GL_NONE, true);
}

bool submit_vertex_batch(DrawKind kind)
{
    if (current->selection.mode == GL_FEEDBACK) {
        feedback_process_batch();
        return true;
    }
    if (kind == DrawKind::primitive && current->selection.mode == GL_SELECT) {
        if (!(current->primitive >= GL_TRIANGLES && current->cull && current->cull_face == GL_FRONT_AND_BACK))
            selection_process_batch();
        return true;
    }
    const auto cull = current->cull ? current->cull_face : GL_NONE;
    if (kind == DrawKind::bitmap || current->primitive < GL_TRIANGLES)
        return submit_vertex_pass(kind, GL_FILL, cull == GL_FRONT_AND_BACK ? GL_NONE : cull);
    if (cull == GL_FRONT_AND_BACK)
        return true;
    const auto front = current->polygon_mode[0], back = current->polygon_mode[1];
    if (front == back)
        return submit_vertex_pass(kind, front, front == GL_FILL ? cull : GL_NONE);

    // The filled face keeps hardware winding and culling. Outlines select their face
    // before submission because a line or point carries no polygon winding.
    return (cull == GL_FRONT || submit_vertex_pass(kind, front, front == GL_FILL ? GL_BACK : GL_NONE)) &&
        (cull == GL_BACK || submit_vertex_pass(kind, back, back == GL_FILL ? GL_FRONT : GL_NONE));
}

void feedback_emit_raster(GLenum token)
{
    const auto &raster = current->raster_position;
    if (!raster.valid) return;
    feedback_write(static_cast<GLfloat>(token));
    const GLenum type = current->feedback.type;
    feedback_write(raster.window[0]); feedback_write(raster.window[1]);
    if (type == GL_2D) return;
    feedback_write(raster.window[2]);
    if (type == GL_3D) return;
    if (type == GL_4D_COLOR_TEXTURE) feedback_write(raster.window[3]);
    for (unsigned i = 0; i < 4; ++i) feedback_write(raster.color[i]);
    if (type == GL_3D_COLOR_TEXTURE || type == GL_4D_COLOR_TEXTURE)
        for (unsigned i = 0; i < 4; ++i) feedback_write(raster.uv[i]);
}

void draw_bitmap(GLsizei width, GLsizei height, const GLfloat *placement, BitmapView bitmap)
{
    if (current->selection.mode == GL_SELECT)
        return;
    if (current->selection.mode == GL_FEEDBACK) {
        if (current->raster_position.valid) {
            feedback_emit_raster(GL_BITMAP_TOKEN);
            current->raster_position.window[0] += placement[2];
            current->raster_position.window[1] += placement[3];
        }
        return;
    }
    BackendLock backing(current->backend, current->drawable, current->handle);
    auto &raster = current->raster_position;
    if (!raster.valid)
        return;
    const double x = std::floor(double(raster.window[0]) - placement[0]);
    const double y = std::floor(double(raster.window[1]) - placement[1]);
    raster.window[0] += placement[2];
    raster.window[1] += placement[3];
    if (!bitmap.bits || !width || !height || !std::isfinite(x) || !std::isfinite(y) ||
        !prepare_surface())
        return;

    // Bitmap fragments use window coordinates and clip to the drawable.
    const double left = std::max(0.0, x), bottom = std::max(0.0, y);
    const double right = std::min(double(current->drawable->width), x + width);
    const double top = std::min(double(current->drawable->height), y + height);
    if (left >= right || bottom >= top)
        return;

    Vertex vertex = {};
    vertex.position[2] = raster.window[2];
    vertex.position[3] = 1;
    memcpy(vertex.color, raster.color, sizeof(vertex.color));
    memcpy(vertex.uv, raster.uv, sizeof(vertex.uv));
    vertex.fog_coord = raster.fog_coord;
    current->vertex_count = 0;
    for (UINT py = static_cast<UINT>(bottom); py < top; ++py) {
        vertex.position[1] = (2.0f * py + 1) / current->drawable->height - 1;
        for (UINT px = static_cast<UINT>(left); px < right; ++px) {
            if (!bitmap.pixel(static_cast<uint64_t>(px - x), static_cast<uint64_t>(py - y)))
                continue;
            vertex.position[0] = (2.0f * px + 1) / current->drawable->width - 1;
            current->vertices[current->vertex_count++] = vertex;
            if (current->vertex_count == max_vertices) {
                if (!submit_vertex_batch(DrawKind::bitmap))
                    return;
                current->vertex_count = 0;
            }
        }
    }
    submit_vertex_batch(DrawKind::bitmap);
}

uint64_t bitmap_pitch(const PixelStoreState &store, GLsizei width)
{
    const uint64_t row_bits = store.row_length ? store.row_length : width;
    const uint64_t alignment = store.alignment;
    return ((row_bits + 7) / 8 + alignment - 1) & ~(alignment - 1);
}

void APIENTRY polygon_stipple(const GLubyte *bits)
{
    if (!outside_primitive() || !bits)
        return;
    const auto &store = current->unpack;
    const BitmapView view = {bits, bitmap_pitch(store, 32), static_cast<uint64_t>(store.skip_rows),
                             static_cast<uint64_t>(store.skip_pixels), store.lsb_first != GL_FALSE};
    StipplePattern pattern{};
    for (unsigned y = 0; y < 32; ++y)
        for (unsigned x = 0; x < 32; ++x)
            if (view.pixel(x, y))
                pattern[y] |= 1u << x;
    if (current->compiling && !current->list_depth) {
        ListCommand command{ListOp::polygon_stipple};
        auto &list = current->pending_list;
        if (!current->compile_failed && sizeof(pattern) <= max_list_payload_bytes - list.payload_bytes)
            command.bitmap.reset(new (std::nothrow) GLubyte[sizeof(pattern)]);
        if (command.bitmap) {
            memcpy(command.bitmap.get(), pattern.data(), sizeof(pattern));
            list.payload_bytes += sizeof(pattern);
        } else {
            current->compile_failed = true;
            set_error(GL_OUT_OF_MEMORY);
        }
        if (record_list_command(std::move(command)))
            return;
    }
    current->stipple = pattern;
}

void APIENTRY get_polygon_stipple(GLubyte *bits)
{
    if (!outside_primitive() || !bits)
        return;
    const auto &store = current->pack;
    const uint64_t pitch = bitmap_pitch(store, 32);
    for (unsigned y = 0; y < 32; ++y) {
        auto *row = bits + (uint64_t(store.skip_rows) + y) * pitch;
        for (unsigned x = 0; x < 32; ++x) {
            const unsigned bit = static_cast<unsigned>(store.skip_pixels) + x;
            const unsigned shift = bit % 8;
            const unsigned mask = 1u << (store.lsb_first ? shift : 7 - shift);
            auto &byte = row[bit / 8];
            if (current->stipple[y] & (1u << x))
                byte |= mask;
            else
                byte &= ~mask;
        }
    }
}

void APIENTRY bitmap(GLsizei width, GLsizei height, GLfloat xorig, GLfloat yorig,
                     GLfloat xmove, GLfloat ymove, const GLubyte *bits)
{
    if (!outside_primitive())
        return;
    if (width < 0 || height < 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    const auto &unpack = current->unpack;
    const uint64_t pitch = bitmap_pitch(unpack, width);
    const BitmapView view = {width && height ? bits : nullptr, pitch,
                             static_cast<uint64_t>(unpack.skip_rows), static_cast<uint64_t>(unpack.skip_pixels),
                             unpack.lsb_first != GL_FALSE};
    ListCommand command{ListOp::bitmap, static_cast<GLenum>(width), static_cast<GLenum>(height),
                        {xorig, yorig, xmove, ymove}};
    const GLfloat placement[] = {xorig, yorig, xmove, ymove};
    if (current->compiling && !current->list_depth && view.bits) {
        auto &list = current->pending_list;
        const uint64_t packed_pitch = (uint64_t(width) + 7) / 8;
        const uint64_t bytes = packed_pitch * height;
        if (!current->compile_failed && bytes <= max_list_payload_bytes - list.payload_bytes)
            command.bitmap.reset(new (std::nothrow) GLubyte[bytes]());
        if (!command.bitmap) {
            current->compile_failed = true;
            set_error(GL_OUT_OF_MEMORY);
            if (!current->compile_execute)
                return;
        } else {
            for (GLsizei y = 0; y < height; ++y)
                for (GLsizei x = 0; x < width; ++x)
                    if (view.pixel(x, y))
                        command.bitmap[y * packed_pitch + x / 8] |= 0x80u >> (x % 8);
            list.payload_bytes += bytes;
        }
    }
    if (!record_list_command(std::move(command)))
        draw_bitmap(width, height, placement, view);
}


size_t pixel_components(GLenum format)
{
    switch(format){case GL_RED:case GL_GREEN:case GL_BLUE:case GL_ALPHA:case GL_LUMINANCE:return 1;case GL_LUMINANCE_ALPHA:return 2;case GL_RGB:case GL_BGR:return 3;case GL_RGBA:case GL_BGRA:return 4;case GL_COLOR_INDEX:return 1;default:return 0;}
}
size_t pixel_type_size(GLenum type){switch(type){case GL_UNSIGNED_BYTE:case GL_BYTE:return 1;case GL_UNSIGNED_SHORT:case GL_SHORT:return 2;case GL_UNSIGNED_INT:case GL_INT:case GL_FLOAT:return 4;default:return 0;}}
template<class T> double pixel_normalize(T value){if constexpr(std::is_floating_point_v<T>)return value;if constexpr(std::is_signed_v<T>)return (2.0*double(value)+1.0)/(2.0*double(std::numeric_limits<T>::max())+1.0);return double(value)/double(std::numeric_limits<T>::max());}
template<class T> T pixel_load(const GLubyte*p,bool swap){T v;memcpy(&v,p,sizeof(v));if(swap&&sizeof(T)>1){auto*b=reinterpret_cast<GLubyte*>(&v);std::reverse(b,b+sizeof(T));}return v;}
bool unpack_draw_pixels(GLsizei w,GLsizei h,GLenum format,GLenum type,const GLvoid*data,
                        std::unique_ptr<GLfloat[]>&rgba,std::unique_ptr<GLuint[]>&indices,
                        std::unique_ptr<GLfloat[]> *depths=nullptr)
{
 const bool depth=format==GL_DEPTH_COMPONENT;
 const bool index=format==GL_COLOR_INDEX||format==GL_STENCIL_INDEX;
 const size_t components=depth||format==GL_STENCIL_INDEX?1:pixel_components(format),scalar=pixel_type_size(type);
 const bool bitmap=type==GL_BITMAP&&index;
 if(!components||(!scalar&&!bitmap)){set_error(GL_INVALID_ENUM);return false;}
 if(depth&&!depths){set_error(GL_INVALID_OPERATION);return false;}
 if(w&&h&&!data){set_error(GL_INVALID_VALUE);return false;}
 if(size_t(w)>SIZE_MAX/size_t(h?h:1)){set_error(GL_INVALID_VALUE);return false;}
 const size_t count=size_t(w)*size_t(h);
 if(!bitmap&&count>SIZE_MAX/(4*sizeof(GLfloat))){set_error(GL_INVALID_VALUE);return false;}
 if(bitmap&&count>SIZE_MAX/sizeof(GLuint)){set_error(GL_INVALID_VALUE);return false;}
 const size_t row_length=current->unpack.row_length?size_t(current->unpack.row_length):size_t(w);
 size_t raw_row=0,skip_pixel_bytes=0,row_span=0;
 if(bitmap){
  if(row_length>SIZE_MAX-7||size_t(current->unpack.skip_pixels)>SIZE_MAX-7-size_t(w)){set_error(GL_INVALID_OPERATION);return false;}
  raw_row=(row_length+7)/8;skip_pixel_bytes=size_t(current->unpack.skip_pixels)/8;
  row_span=(size_t(current->unpack.skip_pixels)%8+size_t(w)+7)/8;
 }else{
  if(components>SIZE_MAX/scalar||row_length>SIZE_MAX/(components*scalar)||size_t(w)>SIZE_MAX/(components*scalar)||size_t(current->unpack.skip_pixels)>SIZE_MAX/(components*scalar)){set_error(GL_INVALID_OPERATION);return false;}
  raw_row=row_length*components*scalar;skip_pixel_bytes=size_t(current->unpack.skip_pixels)*components*scalar;row_span=size_t(w)*components*scalar;
 }
 const size_t align=size_t(current->unpack.alignment);
 if(raw_row>SIZE_MAX-(align-1)){set_error(GL_INVALID_OPERATION);return false;}
 const size_t pitch=(raw_row+align-1)&~(align-1);
 if(!w||!h){return true;}
 if(!pitch||size_t(current->unpack.skip_rows)>SIZE_MAX/pitch){set_error(GL_INVALID_OPERATION);return false;}
 const size_t skip_rows=size_t(current->unpack.skip_rows)*pitch;
 if(skip_pixel_bytes>SIZE_MAX-skip_rows){set_error(GL_INVALID_OPERATION);return false;}
 const size_t first=skip_rows+skip_pixel_bytes;
 if(row_span>SIZE_MAX-first||size_t(h-1)>(SIZE_MAX-first-row_span)/pitch){set_error(GL_INVALID_OPERATION);return false;}
 const size_t end=first+size_t(h-1)*pitch+row_span;
 const uintptr_t base=reinterpret_cast<uintptr_t>(data);
 if(end>UINTPTR_MAX-base){set_error(GL_INVALID_OPERATION);return false;}
 if(bitmap){
  indices.reset(new(std::nothrow) GLuint[count]);if(!indices){set_error(GL_OUT_OF_MEMORY);return false;}
  const auto*bytes=reinterpret_cast<const GLubyte*>(base);
  for(GLsizei y=0;y<h;++y)for(GLsizei x=0;x<w;++x){
   const size_t bit=size_t(current->unpack.skip_pixels)+size_t(x);const unsigned shift=static_cast<unsigned>(bit&7);
   indices[size_t(y)*w+x]=(bytes[skip_rows+size_t(y)*pitch+bit/8]>>(current->unpack.lsb_first?shift:7-shift))&1u;
  }
  return true;
 }
 if(index){indices.reset(new(std::nothrow) GLuint[count]);if(!indices){set_error(GL_OUT_OF_MEMORY);return false;}}
 else if(depth){depths->reset(new(std::nothrow) GLfloat[count]);if(!*depths){set_error(GL_OUT_OF_MEMORY);return false;}}
 else {rgba.reset(new(std::nothrow) GLfloat[count*4]);if(!rgba){set_error(GL_OUT_OF_MEMORY);return false;}}
 for(GLsizei y=0;y<h;++y)for(GLsizei x=0;x<w;++x){
  const auto*p=reinterpret_cast<const GLubyte*>(base+skip_rows+skip_pixel_bytes+size_t(y)*pitch+size_t(x)*components*scalar);
  if(index){uint64_t index_value=0;switch(type){
   case GL_UNSIGNED_BYTE:index_value=pixel_load<GLubyte>(p,current->unpack.swap_bytes!=0);break;
   case GL_BYTE:index_value=static_cast<GLuint>(static_cast<GLint>(pixel_load<GLbyte>(p,current->unpack.swap_bytes!=0)));break;
   case GL_UNSIGNED_SHORT:index_value=pixel_load<GLushort>(p,current->unpack.swap_bytes!=0);break;
   case GL_SHORT:index_value=static_cast<GLuint>(static_cast<GLint>(pixel_load<GLshort>(p,current->unpack.swap_bytes!=0)));break;
   case GL_UNSIGNED_INT:index_value=pixel_load<GLuint>(p,current->unpack.swap_bytes!=0);break;
   case GL_INT:index_value=static_cast<uint32_t>(pixel_load<GLint>(p,current->unpack.swap_bytes!=0));break;
   case GL_FLOAT:{const double f=pixel_load<GLfloat>(p,current->unpack.swap_bytes!=0);if(std::isfinite(f)){const double integer=std::clamp(std::trunc(f),double(INT32_MIN),double(INT32_MAX));index_value=static_cast<GLuint>(static_cast<GLint>(integer));}break;}}
   indices[size_t(y)*w+x]=static_cast<GLuint>(index_value);continue;
  }
  if(depth){double value=0;switch(type){
   case GL_UNSIGNED_BYTE:value=pixel_normalize(pixel_load<GLubyte>(p,current->unpack.swap_bytes!=0));break;
   case GL_BYTE:value=pixel_normalize(pixel_load<GLbyte>(p,current->unpack.swap_bytes!=0));break;
   case GL_UNSIGNED_SHORT:value=pixel_normalize(pixel_load<GLushort>(p,current->unpack.swap_bytes!=0));break;
   case GL_SHORT:value=pixel_normalize(pixel_load<GLshort>(p,current->unpack.swap_bytes!=0));break;
   case GL_UNSIGNED_INT:value=pixel_normalize(pixel_load<GLuint>(p,current->unpack.swap_bytes!=0));break;
   case GL_INT:value=pixel_normalize(pixel_load<GLint>(p,current->unpack.swap_bytes!=0));break;
   case GL_FLOAT:value=pixel_load<GLfloat>(p,current->unpack.swap_bytes!=0);break;}
   (*depths)[size_t(y)*w+x]=static_cast<GLfloat>(value);continue;
  }
  double c[4]={0,0,0,1};
#define LOADPIX(T) for(size_t k=0;k<components;++k)c[k]=pixel_normalize(pixel_load<T>(p+k*sizeof(T),current->unpack.swap_bytes!=0))
  switch(type){case GL_UNSIGNED_BYTE:LOADPIX(GLubyte);break;case GL_BYTE:LOADPIX(GLbyte);break;case GL_UNSIGNED_SHORT:LOADPIX(GLushort);break;case GL_SHORT:LOADPIX(GLshort);break;case GL_UNSIGNED_INT:LOADPIX(GLuint);break;case GL_INT:LOADPIX(GLint);break;case GL_FLOAT:LOADPIX(GLfloat);break;}
#undef LOADPIX
  double o[4]={0,0,0,1};switch(format){
   case GL_RGBA:memcpy(o,c,sizeof(c));break;case GL_BGRA:o[0]=c[2];o[1]=c[1];o[2]=c[0];o[3]=c[3];break;
   case GL_RGB:memcpy(o,c,3*sizeof(double));break;case GL_BGR:o[0]=c[2];o[1]=c[1];o[2]=c[0];break;
   case GL_RED:o[0]=c[0];break;case GL_GREEN:o[1]=c[0];break;case GL_BLUE:o[2]=c[0];break;case GL_ALPHA:o[3]=c[0];break;
   case GL_LUMINANCE:o[0]=o[1]=o[2]=c[0];break;case GL_LUMINANCE_ALPHA:o[0]=o[1]=o[2]=c[0];o[3]=c[1];break;
  }
  auto*d=rgba.get()+(size_t(y)*w+x)*4;for(unsigned k=0;k<4;++k)d[k]=GLfloat(o[k]);
 }
 return true;
}

uint64_t shifted_pixel_index(uint64_t input,const PixelTransferState &transfer);
void draw_pixels_depth(GLsizei w, GLsizei h, const GLfloat *depths)
{
 if(!current->raster_position.valid||!w||!h)return;
 BackendLock backing(current->backend,current->drawable,current->handle);
 if(!prepare_surface())return;
 const double rx=current->raster_position.window[0],ry=current->raster_position.window[1],zx=current->pixel_transfer.zoom_x,zy=current->pixel_transfer.zoom_y;
 if(!zx||!zy||!std::isfinite(zx)||!std::isfinite(zy))return;
 const double x0=zx>0?rx:rx+zx*w,x1=zx>0?rx+zx*w:rx,y0=zy>0?ry:ry+zy*h,y1=zy>0?ry+zy*h:ry;
 if(!std::isfinite(x0)||!std::isfinite(x1)||!std::isfinite(y0)||!std::isfinite(y1))return;
 const double left=std::clamp(x0,0.0,double(current->drawable->width)),right=std::clamp(x1,0.0,double(current->drawable->width));
 const double bottom=std::clamp(y0,0.0,double(current->drawable->height)),top=std::clamp(y1,0.0,double(current->drawable->height));
 if(right<=left||top<=bottom)return;
 const GLint l=static_cast<GLint>(std::floor(left)),b=static_cast<GLint>(std::floor(bottom)),r=static_cast<GLint>(std::ceil(right)),t=static_cast<GLint>(std::ceil(top));
 struct RestoreVertexCount{Context*ctx;UINT count;~RestoreVertexCount(){ctx->vertex_count=count;}} restore{current,current->vertex_count};
 Vertex v={};memcpy(v.color,current->raster_position.color,sizeof(v.color));memcpy(v.uv,current->raster_position.uv,sizeof(v.uv));v.fog_coord=current->raster_position.fog_coord;v.position[3]=1;current->vertex_count=0;
 for(GLint y=b;y<t;++y)for(GLint x=l;x<r;++x){const double sx=(x+.5-rx)/zx,sy=(y+.5-ry)/zy;if(sx<0||sy<0||sx>=w||sy>=h)continue;
  double z=double(depths[size_t(GLsizei(sy))*w+GLsizei(sx)])*current->pixel_transfer.depth_scale+current->pixel_transfer.depth_bias;
  z=std::clamp(std::isnan(z)?0.0:z,0.0,1.0);v.position[2]=static_cast<GLfloat>(z);
  v.position[0]=(2.0f*x+1)/current->drawable->width-1;v.position[1]=(2.0f*y+1)/current->drawable->height-1;
  current->vertices[current->vertex_count++]=v;if(current->vertex_count==max_vertices){if(!submit_vertex_batch(DrawKind::bitmap))return;current->vertex_count=0;}}
 if(current->vertex_count)submit_vertex_batch(DrawKind::bitmap);
}

GLuint draw_stencil_transfer(GLuint input, const PixelTransferState &transfer)
{
 const unsigned bits=depth_format(current->pixel_format).stencil_bits;
 const uint32_t mask=bits>=32?UINT32_MAX:(uint32_t(1)<<bits)-1;
 const uint32_t index=static_cast<uint32_t>(shifted_pixel_index(input,transfer));
 if(!transfer.map_stencil)return index&mask;
 const auto &map=current->pixel_maps[1];
 const double value=map.values[static_cast<size_t>(index&static_cast<uint32_t>(map.size-1))];
 if(!std::isfinite(value))return 0;
 const double rounded=std::round(value);
 if(rounded<=double(INT32_MIN))return static_cast<uint32_t>(INT32_MIN)&mask;
 if(rounded>=double(UINT32_MAX))return UINT32_MAX&mask;
 return static_cast<uint32_t>(static_cast<int64_t>(rounded))&mask;
}

void draw_pixels_stencil(GLsizei w, GLsizei h, const GLuint *indices)
{
 if(!current->raster_position.valid||!w||!h)return;
 BackendLock backing(current->backend,current->drawable,current->handle);
 if(!prepare_surface())return;
 const double rx=current->raster_position.window[0],ry=current->raster_position.window[1],zx=current->pixel_transfer.zoom_x,zy=current->pixel_transfer.zoom_y;
 if(!zx||!zy||!std::isfinite(zx)||!std::isfinite(zy))return;
 const double x0=zx>0?rx:rx+zx*w,x1=zx>0?rx+zx*w:rx,y0=zy>0?ry:ry+zy*h,y1=zy>0?ry+zy*h:ry;
 if(!std::isfinite(x0)||!std::isfinite(x1)||!std::isfinite(y0)||!std::isfinite(y1))return;
 const double left=std::clamp(x0,0.0,double(current->drawable->width)),right=std::clamp(x1,0.0,double(current->drawable->width));
 const double bottom=std::clamp(y0,0.0,double(current->drawable->height)),top=std::clamp(y1,0.0,double(current->drawable->height));
 if(right<=left||top<=bottom)return;
 const GLint l=static_cast<GLint>(std::floor(left)),b=static_cast<GLint>(std::floor(bottom)),r=static_cast<GLint>(std::ceil(right)),t=static_cast<GLint>(std::ceil(top));
 struct RestoreVertexCount{Context*ctx;UINT count;~RestoreVertexCount(){ctx->vertex_count=count;}} restore{current,current->vertex_count};
 current->vertex_count=0;GLuint active=0;bool have_active=false;
 const auto flush=[&](){if(!current->vertex_count)return true;const bool ok=submit_vertex_pass(DrawKind::stencil_pixels,GL_FILL,GL_NONE,true,static_cast<UINT8>(active));current->vertex_count=0;return ok;};
 Vertex v={};v.position[2]=current->raster_position.window[2];v.position[3]=1;memcpy(v.uv,current->raster_position.uv,sizeof(v.uv));v.fog_coord=current->raster_position.fog_coord;
 for(GLint y=b;y<t;++y)for(GLint x=l;x<r;++x){const double sx=(x+.5-rx)/zx,sy=(y+.5-ry)/zy;if(sx<0||sy<0||sx>=w||sy>=h)continue;
  const GLuint value=draw_stencil_transfer(indices[size_t(GLsizei(sy))*w+GLsizei(sx)],current->pixel_transfer);
  if(have_active&&value!=active&&!flush())return;
  active=value;have_active=true;
  v.position[0]=(2.0f*x+1)/current->drawable->width-1;v.position[1]=(2.0f*y+1)/current->drawable->height-1;current->vertices[current->vertex_count++]=v;
  if(current->vertex_count==max_vertices&&!flush())return;
 }
 if(current->vertex_count)flush();
}

void draw_pixels_rgba(GLsizei w,GLsizei h,const GLfloat*pixels,const GLuint*indices=nullptr)
{
 if(!current->raster_position.valid||!w||!h) return;
 BackendLock backing(current->backend,current->drawable,current->handle);
 if(!prepare_surface()) return;
 const double rx=current->raster_position.window[0],ry=current->raster_position.window[1],zx=current->pixel_transfer.zoom_x,zy=current->pixel_transfer.zoom_y;if(!zx||!zy||!std::isfinite(zx)||!std::isfinite(zy))return;
 const double x0=zx>0?rx:rx+zx*w,x1=zx>0?rx+zx*w:rx,y0=zy>0?ry:ry+zy*h,y1=zy>0?ry+zy*h:ry;
 if(!std::isfinite(x0)||!std::isfinite(x1)||!std::isfinite(y0)||!std::isfinite(y1))return;
 const double left=std::clamp(x0,0.0,double(current->drawable->width)),right=std::clamp(x1,0.0,double(current->drawable->width));
 const double bottom=std::clamp(y0,0.0,double(current->drawable->height)),top=std::clamp(y1,0.0,double(current->drawable->height));
 if(right<=left||top<=bottom)return;
 const GLint l=static_cast<GLint>(std::floor(left)),b=static_cast<GLint>(std::floor(bottom)),r=static_cast<GLint>(std::ceil(right)),t=static_cast<GLint>(std::ceil(top));
 struct RestoreVertexCount{Context*ctx;UINT count;~RestoreVertexCount(){ctx->vertex_count=count;}} restore{current,current->vertex_count};
 Vertex v={};v.position[2]=current->raster_position.window[2];v.position[3]=1;memcpy(v.uv,current->raster_position.uv,sizeof(v.uv));v.fog_coord=current->raster_position.fog_coord;current->vertex_count=0;
 for(GLint y=b;y<t;++y)for(GLint x=l;x<r;++x){const double sx=(x+.5-rx)/zx,sy=(y+.5-ry)/zy;if(sx<0||sy<0||sx>=w||sy>=h)continue;const size_t i=(size_t(GLsizei(sy))*w+GLsizei(sx))*4;
  GLfloat mapped_color[4];const GLfloat *source=pixels;if(!indices)source+=i;if(indices){const uint64_t index=shifted_pixel_index(indices[size_t(GLsizei(sy))*w+GLsizei(sx)],current->pixel_transfer);for(unsigned k=0;k<4;++k){const auto&m=current->pixel_maps[2+k];mapped_color[k]=static_cast<GLfloat>(std::clamp(m.values[static_cast<size_t>(index&static_cast<uint64_t>(m.size-1))],0.0,1.0));}source=mapped_color;}
  if(indices){std::copy_n(source,4,v.color);}else for(unsigned c=0;c<4;++c){const GLfloat scale[4]={current->pixel_transfer.red_scale,current->pixel_transfer.green_scale,current->pixel_transfer.blue_scale,current->pixel_transfer.alpha_scale};const GLfloat bias[4]={current->pixel_transfer.red_bias,current->pixel_transfer.green_bias,current->pixel_transfer.blue_bias,current->pixel_transfer.alpha_bias};double q=source[c]*scale[c]+bias[c];q=std::clamp(std::isnan(q)?0.0:q,0.0,1.0);if(current->pixel_transfer.map_color){const auto&m=current->pixel_maps[6+c];q=m.values[size_t(std::floor(q*(m.size-1)+.5))];}v.color[c]=GLfloat(std::clamp(q,0.0,1.0));}
  v.position[0]=(2.0f*x+1)/current->drawable->width-1;v.position[1]=(2.0f*y+1)/current->drawable->height-1;current->vertices[current->vertex_count++]=v;if(current->vertex_count==max_vertices){if(!submit_vertex_batch(DrawKind::bitmap))return;current->vertex_count=0;}}
 if(current->vertex_count)submit_vertex_batch(DrawKind::bitmap);
}
void draw_pixels_decoded(GLsizei w,GLsizei h,GLenum format,const GLfloat *rgba,const GLuint *indices)
{
 if(format==GL_DEPTH_COMPONENT)draw_pixels_depth(w,h,rgba);
 else if(format==GL_STENCIL_INDEX)draw_pixels_stencil(w,h,indices);
 else draw_pixels_rgba(w,h,rgba,indices);
}

void execute_draw_pixels_decoded(GLsizei w, GLsizei h, GLenum format,
                                const GLfloat *pixels, const GLuint *indices)
{
    if (current->selection.mode == GL_SELECT)
        return;
    if (current->selection.mode == GL_FEEDBACK) {
        if (current->raster_position.valid)
            feedback_emit_raster(GL_DRAW_PIXEL_TOKEN);
        return;
    }
    if (current->selection.mode != GL_RENDER) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    if (format == GL_STENCIL_INDEX && !current->has_stencil()) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    if (w && h)
        draw_pixels_decoded(w, h, format, pixels, indices);
}

void APIENTRY draw_pixels(GLsizei w, GLsizei h, GLenum format, GLenum type, const GLvoid *data)
{
    if (!outside_primitive()) return;
    if (w < 0 || h < 0) { set_error(GL_INVALID_VALUE); return; }
    const bool format_valid = pixel_components(format) || format == GL_STENCIL_INDEX || format == GL_DEPTH_COMPONENT;
    const bool type_valid = pixel_type_size(type) ||
        (type == GL_BITMAP && (format == GL_COLOR_INDEX || format == GL_STENCIL_INDEX));
    if (!format_valid || !type_valid) { set_error(GL_INVALID_ENUM); return; }

    const bool recording = current->compiling && !current->list_depth;
    // Feedback and selection ignore client pixel contents while executing.
    // A compiled DrawPixels command still owns a decoded snapshot immediately.
    const bool must_snapshot = recording;
    if (!must_snapshot && current->selection.mode != GL_RENDER) {
        execute_draw_pixels_decoded(w, h, format, nullptr, nullptr);
        return;
    }
    if (!recording && format == GL_STENCIL_INDEX && !current->has_stencil()) {
        set_error(GL_INVALID_OPERATION);
        return;
    }

    std::unique_ptr<GLfloat[]> decoded, depths;
    std::unique_ptr<GLuint[]> indices;
    if (w && h && !unpack_draw_pixels(w, h, format, type, data, decoded, indices, &depths)) return;
    const GLfloat *pixels = format == GL_DEPTH_COMPONENT ? depths.get() : decoded.get();
    ListCommand command{ListOp::draw_pixels};
    command.pixel_width = w;
    command.pixel_height = h;
    command.pixel_format = format;
    if (recording && w && h) {
        const bool indexed = format == GL_COLOR_INDEX || format == GL_STENCIL_INDEX;
        const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
        const size_t bytes = indexed ? count * sizeof(GLuint) :
            count * (format == GL_DEPTH_COMPONENT ? sizeof(GLfloat) : 4 * sizeof(GLfloat));
        if (bytes > max_list_payload_bytes - current->pending_list.payload_bytes) {
            set_error(GL_OUT_OF_MEMORY);
            return;
        }
        if (indexed) {
            command.pixel_indices.reset(new (std::nothrow) GLuint[count]);
            if (!command.pixel_indices) { set_error(GL_OUT_OF_MEMORY); return; }
            memcpy(command.pixel_indices.get(), indices.get(), bytes);
        } else {
            command.pixel_data.reset(new (std::nothrow) GLfloat[count *
                (format == GL_DEPTH_COMPONENT ? 1 : 4)]);
            if (!command.pixel_data) { set_error(GL_OUT_OF_MEMORY); return; }
            memcpy(command.pixel_data.get(), pixels, bytes);
        }
        current->pending_list.payload_bytes += bytes;
    }
    if (record_list_command(std::move(command))) return;
    execute_draw_pixels_decoded(w, h, format, pixels, indices.get());
}

void end_draw(DrawKind kind = DrawKind::primitive)
{
    current->drawing = false;
    if (current->selection.mode == GL_FEEDBACK) {
        if (current->draw_failed) return;
        if (current->primitive == GL_POLYGON && current->polygon_count) {
            const size_t count = std::exchange(current->polygon_count, 0);
            std::unique_ptr<Vertex[]> vertices(new (std::nothrow) Vertex[count]);
            std::unique_ptr<bool[]> edges(new (std::nothrow) bool[count]);
            if ((!vertices || !edges) && count) { set_error(GL_OUT_OF_MEMORY); return; }
            for (size_t i = 0; i < count; ++i) {
                vertices[i] = current->polygon[i].vertex;
                edges[i] = current->polygon[i].edge;
            }
            feedback_emit_polygon(vertices.get(), count, edges.get());
        } else {
            feedback_process_batch(true);
        }
        current->vertex_count = 0;
        current->feedback.line_continuation = false;
        return;
    }
    if (current->selection.mode == GL_SELECT) {
        if (current->draw_failed)
            return;
        if (current->primitive == GL_POLYGON && polygon_outline(GL_POLYGON)) {
            const size_t count = std::exchange(current->polygon_count, 0);
            current->polygon_capacity = 0;
            std::unique_ptr<Vertex[]> vertices(new (std::nothrow) Vertex[count]);
            if (!vertices && count) { set_error(GL_OUT_OF_MEMORY); return; }
            for (size_t i = 0; i < count; ++i) vertices[i] = current->polygon[i].vertex;
            selection_polygon(vertices.get(), count);
        } else {
            selection_process_batch(true);
        }
        current->vertex_count = 0;
        return;
    }
    if (current->primitive == GL_POLYGON && polygon_outline(GL_POLYGON)) {
        const auto polygon = std::move(current->polygon);
        const size_t count = std::exchange(current->polygon_count, 0);
        current->polygon_capacity = 0;
        if (!current->draw_failed)
            submit_polygon(polygon.get(), count);
        current->vertex_count = 0;
        return;
    }
    if (current->draw_failed)
        return;
    if (current->primitive == GL_LINE_LOOP && current->vertex_count >= 2) {
        // The loop limit reserves space for the closing vertex.
        const UINT last = current->vertex_count++;
        current->vertices[last] = current->loop_start;
    }
    submit_vertex_batch(kind);
}

void APIENTRY end()
{
    if (!recording_primitive()) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    if (current->compiling && !current->list_depth)
        current->compile_drawing = false;
    if (record_list_command({ListOp::end}))
        return;
    end_draw();
}

void APIENTRY eval_point1(GLint i)
{
    ListCommand command{ListOp::eval_point1};
    command.plane[0] = i;
    if (record_list_command(std::move(command))) return;
    // Record the grid index once; evaluate against the grid at execution time.
    const auto compiling = std::exchange(current->compiling, GLuint(0));
    eval_coord1d(eval_grid_coordinate(current->grid1, i));
    current->compiling = compiling;
}

void APIENTRY eval_mesh1(GLenum mode, GLint first, GLint last)
{
    if (!outside_primitive()) return;
    if (mode != GL_POINT && mode != GL_LINE) { set_error(GL_INVALID_ENUM); return; }
    ListCommand command{ListOp::eval_mesh1, mode};
    command.plane[0] = first; command.plane[1] = last;
    if (record_list_command(std::move(command))) return;
    if (last < first || (!current->maps1[7].enabled && !current->maps1[8].enabled)) return;
    const auto compiling = std::exchange(current->compiling, GLuint(0));
    begin_draw(mode == GL_POINT ? GL_POINTS : GL_LINE_STRIP);
    // A wider induction variable permits an inclusive INT_MAX endpoint.
    for (int64_t i = first; i <= static_cast<int64_t>(last); ++i)
        eval_coord1d(eval_grid_coordinate(current->grid1, static_cast<GLint>(i)));
    end_draw();
    current->compiling = compiling;
}

void APIENTRY eval_point2(GLint i, GLint j)
{
    ListCommand command{ListOp::eval_point2};
    command.plane[0] = i; command.plane[1] = j;
    if (record_list_command(std::move(command))) return;
    const auto compiling = std::exchange(current->compiling, GLuint(0));
    eval_coord2d(eval_grid_coordinate(current->grid2[0], i),
                 eval_grid_coordinate(current->grid2[1], j));
    current->compiling = compiling;
}

void APIENTRY eval_mesh2(GLenum mode, GLint u1, GLint u2, GLint v1, GLint v2)
{
    if (!outside_primitive()) return;
    if (mode != GL_POINT && mode != GL_LINE && mode != GL_FILL) { set_error(GL_INVALID_ENUM); return; }
    ListCommand command{ListOp::eval_mesh2, mode};
    command.plane[0] = u1; command.plane[1] = u2;
    command.plane[2] = v1; command.plane[3] = v2;
    if (record_list_command(std::move(command))) return;
    if (u2 < u1 || v2 < v1 || (!current->maps2[7].enabled && !current->maps2[8].enabled)) return;
    const auto compiling = std::exchange(current->compiling, GLuint(0));
    const auto ucoord = [&](int64_t i) { return eval_grid_coordinate(current->grid2[0], static_cast<GLint>(i)); };
    const auto vcoord = [&](int64_t j) { return eval_grid_coordinate(current->grid2[1], static_cast<GLint>(j)); };
    const auto point = [&](int64_t i, int64_t j) { eval_coord2d(ucoord(i), vcoord(j)); };
    const auto line = [&](bool along_u, int64_t fixed, int64_t first, int64_t last) {
        begin_draw(GL_LINE_STRIP);
        for (int64_t k = first; k <= last; ++k)
            along_u ? point(k, fixed) : point(fixed, k);
        end_draw();
    };
    if (mode == GL_POINT) {
        begin_draw(GL_POINTS);
        for (int64_t j = v1; j <= static_cast<int64_t>(v2); ++j)
            for (int64_t i = u1; i <= static_cast<int64_t>(u2); ++i) point(i,j);
        end_draw();
    } else if (mode == GL_LINE) {
        for (int64_t j = v1; j <= static_cast<int64_t>(v2); ++j) line(true,j,u1,u2);
        for (int64_t i = u1; i <= static_cast<int64_t>(u2); ++i) line(false,i,v1,v2);
    } else {
        for (int64_t j = v1; j < static_cast<int64_t>(v2); ++j) {
            begin_draw(GL_QUAD_STRIP);
            for (int64_t i = u1; i <= static_cast<int64_t>(u2); ++i) {
                point(i,j); point(i,j+1);
            }
            end_draw();
        }
    }
    current->compiling = compiling;
}

void APIENTRY rectangle(GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2)
{
    if (!outside_primitive() || record_list_command({ListOp::rectangle, 0, 0, {x1, y1, x2, y2}}))
        return;

    begin_draw(GL_QUADS);
    emit_vertex(x1, y1, 0.0f, 1.0f);
    emit_vertex(x2, y1, 0.0f, 1.0f);
    emit_vertex(x2, y2, 0.0f, 1.0f);
    emit_vertex(x1, y2, 0.0f, 1.0f);
    end_draw(DrawKind::rectangle);
}

void APIENTRY rect_i(GLint x1, GLint y1, GLint x2, GLint y2)
{
    rectangle(static_cast<GLfloat>(x1), static_cast<GLfloat>(y1),
              static_cast<GLfloat>(x2), static_cast<GLfloat>(y2));
}

void APIENTRY rect_d(GLdouble x1, GLdouble y1, GLdouble x2, GLdouble y2)
{
    rectangle(static_cast<GLfloat>(x1), static_cast<GLfloat>(y1),
              static_cast<GLfloat>(x2), static_cast<GLfloat>(y2));
}

void APIENTRY rect_s(GLshort x1, GLshort y1, GLshort x2, GLshort y2)
{
    rect_i(x1, y1, x2, y2);
}

void APIENTRY rect_dv(const GLdouble *a, const GLdouble *b)
{
    rect_d(a[0], a[1], b[0], b[1]);
}

void APIENTRY rect_fv(const GLfloat *a, const GLfloat *b)
{
    rectangle(a[0], a[1], b[0], b[1]);
}

void APIENTRY rect_iv(const GLint *a, const GLint *b)
{
    rect_i(a[0], a[1], b[0], b[1]);
}

void APIENTRY rect_sv(const GLshort *a, const GLshort *b)
{
    rect_s(a[0], a[1], b[0], b[1]);
}

template<typename Scalar>
void APIENTRY index_scalar(Scalar value)
{
    if (!current) return;
    const GLfloat converted = static_cast<GLfloat>(value);
    if (!record_list_command({ListOp::index, 0, 0, {converted}}))
        current->color_index = converted;
}

template<typename Scalar>
void APIENTRY index_vector(const Scalar *value)
{
    if (!current) return;
    if (!value) { set_error(GL_INVALID_VALUE); return; }
    index_scalar(*value);
}

void APIENTRY clear_index(GLfloat value)
{
    if (outside_primitive() && !record_list_command({ListOp::clear_index, 0, 0, {value}}))
        current->clear_index = std::trunc(value);
}

void APIENTRY clear_accum(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    if (!current || !outside_primitive() ||
        record_list_command({ListOp::clear_accum, 0, 0, {r, g, b, a}}))
        return;
    const GLfloat values[] = {r, g, b, a};
    for (UINT i = 0; i < ARRAYSIZE(values); ++i)
        current->accum_clear_value[i] = std::clamp(values[i], -1.0f, 1.0f);
}

void APIENTRY clear_color(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
    if (!outside_primitive())
        return;
    if (record_list_command({ListOp::clear_color, 0, 0, {r, g, b, a}}))
        return;
    const GLfloat values[] = {r, g, b, a};
    for (UINT i = 0; i < ARRAYSIZE(values); ++i)
        current->color[i] = clamp_color(values[i]);
}

template<bool enabled>
void APIENTRY set_capability(GLenum capability)
{
    if (!outside_primitive())
        return;
    auto *state = current->capability(capability);
    if (!state) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    // Every valid server capability is display-list state; client enables have a separate entry point.
    if (record_list_command({enabled ? ListOp::enable : ListOp::disable, capability}))
        return;
    if (*state == enabled)
        return;
    *state = enabled;
    if (capability == GL_DEPTH_TEST || capability == GL_STENCIL_TEST)
        current->invalidate_depth_state();
    if (capability == GL_BLEND || capability == GL_COLOR_LOGIC_OP ||
        (capability == GL_FRAMEBUFFER_SRGB && current->color_logic_op))
        current->invalidate_blend_state();
    if (capability == GL_COLOR_MATERIAL && enabled)
        update_color_material();
}

void APIENTRY line_stipple(GLint factor, GLushort pattern)
{
    if (!outside_primitive())
        return;
    if (record_list_command({ListOp::line_stipple, static_cast<GLenum>(factor), pattern}))
        return;
    current->line_stipple_factor = std::clamp(factor, 1, 256);
    current->line_stipple_pattern = pattern;
}

void APIENTRY corePolygonOffsetClamp(GLfloat factor, GLfloat units, GLfloat clamp)
{
    if (outside_primitive()) current->set_polygon_offset(factor, units, clamp);
}

void APIENTRY polygon_offset(GLfloat factor, GLfloat units)
{
    if (outside_primitive() && !record_list_command({ListOp::polygon_offset, 0, 0, {factor, units}}))
        current->set_polygon_offset(factor, units);
}

void APIENTRY point_size(GLfloat size)
{
    if (!outside_primitive())
        return;
    if (!(size > 0) || !std::isfinite(size)) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (record_list_command({ListOp::point_size, 0, 0, {size}}))
        return;
    current->point_size = size;
}


void APIENTRY alpha_func(GLenum func, GLclampf ref)
{
    if (!outside_primitive())
        return;
    if (func < GL_NEVER || func > GL_ALWAYS) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (record_list_command({ListOp::alpha_func, func, 0, {ref}}))
        return;
    current->alpha_test.func = func;
    current->alpha_test.ref = clamp_color(ref);
}

void APIENTRY blend_func(GLenum src, GLenum dst)
{
    if (!outside_primitive())
        return;
    if (!blend_factor(src).rgb || !blend_factor(dst).rgb ||
        src == GL_SRC_COLOR || src == GL_ONE_MINUS_SRC_COLOR ||
        dst == GL_DST_COLOR || dst == GL_ONE_MINUS_DST_COLOR || dst == GL_SRC_ALPHA_SATURATE) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (record_list_command({ListOp::blend_func, src, dst}))
        return;
    if (src != current->blend_src || dst != current->blend_dst) {
        current->blend_src = src;
        current->blend_dst = dst;
        current->invalidate_blend_state();
    }
}

void APIENTRY logic_op(GLenum operation)
{
    if (!outside_primitive())
        return;
    switch (operation) {
    case GL_CLEAR: case GL_AND: case GL_AND_REVERSE: case GL_COPY:
    case GL_AND_INVERTED: case GL_NOOP: case GL_XOR: case GL_OR:
    case GL_NOR: case GL_EQUIV: case GL_INVERT: case GL_OR_REVERSE:
    case GL_COPY_INVERTED: case GL_OR_INVERTED: case GL_NAND: case GL_SET:
        break;
    default: set_error(GL_INVALID_ENUM); return;
    }
    if (record_list_command({ListOp::logic_op, operation}))
        return;
    if (current->logic_op != operation) {
        current->logic_op = operation;
        current->invalidate_blend_state();
    }
}

GLboolean APIENTRY is_enabled(GLenum capability)
{
    if (!outside_primitive())
        return GL_FALSE;
    if (const auto *state = current->capability(capability))
        return *state ? GL_TRUE : GL_FALSE;
    if (!current->core)
        if (const auto bit = client_array_bit(capability))
            return current->arrays.enabled & bit ? GL_TRUE : GL_FALSE;
    set_error(GL_INVALID_ENUM);
    return GL_FALSE;
}

void set_fog(GLenum name, const GLfloat *values)
{
    if (!outside_primitive())
        return;
    const GLfloat value = values[0];
    GLfloat *destination;
    switch (name) {
    case GL_FOG_COORDINATE_SOURCE_EXT:
        if (value != GL_FRAGMENT_DEPTH_EXT && value != GL_FOG_COORDINATE_EXT) {
            set_error(GL_INVALID_ENUM);
            return;
        }
        if (!record_list_command({ListOp::fog, name, 0, {value}}))
            current->fog.source = static_cast<GLenum>(value);
        return;
    case GL_FOG_COLOR: destination = current->fog.color; break;
    case GL_FOG_MODE:
        if (value != GL_LINEAR && value != GL_EXP && value != GL_EXP2) {
            set_error(GL_INVALID_ENUM);
            return;
        }
        destination = &current->fog.mode;
        break;
    case GL_FOG_DENSITY:
        if (value < 0) {
            set_error(GL_INVALID_VALUE);
            return;
        }
        destination = &current->fog.density;
        break;
    case GL_FOG_START: destination = &current->fog.start; break;
    case GL_FOG_END: destination = &current->fog.end; break;
    case GL_FOG_INDEX: destination = &current->fog_index; break;
    default:
        set_error(GL_INVALID_ENUM);
        return;
    }
    ListCommand command{ListOp::fog, name};
    const unsigned count = name == GL_FOG_COLOR ? 4 : 1;
    std::copy_n(values, count, command.values);
    if (record_list_command(std::move(command)))
        return;
    for (unsigned i = 0; i < count; ++i)
        destination[i] = name == GL_FOG_COLOR ? clamp_color(values[i]) : values[i];
}

template<typename Scalar>
void APIENTRY fog_scalar(GLenum name, Scalar value)
{
    if (!outside_primitive())
        return;
    if (name == GL_FOG_COLOR) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    const GLfloat converted = static_cast<GLfloat>(value);
    set_fog(name, &converted);
}

template<typename Scalar>
void APIENTRY fog_vector(GLenum name, const Scalar *values)
{
    if (!outside_primitive())
        return;
    if (!values) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    GLfloat converted[4];
    const unsigned count = name == GL_FOG_COLOR ? 4 : 1;
    for (unsigned i = 0; i < count; ++i) {
        if constexpr (std::is_same_v<Scalar, GLint>)
            converted[i] = name == GL_FOG_COLOR ?
                static_cast<GLfloat>((2.0 * values[i] + 1.0) / 4294967295.0) :
                static_cast<GLfloat>(values[i]);
        else
            converted[i] = values[i];
    }
    set_fog(name, converted);
}

void APIENTRY hint(GLenum target, GLenum mode)
{
    if (!outside_primitive())
        return;
    unsigned index;
    switch (target) {
    case GL_FOG_HINT: index = 0; break;
    case GL_PERSPECTIVE_CORRECTION_HINT: index = 1; break;
    case GL_POINT_SMOOTH_HINT: index = 2; break;
    case GL_LINE_SMOOTH_HINT: index = 3; break;
    case GL_POLYGON_SMOOTH_HINT: index = 4; break;
    default: set_error(GL_INVALID_ENUM); return;
    }
    if (mode != GL_DONT_CARE && mode != GL_FASTEST && mode != GL_NICEST) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (record_list_command({ListOp::hint, target, mode}))
        return;
    // Hints are advisory; all modes retain the implementation's rendering path.
    current->hints[index] = mode;
}

void APIENTRY clear_depth(GLclampd value)
{
    ListCommand command{ListOp::clear_depth};
    command.plane[0] = value;
    if (outside_primitive() && !record_list_command(std::move(command)))
        current->depth_clear_value = !(value > 0.0) ? 0.0 : value > 1.0 ? 1.0 : value;
}

void APIENTRY clear_stencil(GLint value)
{
    if (outside_primitive() && !record_list_command({ListOp::clear_stencil, static_cast<GLuint>(value)}))
        current->stencil.clear_value = value;
}

void APIENTRY index_mask(GLuint mask)
{
    if (outside_primitive() && !record_list_command({ListOp::index_mask, mask}))
        current->index_write_mask = mask;
}

void APIENTRY stencil_mask(GLuint mask)
{
    if (outside_primitive() && !record_list_command({ListOp::stencil_mask, mask}) &&
        current->stencil.write_mask != mask) {
        current->stencil.write_mask = mask;
        current->invalidate_depth_state();
    }
}

void APIENTRY stencil_func(GLenum func, GLint ref, GLuint mask)
{
    if (!outside_primitive())
        return;
    if (func < GL_NEVER || func > GL_ALWAYS) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    ListCommand command{ListOp::stencil_func, func, mask};
    command.plane[0] = ref;
    if (record_list_command(std::move(command)))
        return;
    auto &state = current->stencil;
    state.ref = std::clamp(ref, 0, current->has_stencil() ? 255 : 0);
    if (state.func != func || state.read_mask != mask) {
        state.func = func;
        state.read_mask = mask;
        current->invalidate_depth_state();
    }
}

void APIENTRY stencil_op(GLenum fail, GLenum depth_fail, GLenum pass)
{
    if (!outside_primitive())
        return;
    if (!stencil_operation(fail) || !stencil_operation(depth_fail) || !stencil_operation(pass)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    ListCommand command{ListOp::stencil_op, fail, depth_fail};
    command.plane[0] = pass;
    if (record_list_command(std::move(command)))
        return;
    auto &state = current->stencil;
    if (state.fail != fail || state.depth_fail != depth_fail || state.pass != pass) {
        state.fail = fail;
        state.depth_fail = depth_fail;
        state.pass = pass;
        current->invalidate_depth_state();
    }
}

void APIENTRY color_mask(GLboolean r, GLboolean g, GLboolean b, GLboolean a)
{
    if (!outside_primitive())
        return;
    const UINT8 mask = (r ? D3D11_COLOR_WRITE_ENABLE_RED : 0) |
                       (g ? D3D11_COLOR_WRITE_ENABLE_GREEN : 0) |
                       (b ? D3D11_COLOR_WRITE_ENABLE_BLUE : 0) |
                       (a ? D3D11_COLOR_WRITE_ENABLE_ALPHA : 0);
    if (!record_list_command({ListOp::color_mask, mask}) && current->color_write_mask != mask) {
        current->color_write_mask = mask;
        current->invalidate_blend_state();
    }
}

void set_buffer(GLenum mode, bool reading)
{
    if (!outside_primitive())
        return;
    auto &state = current->programmable;
    const GLuint id = reading ? state.read_framebuffer : state.draw_framebuffer;
    if (id) {
        if (mode != GL_NONE && (mode < GL_COLOR_ATTACHMENT0 ||
            mode >= GL_COLOR_ATTACHMENT0 + core_color_slots)) { set_error(GL_INVALID_ENUM); return; }
        auto &framebuffer = state.framebuffers.at(id);
        if (reading) framebuffer.read = mode;
        else {
            framebuffer.draw.fill(GL_NONE);
            framebuffer.draw[0] = mode;
        }
        return;
    }
    const bool supported = mode == GL_BACK || mode == GL_BACK_LEFT ||
        (reading && (mode == GL_FRONT || mode == GL_FRONT_LEFT));
    if (!supported && (reading || mode != GL_NONE)) {
        const bool buffer_enum = (mode >= GL_FRONT_LEFT && mode <= GL_AUX3) || mode == GL_NONE;
        set_error(buffer_enum ? GL_INVALID_OPERATION : GL_INVALID_ENUM);
        return;
    }
    if (!record_list_command({reading ? ListOp::read_buffer : ListOp::draw_buffer, mode}))
        (reading ? current->read_buffer : current->draw_buffer) = mode;
}

void APIENTRY draw_buffer(GLenum mode) { set_buffer(mode, false); }
void APIENTRY read_buffer(GLenum mode) { set_buffer(mode, true); }

void APIENTRY scissor(GLint x, GLint y, GLsizei width, GLsizei height)
{
    if (!outside_primitive())
        return;
    if (width < 0 || height < 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    ListCommand command{ListOp::scissor};
    command.plane[0] = x;
    command.plane[1] = y;
    command.plane[2] = width;
    command.plane[3] = height;
    if (!record_list_command(std::move(command)))
        current->scissor = {x, y, width, height, true, current->scissor.enabled};
}

void APIENTRY depth_mask(GLboolean write)
{
    if (!outside_primitive() || record_list_command({ListOp::depth_mask, write}))
        return;
    const bool enabled = write != GL_FALSE;
    if (enabled != current->depth_write) {
        current->depth_write = enabled;
        current->invalidate_depth_state();
    }
}

void APIENTRY depth_func(GLenum func)
{
    if (!outside_primitive())
        return;
    if (func < GL_NEVER || func > GL_ALWAYS) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (func != current->depth_func) {
        current->depth_func = func;
        current->invalidate_depth_state();
    }
}

void APIENTRY clear(GLbitfield mask)
{
    if (!outside_primitive())
        return;
    if (mask & ~(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT |
                 GL_ACCUM_BUFFER_BIT)) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (record_list_command({ListOp::clear, mask}))
        return;
    const GLuint framebuffer = current->programmable.draw_framebuffer;
    const bool color_clear = (mask & GL_COLOR_BUFFER_BIT) &&
        (framebuffer || current->draw_buffer != GL_NONE) && current->color_write_mask;
    const bool depth_clear = (mask & GL_DEPTH_BUFFER_BIT) &&
        current->has_depth() && current->depth_write;
    const UINT8 stencil_mask = static_cast<UINT8>(current->stencil.write_mask);
    const bool stencil_clear = (mask & GL_STENCIL_BUFFER_BIT) && current->has_stencil() && stencil_mask;
    const UINT aspects = (depth_clear ? D3D11_CLEAR_DEPTH : 0) |
                         (stencil_clear ? D3D11_CLEAR_STENCIL : 0);
    BackendLock backing(current->backend, current->drawable, current->handle);
    if ((!color_clear && !aspects) || !prepare_surface())
        return;
    std::optional<ListLock<true>> framebuffer_lock;
    if (framebuffer) framebuffer_lock.emplace(current->list_space->texture_lock);
    CoreSurface surface;
    if (!prepare_core_surface(framebuffer, false, surface)) return;
    if (current->rasterizer_discard) return;
    const D3D11_RECT full = {0, 0, static_cast<LONG>(surface.width), static_cast<LONG>(surface.height)};
    const auto rect = current->scissor.enabled ? current->surface_scissor(surface.width, surface.height) : full;
    if (rect.left == rect.right || rect.top == rect.bottom) return;
    const bool clipped = rect.left || rect.top || rect.right != full.right || rect.bottom != full.bottom;
    auto *queue = current->drawable->immediate;
    const auto clear_target = [&](ID3D11RenderTargetView *target, UINT depth_aspects) {
        if (clipped || ((depth_aspects & D3D11_CLEAR_STENCIL) && stencil_mask != 0xff) ||
            (target && current->color_write_mask != D3D11_COLOR_WRITE_ENABLE_ALL)) {
            const HRESULT hr = current->draw_clear(rect, target, surface.depth, depth_aspects, stencil_mask);
            if (FAILED(hr)) {
                SetLastError(static_cast<DWORD>(hr));
                set_error(GL_INVALID_OPERATION);
                return false;
            }
        } else {
            if (depth_aspects)
                queue->ClearDepthStencilView(surface.depth, depth_aspects,
                    static_cast<FLOAT>(current->depth_clear_value), static_cast<UINT8>(current->stencil.clear_value));
            if (target) queue->ClearRenderTargetView(target, current->color);
        }
        return true;
    };
    if (!framebuffer) {
        auto *target = color_clear ? surface.view : nullptr;
        if (clear_target(target, aspects) && target) current->drawable->has_pixels = true;
        return;
    }
    if (aspects && !clear_target(nullptr, aspects)) return;
    if (color_clear)
        for (const auto &channel : surface.draw_colors)
            if (channel.view && (!clear_target(channel.view, 0) ||
                !store_core_color(channel, surface.width, surface.height))) return;
}

void APIENTRY flush()
{
    if (!outside_primitive())
        return;
    current->flush_binding();
}

D3D11_MAPPED_SUBRESOURCE map_readback(ID3D11Texture2D *stage, ID3D11Resource *source, UINT row_bytes)
{
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    current->drawable->immediate->CopyResource(stage, source);
    HRESULT hr = current->drawable->immediate->Map(stage, 0, D3D11_MAP_READ, 0, &mapped);
    const bool mapped_ok = SUCCEEDED(hr);
    if (mapped_ok)
        hr = current->drawable->device->GetDeviceRemovedReason();
    if (SUCCEEDED(hr) && (!mapped.pData || mapped.RowPitch < row_bytes))
        hr = E_FAIL;
    if (FAILED(hr)) {
        if (mapped_ok)
            current->drawable->immediate->Unmap(stage, 0);
        mapped = {};
        SetLastError(current->drawable->observe_status(static_cast<DWORD>(hr)));
        set_error(GL_INVALID_OPERATION);
    }
    return mapped;
}

// Snapshot the selected color buffer as raw RGBA8 in GL bottom-to-top row order.
// Unlike ReadPixels this helper deliberately does not apply pixel-transfer state.
// The lock covers source selection, CopyResource/Map, the copy, and Unmap so a
// concurrent Present/resize cannot change the front/back resource mid-snapshot.
[[maybe_unused]] bool snapshot_selected_color_rgba(GLint x, GLint y, GLsizei w, GLsizei h,
                                  GLubyte *rgba, size_t rgba_bytes)
{
    if (w < 0 || h < 0) {
        set_error(GL_INVALID_VALUE);
        return false;
    }
    if (size_t(w) > SIZE_MAX / 4 || (w && size_t(h) > SIZE_MAX / (size_t(w) * 4))) {
        set_error(GL_INVALID_VALUE);
        return false;
    }
    const size_t row_bytes = size_t(w) * 4;
    const size_t byte_count = row_bytes * size_t(h);
    if (!w || !h)
        return true;
    if (!rgba || rgba_bytes < byte_count) {
        set_error(GL_INVALID_VALUE);
        return false;
    }

    BackendLock backing(current->backend, current->drawable, current->handle);
    if (!prepare_surface())
        return false;
    const UINT width = current->drawable->width, height = current->drawable->height;
    if (x < 0 || y < 0 || int64_t(x) + w > width || int64_t(y) + h > height) {
        set_error(GL_INVALID_VALUE);
        return false;
    }
    const bool front_color = current->read_buffer == GL_FRONT || current->read_buffer == GL_FRONT_LEFT;
    if (front_color ? !current->drawable->has_front_pixels : !current->drawable->has_pixels) {
        set_error(GL_INVALID_OPERATION);
        return false;
    }
    ID3D11Texture2D *stage = front_color ? current->drawable->front_readback : current->drawable->readback;
    ID3D11Resource *source = front_color ? static_cast<ID3D11Resource *>(current->drawable->front) :
                                           static_cast<ID3D11Resource *>(current->drawable->target);
    auto mapped = map_readback(stage, source, width * 4);
    if (!mapped.pData)
        return false;
    const auto *raw = static_cast<const GLubyte *>(mapped.pData);
    for (GLsizei row = 0; row < h; ++row) {
        const auto *source_row = raw + (height - 1 - static_cast<UINT>(int64_t(y) + row)) * mapped.RowPitch + size_t(x) * 4;
        memcpy(rgba + size_t(row) * row_bytes, source_row, row_bytes);
    }
    current->drawable->immediate->Unmap(stage, 0);
    return true;
}

void APIENTRY finish()
{
    if (!outside_primitive())
        return;
    BackendLock backing(current->backend, current->drawable, current->handle);
    if (current->drawable->loss_error != ERROR_SUCCESS || current->drawable->presenting ||
        current->drawable->recreating || current->drawable->configuring) {
        const auto *drawable = current->drawable;
        SetLastError(!drawable->live_window() ? ERROR_INVALID_WINDOW_HANDLE :
                     drawable->loss_error != ERROR_SUCCESS ? drawable->loss_error : ERROR_BUSY);
        set_error(GL_INVALID_OPERATION);
        return;
    }
    if (current->drawable->has_pixels && map_readback(current->drawable->readback, current->drawable->target, current->drawable->width * 4).pData)
        current->drawable->immediate->Unmap(current->drawable->readback, 0);
}

void APIENTRY pixel_store_i(GLenum name, GLint value)
{
    if (!outside_primitive())
        return;
    GLint *parameter;
    switch (name) {
    // Byte-sized components and the supported non-bitmap transfers need no
    // conversion, but GLU saves and restores these client state flags.
    case GL_PACK_SWAP_BYTES: current->pack.swap_bytes = (value != 0); return;
    case GL_PACK_LSB_FIRST: current->pack.lsb_first = (value != 0); return;
    case GL_UNPACK_SWAP_BYTES: current->unpack.swap_bytes = (value != 0); return;
    case GL_UNPACK_LSB_FIRST: current->unpack.lsb_first = (value != 0); return;
    case GL_UNPACK_ALIGNMENT: parameter = &current->unpack.alignment; break;
    case GL_UNPACK_IMAGE_HEIGHT:
    case GL_UNPACK_SKIP_IMAGES:
        if (!current->core) { set_error(GL_INVALID_ENUM); return; }
        parameter = name == GL_UNPACK_IMAGE_HEIGHT ? &current->unpack.image_height : &current->unpack.skip_images;
        break;
    case GL_UNPACK_ROW_LENGTH: parameter = &current->unpack.row_length; break;
    case GL_UNPACK_SKIP_ROWS: parameter = &current->unpack.skip_rows; break;
    case GL_UNPACK_SKIP_PIXELS: parameter = &current->unpack.skip_pixels; break;
    case GL_PACK_ALIGNMENT: parameter = &current->pack.alignment; break;
    case GL_PACK_ROW_LENGTH: parameter = &current->pack.row_length; break;
    case GL_PACK_SKIP_ROWS: parameter = &current->pack.skip_rows; break;
    case GL_PACK_SKIP_PIXELS: parameter = &current->pack.skip_pixels; break;
    default:
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (value < 0 || ((name == GL_PACK_ALIGNMENT || name == GL_UNPACK_ALIGNMENT) &&
        value != 1 && value != 2 && value != 4 && value != 8)) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    *parameter = value;
}

void APIENTRY pixel_store_f(GLenum name, GLfloat value)
{
    if (!outside_primitive())
        return;
    switch (name) {
    case GL_PACK_SWAP_BYTES: current->pack.swap_bytes = (value != 0.0f); return;
    case GL_PACK_LSB_FIRST: current->pack.lsb_first = (value != 0.0f); return;
    case GL_UNPACK_SWAP_BYTES: current->unpack.swap_bytes = (value != 0.0f); return;
    case GL_UNPACK_LSB_FIRST: current->unpack.lsb_first = (value != 0.0f); return;
    default: break;
    }
    if (name != GL_PACK_ALIGNMENT && name != GL_UNPACK_ALIGNMENT &&
        name != GL_PACK_ROW_LENGTH && name != GL_UNPACK_ROW_LENGTH &&
        name != GL_PACK_SKIP_ROWS && name != GL_UNPACK_SKIP_ROWS &&
        name != GL_PACK_SKIP_PIXELS && name != GL_UNPACK_SKIP_PIXELS) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    // Avoid undefined float-to-integer conversions for NaN, infinity and
    // values outside GLint, and leave the old state intact on rejection.
    if (!std::isfinite(value) || value < static_cast<GLfloat>(INT_MIN) ||
        value >= 2147483648.0f) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    const double rounded = std::floor(static_cast<double>(value) + 0.5);
    if (rounded < INT_MIN || rounded > INT_MAX) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    pixel_store_i(name, static_cast<GLint>(rounded));
}

uint64_t shifted_pixel_index(uint64_t input, const PixelTransferState &transfer)
{
    uint32_t index = static_cast<uint32_t>(input);
    const GLint shift = transfer.index_shift;
    if (shift > 0)
        index = shift >= 32 ? 0 : static_cast<uint32_t>(index << shift);
    else if (shift < 0) {
        const uint32_t amount = shift == INT_MIN ? 32u : static_cast<uint32_t>(-shift);
        index = amount >= 32 ? 0 : index >> amount;
    }
    return static_cast<uint32_t>(index + static_cast<uint32_t>(transfer.index_offset));
}

size_t shifted_float_pixel_map_index(float input, const PixelTransferState &transfer,
                                     size_t map_size)
{
    const uint64_t mask = static_cast<uint64_t>(map_size - 1);
    if (!std::isfinite(input))
        return static_cast<size_t>(static_cast<uint64_t>(transfer.index_offset) & mask);
    if (input == 0.0f)
        return static_cast<size_t>(static_cast<uint64_t>(transfer.index_offset) & mask);

    // Preserve the exact binary GL_FLOAT value through INDEX_SHIFT and the
    // signed INDEX_OFFSET. GL 1.1 leaves the fixed-point fractional precision
    // unspecified; this implementation retains the source float's full exact
    // binary fraction, then rounds the shifted result once for map addressing.
    int exponent = 0;
    const double fraction = std::frexp(std::fabs(static_cast<double>(input)), &exponent);
    const uint64_t significand = static_cast<uint64_t>(std::ldexp(fraction, 24));
    const int64_t power = static_cast<int64_t>(exponent) - 24 + transfer.index_shift;
    const bool negative = std::signbit(input);
    uint64_t modulo = 0;

    if (power >= 0) {
        if (power < 64 && (static_cast<unsigned>(power) < sizeof(size_t) * 8))
            modulo = (significand << static_cast<unsigned>(power)) & mask;
    } else {
        const uint64_t denominator_shift = static_cast<uint64_t>(-power);
        uint64_t quotient = 0, remainder = significand;
        bool increment = false;
        if (denominator_shift < 64) {
            quotient = significand >> static_cast<unsigned>(denominator_shift);
            remainder = significand - (quotient << static_cast<unsigned>(denominator_shift));
            const uint64_t halfway = uint64_t(1) << (static_cast<unsigned>(denominator_shift) - 1);
            increment = negative ? remainder > halfway : remainder >= halfway;
        } else if (denominator_shift == 64) {
            const uint64_t halfway = uint64_t(1) << 63;
            increment = negative ? remainder > halfway : remainder >= halfway;
        }
        modulo = quotient & mask;
        if (increment) modulo = (modulo + 1) & mask;
        if (negative) modulo = (uint64_t(0) - modulo) & mask;
    }

    return static_cast<size_t>((modulo +
        (static_cast<uint64_t>(transfer.index_offset) & mask)) & mask);
}

void apply_color_index_transfer(GLubyte *rgba, uint64_t input_index,
                                const PixelTransferState &transfer,
                                bool index_is_float, float float_index)
{
    const uint64_t index = shifted_pixel_index(input_index, transfer);
    for (unsigned channel = 0; channel < 4; ++channel) {
        const auto &map = current->pixel_maps[2 + channel];
        const size_t address = index_is_float
            ? shifted_float_pixel_map_index(float_index, transfer, map.size)
            : static_cast<size_t>(index & static_cast<uint64_t>(map.size - 1));
        const double value = std::clamp(map.values[address], 0.0, 1.0);
        rgba[channel] = static_cast<GLubyte>(std::lround(value * 255.0));
    }
}

GLubyte apply_stencil_index_transfer(GLubyte input_index,
                                     const PixelTransferState &transfer)
{
    const uint64_t index = shifted_pixel_index(input_index, transfer);
    uint64_t value = index;
    if (transfer.map_stencil) {
        const auto &map = current->pixel_maps[1];
        value = static_cast<uint64_t>(std::max(0.0, map.values[
            static_cast<size_t>(index & static_cast<uint64_t>(map.size - 1))]));
    }
    return static_cast<GLubyte>(value & 0xffu);
}

void APIENTRY pixel_zoom(GLfloat xfactor, GLfloat yfactor)
{
    if (!outside_primitive()) return;
    ListCommand command{};
    command.op = ListOp::pixel_zoom;
    command.values[0] = xfactor;
    command.values[1] = yfactor;
    if (record_list_command(std::move(command))) return;
    current->pixel_transfer.zoom_x = xfactor;
    current->pixel_transfer.zoom_y = yfactor;
}

void APIENTRY pixel_transfer_f(GLenum name, GLfloat value)
{
    if (!outside_primitive())
        return;
    bool real_parameter = false, integer_parameter = false, boolean_parameter = false;
    GLfloat *parameter = nullptr;
    switch (name) {
    case GL_RED_SCALE: parameter = &current->pixel_transfer.red_scale; real_parameter = true; break;
    case GL_GREEN_SCALE: parameter = &current->pixel_transfer.green_scale; real_parameter = true; break;
    case GL_BLUE_SCALE: parameter = &current->pixel_transfer.blue_scale; real_parameter = true; break;
    case GL_ALPHA_SCALE: parameter = &current->pixel_transfer.alpha_scale; real_parameter = true; break;
    case GL_RED_BIAS: parameter = &current->pixel_transfer.red_bias; real_parameter = true; break;
    case GL_GREEN_BIAS: parameter = &current->pixel_transfer.green_bias; real_parameter = true; break;
    case GL_BLUE_BIAS: parameter = &current->pixel_transfer.blue_bias; real_parameter = true; break;
    case GL_ALPHA_BIAS: parameter = &current->pixel_transfer.alpha_bias; real_parameter = true; break;
    case GL_DEPTH_SCALE: parameter = &current->pixel_transfer.depth_scale; real_parameter = true; break;
    case GL_DEPTH_BIAS: parameter = &current->pixel_transfer.depth_bias; real_parameter = true; break;
    default: break;
    }
    GLint *integer = nullptr;
    switch (name) {
    case GL_INDEX_SHIFT: integer = &current->pixel_transfer.index_shift; integer_parameter = true; break;
    case GL_INDEX_OFFSET: integer = &current->pixel_transfer.index_offset; integer_parameter = true; break;
    default: break;
    }
    boolean_parameter = name == GL_MAP_COLOR || name == GL_MAP_STENCIL;
    if (!real_parameter && !integer_parameter && !boolean_parameter) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (integer_parameter) {
        if (!std::isfinite(value) || value < static_cast<GLfloat>(INT_MIN) ||
            value >= 2147483648.0f) {
            set_error(GL_INVALID_VALUE);
            return;
        }
        const double rounded = std::floor(static_cast<double>(value) + 0.5);
        if (rounded < INT_MIN || rounded > INT_MAX) {
            set_error(GL_INVALID_VALUE);
            return;
        }
    }
    ListCommand command{};
    command.op = ListOp::pixel_transfer_f;
    command.first = name;
    command.values[0] = value;
    if (record_list_command(std::move(command)))
        return;
    if (real_parameter) {
        *parameter = value;
    } else if (integer_parameter) {
        *integer = static_cast<GLint>(std::floor(static_cast<double>(value) + 0.5));
    } else if (name == GL_MAP_COLOR) {
        current->pixel_transfer.map_color = value != 0.0f;
    } else {
        current->pixel_transfer.map_stencil = value != 0.0f;
    }
}

enum class PixelMapInput { floating, unsigned_short, unsigned_int };

template<typename Scalar>
double convert_pixel_map_value(int map_index, Scalar value)
{
    if constexpr (std::is_floating_point_v<Scalar>) {
        const double number = value;
        if (map_index == 1)
            return std::isfinite(number) ? std::floor(number + 0.5) : 0.0;
        if (map_index == 0)
            return std::isfinite(number) ? number : 0.0;
        return std::clamp(std::isnan(number) ? 0.0 : number, 0.0, 1.0);
    } else {
        if (map_index < 2)
            return static_cast<double>(value);
        return static_cast<double>(value) /
            static_cast<double>(std::numeric_limits<Scalar>::max());
    }
}

template<typename Scalar>
void pixel_map(GLenum name, GLsizei size, const Scalar *values)
{
    if (!outside_primitive())
        return;
    const int index = pixel_map_index(name);
    if (index < 0) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (size < 1 || size > max_pixel_map_table ||
        (pixel_map_needs_power_of_two(index) &&
         (static_cast<unsigned>(size) & (static_cast<unsigned>(size) - 1)))) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (!values) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    std::array<GLdouble, max_pixel_map_table> converted{};
    for (GLsizei i = 0; i < size; ++i)
        converted[static_cast<size_t>(i)] = convert_pixel_map_value(index, values[i]);

    ListCommand command{};
    command.op = ListOp::pixel_map;
    command.first = name;
    command.pixel_map_size = size;
    command.pixel_map_values.reset(new (std::nothrow) GLdouble[static_cast<size_t>(size)]);
    if (!command.pixel_map_values) {
        set_error(GL_OUT_OF_MEMORY);
        return;
    }
    memcpy(command.pixel_map_values.get(), converted.data(),
           static_cast<size_t>(size) * sizeof(GLdouble));
    if (record_list_command(std::move(command)))
        return;
    store_pixel_map(index, size, converted.data());
}

template<typename Scalar>
void APIENTRY get_pixel_map(GLenum name, Scalar *values)
{
    if (!outside_primitive())
        return;
    const int index = pixel_map_index(name);
    if (index < 0) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (!values) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    const auto &table = current->pixel_maps[static_cast<size_t>(index)];
    for (GLsizei i = 0; i < table.size; ++i) {
        const double value = table.values[i];
        if constexpr (std::is_floating_point_v<Scalar>) {
            values[i] = static_cast<Scalar>(value);
        } else if (index < 2) {
            values[i] = static_cast<Scalar>(std::clamp(std::isnan(value) ? 0.0 : value, 0.0,
                static_cast<double>(std::numeric_limits<Scalar>::max())));
        } else {
            const double bounded = std::clamp(std::isnan(value) ? 0.0 : value, 0.0, 1.0);
            values[i] = static_cast<Scalar>(std::round(
                bounded * static_cast<double>(std::numeric_limits<Scalar>::max())));
        }
    }
}

void APIENTRY pixel_mapfv(GLenum name, GLsizei size, const GLfloat *values)
{
    pixel_map(name, size, values);
}

void APIENTRY pixel_mapuiv(GLenum name, GLsizei size, const GLuint *values)
{
    pixel_map(name, size, values);
}

void APIENTRY pixel_mapusv(GLenum name, GLsizei size, const GLushort *values)
{
    pixel_map(name, size, values);
}

void APIENTRY pixel_transfer_i(GLenum name, GLint value)
{
    if (!outside_primitive())
        return;
    const bool valid = name == GL_INDEX_SHIFT || name == GL_INDEX_OFFSET ||
        name == GL_MAP_COLOR || name == GL_MAP_STENCIL || name == GL_RED_SCALE ||
        name == GL_GREEN_SCALE || name == GL_BLUE_SCALE || name == GL_ALPHA_SCALE ||
        name == GL_RED_BIAS || name == GL_GREEN_BIAS || name == GL_BLUE_BIAS ||
        name == GL_ALPHA_BIAS || name == GL_DEPTH_SCALE || name == GL_DEPTH_BIAS;
    if (!valid) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    ListCommand command{};
    command.op = ListOp::pixel_transfer_i;
    command.first = name;
    command.plane[0] = value;
    if (record_list_command(std::move(command)))
        return;
    switch (name) {
    case GL_INDEX_SHIFT: current->pixel_transfer.index_shift = value; return;
    case GL_INDEX_OFFSET: current->pixel_transfer.index_offset = value; return;
    case GL_MAP_COLOR: current->pixel_transfer.map_color = value != 0; return;
    case GL_MAP_STENCIL: current->pixel_transfer.map_stencil = value != 0; return;
    default: break;
    }
    GLfloat *parameter = nullptr;
    switch (name) {
    case GL_RED_SCALE: parameter = &current->pixel_transfer.red_scale; break;
    case GL_GREEN_SCALE: parameter = &current->pixel_transfer.green_scale; break;
    case GL_BLUE_SCALE: parameter = &current->pixel_transfer.blue_scale; break;
    case GL_ALPHA_SCALE: parameter = &current->pixel_transfer.alpha_scale; break;
    case GL_RED_BIAS: parameter = &current->pixel_transfer.red_bias; break;
    case GL_GREEN_BIAS: parameter = &current->pixel_transfer.green_bias; break;
    case GL_BLUE_BIAS: parameter = &current->pixel_transfer.blue_bias; break;
    case GL_ALPHA_BIAS: parameter = &current->pixel_transfer.alpha_bias; break;
    case GL_DEPTH_SCALE: parameter = &current->pixel_transfer.depth_scale; break;
    case GL_DEPTH_BIAS: parameter = &current->pixel_transfer.depth_bias; break;
    default: set_error(GL_INVALID_ENUM); return;
    }
    *parameter = static_cast<GLfloat>(value);
}

HRESULT create_stencil_readback()
{
    // OSVGPU copies typed D24S8 to a linear staging texture in the
    // same DXGI format family. Its S8Z24 stencil byte is the high byte.
    if (!GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")) {
        D3D11_TEXTURE2D_DESC desc = {};
        desc.Width = current->drawable->width;
        desc.Height = current->drawable->height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R24G8_TYPELESS;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        current->drawable->stencil_byte = 3;
        return current->drawable->device->CreateTexture2D(&desc, nullptr, &current->drawable->stencil_readback);
    }
    // Wine's GL backend can put stencil in the low byte.
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ID3D11Texture2D *sample = nullptr, *stage = nullptr;
    ID3D11DepthStencilView *view = nullptr;
    HRESULT hr = current->drawable->device->CreateTexture2D(&desc, nullptr, &sample);
    if (SUCCEEDED(hr))
        hr = current->drawable->device->CreateDepthStencilView(sample, nullptr, &view);
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (SUCCEEDED(hr))
        hr = current->drawable->device->CreateTexture2D(&desc, nullptr, &stage);
    if (SUCCEEDED(hr)) {
        constexpr BYTE marker = 0xa5;
        current->drawable->immediate->ClearDepthStencilView(view, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL,
                                                   0.0f, marker);
        const auto mapped = map_readback(stage, sample, 4);
        hr = E_FAIL;
        if (mapped.pData) {
            DWORD packed;
            memcpy(&packed, mapped.pData, sizeof(packed));
            current->drawable->immediate->Unmap(stage, 0);
            if (packed == marker || packed == (DWORD(marker) << 24)) {
                current->drawable->stencil_byte = packed == marker ? 0 : 3;
                hr = S_OK;
            }
        }
    }
    if (stage) stage->Release();
    if (view) view->Release();
    if (sample) sample->Release();
    if (FAILED(hr))
        return hr;

    desc.Width = current->drawable->width;
    desc.Height = current->drawable->height;
    return current->drawable->device->CreateTexture2D(&desc, nullptr, &current->drawable->stencil_readback);
}

HRESULT create_depth_readback()
{
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = current->drawable->width;
    desc.Height = current->drawable->height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    const DXGI_FORMAT storage = depth_format(current->pixel_format).storage;
    // Staging copies from depth resources use the typeless member of the same
    // format family, as the calibrated D24S8 readback above does.
    desc.Format = storage == DXGI_FORMAT_D16_UNORM ? DXGI_FORMAT_R16_TYPELESS :
        storage == DXGI_FORMAT_D32_FLOAT ? DXGI_FORMAT_R32_TYPELESS : storage;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return current->drawable->device->CreateTexture2D(&desc, nullptr,
        &current->drawable->stencil_readback);
}

D3D11_MAPPED_SUBRESOURCE map_stencil()
{
    if (!current->drawable->stencil_readback) {
        const HRESULT hr = create_stencil_readback();
        if (FAILED(hr)) {
            SetLastError(static_cast<DWORD>(hr));
            set_error(GL_INVALID_OPERATION);
            return {};
        }
    }
    ID3D11Resource *source = nullptr;
    current->drawable->depth_view->GetResource(&source);
    const auto mapped = map_readback(current->drawable->stencil_readback, source, current->drawable->width * 4);
    source->Release();
    return mapped;
}

bool read_framebuffer_rgba(GLint x, GLint y, GLsizei w, GLsizei h, GLubyte *pixels)
{
    if (w < 0 || h < 0 || !pixels) { set_error(GL_INVALID_VALUE); return false; }
    if (!w || !h) return true;
    if (static_cast<size_t>(w) > SIZE_MAX / 4 / static_cast<size_t>(h)) { set_error(GL_INVALID_VALUE); return false; }
    memset(pixels, 0, static_cast<size_t>(w) * h * 4); // CopyTex source pixels outside framebuffer are zero.
    BackendLock backing(current->backend, current->drawable, current->handle);
    if (!prepare_surface()) return false;
    const UINT fbw = current->drawable->width, fbh = current->drawable->height;
    if (!current->drawable->has_pixels) { set_error(GL_INVALID_OPERATION); return false; }
    const int64_t left = std::max<int64_t>(x, 0), bottom = std::max<int64_t>(y, 0);
    const int64_t right = std::min<int64_t>(static_cast<int64_t>(x) + w, fbw);
    const int64_t top = std::min<int64_t>(static_cast<int64_t>(y) + h, fbh);
    if (right <= left || top <= bottom) return true;
    auto mapped = map_readback(current->drawable->readback, current->drawable->target, fbw * 4);
    if (!mapped.pData) return false;
    const auto *src = static_cast<const BYTE *>(mapped.pData);
    for (int64_t fy = bottom; fy < top; ++fy) {
        const int64_t outrow = fy - y;
        const int64_t srcrow = static_cast<int64_t>(fbh) - 1 - fy;
        const int64_t outcol = left - x;
        memcpy(pixels + (outrow * w + outcol) * 4,
               src + srcrow * mapped.RowPitch + left * 4,
               static_cast<size_t>(right - left) * 4);
    }
    current->drawable->immediate->Unmap(current->drawable->readback, 0);
    return true;
}

D3D11_MAPPED_SUBRESOURCE map_depth()
{
    if (depth_format(current->pixel_format).storage == DXGI_FORMAT_D24_UNORM_S8_UINT)
        return map_stencil();
    if (!current->drawable->stencil_readback) {
        const HRESULT hr = create_depth_readback();
        if (FAILED(hr)) {
            SetLastError(static_cast<DWORD>(hr));
            set_error(GL_INVALID_OPERATION);
            return {};
        }
    }
    ID3D11Resource *source = nullptr;
    current->drawable->depth_view->GetResource(&source);
    const auto mapped = map_readback(current->drawable->stencil_readback, source,
        current->drawable->width * (depth_format(current->pixel_format).bits == 16 ? 2 : 4));
    source->Release();
    return mapped;
}

void APIENTRY read_pixels(GLint x, GLint y, GLsizei w, GLsizei h,
                          GLenum format, GLenum type, GLvoid *pixels)
{
    if (!outside_primitive())
        return;
    const bool stencil = format == GL_STENCIL_INDEX;
    const bool reverse_color = format == GL_BGR || format == GL_BGRA;
    if ((!stencil && !reverse_color && format != GL_RGBA && format != GL_RGB) || type != GL_UNSIGNED_BYTE) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (x < 0 || y < 0 || w < 0 || h < 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (w == 0 || h == 0)
        return;
    if (stencil && !current->has_stencil()) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    if (!pixels) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    // Validate client-memory addressing before initializing the backend. A bad
    // pack span is an API error even when the drawable cannot be prepared.
    const SIZE_T components = stencil ? 1 : (format == GL_RGBA || format == GL_BGRA) ? 4 : 3;
    const SIZE_T row_bytes = static_cast<SIZE_T>(w) * components;
    const SIZE_T alignment = current->pack.alignment;
    const SIZE_T row_length = current->pack.row_length ? current->pack.row_length : w;
    const SIZE_T max_size = static_cast<SIZE_T>(-1);
    const SIZE_T skip_pixels = current->pack.skip_pixels;
    if (row_length > (max_size - alignment + 1) / components ||
        skip_pixels > max_size / components) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    const SIZE_T stride = (row_length * components + alignment - 1) & ~(alignment - 1);
    const SIZE_T skip_bytes = skip_pixels * components;
    const SIZE_T last_row = static_cast<SIZE_T>(current->pack.skip_rows) + h - 1;
    const SIZE_T available = static_cast<SIZE_T>(-1) - reinterpret_cast<ULONG_PTR>(pixels);
    if (row_bytes > available || skip_bytes > available - row_bytes ||
        last_row > (available - skip_bytes - row_bytes) / stride) {
        set_error(GL_INVALID_OPERATION);
        return;
    }

    // A failed initialization leaves zero-sized backing storage, so check its
    // status before using the backing dimensions to validate the rectangle.
    BackendLock backing(current->backend, current->drawable, current->handle);
    if (!prepare_surface())
        return;
    const GLuint framebuffer = current->programmable.read_framebuffer;
    std::optional<ListLock<true>> framebuffer_lock;
    if (framebuffer) framebuffer_lock.emplace(current->list_space->texture_lock);
    CoreSurface surface;
    if (!prepare_core_surface(framebuffer, true, surface)) return;
    if (framebuffer && (stencil || !surface.target)) { set_error(GL_INVALID_OPERATION); return; }
    const UINT width = surface.width, height = surface.height;
    if (x > static_cast<GLint>(width) ||
        y > static_cast<GLint>(height) || w > static_cast<GLint>(width) - x ||
        h > static_cast<GLint>(height) - y) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    const bool front_color = !framebuffer && !stencil &&
        (current->read_buffer == GL_FRONT || current->read_buffer == GL_FRONT_LEFT);
    if (!framebuffer && !stencil && (front_color ? !current->drawable->has_front_pixels : !current->drawable->has_pixels)) {
        set_error(GL_INVALID_OPERATION);
        return;
    }

    const auto mapped = stencil ? map_stencil() : front_color ?
        map_readback(current->drawable->front_readback, current->drawable->front, width * 4) :
        map_readback(surface.staging, surface.target, width * 4);
    if (!mapped.pData)
        return;
    const auto *src = static_cast<const BYTE *>(mapped.pData);
    auto *dst = static_cast<BYTE *>(pixels) + current->pack.skip_rows * stride + skip_bytes;
    for (GLint row = 0; row < h; ++row) {
        const auto *source = src + (height - 1 - y - row) * mapped.RowPitch + x * 4;
        auto *destination = dst + static_cast<SIZE_T>(row) * stride;
        if (components == 4) {
            memcpy(destination, source, row_bytes);
        } else if (stencil) {
            for (GLint col = 0; col < w; ++col)
                destination[col] = apply_stencil_index_transfer(
                    source[col * 4 + current->drawable->stencil_byte], current->pixel_transfer);
        } else {
            for (GLint col = 0; col < w; ++col)
                memcpy(destination + col * 3, source + col * 4, 3);
        }
        if (!stencil) {
            for (GLint col = 0; col < w; ++col) {
                GLubyte rgba[4] = {destination[col * components],
                    destination[col * components + 1], destination[col * components + 2],
                    components == 4 ? destination[col * components + 3] : source[col * 4 + 3]};
                apply_color_pixel_transfer(rgba, 1, current->pixel_transfer);
                if (reverse_color) std::swap(rgba[0], rgba[2]);
                const unsigned channels = components == 4 ? 4 : 3;
                for (unsigned channel = 0; channel < channels; ++channel)
                    destination[col * components + channel] = rgba[channel];
            }
        }
    }
    current->drawable->immediate->Unmap(stencil ? current->drawable->stencil_readback :
        front_color ? current->drawable->front_readback : surface.staging, 0);
}

void copy_pixels_execute(GLint source_x, GLint source_y, GLsizei w, GLsizei h, GLenum type)
{
    if (type != GL_COLOR && type != GL_DEPTH && type != GL_STENCIL) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (w < 0 || h < 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    const bool depth = type == GL_DEPTH;
    const bool stencil = type == GL_STENCIL;
    if ((depth && !current->has_depth()) || (stencil && !current->has_stencil())) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    if (!w || !h || !current->raster_position.valid ||
        current->pixel_transfer.zoom_x == 0 || current->pixel_transfer.zoom_y == 0)
        return;
    if ((depth || stencil) && !current->drawable->depth_view) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    const size_t width = static_cast<size_t>(w), height = static_cast<size_t>(h);
    if (height && width > SIZE_MAX / height) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    const size_t count = width * height;
    if (!stencil && count > SIZE_MAX / (4 * sizeof(GLfloat))) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    std::unique_ptr<GLfloat[]> rgba_or_depth;
    std::unique_ptr<GLuint[]> indices;
    if (stencil)
        indices.reset(new (std::nothrow) GLuint[count]{});
    else
        rgba_or_depth.reset(new (std::nothrow) GLfloat[count * (depth ? 1 : 4)]{});
    if ((stencil && !indices) || (!stencil && !rgba_or_depth)) {
        set_error(GL_OUT_OF_MEMORY);
        return;
    }

    {
        BackendLock backing(current->backend, current->drawable, current->handle);
        if (!prepare_surface())
            return;
        const UINT drawable_width = current->drawable->width;
        const UINT drawable_height = current->drawable->height;
        const bool source_intersects = int64_t(source_x) < drawable_width &&
            int64_t(source_y) < drawable_height &&
            int64_t(source_x) + w > 0 && int64_t(source_y) + h > 0;
        if (source_intersects) {
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            ID3D11Texture2D *stage = current->drawable->readback;
            if (depth || stencil) {
                mapped = stencil ? map_stencil() : map_depth();
            } else if (current->read_buffer == GL_FRONT || current->read_buffer == GL_FRONT_LEFT) {
                if (!current->drawable->has_front_pixels)
                    return;
                mapped = map_readback(current->drawable->front_readback,
                    current->drawable->front, drawable_width * 4);
            } else {
                mapped = map_readback(stage, current->drawable->target, drawable_width * 4);
            }
            if (!mapped.pData)
                return;
            const auto *raw = static_cast<const BYTE *>(mapped.pData);
            for (GLsizei row = 0; row < h; ++row) {
                const int64_t gl_y = int64_t(source_y) + row;
                if (gl_y < 0 || gl_y >= drawable_height)
                    continue; // Out-of-window source values are undefined by GL.
                const BYTE *source_row = raw + (drawable_height - 1 - static_cast<UINT>(gl_y)) * mapped.RowPitch;
                for (GLsizei col = 0; col < w; ++col) {
                    const int64_t gl_x = int64_t(source_x) + col;
                    if (gl_x < 0 || gl_x >= drawable_width)
                        continue;
                    const size_t i = size_t(row) * width + static_cast<size_t>(col);
                    const BYTE *pixel = source_row + static_cast<size_t>(gl_x) * 4;
                    if (stencil) {
                        indices[i] = pixel[current->drawable->stencil_byte];
                    } else if (depth) {
                        double value = 0;
                        switch (depth_format(current->pixel_format).storage) {
                        case DXGI_FORMAT_D16_UNORM: {
                            uint16_t depth_value = 0;
                            memcpy(&depth_value, source_row + static_cast<size_t>(gl_x) * 2, sizeof(depth_value));
                            value = double(depth_value) / 65535.0;
                            break;
                        }
                        case DXGI_FORMAT_D32_FLOAT: {
                            float depth_value = 0;
                            memcpy(&depth_value, source_row + static_cast<size_t>(gl_x) * 4, sizeof(depth_value));
                            value = std::isfinite(depth_value) ? depth_value : 0.0;
                            break;
                        }
                        default: {
                            uint32_t packed = 0;
                            memcpy(&packed, pixel, sizeof(packed));
                            const uint32_t depth_value = current->drawable->stencil_byte == 0 ?
                                packed >> 8 : packed & 0x00ffffffu;
                            value = double(depth_value) / 16777215.0;
                            break;
                        }
                        }
                        rgba_or_depth[i] = static_cast<GLfloat>(std::clamp(value, 0.0, 1.0));
                    } else {
                        for (unsigned channel = 0; channel < 4; ++channel)
                            rgba_or_depth[i * 4 + channel] = pixel_normalize(pixel[channel]);
                    }
                }
            }
            ID3D11Texture2D *mapped_stage = (depth || stencil) ? current->drawable->stencil_readback :
                (current->read_buffer == GL_FRONT || current->read_buffer == GL_FRONT_LEFT) ?
                    current->drawable->front_readback : current->drawable->readback;
            current->drawable->immediate->Unmap(mapped_stage, 0);
        }
    }

    // The framebuffer read above snapshots the complete source before any
    // destination writes, so overlapping source and destination rectangles
    // have stable copy semantics in either direction.
    const GLenum draw_format = depth ? GL_DEPTH_COMPONENT :
        stencil ? GL_STENCIL_INDEX : GL_RGBA;
    draw_pixels_decoded(w, h, draw_format, rgba_or_depth.get(), indices.get());
}

void APIENTRY copy_pixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum type)
{
    if (!outside_primitive()) return;
    if (w < 0 || h < 0) { set_error(GL_INVALID_VALUE); return; }
    ListCommand command{ListOp::copy_pixels, type};
    command.pixel_width = w;
    command.pixel_height = h;
    command.copy_x = x;
    command.copy_y = y;
    if (record_list_command(std::move(command))) return;
    if (type != GL_COLOR && type != GL_STENCIL && type != GL_DEPTH) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if ((type == GL_DEPTH && !current->has_depth()) ||
        (type == GL_STENCIL && !current->has_stencil())) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    if (current->selection.mode == GL_SELECT) return;
    if (current->selection.mode == GL_FEEDBACK) {
        if (current->raster_position.valid)
            feedback_emit_raster(GL_COPY_PIXEL_TOKEN);
        return;
    }
    if (current->selection.mode != GL_RENDER) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    copy_pixels_execute(x, y, w, h, type);
}

void APIENTRY get_tex_image(GLenum target, GLint level, GLenum format, GLenum type, GLvoid *pixels)
{
    if (!outside_primitive()) return;
    if (target != GL_TEXTURE_1D && target != GL_TEXTURE_2D) {set_error(GL_INVALID_ENUM);return;}
    if (level < 0 || level >= static_cast<GLint>(max_texture_levels)) {set_error(GL_INVALID_VALUE);return;}
    const bool red_integer = current->core && target == GL_TEXTURE_2D &&
                             format == GL_RED_INTEGER && type == GL_UNSIGNED_INT;
    unsigned channels[4]={}, components=1;
    switch (format) {
    case GL_RED_INTEGER: if (!red_integer) { set_error(GL_INVALID_ENUM); return; } break;
    case GL_RED: channels[0]=0;break;
    case GL_GREEN: channels[0]=1;break;
    case GL_BLUE: channels[0]=2;break;
    case GL_ALPHA: channels[0]=3;break;
    case GL_RGB: components=3;channels[1]=1;channels[2]=2;break;
    case GL_RGBA: components=4;channels[1]=1;channels[2]=2;channels[3]=3;break;
    case GL_LUMINANCE: channels[0]=4;break;
    case GL_LUMINANCE_ALPHA: components=2;channels[0]=4;channels[1]=3;break;
    default: set_error(GL_INVALID_ENUM);return;
    }
    unsigned bytes;
    switch (type) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: bytes=1;break;
    case GL_SHORT: case GL_UNSIGNED_SHORT: bytes=2;break;
    case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: bytes=4;break;
    default: set_error(GL_INVALID_ENUM);return;
    }
    ListLock<false> lock(current->list_space->texture_lock);
    const auto &image=current->texture(target).levels[level];
    if (!image.width || !image.height || !image.rgba()) return;
    if (red_integer != (image.requested_format == GL_R32UI)) {
        set_error(GL_INVALID_OPERATION); return;
    }
    if (!pixels) {set_error(GL_INVALID_OPERATION);return;}
    const bool one_dimensional = target == GL_TEXTURE_1D;
    const size_t pixel_bytes=components*bytes;
    const size_t alignment=one_dimensional ? 1 : current->pack.alignment;
    const size_t row_length=one_dimensional ? image.width :
        (current->pack.row_length?size_t(current->pack.row_length):image.width);
    const size_t skip=size_t(current->pack.skip_pixels), maximum=SIZE_MAX;
    if (!alignment || (alignment&(alignment-1)) ||
        row_length>(maximum-alignment+1)/pixel_bytes || skip>maximum/pixel_bytes) {
        set_error(GL_INVALID_OPERATION);return;
    }
    const size_t stride=one_dimensional ? row_length*pixel_bytes :
        (row_length*pixel_bytes+alignment-1)&~(alignment-1);
    const size_t row_bytes=size_t(image.width)*pixel_bytes, skip_bytes=skip*pixel_bytes;
    const size_t skip_rows=one_dimensional ? 0 : size_t(current->pack.skip_rows);
    const size_t last_row=skip_rows+image.height-1;
    const size_t available=UINTPTR_MAX-reinterpret_cast<uintptr_t>(pixels);
    if (!stride || row_bytes>available || skip_bytes>available-row_bytes ||
        last_row>(available-skip_bytes-row_bytes)/stride) {
        set_error(GL_INVALID_OPERATION);return;
    }
    auto *output=static_cast<GLubyte*>(pixels)+skip_rows*stride+skip_bytes;
    if (red_integer) {
        for (UINT y = 0; y < image.height; ++y) {
            const auto *source = image.rgba() + size_t(y) * row_bytes;
            auto *destination = output + size_t(y) * stride;
            memcpy(destination, source, row_bytes);
            if (current->pack.swap_bytes)
                for (UINT x = 0; x < image.width; ++x)
                    std::reverse(destination + size_t(x) * 4, destination + size_t(x + 1) * 4);
        }
        return;
    }
    // This query is immediate and deliberately bypasses pixel-transfer state.
    for (UINT y=0;y<image.height;++y) for (UINT x=0;x<image.width;++x) {
        const auto *source=image.rgba()+(size_t(y)*image.width+x)*4;
        // GL 1.1 table 6.1 query expansion differs from texture sampling.
        unsigned rgba[5]={source[0],source[1],source[2],source[3],0};
        switch (texture_logical_format(image)) {
        case GL_ALPHA: rgba[0]=rgba[1]=rgba[2]=0; break;
        case GL_LUMINANCE: case GL_INTENSITY:
            rgba[1]=rgba[2]=0; rgba[3]=255; break;
        case GL_LUMINANCE_ALPHA: rgba[1]=rgba[2]=0; break;
        case GL_RGB: rgba[3]=255; break;
        default: break;
        }
        rgba[4]=std::min(255u,rgba[0]+rgba[1]+rgba[2]);
        auto *destination=output+size_t(y)*stride+size_t(x)*pixel_bytes;
        for (unsigned c=0;c<components;++c) {
            const double normalized=double(rgba[channels[c]])/255.0;
            GLubyte encoded[4];
            if (type==GL_FLOAT) {
                const GLfloat value=static_cast<GLfloat>(normalized);memcpy(encoded,&value,4);
            } else {
                const double limit=bytes==1?255.0:bytes==2?65535.0:4294967295.0;
                const bool is_signed=type==GL_BYTE||type==GL_SHORT||type==GL_INT;
                const double value=std::round(is_signed?(limit*normalized-1.0)*.5:limit*normalized);
                const GLuint integer=is_signed?static_cast<GLuint>(static_cast<GLint>(value)):static_cast<GLuint>(value);
                memcpy(encoded,&integer,bytes);
            }
            if (current->pack.swap_bytes && bytes>1) std::reverse(encoded,encoded+bytes);
            memcpy(destination+c*bytes,encoded,bytes);
        }
    }
}

DisplayList **find_list(GLuint name)
{
    auto **link = &current->list_space->lists;
    while (*link && (*link)->name != name)
        link = &(*link)->next;
    return link;
}

GLuint APIENTRY gen_lists(GLsizei range)
{
    if (recording_primitive()) {
        set_error(GL_INVALID_OPERATION);
        return 0;
    }
    if (range < 0) {
        set_error(GL_INVALID_VALUE);
        return 0;
    }
    if (!range)
        return 0;
    ListLock<true> lock(*current->list_space);
    uint64_t first = 1;
    for (auto *list = current->list_space->lists; list;) {
        if (list->name >= first && list->name - first < static_cast<GLuint>(range)) {
            first = uint64_t(list->name) + 1;
            list = current->list_space->lists;
        } else {
            list = list->next;
        }
    }
    if (first + range - 1 > UINT_MAX)
        return 0;
    DisplayList *pending = nullptr;
    for (GLsizei i = 0; i < range; ++i) {
        auto *list = new (std::nothrow) DisplayList{static_cast<GLuint>(first + i), pending};
        if (!list) {
            while (pending) {
                auto *next = pending->next;
                delete pending;
                pending = next;
            }
            set_error(GL_OUT_OF_MEMORY);
            return 0;
        }
        pending = list;
    }
    *find_list(0) = pending;
    return static_cast<GLuint>(first);
}

void APIENTRY new_list(GLuint name, GLenum mode)
{
    if (current->compiling || current->drawing) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    if (!name || (mode != GL_COMPILE && mode != GL_COMPILE_AND_EXECUTE)) {
        set_error(name ? GL_INVALID_ENUM : GL_INVALID_VALUE);
        return;
    }
    ListLock<true> lock(*current->list_space);
    auto **link = find_list(name);
    if (!*link)
        *link = new (std::nothrow) DisplayList{name};
    if (!*link) {
        set_error(GL_OUT_OF_MEMORY);
        return;
    }
    current->compiling = name;
    current->compile_execute = mode == GL_COMPILE_AND_EXECUTE;
    current->compile_drawing = current->compile_failed = false;
}

void APIENTRY end_list()
{
    if (!current->compiling || current->compile_drawing || current->drawing) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    auto &pending = current->pending_list;
    if (!current->compile_failed) {
        ListLock<true> lock(*current->list_space);
        auto **link = find_list(current->compiling);
        auto *previous = *link;
        // Published commands are immutable. Replace a defined list even if
        // another context is still replaying it. A peer may also have removed
        // the name since recording began.
        auto *list = previous && !previous->defined ? previous :
            new (std::nothrow) DisplayList{current->compiling};
        if (list) {
            std::swap(list->commands, pending.commands);
            list->count = pending.count;
            list->capacity = pending.capacity;
            list->payload_bytes = pending.payload_bytes;
            list->defined = true;
            if (previous && previous != list) {
                list->next = previous->next;
                previous->release();
            }
            *link = list;
        } else {
            set_error(GL_OUT_OF_MEMORY);
        }
    }
    delete[] pending.commands;
    pending.commands = nullptr;
    pending.count = pending.capacity = pending.payload_bytes = 0;
    current->compiling = 0;
}

template <typename Fetch>
void submit_array_draw(GLenum mode, GLsizei count, unsigned attributes, Fetch fetch)
{
    if (!outside_primitive())
        return;
    // The current value after an enabled array draw is unspecified. Preserve the incoming value.
    const GLfloat saved_fog_coord = current->fog_coord;
    const Vec3 saved_normal = current->normal;
    const bool saved_edge = current->edge;
    GLfloat saved_uv[4], saved_color[4];
    memcpy(saved_uv, current->uv, sizeof(saved_uv));
    memcpy(saved_color, current->vertex_color, sizeof(saved_color));
    // Keep single-batch draws intact, including strips at the original limit.
    const UINT limit = static_cast<UINT>(count) <= primitive_vertex_limit(mode)
        ? static_cast<UINT>(count) : primitive_batch_limit(mode);
    begin_draw(mode);
    for (GLsizei i = 0; i < count; ++i) {
        if (current->vertex_count == limit && !continue_primitive()) {
            current->draw_failed = true;
            break;
        }
        const ArrayVertex vertex = fetch(i);
        if (attributes & array_texcoord)
            memcpy(current->uv, vertex.uv, sizeof(vertex.uv));
        if (attributes & array_color)
            memcpy(current->vertex_color, vertex.color, sizeof(vertex.color));
        if (attributes & array_fog)
            current->fog_coord = vertex.fog_coord;
        if (attributes & array_normal)
            current->normal = vertex.normal;
        if (attributes & array_edge)
            current->edge = vertex.edge != GL_FALSE;
        emit_vertex(vertex.position[0], vertex.position[1], vertex.position[2], vertex.position[3]);
        if (current->draw_failed)
            break;
    }
    current->fog_coord = saved_fog_coord;
    current->normal = saved_normal;
    current->edge = saved_edge;
    memcpy(current->uv, saved_uv, sizeof(saved_uv));
    memcpy(current->vertex_color, saved_color, sizeof(saved_color));
    end_draw();
}

void APIENTRY push_attrib(GLbitfield mask)
{
    if (!outside_primitive() || record_list_command({ListOp::push_attrib, mask}))
        return;
    if (current->attrib_depth == max_attrib_depth) {
        set_error(GL_STACK_OVERFLOW);
        return;
    }
    // Save the groups this ICD implements, including when selected by GL_ALL_ATTRIB_BITS.
    auto &saved = current->attribs[current->attrib_depth++];
    saved.mask = mask;
    if (mask & GL_HINT_BIT)
        saved.hints = current->hints;
    if (mask & GL_EVAL_BIT) {
        saved.grid1 = current->grid1;
        std::copy_n(current->grid2, 2, saved.grid2);
    }
    if (mask & GL_EVAL_BIT) {
        for (unsigned i = 0; i < saved.maps1_enabled.size(); ++i)
            saved.maps1_enabled[i] = current->maps1[i].enabled;
        for (unsigned i = 0; i < saved.maps2_enabled.size(); ++i)
            saved.maps2_enabled[i] = current->maps2[i].enabled;
        saved.auto_normal = current->auto_normal;
    }
    if (mask & GL_LIST_BIT)
        saved.list_base = current->list_base;
    if (mask & GL_VIEWPORT_BIT) {
        saved.depth_range = current->depth_range;
        saved.viewport_set = current->viewport_set;
        saved.viewport_x = current->viewport_x; saved.viewport_y = current->viewport_y;
        saved.viewport_width = current->viewport_width; saved.viewport_height = current->viewport_height;
    }
    if (mask & GL_POLYGON_STIPPLE_BIT)
        saved.stipple = current->stipple;
    if (mask & GL_LINE_BIT) {
        saved.line_stipple_enabled = current->line_stipple_enabled;
        saved.line_stipple_factor = current->line_stipple_factor;
        saved.line_stipple_pattern = current->line_stipple_pattern;
        saved.line_width = current->line_width;
    }
    if (mask & GL_POLYGON_BIT) {
        saved.cull = current->cull; saved.cull_face = current->cull_face; saved.front_face = current->front_face;
        saved.stipple_enabled = current->stipple_enabled;
        saved.polygon_offset = current->polygon_offset;
        std::copy_n(current->polygon_mode, 2, saved.polygon_mode);
    }
    if (mask & GL_POINT_BIT)
        saved.point_size = current->point_size;
    if (mask & GL_SCISSOR_BIT)
        saved.scissor = current->scissor;
    if (mask & GL_DEPTH_BUFFER_BIT) {
        saved.depth_write = current->depth_write;
        saved.depth_test = current->depth_test;
        saved.depth_clear_value = current->depth_clear_value;
        saved.depth_func = current->depth_func;
    }
    if (mask & GL_ACCUM_BUFFER_BIT)
        std::copy_n(current->accum_clear_value, 4, saved.accum_clear_value);
    if (mask & GL_STENCIL_BUFFER_BIT)
        saved.stencil = current->stencil;
    if (mask & GL_COLOR_BUFFER_BIT) {
        std::copy_n(current->color, 4, saved.color_clear_value);
        saved.blend = current->blend;
        saved.color_logic_op = current->color_logic_op;
        saved.index_logic_op = current->index_logic_op;
        saved.logic_op = current->logic_op;
        saved.blend_src = current->blend_src;
        saved.blend_dst = current->blend_dst;
        saved.index_write_mask = current->index_write_mask;
        saved.clear_index = current->clear_index;
        saved.alpha_test = current->alpha_test;
        saved.color_write_mask = current->color_write_mask;
        saved.draw_buffer = current->draw_buffer;
    }
    if (mask & GL_PIXEL_MODE_BIT) {
        saved.read_buffer = current->read_buffer;
        saved.pixel_transfer = current->pixel_transfer;
        saved.pixel_maps = current->pixel_maps;
    }
    if (mask & GL_TEXTURE_BIT) {
        std::copy_n(current->texgen, 4, saved.texgen);
        saved.texture_env = current->texture_env;
        std::copy_n(current->texture_env_color, 4, saved.texture_env_color);
    }
    if (mask & GL_TRANSFORM_BIT) {
        saved.matrix_mode = current->matrix_mode; saved.normalize = current->normalize;
        memcpy(saved.eye_plane, current->eye_plane, sizeof(saved.eye_plane));
        memcpy(saved.clip_plane_enabled, current->clip_plane_enabled,
               sizeof(saved.clip_plane_enabled));
    }
    if (mask & GL_CURRENT_BIT) {
        saved.color_index = current->color_index;
        saved.edge = current->edge;
        saved.raster_position = current->raster_position;
        saved.fog_coord = current->fog_coord;
        memcpy(saved.color, current->vertex_color, sizeof(saved.color));
        memcpy(saved.uv, current->uv, sizeof(saved.uv));
        saved.normal = current->normal;
    }
    if (mask & GL_FOG_BIT) {
        saved.fog = current->fog;
        saved.fog_index = current->fog_index;
        saved.fog_enabled = current->fog_enabled;
    }
    if (mask & GL_LIGHTING_BIT) {
        saved.lighting = current->lighting;
        saved.two_sided = current->two_sided;
        saved.local_viewer = current->local_viewer;
        std::copy_n(current->scene_ambient, 4, saved.scene_ambient);
        saved.shade = current->shade;
        saved.color_material = current->color_material;
        saved.color_material_face = current->color_material_face;
        saved.color_material_mode = current->color_material_mode;
        saved.front_material = current->front_material;
        saved.back_material = current->back_material;
        memcpy(saved.light_state, current->lights, sizeof(saved.light_state));
    }
    if (mask & GL_ENABLE_BIT) {
        for (unsigned i = 0; i < ARRAYSIZE(saved_enables); ++i)
            saved.enables[i] = *current->capability(saved_enables[i]);
        for (unsigned i = 0; i < light_count; ++i)
            saved.lights[i] = current->lights[i].enabled;
    }
}

void APIENTRY pop_attrib()
{
    if (!outside_primitive() || record_list_command({ListOp::pop_attrib}))
        return;
    if (!current->attrib_depth) {
        set_error(GL_STACK_UNDERFLOW);
        return;
    }
    const auto &saved = current->attribs[--current->attrib_depth];
    if (saved.mask & GL_HINT_BIT)
        current->hints = saved.hints;
    if (saved.mask & GL_EVAL_BIT) {
        current->grid1 = saved.grid1;
        std::copy_n(saved.grid2, 2, current->grid2);
    }
    if (saved.mask & GL_EVAL_BIT) {
        // Map definitions are not part of GL_EVAL_BIT; restore only enables.
        for (unsigned i = 0; i < saved.maps1_enabled.size(); ++i)
            current->maps1[i].enabled = saved.maps1_enabled[i];
        for (unsigned i = 0; i < saved.maps2_enabled.size(); ++i)
            current->maps2[i].enabled = saved.maps2_enabled[i];
        current->auto_normal = saved.auto_normal;
    }
    if (saved.mask & GL_LIST_BIT)
        current->list_base = saved.list_base;
    if (saved.mask & GL_VIEWPORT_BIT) {
        current->depth_range = saved.depth_range;
        current->viewport_set = saved.viewport_set;
        current->viewport_x = saved.viewport_x; current->viewport_y = saved.viewport_y;
        current->viewport_width = saved.viewport_width; current->viewport_height = saved.viewport_height;
    }
    if (saved.mask & GL_POLYGON_STIPPLE_BIT)
        current->stipple = saved.stipple;
    if (saved.mask & GL_LINE_BIT) {
        current->line_stipple_enabled = saved.line_stipple_enabled;
        current->line_stipple_factor = saved.line_stipple_factor;
        current->line_stipple_pattern = saved.line_stipple_pattern;
        current->line_width = saved.line_width;
    }
    if (saved.mask & GL_POLYGON_BIT) {
        current->cull = saved.cull; current->cull_face = saved.cull_face; current->front_face = saved.front_face;
        current->stipple_enabled = saved.stipple_enabled;
        current->set_polygon_offset(saved.polygon_offset.factor, saved.polygon_offset.units, saved.polygon_offset.clamp);
        current->polygon_offset.enabled = saved.polygon_offset.enabled;
        std::copy_n(saved.polygon_mode, 2, current->polygon_mode);
    }
    if (saved.mask & GL_POINT_BIT)
        current->point_size = saved.point_size;
    if (saved.mask & GL_SCISSOR_BIT)
        current->scissor = saved.scissor;
    if (saved.mask & GL_DEPTH_BUFFER_BIT) {
        current->depth_write = saved.depth_write;
        current->depth_test = saved.depth_test;
        current->depth_clear_value = saved.depth_clear_value;
        current->depth_func = saved.depth_func;
        current->invalidate_depth_state();
    }
    if (saved.mask & GL_ACCUM_BUFFER_BIT)
        std::copy_n(saved.accum_clear_value, 4, current->accum_clear_value);
    if (saved.mask & GL_STENCIL_BUFFER_BIT) {
        current->stencil = saved.stencil;
        current->invalidate_depth_state();
    }
    if (saved.mask & GL_COLOR_BUFFER_BIT) {
        std::copy_n(saved.color_clear_value, 4, current->color);
        current->blend = saved.blend;
        current->color_logic_op = saved.color_logic_op;
        current->index_logic_op = saved.index_logic_op;
        current->logic_op = saved.logic_op;
        current->blend_src = saved.blend_src;
        current->blend_dst = saved.blend_dst;
        current->index_write_mask = saved.index_write_mask;
        current->clear_index = saved.clear_index;
        current->alpha_test = saved.alpha_test;
        current->color_write_mask = saved.color_write_mask;
        current->draw_buffer = saved.draw_buffer;
        current->invalidate_blend_state();
    }
    if (saved.mask & GL_PIXEL_MODE_BIT) {
        current->read_buffer = saved.read_buffer;
        current->pixel_transfer = saved.pixel_transfer;
        current->pixel_maps = saved.pixel_maps;
    }
    if (saved.mask & GL_TEXTURE_BIT) {
        std::copy_n(saved.texgen, 4, current->texgen);
        current->texture_env = saved.texture_env;
        std::copy_n(saved.texture_env_color, 4, current->texture_env_color);
    }
    if (saved.mask & GL_TRANSFORM_BIT) {
        current->matrix_mode = saved.matrix_mode; current->normalize = saved.normalize;
        memcpy(current->eye_plane, saved.eye_plane, sizeof(saved.eye_plane));
        memcpy(current->clip_plane_enabled, saved.clip_plane_enabled,
               sizeof(saved.clip_plane_enabled));
    }
    if (saved.mask & GL_CURRENT_BIT) {
        current->color_index = saved.color_index;
        current->edge = saved.edge;
        current->raster_position = saved.raster_position;
        current->fog_coord = saved.fog_coord;
        memcpy(current->vertex_color, saved.color, sizeof(saved.color));
        memcpy(current->uv, saved.uv, sizeof(saved.uv));
        current->normal = saved.normal;
    }
    if (saved.mask & GL_FOG_BIT) {
        current->fog = saved.fog;
        current->fog_index = saved.fog_index;
        current->fog_enabled = saved.fog_enabled;
    }
    if (saved.mask & GL_ENABLE_BIT) {
        current->invalidate_depth_state();
        current->invalidate_blend_state();
        const bool tracked = current->color_material;
        for (unsigned i = 0; i < ARRAYSIZE(saved_enables); ++i)
            *current->capability(saved_enables[i]) = saved.enables[i];
        if (!tracked && !(saved.mask & GL_LIGHTING_BIT))
            update_color_material();
        for (unsigned i = 0; i < light_count; ++i)
            current->lights[i].enabled = saved.lights[i];
    }
    if (saved.mask & GL_LIGHTING_BIT) {
        const bool selector_changed = current->color_material_face != saved.color_material_face ||
                                      current->color_material_mode != saved.color_material_mode;
        current->lighting = saved.lighting;
        current->two_sided = saved.two_sided;
        current->local_viewer = saved.local_viewer;
        std::copy_n(saved.scene_ambient, 4, current->scene_ambient);
        current->shade = saved.shade;
        current->color_material = saved.color_material;
        current->color_material_face = saved.color_material_face;
        current->color_material_mode = saved.color_material_mode;
        current->front_material = saved.front_material;
        current->back_material = saved.back_material;
        // Restoring a different selector also restores its saved material values.
        if (!selector_changed)
            update_color_material();
        memcpy(current->lights, saved.light_state, sizeof(saved.light_state));
    }
}

void copy_texture_image(GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLint);
void copy_texture_subimage(GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei);

void replay_list(GLuint name)
{
    if (current->list_depth >= max_list_nesting)
        return;
    auto release = [](DisplayList *list) { list->release(); };
    std::unique_ptr<DisplayList, decltype(release)> list(nullptr, release);
    {
        ListLock<false> lock(*current->list_space);
        auto *found = *find_list(name);
        if (!found || !found->defined)
            return;
        found->retain();
        list.reset(found);
    }
    // Commands can enter DXGI and wait on a peer publishing a list. Pin only
    // this definition across playback. Nested calls resolve their own names.
    ++current->list_depth;
    for (size_t i = 0; i < list->count; ++i) {
        const auto &command = list->commands[i];
        const auto *v = command.values;
        switch (command.op) {
        case ListOp::viewport:
            viewport(static_cast<GLint>(command.plane[0]), static_cast<GLint>(command.plane[1]),
                     static_cast<GLsizei>(command.plane[2]), static_cast<GLsizei>(command.plane[3]));
            break;
        case ListOp::line_stipple: line_stipple(static_cast<GLint>(command.first), static_cast<GLushort>(command.second)); break;
        case ListOp::polygon_offset: polygon_offset(v[0], v[1]); break;
        case ListOp::front_face: front_face(command.first); break;
        case ListOp::polygon_mode: polygon_mode(command.first, command.second); break;
        case ListOp::point_size: point_size(v[0]); break;
        case ListOp::line_width: line_width(v[0]); break;
        case ListOp::edge_flag: edge_flag(static_cast<GLboolean>(command.first)); break;
        case ListOp::scale: scale(v[0], v[1], v[2]); break;
        case ListOp::matrix_mode: matrix_mode(command.first); break;
        case ListOp::load_identity: load_identity(); break;
        case ListOp::load_matrix: load_matrix(command.matrix.values); break;
        case ListOp::mult_matrix: mult_matrix(command.matrix.values); break;
        case ListOp::push_matrix: push_matrix(); break;
        case ListOp::pop_matrix: pop_matrix(); break;
        case ListOp::begin: begin(command.first); break;
        case ListOp::end: end(); break;
        case ListOp::vertex: vertex4f(v[0], v[1], v[2], v[3]); break;
        case ListOp::rectangle: rectangle(v[0], v[1], v[2], v[3]); break;
        case ListOp::raster_position:
            raster_position(command.plane[0], command.plane[1], command.plane[2], command.plane[3]);
            break;
        case ListOp::polygon_stipple:
            if (!outside_primitive())
                break;
            memcpy(current->stipple.data(), command.bitmap.get(), sizeof(current->stipple));
            break;
        case ListOp::bitmap:
            draw_bitmap(command.first, command.second, v,
                        {command.bitmap.get(), (uint64_t(command.first) + 7) / 8, 0, 0, false});
            break;
        case ListOp::translate: translate(v[0], v[1], v[2]); break;
        case ListOp::normal: normal3(v[0], v[1], v[2]); break;
        case ListOp::color: color4f(v[0], v[1], v[2], v[3]); break;
        case ListOp::material: materialfv(command.first, command.second, v); break;
        case ListOp::light_model: light_model_vector(command.first, v); break;
        case ListOp::light: lightfv(command.first, command.second, v); break;
        case ListOp::tex_gen_mode: tex_gen_mode(command.first, GL_TEXTURE_GEN_MODE, command.second); break;
        case ListOp::tex_gen_plane: tex_gen_mode_vector(command.first, command.second, command.plane); break;
        case ListOp::clip_plane: clip_plane(command.first, command.plane); break;
        case ListOp::color_material: color_material(command.first, command.second); break;
        case ListOp::map_grid1: map_grid1d(command.first, command.plane[0], command.plane[1]); break;
        case ListOp::map_grid2: map_grid2d(command.first, command.plane[0], command.plane[1], command.second, command.plane[2], command.plane[3]); break;
        case ListOp::map1: map1(command.first, command.plane[0], command.plane[1], 4,
            command.second, reinterpret_cast<const GLdouble *>(command.bitmap.get())); break;
        case ListOp::map2: {
            const GLint uorder = command.second >> 4, vorder = command.second & 15;
            // Captured control points have four doubles each, independent of target arity.
            map2(command.first, command.plane[0], command.plane[1], vorder * 4,
                 uorder, command.plane[2], command.plane[3], 4, vorder,
                 reinterpret_cast<const GLdouble *>(command.bitmap.get()));
            break;
        }
        case ListOp::eval1: eval_coord1d(command.plane[0]); break;
        case ListOp::eval2: eval_coord2d(command.plane[0],command.plane[1]); break;
        case ListOp::eval_point1: eval_point1(static_cast<GLint>(command.plane[0])); break;
        case ListOp::eval_mesh1: eval_mesh1(command.first, static_cast<GLint>(command.plane[0]),
                                         static_cast<GLint>(command.plane[1])); break;
        case ListOp::eval_point2: eval_point2(static_cast<GLint>(command.plane[0]), static_cast<GLint>(command.plane[1])); break;
        case ListOp::eval_mesh2: eval_mesh2(command.first, static_cast<GLint>(command.plane[0]), static_cast<GLint>(command.plane[1]), static_cast<GLint>(command.plane[2]), static_cast<GLint>(command.plane[3])); break;
        case ListOp::pixel_zoom: pixel_zoom(v[0], v[1]); break;
        case ListOp::init_names: init_names(); break;
        case ListOp::load_name: load_name(command.first); break;
        case ListOp::pop_name: pop_name(); break;
        case ListOp::push_name: push_name(command.first); break;
        case ListOp::pass_through: pass_through(v[0]); break;
        case ListOp::draw_pixels: execute_draw_pixels_decoded(command.pixel_width, command.pixel_height,
            command.pixel_format, command.pixel_data.get(), command.pixel_indices.get()); break;
        case ListOp::copy_pixels: copy_pixels(command.copy_x, command.copy_y,
            command.pixel_width, command.pixel_height, command.first); break;
        case ListOp::pixel_transfer_f: pixel_transfer_f(command.first, v[0]); break;
        case ListOp::pixel_transfer_i: pixel_transfer_i(command.first, static_cast<GLint>(command.plane[0])); break;
        case ListOp::pixel_map:
            store_pixel_map(pixel_map_index(command.first), command.pixel_map_size,
                            command.pixel_map_values.get());
            break;
        case ListOp::shade: shade_model(command.first); break;
        case ListOp::fog_coord: fog_coord_scalar(v[0]); break;
        case ListOp::push_attrib: push_attrib(command.first); break;
        case ListOp::pop_attrib: pop_attrib(); break;
        case ListOp::fog: set_fog(command.first, v); break;
        case ListOp::hint: hint(command.first, command.second); break;
        case ListOp::call: replay_list(command.first); break;
        case ListOp::call_offset: replay_list(current->list_base + command.first); break;
        case ListOp::list_base: current->list_base = command.first; break;
        case ListOp::enable: set_capability<true>(command.first); break;
        case ListOp::disable: set_capability<false>(command.first); break;
        case ListOp::clear: clear(command.first); break;
        case ListOp::index: index_scalar(v[0]); break;
        case ListOp::clear_index: clear_index(v[0]); break;
        case ListOp::clear_accum: clear_accum(v[0], v[1], v[2], v[3]); break;
        case ListOp::clear_color: clear_color(v[0], v[1], v[2], v[3]); break;
        case ListOp::clear_depth: clear_depth(command.plane[0]); break;
        case ListOp::depth_range: depth_range(command.plane[0], command.plane[1]); break;
        case ListOp::depth_mask: depth_mask(static_cast<GLboolean>(command.first)); break;
        case ListOp::clear_stencil: clear_stencil(static_cast<GLint>(command.first)); break;
        case ListOp::stencil_func: stencil_func(command.first, static_cast<GLint>(command.plane[0]), command.second); break;
        case ListOp::stencil_op: stencil_op(command.first, command.second, static_cast<GLenum>(command.plane[0])); break;
        case ListOp::color_mask: color_mask(command.first & 1, command.first & 2, command.first & 4, command.first & 8); break;
        case ListOp::draw_buffer: draw_buffer(command.first); break;
        case ListOp::read_buffer: read_buffer(command.first); break;
        case ListOp::index_mask: index_mask(command.first); break;
        case ListOp::stencil_mask: stencil_mask(command.first); break;
        case ListOp::scissor:
            scissor(static_cast<GLint>(command.plane[0]), static_cast<GLint>(command.plane[1]),
                    static_cast<GLsizei>(command.plane[2]), static_cast<GLsizei>(command.plane[3]));
            break;
        case ListOp::alpha_func: alpha_func(command.first, v[0]); break;
        case ListOp::blend_func: blend_func(command.first, command.second); break;
        case ListOp::logic_op: logic_op(command.first); break;
        case ListOp::tex_coord: tex_coord4f(v[0], v[1], v[2], v[3]); break;
        case ListOp::prioritize_textures:
            prioritize_textures(command.first, reinterpret_cast<const GLuint *>(command.bitmap.get()),
                reinterpret_cast<const GLfloat *>(command.bitmap.get() + size_t(command.first) * sizeof(GLuint)));
            break;
        case ListOp::bind_texture: bind_texture(command.first, command.second); break;
        case ListOp::tex_parameter: tex_parameter_f(command.first, command.second, v[0]); break;
        case ListOp::tex_border: tex_parameter_vector<GLfloat>(command.first, GL_TEXTURE_BORDER_COLOR, v); break;
        case ListOp::tex_env:
            if (command.first == GL_TEXTURE_ENV_COLOR)
                tex_env_vector(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, v);
            else
                tex_env_i(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, command.first);
            break;
        case ListOp::copy_texture_image:
            if (command.first == GL_TEXTURE_1D)
                copy_texture_image1d(command.first, command.args[0], command.second, command.args[1], command.args[2], command.args[3], command.args[5]);
            else
                copy_texture_image(command.first, command.args[0], command.second, command.args[1], command.args[2], command.args[3], command.args[4], command.args[5]);
            break;
        case ListOp::copy_texture_subimage:
            if (command.first == GL_TEXTURE_1D)
                copy_texture_subimage1d(command.first, command.args[0], command.args[1], command.args[3], command.args[4], command.args[5]);
            else
                copy_texture_subimage(command.first, command.args[0], command.args[1], command.args[2], command.args[3], command.args[4], command.args[5], command.args[6]);
            break;
        case ListOp::texture_upload:
            if (outside_primitive())
                apply_decoded_texture_upload(*command.upload, command.upload->decoded.get(), false);
            break;
        case ListOp::array_draw:
            submit_array_draw(command.first, command.second, command.array_attributes,
                              [&](GLsizei i) { return command.array_vertices[i]; });
            break;
        }
    }
    --current->list_depth;
}

void APIENTRY call_list(GLuint name)
{
    if (record_list_command({ListOp::call, name}))
        return;
    replay_list(name);
}

void APIENTRY list_base(GLuint base)
{
    if (!outside_primitive() || record_list_command({ListOp::list_base, base}))
        return;
    current->list_base = base;
}

void APIENTRY call_lists(GLsizei count, GLenum type, const GLvoid *lists)
{
    unsigned width = 0;
    switch (type) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: width = 1; break;
    case GL_SHORT: case GL_UNSIGNED_SHORT: case GL_2_BYTES: width = 2; break;
    case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: case GL_4_BYTES: width = 4; break;
    case GL_3_BYTES: width = 3; break;
    default: set_error(GL_INVALID_ENUM); return;
    }
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    if (!count) return;
    if (!lists || static_cast<size_t>(count) > SIZE_MAX / width) {
        set_error(lists ? GL_OUT_OF_MEMORY : GL_INVALID_VALUE);
        return;
    }
    const auto *bytes = static_cast<const GLubyte *>(lists);
    for (GLsizei i = 0; i < count; ++i) {
        const auto *item = bytes + static_cast<size_t>(i) * width;
        GLuint offset = 0;
        switch (type) {
        case GL_BYTE: { GLbyte value; memcpy(&value, item, 1); offset = static_cast<GLuint>(value); break; }
        case GL_UNSIGNED_BYTE: offset = item[0]; break;
        case GL_SHORT: { GLshort value; memcpy(&value, item, 2); offset = static_cast<GLuint>(value); break; }
        case GL_UNSIGNED_SHORT: { GLushort value; memcpy(&value, item, 2); offset = value; break; }
        case GL_INT: { GLint value; memcpy(&value, item, 4); offset = static_cast<GLuint>(value); break; }
        case GL_UNSIGNED_INT: memcpy(&offset, item, 4); break;
        case GL_FLOAT: {
            GLfloat value; memcpy(&value, item, 4);
            const double rounded = std::trunc(static_cast<double>(value));
            if (std::isfinite(rounded) && rounded >= -2147483648.0 && rounded < 4294967296.0)
                offset = static_cast<GLuint>(static_cast<int64_t>(rounded));
            break;
        }
        default:
            for (unsigned j = 0; j < width; ++j)
                offset = (offset << 8) | item[j];
            break;
        }
        if (!record_list_command({ListOp::call_offset, offset}))
            replay_list(current->list_base + offset);
    }
}

void APIENTRY delete_lists(GLuint first, GLsizei range)
{
    if (recording_primitive()) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    if (range < 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    ListLock<true> lock(*current->list_space);
    auto **link = &current->list_space->lists;
    while (*link) {
        auto *list = *link;
        if (list->name != current->compiling && list->name >= first &&
            list->name - first < static_cast<GLuint>(range)) {
            *link = list->next;
            list->release();
        } else {
            link = &list->next;
        }
    }
}

// Client state commands execute immediately in both display-list compile modes.
void APIENTRY push_client_attrib(GLbitfield mask)
{
    if (!outside_primitive())
        return;
    if (current->client_attrib_depth == max_client_attrib_depth) {
        set_error(GL_STACK_OVERFLOW);
        return;
    }
    auto &saved = current->client_attribs[current->client_attrib_depth++];
    saved.mask = mask;
    if (mask & GL_CLIENT_VERTEX_ARRAY_BIT)
        saved.arrays = current->arrays;
    if (mask & GL_CLIENT_PIXEL_STORE_BIT) {
        saved.pack = current->pack;
        saved.unpack = current->unpack;
    }
}

void APIENTRY pop_client_attrib()
{
    if (!outside_primitive())
        return;
    if (!current->client_attrib_depth) {
        set_error(GL_STACK_UNDERFLOW);
        return;
    }
    const auto &saved = current->client_attribs[--current->client_attrib_depth];
    if (saved.mask & GL_CLIENT_VERTEX_ARRAY_BIT)
        current->arrays = saved.arrays;
    if (saved.mask & GL_CLIENT_PIXEL_STORE_BIT) {
        current->pack = saved.pack;
        current->unpack = saved.unpack;
    }
}

template <bool Enable>
void APIENTRY set_client_state(GLenum array)
{
    if (!outside_primitive())
        return;
    const auto attribute = client_array_bit(array);
    if (!attribute) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (Enable)
        current->arrays.enabled |= attribute;
    else
        current->arrays.enabled &= ~attribute;
}


std::shared_ptr<CoreBuffer> bound_array_buffer()
{
    auto &state = current->programmable;
    return state.buffer.object;
}

template <ArrayAttribute Attribute>
void APIENTRY array_pointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer)
{
    if (!outside_primitive())
        return;
    const GLint min_size = Attribute == array_vertex ? 2 : Attribute == array_color ? 3 : 1;
    if (size < min_size || size > 4 || stride < 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    const bool valid_type = type == GL_FLOAT || type == GL_DOUBLE || type == GL_SHORT ||
                            type == GL_INT || (Attribute == array_color &&
                            (type == GL_BYTE || type == GL_UNSIGNED_BYTE ||
                             type == GL_UNSIGNED_SHORT || type == GL_UNSIGNED_INT));
    if (!valid_type) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    ClientArray array = {reinterpret_cast<uintptr_t>(pointer), static_cast<size_t>(stride),
                         static_cast<unsigned>(size), type, stride, bound_array_buffer()};
    if (!array.stride)
        array.stride = array.size();
    if constexpr (Attribute == array_vertex)
        current->arrays.vertex = array;
    else if constexpr (Attribute == array_color)
        current->arrays.color = array;
    else
        current->arrays.texcoord = array;
}

void APIENTRY index_pointer(GLenum type, GLsizei stride, const GLvoid *pointer)
{
    if (!outside_primitive()) return;
    if (type != GL_UNSIGNED_BYTE && type != GL_SHORT && type != GL_INT &&
        type != GL_FLOAT && type != GL_DOUBLE) { set_error(GL_INVALID_ENUM); return; }
    if (stride < 0) { set_error(GL_INVALID_VALUE); return; }
    ClientArray array{reinterpret_cast<uintptr_t>(pointer), static_cast<size_t>(stride),
                      1, type, stride, bound_array_buffer()};
    if (!array.stride) array.stride = array.size();
    current->arrays.index_array = array;
}

void APIENTRY edge_flag_pointer(GLsizei stride, const GLvoid *pointer)
{
    if (!outside_primitive())
        return;
    if (stride < 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    current->arrays.edge = {reinterpret_cast<uintptr_t>(pointer),
        stride ? static_cast<size_t>(stride) : sizeof(GLboolean), 1, GL_UNSIGNED_BYTE, stride, bound_array_buffer()};
}

void APIENTRY normal_pointer(GLenum type, GLsizei stride, const GLvoid *pointer)
{
    if (!outside_primitive())
        return;
    if (type != GL_BYTE && type != GL_SHORT && type != GL_INT &&
        type != GL_FLOAT && type != GL_DOUBLE) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (stride < 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    ClientArray array{reinterpret_cast<uintptr_t>(pointer), static_cast<size_t>(stride),
                      3, type, stride, bound_array_buffer()};
    if (!array.stride)
        array.stride = array.size();
    current->arrays.normal = array;
}

void APIENTRY fog_coord_pointer(GLenum type, GLsizei stride, const GLvoid *pointer)
{
    if (!current || !outside_primitive())
        return;
    if (type != GL_FLOAT && type != GL_DOUBLE) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (stride < 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    ClientArray array{reinterpret_cast<uintptr_t>(pointer), static_cast<size_t>(stride),
                      1, type, stride, bound_array_buffer()};
    if (!array.stride)
        array.stride = array.size();
    current->arrays.fog = array;
}

void APIENTRY array_element(GLint index)
{
    if (!current)
        return;
    auto arrays = current->arrays;
    if (!recording_primitive())
        arrays.enabled &= ~array_vertex;
    if (index < 0 || !arrays.contains_address(static_cast<uint64_t>(index))) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    const auto value = arrays.read(static_cast<size_t>(index));
    // Record values at compile time so the list does not retain client addresses.
    if (arrays.enabled & array_index)
        index_scalar(value.color_index);
    if (arrays.enabled & array_color)
        color4f(value.color[0], value.color[1], value.color[2], value.color[3]);
    if (arrays.enabled & array_texcoord)
        tex_coord4f(value.uv[0], value.uv[1], value.uv[2], value.uv[3]);
    if (arrays.enabled & array_fog)
        fog_coord_scalar(value.fog_coord);
    if (arrays.enabled & array_normal)
        normal3(value.normal.x, value.normal.y, value.normal.z);
    if (arrays.enabled & array_edge)
        edge_flag(value.edge);
    if (arrays.enabled & array_vertex)
        vertex4f(value.position[0], value.position[1], value.position[2], value.position[3]);
}

void APIENTRY interleaved_arrays(GLenum format, GLsizei stride, const GLvoid *pointer)
{
    if (!outside_primitive())
        return;
    if (format < GL_V2F || format > GL_T4F_C4F_N3F_V4F) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (stride < 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    struct Layout { unsigned texcoords, colors, normals, vertices; bool byte_color; };
    // OpenGL 1.1 table 2.5, in the contiguous GL_V2F..GL_T4F_C4F_N3F_V4F order.
    static constexpr Layout layouts[] = {
        {0,0,0,2,false}, {0,0,0,3,false}, {0,4,0,2,true}, {0,4,0,3,true},
        {0,3,0,3,false}, {0,0,3,3,false}, {0,4,3,3,false}, {2,0,0,3,false},
        {4,0,0,4,false}, {2,4,0,3,true}, {2,3,0,3,false}, {2,0,3,3,false},
        {2,4,3,3,false}, {4,4,3,4,false},
    };
    const auto &layout = layouts[format - GL_V2F];
    const size_t color_offset = layout.texcoords * sizeof(GLfloat);
    const size_t normal_offset = color_offset + layout.colors *
        (layout.byte_color ? sizeof(GLubyte) : sizeof(GLfloat));
    const size_t vertex_offset = normal_offset + layout.normals * sizeof(GLfloat);
    const GLsizei array_stride = stride ? stride : static_cast<GLsizei>(
        vertex_offset + layout.vertices * sizeof(GLfloat));
    const auto base = reinterpret_cast<uintptr_t>(pointer);
    const auto buffer = bound_array_buffer();
    if (buffer && UINTPTR_MAX - base < vertex_offset) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    const auto address = [base](size_t offset) {
        return UINTPTR_MAX - base >= offset ? base + offset : 0;
    };
    const auto pitch = static_cast<size_t>(array_stride);
    auto &arrays = current->arrays;
    arrays.vertex = {address(vertex_offset), pitch, layout.vertices, GL_FLOAT, array_stride, buffer};
    arrays.enabled = (arrays.enabled & array_fog) | array_vertex;
    if (layout.colors) {
        arrays.color = {address(color_offset), pitch, layout.colors,
            static_cast<GLenum>(layout.byte_color ? GL_UNSIGNED_BYTE : GL_FLOAT), array_stride, buffer};
        arrays.enabled |= array_color;
    }
    if (layout.normals) {
        arrays.normal = {address(normal_offset), pitch, 3, GL_FLOAT, array_stride, buffer};
        arrays.enabled |= array_normal;
    }
    if (layout.texcoords) {
        arrays.texcoord = {base, pitch, layout.texcoords, GL_FLOAT, array_stride, buffer};
        arrays.enabled |= array_texcoord;
    }
}

template <typename Fetch>
void draw_client_records(GLenum mode, GLsizei count, unsigned attributes, Fetch fetch)
{
    if (!current->compiling || current->list_depth) {
        submit_array_draw(mode, count, attributes, fetch);
        return;
    }

    // Keep object-space data so list replay uses replay-time matrices and state.
    auto &list = current->pending_list;
    std::unique_ptr<ArrayVertex[]> snapshot;
    if (!current->compile_failed &&
        size_t(count) <= (max_list_payload_bytes - list.payload_bytes) / sizeof(ArrayVertex))
        snapshot.reset(new (std::nothrow) ArrayVertex[count]);
    if (!snapshot) {
        if (!current->compile_failed)
            set_error(GL_OUT_OF_MEMORY);
        current->compile_failed = true;
        if (current->compile_execute)
            submit_array_draw(mode, count, attributes, fetch);
        return;
    }
    for (GLsizei i = 0; i < count; ++i)
        snapshot[i] = fetch(i);
    if (current->compile_execute)
        submit_array_draw(mode, count, attributes, [&](GLsizei i) { return snapshot[i]; });
    list.payload_bytes += size_t(count) * sizeof(ArrayVertex);
    record_list_command({ListOp::array_draw, mode, static_cast<GLenum>(count), {},
                         {}, std::move(snapshot), attributes});
}

#include "osvgpu_gl_core.inc"
#include "osvgpu_wgl_dx_interop.inc"

void APIENTRY draw_arrays(GLenum mode, GLint first, GLsizei count)
{
    if (!outside_primitive())
        return;
    if (mode > GL_POLYGON) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (first < 0 || count < 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (current->core) { draw_core(mode, first, count); return; }
    const auto &arrays = current->arrays;
    if (!count || !(arrays.enabled & array_vertex))
        return;
    const uint64_t last = static_cast<uint64_t>(first) + count - 1;
    if (!arrays.contains_address(last)) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    draw_client_records(mode, count, arrays.enabled,
                        [&](GLsizei i) { return arrays.read(static_cast<size_t>(first) + i); });
}

void APIENTRY draw_elements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
    if (!outside_primitive())
        return;
    if (mode > GL_POLYGON ||
        (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT)) {
        set_error(GL_INVALID_ENUM);
        return;
    }
    if (count < 0) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    if (current->core) { draw_core_elements(mode, count, type, indices); return; }
    const auto &arrays = current->arrays;
    if (!count || !(arrays.enabled & array_vertex))
        return;

    const size_t index_size = type == GL_UNSIGNED_BYTE ? 1 : type == GL_UNSIGNED_SHORT ? 2 : 4;
    const auto offset = reinterpret_cast<uintptr_t>(indices);
    const auto &state = current->programmable;
    const auto &buffer = state.element_buffer.object;
    const size_t byte_count = size_t(count) * index_size;
    const bool indices_valid = buffer ? !buffer->blocks_gpu_access() && offset <= buffer->size() && byte_count <= buffer->size() - offset
                                      : offset && UINTPTR_MAX - offset >= byte_count - 1;
    if (!arrays.contains_address(0) || !indices_valid) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    const auto *index_base = buffer ? buffer->data() + offset : static_cast<const GLubyte *>(indices);
    const auto index_at = [&](GLsizei i) {
        // Windows is little-endian. Copying also permits unaligned client indices.
        GLuint index = 0;
        memcpy(&index, index_base + size_t(i) * index_size, index_size);
        return index;
    };
    const GLuint type_max = type == GL_UNSIGNED_BYTE ? UINT8_MAX :
                            type == GL_UNSIGNED_SHORT ? UINT16_MAX : UINT32_MAX;
    if (!arrays.contains_address(type_max)) {
        for (GLsizei i = 0; i < count; ++i) {
            if (!arrays.contains_address(index_at(i))) {
                set_error(GL_INVALID_OPERATION);
                return;
            }
        }
    }
    draw_client_records(mode, count, arrays.enabled,
                        [&](GLsizei i) { return arrays.read(index_at(i)); });
}

GLboolean APIENTRY is_list(GLuint name)
{
    if (recording_primitive()) {
        set_error(GL_INVALID_OPERATION);
        return GL_FALSE;
    }
    ListLock<false> lock(*current->list_space);
    const auto *list = *find_list(name);
    return list && list->defined ? GL_TRUE : GL_FALSE;
}

#include "osvgpu_gl_debug.inc"

// DXGI can dispatch a window callback on this thread during surface setup.
// Reject reentrant GL commands at dispatch, before they can alter the issuing
// command's vertices, state, list execution or readback parameters. Keep
// glGetError callable so the callback can consume the error. The reservation
// is thread-local, so a peer on its own thread can still use the backend.
template<auto Function>
struct SurfaceGuard;

template<typename Result, typename... Args, Result (APIENTRY *Function)(Args...)>
struct SurfaceGuard<Function> {
    static Result APIENTRY call(Args... args)
    {
        if (in_surface_setup) {
            SetLastError(ERROR_BUSY);
            set_error(GL_INVALID_OPERATION);
            return Result{};
        }
        const auto entry = binding_serial;
        if constexpr (std::is_void_v<Result>) {
            Function(args...);
            if (entry == binding_serial) deliver_core_debug();
        } else {
            auto result = Function(args...);
            if (entry == binding_serial) deliver_core_debug();
            return result;
        }
    }
};

template<auto Function> struct CoreGuard;
template<typename Result, typename... Args, Result (APIENTRY *Function)(Args...)>
struct CoreGuard<Function> {
    static Result APIENTRY call(Args... args)
    {
        if (!current || !current->core) {
            set_error(GL_INVALID_OPERATION);
            return Result{};
        }
        return SurfaceGuard<Function>::call(args...);
    }
};
template<auto Function>
PROC surface_guarded_proc()
{
    return reinterpret_cast<PROC>(SurfaceGuard<Function>::call);
}

const osvgpu_gl_dispatch &dispatch()
{
    // Windows ICD OpenGL 1.1 client table uses fixed entry ordinals.
    static const osvgpu_gl_dispatch table = [] {
        osvgpu_gl_dispatch entries = {OSVGPU_GL_DISPATCH_COUNT, {}};
        for (PROC &slot : entries.slots)
            slot = surface_guarded_proc<unsupported>();
        entries.slots[OSVGPU_GL_MAP_GRID1D] = surface_guarded_proc<map_grid1d>();
        entries.slots[OSVGPU_GL_MAP_GRID1F] = surface_guarded_proc<map_grid1f>();
        entries.slots[OSVGPU_GL_MAP_GRID2D] = surface_guarded_proc<map_grid2d>();
        entries.slots[OSVGPU_GL_MAP_GRID2F] = surface_guarded_proc<map_grid2f>();
        entries.slots[OSVGPU_GL_MAP1D] = surface_guarded_proc<map1<GLdouble>>();
        entries.slots[OSVGPU_GL_MAP1F] = surface_guarded_proc<map1f>();
        entries.slots[222] = surface_guarded_proc<map2d>();
        entries.slots[223] = surface_guarded_proc<map2f>();
        entries.slots[OSVGPU_GL_EVAL_POINT1] = surface_guarded_proc<eval_point1>();
        entries.slots[OSVGPU_GL_EVAL_MESH1] = surface_guarded_proc<eval_mesh1>();
        entries.slots[OSVGPU_GL_EVAL_MESH2] = surface_guarded_proc<eval_mesh2>();
        entries.slots[OSVGPU_GL_EVAL_POINT2] = surface_guarded_proc<eval_point2>();
        entries.slots[232] = surface_guarded_proc<eval_coord2d>();
        entries.slots[233] = surface_guarded_proc<eval_coord2v<GLdouble>>();
        entries.slots[234] = surface_guarded_proc<eval_coord2f>();
        entries.slots[235] = surface_guarded_proc<eval_coord2v<GLfloat>>();
        entries.slots[OSVGPU_GL_EVAL_COORD1D] = surface_guarded_proc<eval_coord1d>();
        entries.slots[OSVGPU_GL_EVAL_COORD1DV] = surface_guarded_proc<eval_coord1v<GLdouble>>();
        entries.slots[OSVGPU_GL_EVAL_COORD1F] = surface_guarded_proc<eval_coord1f>();
        entries.slots[OSVGPU_GL_EVAL_COORD1FV] = surface_guarded_proc<eval_coord1v<GLfloat>>();
        entries.slots[OSVGPU_GL_GET_MAPDV] = surface_guarded_proc<get_map<GLdouble>>();
        entries.slots[OSVGPU_GL_GET_MAPFV] = surface_guarded_proc<get_map<GLfloat>>();
        entries.slots[OSVGPU_GL_GET_MAPIV] = surface_guarded_proc<get_map<GLint>>();
        entries.slots[OSVGPU_GL_POLYGON_MODE] = surface_guarded_proc<polygon_mode>();
        entries.slots[OSVGPU_GL_EDGE_FLAG] = surface_guarded_proc<edge_flag>();
        entries.slots[OSVGPU_GL_EDGE_FLAGV] = surface_guarded_proc<edge_flag_vector>();
        entries.slots[OSVGPU_GL_POLYGON_OFFSET] = surface_guarded_proc<polygon_offset>();
        entries.slots[OSVGPU_GL_LINE_STIPPLE] = surface_guarded_proc<line_stipple>();
        entries.slots[OSVGPU_GL_POINT_SIZE] = surface_guarded_proc<point_size>();
        entries.slots[OSVGPU_GL_POLYGON_STIPPLE] = surface_guarded_proc<polygon_stipple>();
        entries.slots[OSVGPU_GL_GET_POLYGON_STIPPLE] = surface_guarded_proc<get_polygon_stipple>();
        entries.slots[OSVGPU_GL_BITMAP] = surface_guarded_proc<bitmap>();
        entries.slots[OSVGPU_GL_RECTD] = surface_guarded_proc<rect_d>();
        entries.slots[OSVGPU_GL_RECTDV] = surface_guarded_proc<rect_dv>();
        entries.slots[OSVGPU_GL_RECTF] = surface_guarded_proc<rectangle>();
        entries.slots[OSVGPU_GL_RECTFV] = surface_guarded_proc<rect_fv>();
        entries.slots[OSVGPU_GL_RECTI] = surface_guarded_proc<rect_i>();
        entries.slots[OSVGPU_GL_RECTIV] = surface_guarded_proc<rect_iv>();
        entries.slots[OSVGPU_GL_RECTS] = surface_guarded_proc<rect_s>();
        entries.slots[OSVGPU_GL_RECTSV] = surface_guarded_proc<rect_sv>();
        entries.slots[OSVGPU_GL_RASTER_POS2D] = surface_guarded_proc<raster_pos2d>();
        entries.slots[OSVGPU_GL_RASTER_POS2DV] = surface_guarded_proc<raster_pos2dv>();
        entries.slots[OSVGPU_GL_RASTER_POS2F] = surface_guarded_proc<raster_pos2f>();
        entries.slots[OSVGPU_GL_RASTER_POS2FV] = surface_guarded_proc<raster_pos2fv>();
        entries.slots[OSVGPU_GL_RASTER_POS2I] = surface_guarded_proc<raster_pos2i>();
        entries.slots[OSVGPU_GL_RASTER_POS2IV] = surface_guarded_proc<raster_pos2iv>();
        entries.slots[OSVGPU_GL_RASTER_POS2S] = surface_guarded_proc<raster_pos2s>();
        entries.slots[OSVGPU_GL_RASTER_POS2SV] = surface_guarded_proc<raster_pos2sv>();
        entries.slots[OSVGPU_GL_RASTER_POS3D] = surface_guarded_proc<raster_pos3d>();
        entries.slots[OSVGPU_GL_RASTER_POS3DV] = surface_guarded_proc<raster_pos3dv>();
        entries.slots[OSVGPU_GL_RASTER_POS3F] = surface_guarded_proc<raster_pos3f>();
        entries.slots[OSVGPU_GL_RASTER_POS3FV] = surface_guarded_proc<raster_pos3fv>();
        entries.slots[OSVGPU_GL_RASTER_POS3I] = surface_guarded_proc<raster_pos3i>();
        entries.slots[OSVGPU_GL_RASTER_POS3IV] = surface_guarded_proc<raster_pos3iv>();
        entries.slots[OSVGPU_GL_RASTER_POS3S] = surface_guarded_proc<raster_pos3s>();
        entries.slots[OSVGPU_GL_RASTER_POS3SV] = surface_guarded_proc<raster_pos3sv>();
        entries.slots[OSVGPU_GL_RASTER_POS4D] = surface_guarded_proc<raster_pos4d>();
        entries.slots[OSVGPU_GL_RASTER_POS4DV] = surface_guarded_proc<raster_pos4dv>();
        entries.slots[OSVGPU_GL_RASTER_POS4F] = surface_guarded_proc<raster_pos4f>();
        entries.slots[OSVGPU_GL_RASTER_POS4FV] = surface_guarded_proc<raster_pos4fv>();
        entries.slots[OSVGPU_GL_RASTER_POS4I] = surface_guarded_proc<raster_pos4i>();
        entries.slots[OSVGPU_GL_RASTER_POS4IV] = surface_guarded_proc<raster_pos4iv>();
        entries.slots[OSVGPU_GL_RASTER_POS4S] = surface_guarded_proc<raster_pos4s>();
        entries.slots[OSVGPU_GL_RASTER_POS4SV] = surface_guarded_proc<raster_pos4sv>();
        entries.slots[OSVGPU_GL_TEX_COORD1D] = surface_guarded_proc<tex_coord1d>();
        entries.slots[OSVGPU_GL_TEX_COORD1DV] = surface_guarded_proc<tex_coord1dv>();
        entries.slots[OSVGPU_GL_TEX_COORD1F] = surface_guarded_proc<tex_coord1f>();
        entries.slots[OSVGPU_GL_TEX_COORD1FV] = surface_guarded_proc<tex_coord1fv>();
        entries.slots[OSVGPU_GL_TEX_COORD1I] = surface_guarded_proc<tex_coord1i>();
        entries.slots[OSVGPU_GL_TEX_COORD1IV] = surface_guarded_proc<tex_coord1iv>();
        entries.slots[OSVGPU_GL_TEX_COORD1S] = surface_guarded_proc<tex_coord1s>();
        entries.slots[OSVGPU_GL_TEX_COORD1SV] = surface_guarded_proc<tex_coord1sv>();
        entries.slots[OSVGPU_GL_TEX_COORD2D] = surface_guarded_proc<tex_coord2d>();
        entries.slots[OSVGPU_GL_TEX_COORD2DV] = surface_guarded_proc<tex_coord2dv>();
        entries.slots[OSVGPU_GL_TEX_COORD2I] = surface_guarded_proc<tex_coord2i>();
        entries.slots[OSVGPU_GL_TEX_COORD2IV] = surface_guarded_proc<tex_coord2iv>();
        entries.slots[OSVGPU_GL_TEX_COORD2S] = surface_guarded_proc<tex_coord2s>();
        entries.slots[OSVGPU_GL_TEX_COORD2SV] = surface_guarded_proc<tex_coord2sv>();
        entries.slots[OSVGPU_GL_TEX_COORD3D] = surface_guarded_proc<tex_coord3d>();
        entries.slots[OSVGPU_GL_TEX_COORD3DV] = surface_guarded_proc<tex_coord3dv>();
        entries.slots[OSVGPU_GL_TEX_COORD3F] = surface_guarded_proc<tex_coord3f>();
        entries.slots[OSVGPU_GL_TEX_COORD3FV] = surface_guarded_proc<tex_coord3fv>();
        entries.slots[OSVGPU_GL_TEX_COORD3I] = surface_guarded_proc<tex_coord3i>();
        entries.slots[OSVGPU_GL_TEX_COORD3IV] = surface_guarded_proc<tex_coord3iv>();
        entries.slots[OSVGPU_GL_TEX_COORD3S] = surface_guarded_proc<tex_coord3s>();
        entries.slots[OSVGPU_GL_TEX_COORD3SV] = surface_guarded_proc<tex_coord3sv>();
        entries.slots[OSVGPU_GL_TEX_COORD4D] = surface_guarded_proc<tex_coord4d>();
        entries.slots[OSVGPU_GL_TEX_COORD4DV] = surface_guarded_proc<tex_coord4dv>();
        entries.slots[OSVGPU_GL_TEX_COORD4F] = surface_guarded_proc<tex_coord4f>();
        entries.slots[OSVGPU_GL_TEX_COORD4FV] = surface_guarded_proc<tex_coord4fv>();
        entries.slots[OSVGPU_GL_TEX_COORD4I] = surface_guarded_proc<tex_coord4i>();
        entries.slots[OSVGPU_GL_TEX_COORD4IV] = surface_guarded_proc<tex_coord4iv>();
        entries.slots[OSVGPU_GL_TEX_COORD4S] = surface_guarded_proc<tex_coord4s>();
        entries.slots[OSVGPU_GL_TEX_COORD4SV] = surface_guarded_proc<tex_coord4sv>();
        entries.slots[OSVGPU_GL_TEX_COORD2F] = surface_guarded_proc<tex_coord2f>();
        entries.slots[OSVGPU_GL_TEX_COORD2FV] = surface_guarded_proc<tex_coord2fv>();
        entries.slots[OSVGPU_GL_TEX_PARAMETER_F] = surface_guarded_proc<tex_parameter_f>();
        entries.slots[OSVGPU_GL_TEX_PARAMETER_I] = surface_guarded_proc<tex_parameter_i>();
        entries.slots[OSVGPU_GL_TEX_PARAMETER_FV] = surface_guarded_proc<tex_parameter_vector<GLfloat>>();
        entries.slots[OSVGPU_GL_TEX_PARAMETER_IV] = surface_guarded_proc<tex_parameter_vector<GLint>>();
        entries.slots[OSVGPU_GL_TEX_SUB_IMAGE1D] = surface_guarded_proc<tex_sub_image1d>();
        entries.slots[OSVGPU_GL_COPY_TEX_IMAGE1D] = surface_guarded_proc<copy_texture_image1d>();
        entries.slots[OSVGPU_GL_COPY_TEX_IMAGE2D] = surface_guarded_proc<copy_texture_image>();
        entries.slots[OSVGPU_GL_COPY_TEX_SUB_IMAGE1D] = surface_guarded_proc<copy_texture_subimage1d>();
        entries.slots[OSVGPU_GL_COPY_TEX_SUB_IMAGE2D] = surface_guarded_proc<copy_texture_subimage>();
        entries.slots[OSVGPU_GL_TEX_SUB_IMAGE2D] = surface_guarded_proc<tex_sub_image2d>();
        entries.slots[OSVGPU_GL_TEX_IMAGE1D] = surface_guarded_proc<tex_image1d>();
        entries.slots[OSVGPU_GL_TEX_IMAGE2D] = surface_guarded_proc<tex_image2d>();
        entries.slots[OSVGPU_GL_TEX_ENV_F] = surface_guarded_proc<tex_env_f>();
        entries.slots[OSVGPU_GL_TEX_ENV_I] = surface_guarded_proc<tex_env_i>();
        entries.slots[OSVGPU_GL_TEX_ENV_FV] = surface_guarded_proc<tex_env_vector<GLfloat>>();
        entries.slots[OSVGPU_GL_TEX_ENV_IV] = surface_guarded_proc<tex_env_vector<GLint>>();
        entries.slots[OSVGPU_GL_GET_TEX_ENV_FV] = surface_guarded_proc<get_tex_env<GLfloat>>();
        entries.slots[OSVGPU_GL_GET_TEX_ENV_IV] = surface_guarded_proc<get_tex_env<GLint>>();
        entries.slots[OSVGPU_GL_TEX_GEN_D] = surface_guarded_proc<tex_gen_mode<GLdouble>>();
        entries.slots[OSVGPU_GL_TEX_GEN_DV] = surface_guarded_proc<tex_gen_mode_vector<GLdouble>>();
        entries.slots[OSVGPU_GL_TEX_GEN_F] = surface_guarded_proc<tex_gen_mode<GLfloat>>();
        entries.slots[OSVGPU_GL_TEX_GEN_FV] = surface_guarded_proc<tex_gen_mode_vector<GLfloat>>();
        entries.slots[OSVGPU_GL_TEX_GEN_I] = surface_guarded_proc<tex_gen_mode<GLint>>();
        entries.slots[OSVGPU_GL_TEX_GEN_IV] = surface_guarded_proc<tex_gen_mode_vector<GLint>>();
        entries.slots[OSVGPU_GL_GET_TEX_GEN_DV] = surface_guarded_proc<get_tex_gen<GLdouble>>();
        entries.slots[OSVGPU_GL_GET_TEX_GEN_FV] = surface_guarded_proc<get_tex_gen<GLfloat>>();
        entries.slots[OSVGPU_GL_GET_TEX_GEN_IV] = surface_guarded_proc<get_tex_gen<GLint>>();
        entries.slots[OSVGPU_GL_BIND_TEXTURE] = surface_guarded_proc<bind_texture>();
        entries.slots[OSVGPU_GL_DELETE_TEXTURES] = surface_guarded_proc<delete_textures>();
        entries.slots[OSVGPU_GL_GEN_TEXTURES] = surface_guarded_proc<gen_textures>();
        entries.slots[OSVGPU_GL_IS_TEXTURE] = surface_guarded_proc<is_texture>();
        entries.slots[OSVGPU_GL_PRIORITIZE_TEXTURES] = surface_guarded_proc<prioritize_textures>();
        entries.slots[OSVGPU_GL_ARE_TEXTURES_RESIDENT] = surface_guarded_proc<are_textures_resident>();
        entries.slots[OSVGPU_GL_NEW_LIST] = surface_guarded_proc<new_list>();
        entries.slots[OSVGPU_GL_END_LIST] = surface_guarded_proc<end_list>();
        entries.slots[OSVGPU_GL_CALL_LIST] = surface_guarded_proc<call_list>();
        entries.slots[OSVGPU_GL_CALL_LISTS] = surface_guarded_proc<call_lists>();
        entries.slots[OSVGPU_GL_LIST_BASE] = surface_guarded_proc<list_base>();
        entries.slots[OSVGPU_GL_DELETE_LISTS] = surface_guarded_proc<delete_lists>();
        entries.slots[OSVGPU_GL_GEN_LISTS] = surface_guarded_proc<gen_lists>();
        entries.slots[OSVGPU_GL_IS_LIST] = surface_guarded_proc<is_list>();
        entries.slots[OSVGPU_GL_COLOR3B] = surface_guarded_proc<color3_scalar<GLbyte>>();
        entries.slots[OSVGPU_GL_COLOR3BV] = surface_guarded_proc<color_vector<GLbyte, 3>>();
        entries.slots[OSVGPU_GL_COLOR4B] = surface_guarded_proc<color_scalar<GLbyte, 4>>();
        entries.slots[OSVGPU_GL_COLOR4BV] = surface_guarded_proc<color_vector<GLbyte, 4>>();
        entries.slots[OSVGPU_GL_COLOR3D] = surface_guarded_proc<color3_scalar<GLdouble>>();
        entries.slots[OSVGPU_GL_COLOR3DV] = surface_guarded_proc<color_vector<GLdouble, 3>>();
        entries.slots[OSVGPU_GL_COLOR4D] = surface_guarded_proc<color_scalar<GLdouble, 4>>();
        entries.slots[OSVGPU_GL_COLOR4DV] = surface_guarded_proc<color_vector<GLdouble, 4>>();
        entries.slots[OSVGPU_GL_COLOR3I] = surface_guarded_proc<color3_scalar<GLint>>();
        entries.slots[OSVGPU_GL_COLOR3IV] = surface_guarded_proc<color_vector<GLint, 3>>();
        entries.slots[OSVGPU_GL_COLOR4I] = surface_guarded_proc<color_scalar<GLint, 4>>();
        entries.slots[OSVGPU_GL_COLOR4IV] = surface_guarded_proc<color_vector<GLint, 4>>();
        entries.slots[OSVGPU_GL_COLOR3S] = surface_guarded_proc<color3_scalar<GLshort>>();
        entries.slots[OSVGPU_GL_COLOR3SV] = surface_guarded_proc<color_vector<GLshort, 3>>();
        entries.slots[OSVGPU_GL_COLOR4S] = surface_guarded_proc<color_scalar<GLshort, 4>>();
        entries.slots[OSVGPU_GL_COLOR4SV] = surface_guarded_proc<color_vector<GLshort, 4>>();
        entries.slots[OSVGPU_GL_COLOR3UBV] = surface_guarded_proc<color_vector<GLubyte, 3>>();
        entries.slots[OSVGPU_GL_COLOR3UI] = surface_guarded_proc<color3_scalar<GLuint>>();
        entries.slots[OSVGPU_GL_COLOR3UIV] = surface_guarded_proc<color_vector<GLuint, 3>>();
        entries.slots[OSVGPU_GL_COLOR4UI] = surface_guarded_proc<color_scalar<GLuint, 4>>();
        entries.slots[OSVGPU_GL_COLOR4UIV] = surface_guarded_proc<color_vector<GLuint, 4>>();
        entries.slots[OSVGPU_GL_COLOR3US] = surface_guarded_proc<color3_scalar<GLushort>>();
        entries.slots[OSVGPU_GL_COLOR3USV] = surface_guarded_proc<color_vector<GLushort, 3>>();
        entries.slots[OSVGPU_GL_COLOR4US] = surface_guarded_proc<color_scalar<GLushort, 4>>();
        entries.slots[OSVGPU_GL_COLOR4USV] = surface_guarded_proc<color_vector<GLushort, 4>>();
        entries.slots[OSVGPU_GL_COLOR3FV] = surface_guarded_proc<color3fv>();
        entries.slots[OSVGPU_GL_COLOR4UBV] = surface_guarded_proc<color4ubv>();
        entries.slots[OSVGPU_GL_INDEX_POINTER] = surface_guarded_proc<index_pointer>();
        entries.slots[OSVGPU_GL_COLOR_POINTER] = surface_guarded_proc<array_pointer<array_color>>();
        entries.slots[OSVGPU_GL_EDGE_FLAG_POINTER] = surface_guarded_proc<edge_flag_pointer>();
        entries.slots[OSVGPU_GL_DISABLE_CLIENT_STATE] = surface_guarded_proc<set_client_state<false>>();
        entries.slots[OSVGPU_GL_ENABLE_CLIENT_STATE] = surface_guarded_proc<set_client_state<true>>();
        entries.slots[OSVGPU_GL_TEX_COORD_POINTER] = surface_guarded_proc<array_pointer<array_texcoord>>();
        entries.slots[OSVGPU_GL_NORMAL_POINTER] = surface_guarded_proc<normal_pointer>();
        entries.slots[OSVGPU_GL_VERTEX_POINTER] = surface_guarded_proc<array_pointer<array_vertex>>();
        entries.slots[OSVGPU_GL_INTERLEAVED_ARRAYS] = surface_guarded_proc<interleaved_arrays>();
        entries.slots[OSVGPU_GL_DRAW_ARRAYS] = surface_guarded_proc<draw_arrays>();
        entries.slots[OSVGPU_GL_DRAW_ELEMENTS] = surface_guarded_proc<draw_elements>();
        entries.slots[OSVGPU_GL_BEGIN] = surface_guarded_proc<begin>();
        entries.slots[OSVGPU_GL_COLOR3F] = surface_guarded_proc<color3f>();
        entries.slots[OSVGPU_GL_COLOR3UB] = surface_guarded_proc<color3ub>();
        entries.slots[OSVGPU_GL_COLOR4F] = surface_guarded_proc<color4f>();
        entries.slots[OSVGPU_GL_COLOR4FV] = surface_guarded_proc<color4fv>();
        entries.slots[OSVGPU_GL_COLOR4UB] = surface_guarded_proc<color4ub>();
        entries.slots[OSVGPU_GL_NORMAL3B] = surface_guarded_proc<normal3<GLbyte>>();
        entries.slots[OSVGPU_GL_NORMAL3BV] = surface_guarded_proc<normal3v<GLbyte>>();
        entries.slots[OSVGPU_GL_NORMAL3D] = surface_guarded_proc<normal3<GLdouble>>();
        entries.slots[OSVGPU_GL_NORMAL3DV] = surface_guarded_proc<normal3v<GLdouble>>();
        entries.slots[OSVGPU_GL_NORMAL3F] = surface_guarded_proc<normal3<GLfloat>>();
        entries.slots[OSVGPU_GL_NORMAL3FV] = surface_guarded_proc<normal3v<GLfloat>>();
        entries.slots[OSVGPU_GL_NORMAL3I] = surface_guarded_proc<normal3<GLint>>();
        entries.slots[OSVGPU_GL_NORMAL3IV] = surface_guarded_proc<normal3v<GLint>>();
        entries.slots[OSVGPU_GL_NORMAL3S] = surface_guarded_proc<normal3<GLshort>>();
        entries.slots[OSVGPU_GL_NORMAL3SV] = surface_guarded_proc<normal3v<GLshort>>();
        entries.slots[OSVGPU_GL_PUSH_ATTRIB] = surface_guarded_proc<push_attrib>();
        entries.slots[OSVGPU_GL_POP_ATTRIB] = surface_guarded_proc<pop_attrib>();
        entries.slots[OSVGPU_GL_ARRAY_ELEMENT] = surface_guarded_proc<array_element>();
        entries.slots[OSVGPU_GL_FOGF] = surface_guarded_proc<fog_scalar<GLfloat>>();
        entries.slots[OSVGPU_GL_FOGFV] = surface_guarded_proc<fog_vector<GLfloat>>();
        entries.slots[OSVGPU_GL_FOGI] = surface_guarded_proc<fog_scalar<GLint>>();
        entries.slots[OSVGPU_GL_FOGIV] = surface_guarded_proc<fog_vector<GLint>>();
        entries.slots[OSVGPU_GL_HINT] = surface_guarded_proc<hint>();
        entries.slots[OSVGPU_GL_LIGHTF] = surface_guarded_proc<lightf>();
        entries.slots[OSVGPU_GL_LIGHTFV] = surface_guarded_proc<lightfv>();
        entries.slots[OSVGPU_GL_LIGHTI] = surface_guarded_proc<lighti>();
        entries.slots[OSVGPU_GL_LIGHTIV] = surface_guarded_proc<lightiv>();
        entries.slots[OSVGPU_GL_LIGHT_MODELF] = surface_guarded_proc<light_model<GLfloat>>();
        entries.slots[OSVGPU_GL_LIGHT_MODELFV] = surface_guarded_proc<light_model_vector<GLfloat>>();
        entries.slots[OSVGPU_GL_LIGHT_MODELI] = surface_guarded_proc<light_model<GLint>>();
        entries.slots[OSVGPU_GL_LIGHT_MODELIV] = surface_guarded_proc<light_model_vector<GLint>>();
        entries.slots[OSVGPU_GL_LINE_WIDTH] = surface_guarded_proc<line_width>();
        entries.slots[OSVGPU_GL_MATERIALF] = surface_guarded_proc<materialf>();
        entries.slots[OSVGPU_GL_MATERIALFV] = surface_guarded_proc<materialfv>();
        entries.slots[OSVGPU_GL_MATERIALI] = surface_guarded_proc<materiali>();
        entries.slots[OSVGPU_GL_MATERIALIV] = surface_guarded_proc<materialiv>();
        entries.slots[OSVGPU_GL_SHADE_MODEL] = surface_guarded_proc<shade_model>();
        entries.slots[OSVGPU_GL_CLIP_PLANE] = surface_guarded_proc<clip_plane>();
        entries.slots[OSVGPU_GL_GET_CLIP_PLANE] = surface_guarded_proc<get_clip_plane>();
        entries.slots[OSVGPU_GL_COLOR_MATERIAL] = surface_guarded_proc<color_material>();
        entries.slots[OSVGPU_GL_CULL_FACE] = surface_guarded_proc<cull_face>();
        entries.slots[OSVGPU_GL_FRONT_FACE] = surface_guarded_proc<front_face>();
        entries.slots[OSVGPU_GL_END] = surface_guarded_proc<end>();
        entries.slots[OSVGPU_GL_VERTEX2D] = surface_guarded_proc<vertex2d>();
        entries.slots[OSVGPU_GL_VERTEX2DV] =
            surface_guarded_proc<vertex_vector<GLdouble, 2>>();
        entries.slots[OSVGPU_GL_VERTEX2I] = surface_guarded_proc<vertex2i>();
        entries.slots[OSVGPU_GL_VERTEX2IV] =
            surface_guarded_proc<vertex_vector<GLint, 2>>();
        entries.slots[OSVGPU_GL_VERTEX2S] = surface_guarded_proc<vertex2s>();
        entries.slots[OSVGPU_GL_VERTEX2SV] =
            surface_guarded_proc<vertex_vector<GLshort, 2>>();
        entries.slots[OSVGPU_GL_VERTEX2F] = surface_guarded_proc<vertex2f>();
        entries.slots[OSVGPU_GL_VERTEX2FV] =
            surface_guarded_proc<vertex_vector<GLfloat, 2>>();
        entries.slots[OSVGPU_GL_VERTEX3D] = surface_guarded_proc<vertex3d>();
        entries.slots[OSVGPU_GL_VERTEX3DV] =
            surface_guarded_proc<vertex_vector<GLdouble, 3>>();
        entries.slots[OSVGPU_GL_VERTEX3F] = surface_guarded_proc<vertex3f>();
        entries.slots[OSVGPU_GL_VERTEX3FV] =
            surface_guarded_proc<vertex_vector<GLfloat, 3>>();
        entries.slots[OSVGPU_GL_VERTEX3I] = surface_guarded_proc<vertex3i>();
        entries.slots[OSVGPU_GL_VERTEX3IV] =
            surface_guarded_proc<vertex_vector<GLint, 3>>();
        entries.slots[OSVGPU_GL_VERTEX3S] = surface_guarded_proc<vertex3s>();
        entries.slots[OSVGPU_GL_VERTEX3SV] =
            surface_guarded_proc<vertex_vector<GLshort, 3>>();
        entries.slots[OSVGPU_GL_VERTEX4D] = surface_guarded_proc<vertex4d>();
        entries.slots[OSVGPU_GL_VERTEX4DV] =
            surface_guarded_proc<vertex_vector<GLdouble, 4>>();
        entries.slots[OSVGPU_GL_VERTEX4F] = surface_guarded_proc<vertex4f>();
        entries.slots[OSVGPU_GL_VERTEX4FV] =
            surface_guarded_proc<vertex_vector<GLfloat, 4>>();
        entries.slots[OSVGPU_GL_VERTEX4I] = surface_guarded_proc<vertex4i>();
        entries.slots[OSVGPU_GL_VERTEX4IV] =
            surface_guarded_proc<vertex_vector<GLint, 4>>();
        entries.slots[OSVGPU_GL_VERTEX4S] = surface_guarded_proc<vertex4s>();
        entries.slots[OSVGPU_GL_VERTEX4SV] =
            surface_guarded_proc<vertex_vector<GLshort, 4>>();
        entries.slots[OSVGPU_GL_CLEAR] = surface_guarded_proc<clear>();
        entries.slots[OSVGPU_GL_INDEX_D] = surface_guarded_proc<index_scalar<GLdouble>>();
        entries.slots[OSVGPU_GL_INDEX_DV] = surface_guarded_proc<index_vector<GLdouble>>();
        entries.slots[OSVGPU_GL_INDEX_F] = surface_guarded_proc<index_scalar<GLfloat>>();
        entries.slots[OSVGPU_GL_INDEX_FV] = surface_guarded_proc<index_vector<GLfloat>>();
        entries.slots[OSVGPU_GL_INDEX_I] = surface_guarded_proc<index_scalar<GLint>>();
        entries.slots[OSVGPU_GL_INDEX_IV] = surface_guarded_proc<index_vector<GLint>>();
        entries.slots[OSVGPU_GL_INDEX_S] = surface_guarded_proc<index_scalar<GLshort>>();
        entries.slots[OSVGPU_GL_INDEX_SV] = surface_guarded_proc<index_vector<GLshort>>();
        entries.slots[OSVGPU_GL_INDEX_UB] = surface_guarded_proc<index_scalar<GLubyte>>();
        entries.slots[OSVGPU_GL_INDEX_UBV] = surface_guarded_proc<index_vector<GLubyte>>();
        entries.slots[OSVGPU_GL_CLEAR_INDEX] = surface_guarded_proc<clear_index>();
        entries.slots[OSVGPU_GL_CLEAR_ACCUM] = surface_guarded_proc<clear_accum>();
        entries.slots[OSVGPU_GL_CLEAR_COLOR] = surface_guarded_proc<clear_color>();
        entries.slots[OSVGPU_GL_SCISSOR] = surface_guarded_proc<scissor>();
        entries.slots[OSVGPU_GL_CLEAR_STENCIL] = surface_guarded_proc<clear_stencil>();
        entries.slots[OSVGPU_GL_DRAW_BUFFER] = surface_guarded_proc<draw_buffer>();
        entries.slots[OSVGPU_GL_READ_BUFFER] = surface_guarded_proc<read_buffer>();
        entries.slots[OSVGPU_GL_COLOR_MASK] = surface_guarded_proc<color_mask>();
        entries.slots[OSVGPU_GL_STENCIL_FUNC] = surface_guarded_proc<stencil_func>();
        entries.slots[OSVGPU_GL_STENCIL_OP] = surface_guarded_proc<stencil_op>();
        entries.slots[OSVGPU_GL_INDEX_MASK] = surface_guarded_proc<index_mask>();
        entries.slots[OSVGPU_GL_STENCIL_MASK] = surface_guarded_proc<stencil_mask>();
        entries.slots[OSVGPU_GL_CLEAR_DEPTH] = surface_guarded_proc<clear_depth>();
        entries.slots[OSVGPU_GL_DEPTH_MASK] = surface_guarded_proc<depth_mask>();
        entries.slots[OSVGPU_GL_ALPHA_FUNC] = surface_guarded_proc<alpha_func>();
        entries.slots[OSVGPU_GL_BLEND_FUNC] = surface_guarded_proc<blend_func>();
        entries.slots[OSVGPU_GL_LOGIC_OP] = surface_guarded_proc<logic_op>();
        entries.slots[OSVGPU_GL_DEPTH_FUNC] = surface_guarded_proc<depth_func>();
        entries.slots[OSVGPU_GL_ENABLE] = surface_guarded_proc<set_capability<true>>();
        entries.slots[OSVGPU_GL_DISABLE] = surface_guarded_proc<set_capability<false>>();
        entries.slots[OSVGPU_GL_IS_ENABLED] = surface_guarded_proc<is_enabled>();
        entries.slots[OSVGPU_GL_FINISH] = surface_guarded_proc<finish>();
        entries.slots[OSVGPU_GL_FLUSH] = surface_guarded_proc<flush>();
        entries.slots[OSVGPU_GL_PIXEL_STORE_I] = surface_guarded_proc<pixel_store_i>();
        entries.slots[OSVGPU_GL_PIXEL_STORE_F] = surface_guarded_proc<pixel_store_f>();
        entries.slots[246] = surface_guarded_proc<pixel_zoom>();
        entries.slots[OSVGPU_GL_PIXEL_TRANSFER_F] = surface_guarded_proc<pixel_transfer_f>();
        entries.slots[OSVGPU_GL_PIXEL_TRANSFER_I] = surface_guarded_proc<pixel_transfer_i>();
        entries.slots[OSVGPU_GL_PIXEL_MAP_FV] = surface_guarded_proc<pixel_mapfv>();
        entries.slots[OSVGPU_GL_PIXEL_MAP_UIV] = surface_guarded_proc<pixel_mapuiv>();
        entries.slots[OSVGPU_GL_PIXEL_MAP_USV] = surface_guarded_proc<pixel_mapusv>();
        entries.slots[OSVGPU_GL_GET_PIXEL_MAP_FV] = surface_guarded_proc<get_pixel_map<GLfloat>>();
        entries.slots[OSVGPU_GL_GET_PIXEL_MAP_UIV] = surface_guarded_proc<get_pixel_map<GLuint>>();
        entries.slots[OSVGPU_GL_GET_PIXEL_MAP_USV] = surface_guarded_proc<get_pixel_map<GLushort>>();
        entries.slots[OSVGPU_GL_READ_PIXELS] = surface_guarded_proc<read_pixels>();
        entries.slots[OSVGPU_GL_COPY_PIXELS] = surface_guarded_proc<copy_pixels>();
        entries.slots[OSVGPU_GL_DRAW_PIXELS] = surface_guarded_proc<draw_pixels>();
        entries.slots[OSVGPU_GL_GET_ERROR] = reinterpret_cast<PROC>(get_error);
        entries.slots[OSVGPU_GL_GET_POINTERV] = surface_guarded_proc<get_pointerv>();
        entries.slots[OSVGPU_GL_PUSH_CLIENT_ATTRIB] = surface_guarded_proc<push_client_attrib>();
        entries.slots[OSVGPU_GL_POP_CLIENT_ATTRIB] = surface_guarded_proc<pop_client_attrib>();
        entries.slots[OSVGPU_GL_GET_BOOLEANV] = surface_guarded_proc<get_state<GLboolean>>();
        entries.slots[OSVGPU_GL_GET_DOUBLEV] = surface_guarded_proc<get_state<GLdouble>>();
        entries.slots[OSVGPU_GL_GET_FLOATV] = surface_guarded_proc<get_state<GLfloat>>();
        entries.slots[OSVGPU_GL_GET_TEX_IMAGE] = surface_guarded_proc<get_tex_image>();
        entries.slots[OSVGPU_GL_GET_TEX_PARAMETER_FV] = surface_guarded_proc<get_tex_parameter_fv>();
        entries.slots[OSVGPU_GL_GET_TEX_PARAMETER_IV] = surface_guarded_proc<get_tex_parameter_iv>();
        entries.slots[OSVGPU_GL_GET_TEX_LEVEL_PARAMETER_FV] = surface_guarded_proc<get_tex_level_parameter<GLfloat>>();
        entries.slots[OSVGPU_GL_GET_TEX_LEVEL_PARAMETER_IV] = surface_guarded_proc<get_tex_level_parameter<GLint>>();
        entries.slots[OSVGPU_GL_GET_INTEGERV] = surface_guarded_proc<get_state<GLint>>();
        entries.slots[OSVGPU_GL_GET_LIGHTFV] = surface_guarded_proc<get_lightfv>();
        entries.slots[OSVGPU_GL_GET_LIGHTIV] = surface_guarded_proc<get_lightiv>();
        entries.slots[OSVGPU_GL_GET_MATERIALFV] = surface_guarded_proc<get_materialfv>();
        entries.slots[OSVGPU_GL_GET_MATERIALIV] = surface_guarded_proc<get_materialiv>();
        entries.slots[OSVGPU_GL_GET_STRING] = surface_guarded_proc<get_string>();
        entries.slots[OSVGPU_GL_DEPTH_RANGE] = surface_guarded_proc<depth_range>();
        entries.slots[OSVGPU_GL_FEEDBACK_BUFFER] = surface_guarded_proc<feedback_buffer>();
        entries.slots[OSVGPU_GL_PASS_THROUGH] = surface_guarded_proc<pass_through>();
        entries.slots[OSVGPU_GL_COPY_PIXELS] = surface_guarded_proc<copy_pixels>();
        entries.slots[OSVGPU_GL_DRAW_PIXELS] = surface_guarded_proc<draw_pixels>();
        entries.slots[OSVGPU_GL_SELECT_BUFFER] = surface_guarded_proc<select_buffer>();
        entries.slots[OSVGPU_GL_RENDER_MODE] = surface_guarded_proc<render_mode>();
        entries.slots[OSVGPU_GL_INIT_NAMES] = surface_guarded_proc<init_names>();
        entries.slots[OSVGPU_GL_LOAD_NAME] = surface_guarded_proc<load_name>();
        entries.slots[OSVGPU_GL_POP_NAME] = surface_guarded_proc<pop_name>();
        entries.slots[OSVGPU_GL_PUSH_NAME] = surface_guarded_proc<push_name>();
        entries.slots[OSVGPU_GL_FRUSTUM] = surface_guarded_proc<frustum>();
        entries.slots[OSVGPU_GL_LOAD_IDENTITY] = surface_guarded_proc<load_identity>();
        entries.slots[OSVGPU_GL_LOAD_MATRIXF] = surface_guarded_proc<load_matrix<GLfloat>>();
        entries.slots[OSVGPU_GL_LOAD_MATRIXD] = surface_guarded_proc<load_matrix<GLdouble>>();
        entries.slots[OSVGPU_GL_MATRIX_MODE] = surface_guarded_proc<matrix_mode>();
        entries.slots[OSVGPU_GL_MULT_MATRIXF] = surface_guarded_proc<mult_matrix<GLfloat>>();
        entries.slots[OSVGPU_GL_MULT_MATRIXD] = surface_guarded_proc<mult_matrix<GLdouble>>();
        entries.slots[OSVGPU_GL_ORTHO] = surface_guarded_proc<ortho>();
        entries.slots[OSVGPU_GL_POP_MATRIX] = surface_guarded_proc<pop_matrix>();
        entries.slots[OSVGPU_GL_PUSH_MATRIX] = surface_guarded_proc<push_matrix>();
        entries.slots[OSVGPU_GL_ROTATEF] = surface_guarded_proc<rotate<GLfloat>>();
        entries.slots[OSVGPU_GL_ROTATED] = surface_guarded_proc<rotate<GLdouble>>();
        entries.slots[OSVGPU_GL_SCALEF] = surface_guarded_proc<scale<GLfloat>>();
        entries.slots[OSVGPU_GL_SCALED] = surface_guarded_proc<scale<GLdouble>>();
        entries.slots[OSVGPU_GL_TRANSLATEF] = surface_guarded_proc<translate<GLfloat>>();
        entries.slots[OSVGPU_GL_TRANSLATED] = surface_guarded_proc<translate<GLdouble>>();
        entries.slots[OSVGPU_GL_VIEWPORT] = surface_guarded_proc<viewport>();
        return entries;
    }();
    return table;
}

bool valid_pixel_format(int index)
{
    return index >= depth_free_format && index <= pixel_format_count;
}

PIXELFORMATDESCRIPTOR describe_pixel_format(int index)
{
    PIXELFORMATDESCRIPTOR format = {};
    format.nSize = sizeof(format);
    format.nVersion = 1;
    // Windowed hardware ICD contexts use the composited pixel-format path.
    format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER |
                     PFD_SUPPORT_COMPOSITION;
    format.iPixelType = PFD_TYPE_RGBA;
    // PIXELFORMATDESCRIPTOR counts RGB bitplanes separately from alpha.
    format.cColorBits = 24;
    format.cRedBits = format.cGreenBits = format.cBlueBits = format.cAlphaBits = 8;
    format.cGreenShift = 8;
    format.cBlueShift = 16;
    format.cAlphaShift = 24;
    format.cDepthBits = depth_format(index).bits;
    format.cStencilBits = depth_format(index).stencil_bits;
    return format;
}

bool display_dc(HDC dc)
{
    if (GetObjectType(dc) == OBJ_DC && GetDeviceCaps(dc, TECHNOLOGY) == DT_RASDISPLAY)
        return true;
    SetLastError(ERROR_INVALID_HANDLE);
    return false;
}

constexpr int attribute_slots = WGL_AUX_BUFFERS_ARB - WGL_NUMBER_PIXEL_FORMATS_ARB + 1;
constexpr int transparency_slots = 5;
constexpr int srgb_attribute_slot = attribute_slots + transparency_slots;

int pixel_attribute_slot(int attribute)
{
    if (attribute >= WGL_NUMBER_PIXEL_FORMATS_ARB && attribute <= WGL_AUX_BUFFERS_ARB)
        return attribute - WGL_NUMBER_PIXEL_FORMATS_ARB;
    if (attribute >= WGL_TRANSPARENT_RED_VALUE_ARB && attribute <= WGL_TRANSPARENT_INDEX_VALUE_ARB)
        return attribute_slots + attribute - WGL_TRANSPARENT_RED_VALUE_ARB;
    if (attribute == WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB)
        return srgb_attribute_slot;
    return -1;
}

int pixel_attribute(int index, int attribute)
{
    const auto format = describe_pixel_format(index);
    switch (attribute) {
    case WGL_NUMBER_PIXEL_FORMATS_ARB: return pixel_format_count;
    case WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB: return srgb_capable(index);
    case WGL_DRAW_TO_WINDOW_ARB: return !!(format.dwFlags & PFD_DRAW_TO_WINDOW);
    case WGL_DRAW_TO_BITMAP_ARB: return !!(format.dwFlags & PFD_DRAW_TO_BITMAP);
    case WGL_ACCELERATION_ARB: return WGL_FULL_ACCELERATION_ARB;
    case WGL_NEED_PALETTE_ARB: return !!(format.dwFlags & PFD_NEED_PALETTE);
    case WGL_NEED_SYSTEM_PALETTE_ARB: return !!(format.dwFlags & PFD_NEED_SYSTEM_PALETTE);
    case WGL_SWAP_LAYER_BUFFERS_ARB: return !!(format.dwFlags & PFD_SWAP_LAYER_BUFFERS);
    case WGL_SWAP_METHOD_ARB: return WGL_SWAP_UNDEFINED_ARB;
    case WGL_SUPPORT_GDI_ARB: return !!(format.dwFlags & PFD_SUPPORT_GDI);
    case WGL_SUPPORT_OPENGL_ARB: return !!(format.dwFlags & PFD_SUPPORT_OPENGL);
    case WGL_DOUBLE_BUFFER_ARB: return !!(format.dwFlags & PFD_DOUBLEBUFFER);
    case WGL_STEREO_ARB: return !!(format.dwFlags & PFD_STEREO);
    case WGL_PIXEL_TYPE_ARB: return WGL_TYPE_RGBA_ARB;
    case WGL_COLOR_BITS_ARB: return format.cColorBits;
    case WGL_RED_BITS_ARB: return format.cRedBits;
    case WGL_RED_SHIFT_ARB: return format.cRedShift;
    case WGL_GREEN_BITS_ARB: return format.cGreenBits;
    case WGL_GREEN_SHIFT_ARB: return format.cGreenShift;
    case WGL_BLUE_BITS_ARB: return format.cBlueBits;
    case WGL_BLUE_SHIFT_ARB: return format.cBlueShift;
    case WGL_ALPHA_BITS_ARB: return format.cAlphaBits;
    case WGL_ALPHA_SHIFT_ARB: return format.cAlphaShift;
    case WGL_ACCUM_BITS_ARB: return format.cAccumBits;
    case WGL_ACCUM_RED_BITS_ARB: return format.cAccumRedBits;
    case WGL_ACCUM_GREEN_BITS_ARB: return format.cAccumGreenBits;
    case WGL_ACCUM_BLUE_BITS_ARB: return format.cAccumBlueBits;
    case WGL_ACCUM_ALPHA_BITS_ARB: return format.cAccumAlphaBits;
    case WGL_DEPTH_BITS_ARB: return format.cDepthBits;
    case WGL_STENCIL_BITS_ARB: return format.cStencilBits;
    case WGL_AUX_BUFFERS_ARB: return format.cAuxBuffers;
    default: return 0; // No layers, layer sharing or transparent colors.
    }
}

BOOL invalid_pixel_attribute()
{
    SetLastError(ERROR_INVALID_DATA);
    return FALSE;
}

template<typename T>
BOOL WINAPI get_pixel_format_attributes(HDC dc, int index, int layer, UINT count,
                                        const int *attributes, T *values)
{
    if (!display_dc(dc))
        return FALSE;
    if (count && (!attributes || !values)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    for (UINT i = 0; i < count; ++i) {
        if (pixel_attribute_slot(attributes[i]) < 0)
            return invalid_pixel_attribute();
        if (attributes[i] != WGL_NUMBER_PIXEL_FORMATS_ARB &&
            (!valid_pixel_format(index) || layer != 0)) {
            SetLastError(ERROR_INVALID_PIXEL_FORMAT);
            return FALSE;
        }
    }
    for (UINT i = 0; i < count; ++i)
        values[i] = static_cast<T>(pixel_attribute(index, attributes[i]));
    return TRUE;
}

enum class Match { exact, minimum, query_only };

Match pixel_attribute_match(int attribute)
{
    switch (attribute) {
    case WGL_NUMBER_PIXEL_FORMATS_ARB:
    case WGL_RED_SHIFT_ARB:
    case WGL_GREEN_SHIFT_ARB:
    case WGL_BLUE_SHIFT_ARB:
    case WGL_ALPHA_SHIFT_ARB:
    case WGL_TRANSPARENT_ARB:
    case WGL_TRANSPARENT_VALUE_EXT:
    case WGL_TRANSPARENT_RED_VALUE_ARB:
    case WGL_TRANSPARENT_GREEN_VALUE_ARB:
    case WGL_TRANSPARENT_BLUE_VALUE_ARB:
    case WGL_TRANSPARENT_ALPHA_VALUE_ARB:
    case WGL_TRANSPARENT_INDEX_VALUE_ARB:
    // There are no overlay or underlay planes to constrain.
    case WGL_SHARE_DEPTH_ARB:
    case WGL_SHARE_STENCIL_ARB:
    case WGL_SHARE_ACCUM_ARB:
        return Match::query_only;
    case WGL_NUMBER_OVERLAYS_ARB:
    case WGL_NUMBER_UNDERLAYS_ARB:
    case WGL_COLOR_BITS_ARB:
    case WGL_RED_BITS_ARB:
    case WGL_GREEN_BITS_ARB:
    case WGL_BLUE_BITS_ARB:
    case WGL_ALPHA_BITS_ARB:
    case WGL_ACCUM_BITS_ARB:
    case WGL_ACCUM_RED_BITS_ARB:
    case WGL_ACCUM_GREEN_BITS_ARB:
    case WGL_ACCUM_BLUE_BITS_ARB:
    case WGL_ACCUM_ALPHA_BITS_ARB:
    case WGL_DEPTH_BITS_ARB:
    case WGL_STENCIL_BITS_ARB:
    case WGL_AUX_BUFFERS_ARB:
        return Match::minimum;
    default:
        return Match::exact;
    }
}

struct PixelRequirement {
    int attribute = 0;
    double value = 0;
    Match match = Match::exact;
};

template<typename T>
bool read_pixel_requirements(const T *list, PixelRequirement *requirements)
{
    for (; list && list[0]; list += 2) {
        const double token = list[0];
        if (!std::isfinite(token) || token < WGL_NUMBER_PIXEL_FORMATS_ARB ||
            token > WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB || token != std::trunc(token))
            return false;
        const int attribute = static_cast<int>(token);
        const int slot = pixel_attribute_slot(attribute);
        const Match match = pixel_attribute_match(attribute);
        if (slot < 0 || !std::isfinite(list[1]))
            return false;
        if (match != Match::query_only)
            requirements[slot] = {attribute, static_cast<double>(list[1]), match};
    }
    return true;
}

BOOL WINAPI choose_pixel_format(HDC dc, const int *integers, const FLOAT *floats,
                                UINT capacity, int *formats, UINT *count)
{
    if (!display_dc(dc))
        return FALSE;
    if (!count || (capacity && !formats)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    PixelRequirement requirements[srgb_attribute_slot + 1];
    if (!read_pixel_requirements(integers, requirements) ||
        !read_pixel_requirements(floats, requirements))
        return invalid_pixel_attribute();

    struct Candidate { int index; double excess; };
    std::array<Candidate, pixel_format_count> candidates{};
    UINT matches = 0;
    for (int index = depth_free_format; index <= pixel_format_count; ++index) {
        bool matches_format = true;
        double excess = 0;
        for (const auto &requirement : requirements) {
            if (!requirement.attribute) continue;
            const double actual = pixel_attribute(index, requirement.attribute);
            if (requirement.match == Match::minimum ? actual < requirement.value
                                                     : actual != requirement.value) {
                matches_format = false;
                break;
            }
            if (requirement.match == Match::minimum)
                excess += actual - requirement.value;
        }
        if (matches_format) candidates[matches++] = {index, excess};
    }
    // Existing format order breaks ties so linear formats stay preferred.
    std::sort(candidates.begin(), candidates.begin() + matches,
              [](const auto &a, const auto &b) { return a.excess == b.excess ? a.index < b.index : a.excess < b.excess; });
    *count = std::min(matches, capacity);
    for (UINT i = 0; i < *count; ++i) formats[i] = candidates[i].index;
    return TRUE;
}

constexpr char wgl_extension_string[] =
    "WGL_ARB_create_context WGL_OSVGPU_experimental_context WGL_ARB_extensions_string WGL_ARB_pixel_format WGL_ARB_framebuffer_sRGB "
    "WGL_EXT_extensions_string WGL_EXT_pixel_format WGL_EXT_framebuffer_sRGB "
    "WGL_EXT_swap_control"
#if OSVGPU_INTERNAL_INTEROP_BACKING
    " WGL_NV_DX_interop WGL_NV_DX_interop2"
#endif
    ;

const char *WINAPI wgl_extensions(HDC dc)
{
    return display_dc(dc) ? wgl_extension_string : nullptr;
}

const char *WINAPI wgl_extensions_ext()
{
    return current ? wgl_extensions(current->dc) : nullptr;
}

constexpr wchar_t interval_property[] = L"OSVGPU.WGL.SwapInterval";
constexpr UINT max_swap_interval = 4;
UINT window_swap_interval(HWND window)
{
    const auto encoded = reinterpret_cast<UINT_PTR>(GetPropW(window, interval_property));
    return encoded >= 1 && encoded <= max_swap_interval + 1 ? static_cast<UINT>(encoded - 1) : 1;
}

HWND current_swap_window()
{
    if (in_surface_setup) {
        SetLastError(ERROR_BUSY);
        return nullptr;
    }
    if (!current) {
        SetLastError(ERROR_DC_NOT_FOUND);
        return nullptr;
    }
    const HWND window = WindowFromDC(current->dc);
    // A context can bind before adapter discovery succeeds. Swap interval is
    // window state, so it remains usable while that drawable has no generation.
    if (!window || !IsWindow(window) ||
        (current->drawable && (window != current->drawable->window ||
            (current->drawable->generation && !current->drawable->live_window())))) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return nullptr;
    }
    return window;
}

BOOL WINAPI wgl_swap_interval(int interval)
{
    if (interval < 0) {
        SetLastError(ERROR_INVALID_DATA);
        return FALSE;
    }
    const HWND window = current_swap_window();
    if (!window) return FALSE;
    BackendLock lock(current->backend);
    const UINT_PTR encoded = std::min(static_cast<UINT>(interval), max_swap_interval) + 1;
    return SetPropW(window, interval_property, reinterpret_cast<HANDLE>(encoded));
}

int WINAPI wgl_get_swap_interval()
{
    const HWND window = current_swap_window();
    if (!window) return 0;
    BackendLock lock(current->backend);
    return static_cast<int>(window_swap_interval(window));
}
}

#define ICD extern "C" __declspec(dllexport)
#ifdef OSVGPU_GL_CLIP_PROBE
ICD BOOL APIENTRY OsvgpuClipBoundaryProbe(const GLfloat *triples, GLfloat *output,
                                           UINT capacity, UINT *count, GLdouble *area)
{
    return clip_probe(triples, output, capacity, count, area);
}
ICD BOOL APIENTRY OsvgpuClipSegmentProbe(const GLfloat *pairs, GLfloat *output, UINT *count)
{
    return clip_segment_probe(pairs, output, count);
}
#endif
/* Diagnostic address source: the OpenGL 1.1 client dispatch table returned
 * to opengl32 by DrvSetContext, rather than opengl32's import trampoline. */
ICD PROC APIENTRY OsvgpuRendererDispatchAddress()
{
    return dispatch().slots[OSVGPU_GL_GET_STRING];
}

ICD LONG APIENTRY DrvDescribePixelFormat(HDC, LONG index, ULONG bytes,
                                         PIXELFORMATDESCRIPTOR *out)
{
    if (!out)
        return pixel_format_count;
    if (!valid_pixel_format(index) || bytes < sizeof(*out))
        return 0;
    *out = describe_pixel_format(index);
    return pixel_format_count;
}

ICD BOOL APIENTRY DrvSetPixelFormat(HDC dc, LONG index)
{
    return dc && valid_pixel_format(index);
}

ICD osvgpu_gl_context_handle APIENTRY DrvCreateContext(HDC dc)
{
    if (!dc) {
        SetLastError(ERROR_INVALID_HANDLE);
        return 0;
    }
    const int pixel_format = GetPixelFormat(dc);
    if (!valid_pixel_format(pixel_format)) {
        SetLastError(ERROR_INVALID_PIXEL_FORMAT);
        return 0;
    }
    Context *context = new (std::nothrow) Context{dc, pixel_format};
    if (!context) {
        SetLastError(ERROR_OUTOFMEMORY);
        return 0;
    }

    context->list_space = new (std::nothrow) ListSpace;
    if (!context->list_space) {
        delete context;
        SetLastError(ERROR_OUTOFMEMORY);
        return 0;
    }

    AcquireSRWLockExclusive(&contexts_lock);
    const osvgpu_gl_context_handle handle = next_handle;
    if (handle) {
        ++next_handle;
        context->handle = handle;
        context->next = contexts;
        contexts = context;
    }
    ReleaseSRWLockExclusive(&contexts_lock);
    if (!handle) {
        delete context;
        SetLastError(ERROR_OUTOFMEMORY);
    }
    return handle;
}

ICD osvgpu_gl_context_handle APIENTRY DrvCreateLayerContext(HDC dc, INT layer)
{
    return layer == 0 ? DrvCreateContext(dc) : 0;
}

ICD BOOL APIENTRY DrvDeleteContext(osvgpu_gl_context_handle handle)
{
    drain_pending_retirement();
    RetiredDrawables retired;
    AcquireSRWLockExclusive(&contexts_lock);
    Context **link = find_context(handle);
    Context *context = *link;
    if (!context || context->bound || context->swapping || context->binding_backend) {
        ReleaseSRWLockExclusive(&contexts_lock);
        return FALSE;
    }
    *link = context->next;
    delete_context_storage(context, retired);
    ReleaseSRWLockExclusive(&contexts_lock);
    return TRUE;
}

ICD BOOL APIENTRY DrvReleaseContext(osvgpu_gl_context_handle handle)
{
    if (in_surface_setup) {
        SetLastError(ERROR_BUSY);
        return FALSE;
    }
    if (!current || current->handle != handle)
        return FALSE;
    AcquireSRWLockExclusive(&contexts_lock);
    current->flush_binding();
    current->bound = false;
    current = nullptr;
    ++binding_serial;
    ReleaseSRWLockExclusive(&contexts_lock);
    return TRUE;
}

ICD const osvgpu_gl_dispatch *APIENTRY DrvSetContext(HDC dc, osvgpu_gl_context_handle handle,
                                                    osvgpu_gl_set_dispatch)
{
    if (in_surface_setup) {
        SetLastError(ERROR_BUSY);
        return nullptr;
    }
    const auto entry_serial = binding_serial;
    drain_pending_retirement();
    if (binding_serial != entry_serial) {
        SetLastError(ERROR_BUSY);
        return nullptr;
    }
    RetiredDrawables retired;
    AcquireSRWLockExclusive(&contexts_lock);
    Context *context = *find_context(handle);
    if (!context || !dc) {
        ReleaseSRWLockExclusive(&contexts_lock);
        SetLastError(ERROR_INVALID_HANDLE);
        return nullptr;
    }
    const HWND window = WindowFromDC(dc);
    DWORD owner = 0;
    if (!window || !GetWindowThreadProcessId(window, &owner) || owner != GetCurrentProcessId()) {
        ReleaseSRWLockExclusive(&contexts_lock);
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return nullptr;
    }

    if (GetPixelFormat(dc) != context->pixel_format) {
        ReleaseSRWLockExclusive(&contexts_lock);
        SetLastError(ERROR_INVALID_PIXEL_FORMAT);
        return nullptr;
    }
    if (context->swapping || context->binding_backend || (context->bound && context != current)) {
        ReleaseSRWLockExclusive(&contexts_lock);
        SetLastError(ERROR_BUSY);
        return nullptr;
    }
    auto *previous = context->drawable;
    DrawableRundown rundown;
    DWORD status = select_drawable(*context, window, rundown, retired);
    if (rundown.drawable) {
        const auto serial = binding_serial;
        ReleaseSRWLockExclusive(&contexts_lock);
        rundown.storage.release_device_storage();
        AcquireSRWLockExclusive(&contexts_lock);
        auto *slot = rundown.drawable;
        auto *backend = rundown.backend;
        {
            BackendLock lock(backend);
            if (!slot->live_window() || GetPropW(window, drawable_property) != slot ||
                WindowFromDC(dc) != window ||
                !GetWindowThreadProcessId(window, &owner) || owner != GetCurrentProcessId())
                status = ERROR_INVALID_WINDOW_HANDLE;
            else if (GetPixelFormat(dc) != context->pixel_format)
                status = ERROR_INVALID_PIXEL_FORMAT;
            else if (binding_serial != serial)
                status = ERROR_BUSY; // A reentrant bind or release changed this thread.
        }
        if (status == ERROR_SUCCESS)
            status = select_drawable(*context, window, rundown, retired);
        {
            BackendLock lock(backend);
            slot->recreating = false;
        }
        unreserve_window(slot);
        context->binding_backend = nullptr;
        retire_drawables(backend, retired);
        release_backend(backend, retired);
    }
    if (status != ERROR_SUCCESS) {
        ReleaseSRWLockExclusive(&contexts_lock);
        retired.drain();
        SetLastError(status);
        return nullptr;
    }
    if (current) {
        if (current != context || (previous == context->drawable && current->dc != dc))
            current->flush_binding();
        current->bound = false;
    }
    current = context;
    current->dc = dc;
    retire_drawables(current->backend, retired);
    ++binding_serial;
    current->bound = true;
    RECT client = {};
    if (GetClientRect(window, &client) && client.right > 0 && client.bottom > 0) {
        if (!current->viewport_set)
            viewport(0, 0, client.right, client.bottom);
        if (!current->scissor.initialized)
            current->scissor = {0, 0, client.right, client.bottom, true, current->scissor.enabled};
    }
    // Association and TLS are committed exactly once. Storage detached by
    // this commit is drained by a later entry, never by this return path.
    defer_retirement(retired);
    ReleaseSRWLockExclusive(&contexts_lock);
    if (context->core) {
        static const osvgpu_gl_dispatch table = [] {
            osvgpu_gl_dispatch result = {OSVGPU_GL_DISPATCH_COUNT, {}};
            for (auto &slot : result.slots)
                slot = surface_guarded_proc<unsupported>();
            // OpenGL 1.0/1.1 functions retained in the 3.3 core profile.
            for (auto slot : {
                OSVGPU_GL_BLEND_FUNC, OSVGPU_GL_CLEAR, OSVGPU_GL_CLEAR_COLOR,
                OSVGPU_GL_CLEAR_DEPTH, OSVGPU_GL_CLEAR_STENCIL, OSVGPU_GL_COLOR_MASK,
                OSVGPU_GL_CULL_FACE, OSVGPU_GL_DEPTH_FUNC, OSVGPU_GL_DEPTH_MASK,
                OSVGPU_GL_DEPTH_RANGE, OSVGPU_GL_DISABLE, OSVGPU_GL_DRAW_BUFFER,
                OSVGPU_GL_ENABLE, OSVGPU_GL_FINISH, OSVGPU_GL_FLUSH,
                OSVGPU_GL_FRONT_FACE, OSVGPU_GL_GET_BOOLEANV, OSVGPU_GL_GET_DOUBLEV,
                OSVGPU_GL_GET_ERROR, OSVGPU_GL_GET_FLOATV, OSVGPU_GL_GET_INTEGERV,
                OSVGPU_GL_GET_POINTERV, OSVGPU_GL_GET_STRING, OSVGPU_GL_GET_TEX_IMAGE, OSVGPU_GL_GET_TEX_LEVEL_PARAMETER_FV,
                OSVGPU_GL_GET_TEX_LEVEL_PARAMETER_IV, OSVGPU_GL_GET_TEX_PARAMETER_FV, OSVGPU_GL_GET_TEX_PARAMETER_IV,
                OSVGPU_GL_HINT, OSVGPU_GL_IS_ENABLED, OSVGPU_GL_LINE_WIDTH,
                OSVGPU_GL_LOGIC_OP, OSVGPU_GL_PIXEL_STORE_F, OSVGPU_GL_PIXEL_STORE_I,
                OSVGPU_GL_POINT_SIZE, OSVGPU_GL_POLYGON_MODE, OSVGPU_GL_READ_BUFFER,
                OSVGPU_GL_READ_PIXELS, OSVGPU_GL_SCISSOR, OSVGPU_GL_STENCIL_FUNC,
                OSVGPU_GL_STENCIL_MASK, OSVGPU_GL_STENCIL_OP, OSVGPU_GL_TEX_IMAGE1D,
                OSVGPU_GL_TEX_IMAGE2D, OSVGPU_GL_TEX_PARAMETER_F, OSVGPU_GL_TEX_PARAMETER_FV,
                OSVGPU_GL_TEX_PARAMETER_I, OSVGPU_GL_TEX_PARAMETER_IV, OSVGPU_GL_VIEWPORT,
                OSVGPU_GL_BIND_TEXTURE, OSVGPU_GL_COPY_TEX_IMAGE1D, OSVGPU_GL_COPY_TEX_IMAGE2D,
                OSVGPU_GL_COPY_TEX_SUB_IMAGE1D, OSVGPU_GL_COPY_TEX_SUB_IMAGE2D, OSVGPU_GL_DELETE_TEXTURES,
                OSVGPU_GL_DRAW_ARRAYS, OSVGPU_GL_DRAW_ELEMENTS, OSVGPU_GL_GEN_TEXTURES,
                OSVGPU_GL_IS_TEXTURE, OSVGPU_GL_POLYGON_OFFSET, OSVGPU_GL_TEX_SUB_IMAGE1D,
                OSVGPU_GL_TEX_SUB_IMAGE2D,
            }) result.slots[slot] = dispatch().slots[slot];
            return result;
        }();
        return &table;
    }
    return &dispatch();
}

ICD BOOL APIENTRY DrvValidateVersion(ULONG version) { return version == 1; }
ICD PROC APIENTRY DrvGetProcAddress(LPCSTR name)
{
    if (!current) { SetLastError(ERROR_DC_NOT_FOUND); return nullptr; }
    if (!name || !*name) { SetLastError(ERROR_INVALID_PARAMETER); return nullptr; }
#if OSVGPU_INTERNAL_INTEROP_BACKING
    if (const auto proc = dx_interop_proc(name)) return proc;
#endif
    if (current->core) {
        struct Entry { const char *name; PROC address; };
        static const Entry core_procs[] = {
            {"glActiveTexture", reinterpret_cast<PROC>(CoreGuard<coreActiveTexture>::call)},
        {"glAttachShader", reinterpret_cast<PROC>(CoreGuard<coreAttachShader>::call)},
        {"glBeginQuery", reinterpret_cast<PROC>(CoreGuard<coreBeginQuery>::call)},
        {"glBeginTransformFeedback", reinterpret_cast<PROC>(CoreGuard<coreBeginTransformFeedback>::call)},
        {"glBindBufferBase", reinterpret_cast<PROC>(CoreGuard<coreBindBufferBase>::call)},
            {"glBindBufferRange", reinterpret_cast<PROC>(CoreGuard<coreBindBufferRange>::call)},
        {"glBindFramebuffer", reinterpret_cast<PROC>(CoreGuard<coreBindFramebuffer>::call)},
            {"glBindImageTexture", reinterpret_cast<PROC>(CoreGuard<coreBindImageTexture>::call)},
        {"glBindRenderbuffer", reinterpret_cast<PROC>(CoreGuard<coreBindRenderbuffer>::call)},
        {"glBindSampler", reinterpret_cast<PROC>(CoreGuard<coreBindSampler>::call)},
            {"glBindSamplers", reinterpret_cast<PROC>(CoreGuard<coreBindSamplers>::call)},
            {"glBindTextureUnit", reinterpret_cast<PROC>(CoreGuard<coreBindTextureUnit>::call)},
            {"glBindTextures", reinterpret_cast<PROC>(CoreGuard<coreBindTextures>::call)},
            {"glBindTransformFeedback", reinterpret_cast<PROC>(CoreGuard<coreBindTransformFeedback>::call)},
        {"glBindVertexArray", reinterpret_cast<PROC>(CoreGuard<coreBindVertexArray>::call)},
            {"glBindVertexBuffer", reinterpret_cast<PROC>(CoreGuard<coreBindVertexBuffer>::call)},
            {"glBindVertexBuffers", reinterpret_cast<PROC>(CoreGuard<coreBindVertexBuffers>::call)},
        {"glBlitFramebuffer", reinterpret_cast<PROC>(CoreGuard<coreBlitFramebuffer>::call)},
            {"glBufferStorage", reinterpret_cast<PROC>(CoreGuard<coreBufferStorage>::call)},
            {"glBufferSubData", reinterpret_cast<PROC>(CoreGuard<coreBufferSubData>::call)},
        {"glCheckFramebufferStatus", reinterpret_cast<PROC>(CoreGuard<coreCheckFramebufferStatus>::call)},
        {"glClientWaitSync", reinterpret_cast<PROC>(CoreGuard<coreClientWaitSync>::call)},
        {"glCompileShader", reinterpret_cast<PROC>(CoreGuard<coreCompileShader>::call)},
            {"glCopyBufferSubData", reinterpret_cast<PROC>(CoreGuard<coreCopyBufferSubData>::call)},
            {"glCopyNamedBufferSubData", reinterpret_cast<PROC>(CoreGuard<coreCopyNamedBufferSubData>::call)},
            {"glCreateBuffers", reinterpret_cast<PROC>(CoreGuard<coreCreateBuffers>::call)},
        {"glCreateProgram", reinterpret_cast<PROC>(CoreGuard<coreCreateProgram>::call)},
        {"glCreateShader", reinterpret_cast<PROC>(CoreGuard<coreCreateShader>::call)},
            {"glCreateTextures", reinterpret_cast<PROC>(CoreGuard<coreCreateTextures>::call)},
            {"glCreateVertexArrays", reinterpret_cast<PROC>(CoreGuard<coreCreateVertexArrays>::call)},
            {"glDebugMessageCallback", reinterpret_cast<PROC>(CoreGuard<coreDebugMessageCallback>::call)},
            {"glDebugMessageControl", reinterpret_cast<PROC>(CoreGuard<coreDebugMessageControl>::call)},
            {"glDebugMessageInsert", reinterpret_cast<PROC>(CoreGuard<coreDebugMessageInsert>::call)},
        {"glDeleteFramebuffers", reinterpret_cast<PROC>(CoreGuard<coreDeleteFramebuffers>::call)},
            {"glDeleteProgram", reinterpret_cast<PROC>(CoreGuard<coreDeleteProgram>::call)},
        {"glDeleteQueries", reinterpret_cast<PROC>(CoreGuard<coreDeleteQueries>::call)},
        {"glDeleteRenderbuffers", reinterpret_cast<PROC>(CoreGuard<coreDeleteRenderbuffers>::call)},
        {"glDeleteSamplers", reinterpret_cast<PROC>(CoreGuard<coreDeleteSamplers>::call)},
            {"glDeleteShader", reinterpret_cast<PROC>(CoreGuard<coreDeleteShader>::call)},
        {"glDeleteSync", reinterpret_cast<PROC>(CoreGuard<coreDeleteSync>::call)},
            {"glDeleteTransformFeedbacks", reinterpret_cast<PROC>(CoreGuard<coreDeleteTransformFeedbacks>::call)},
            {"glDeleteVertexArrays", reinterpret_cast<PROC>(CoreGuard<coreDeleteVertexArrays>::call)},
            {"glDetachShader", reinterpret_cast<PROC>(CoreGuard<coreDetachShader>::call)},
            {"glDisableVertexArrayAttrib", reinterpret_cast<PROC>(CoreGuard<coreDisableVertexArrayAttrib>::call)},
            {"glDisableVertexAttribArray", reinterpret_cast<PROC>(CoreGuard<coreDisableVertexAttribArray>::call)},
            {"glDispatchCompute", reinterpret_cast<PROC>(CoreGuard<coreDispatchCompute>::call)},
            {"glDispatchComputeIndirect", reinterpret_cast<PROC>(CoreGuard<coreDispatchComputeIndirect>::call)},
            {"glDrawArraysIndirect", reinterpret_cast<PROC>(CoreGuard<coreDrawArraysIndirect>::call)},
        {"glDrawArraysInstanced", reinterpret_cast<PROC>(CoreGuard<coreDrawArraysInstanced>::call)},
            {"glDrawArraysInstancedBaseInstance", reinterpret_cast<PROC>(CoreGuard<coreDrawArraysInstancedBaseInstance>::call)},
        {"glDrawBuffers", reinterpret_cast<PROC>(CoreGuard<coreDrawBuffers>::call)},
            {"glDrawElementsBaseVertex", reinterpret_cast<PROC>(CoreGuard<coreDrawElementsBaseVertex>::call)},
            {"glDrawElementsIndirect", reinterpret_cast<PROC>(CoreGuard<coreDrawElementsIndirect>::call)},
            {"glDrawElementsInstanced", reinterpret_cast<PROC>(CoreGuard<coreDrawElementsInstanced>::call)},
            {"glDrawElementsInstancedBaseInstance", reinterpret_cast<PROC>(CoreGuard<coreDrawElementsInstancedBaseInstance>::call)},
            {"glDrawElementsInstancedBaseVertex", reinterpret_cast<PROC>(CoreGuard<coreDrawElementsInstancedBaseVertex>::call)},
            {"glDrawElementsInstancedBaseVertexBaseInstance", reinterpret_cast<PROC>(CoreGuard<coreDrawElementsInstancedBaseVertexBaseInstance>::call)},
            {"glDrawRangeElements", reinterpret_cast<PROC>(CoreGuard<coreDrawRangeElements>::call)},
            {"glDrawRangeElementsBaseVertex", reinterpret_cast<PROC>(CoreGuard<coreDrawRangeElementsBaseVertex>::call)},
            {"glEnableVertexArrayAttrib", reinterpret_cast<PROC>(CoreGuard<coreEnableVertexArrayAttrib>::call)},
        {"glEnableVertexAttribArray", reinterpret_cast<PROC>(CoreGuard<coreEnableVertexAttribArray>::call)},
        {"glEndQuery", reinterpret_cast<PROC>(CoreGuard<coreEndQuery>::call)},
        {"glEndTransformFeedback", reinterpret_cast<PROC>(CoreGuard<coreEndTransformFeedback>::call)},
        {"glFenceSync", reinterpret_cast<PROC>(CoreGuard<coreFenceSync>::call)},
            {"glFlushMappedBufferRange", reinterpret_cast<PROC>(CoreGuard<coreFlushMappedBufferRange>::call)},
            {"glFlushMappedNamedBufferRange", reinterpret_cast<PROC>(CoreGuard<coreFlushMappedNamedBufferRange>::call)},
        {"glFramebufferParameteri", reinterpret_cast<PROC>(CoreGuard<coreFramebufferParameteri>::call)},
        {"glFramebufferRenderbuffer", reinterpret_cast<PROC>(CoreGuard<coreFramebufferRenderbuffer>::call)},
        {"glFramebufferTexture2D", reinterpret_cast<PROC>(CoreGuard<coreFramebufferTexture2D>::call)},
        {"glGenFramebuffers", reinterpret_cast<PROC>(CoreGuard<coreGenFramebuffers>::call)},
        {"glGenQueries", reinterpret_cast<PROC>(CoreGuard<coreGenQueries>::call)},
        {"glGenRenderbuffers", reinterpret_cast<PROC>(CoreGuard<coreGenRenderbuffers>::call)},
        {"glGenSamplers", reinterpret_cast<PROC>(CoreGuard<coreGenSamplers>::call)},
            {"glGenTransformFeedbacks", reinterpret_cast<PROC>(CoreGuard<coreGenTransformFeedbacks>::call)},
        {"glGenVertexArrays", reinterpret_cast<PROC>(CoreGuard<coreGenVertexArrays>::call)},
        {"glGenerateMipmap", reinterpret_cast<PROC>(CoreGuard<coreGenerateMipmap>::call)},
            {"glGetAttribLocation", reinterpret_cast<PROC>(CoreGuard<coreGetAttribLocation>::call)},
            {"glGetBufferParameteri64v", reinterpret_cast<PROC>(CoreGuard<coreGetBufferParameter<GLint64>>::call)},
        {"glGetBufferParameteriv", reinterpret_cast<PROC>(CoreGuard<coreGetBufferParameter<GLint>>::call)},
            {"glGetBufferPointerv", reinterpret_cast<PROC>(CoreGuard<coreGetBufferPointerv>::call)},
            {"glGetBufferSubData", reinterpret_cast<PROC>(CoreGuard<coreGetBufferSubData>::call)},
            {"glGetDebugMessageLog", reinterpret_cast<PROC>(CoreGuard<coreGetDebugMessageLog>::call)},
        {"glGetFramebufferParameteriv", reinterpret_cast<PROC>(CoreGuard<coreGetFramebufferParameteriv>::call)},
        {"glGetIntegeri_v", reinterpret_cast<PROC>(CoreGuard<coreGetIntegeri_v>::call)},
        {"glGetInternalformati64v", reinterpret_cast<PROC>(CoreGuard<coreGetInternalformat<GLint64>>::call)},
            {"glGetInternalformativ", reinterpret_cast<PROC>(CoreGuard<coreGetInternalformat<GLint>>::call)},
            {"glGetNamedBufferParameteri64v", reinterpret_cast<PROC>(CoreGuard<coreGetNamedBufferParameter<GLint64>>::call)},
            {"glGetNamedBufferParameteriv", reinterpret_cast<PROC>(CoreGuard<coreGetNamedBufferParameter<GLint>>::call)},
        {"glGetNamedBufferPointerv", reinterpret_cast<PROC>(CoreGuard<coreGetNamedBufferPointerv>::call)},
            {"glGetNamedBufferSubData", reinterpret_cast<PROC>(CoreGuard<coreGetNamedBufferSubData>::call)},
            {"glGetObjectLabel", reinterpret_cast<PROC>(CoreGuard<coreGetObjectLabel>::call)},
            {"glGetObjectPtrLabel", reinterpret_cast<PROC>(CoreGuard<coreGetObjectPtrLabel>::call)},
            {"glGetPointerv", reinterpret_cast<PROC>(CoreGuard<get_pointerv>::call)},
        {"glGetProgramInfoLog", reinterpret_cast<PROC>(CoreGuard<coreGetProgramInfoLog>::call)},
            {"glGetProgramResourceIndex", reinterpret_cast<PROC>(CoreGuard<coreGetProgramResourceIndex>::call)},
        {"glGetProgramiv", reinterpret_cast<PROC>(CoreGuard<coreGetProgramiv>::call)},
        {"glGetQueryObjecti64v", reinterpret_cast<PROC>(CoreGuard<coreGetQueryObjecti64v>::call)},
        {"glGetQueryObjectiv", reinterpret_cast<PROC>(CoreGuard<coreGetQueryObjectiv>::call)},
        {"glGetQueryObjectui64v", reinterpret_cast<PROC>(CoreGuard<coreGetQueryObjectui64v>::call)},
        {"glGetQueryObjectuiv", reinterpret_cast<PROC>(CoreGuard<coreGetQueryObjectuiv>::call)},
        {"glGetQueryiv", reinterpret_cast<PROC>(CoreGuard<coreGetQueryiv>::call)},
        {"glGetRenderbufferParameteriv", reinterpret_cast<PROC>(CoreGuard<coreGetRenderbufferParameteriv>::call)},
        {"glGetSamplerParameterIiv", reinterpret_cast<PROC>(CoreGuard<coreGetSamplerParameterIiv>::call)},
        {"glGetSamplerParameterIuiv", reinterpret_cast<PROC>(CoreGuard<coreGetSamplerParameterIuiv>::call)},
        {"glGetSamplerParameterfv", reinterpret_cast<PROC>(CoreGuard<coreGetSamplerParameterfv>::call)},
        {"glGetSamplerParameteriv", reinterpret_cast<PROC>(CoreGuard<coreGetSamplerParameteriv>::call)},
        {"glGetShaderInfoLog", reinterpret_cast<PROC>(CoreGuard<coreGetShaderInfoLog>::call)},
            {"glGetShaderSource", reinterpret_cast<PROC>(CoreGuard<coreGetShaderSource>::call)},
        {"glGetShaderiv", reinterpret_cast<PROC>(CoreGuard<coreGetShaderiv>::call)},
        {"glGetStringi", reinterpret_cast<PROC>(CoreGuard<get_string_i>::call)},
        {"glGetSynciv", reinterpret_cast<PROC>(CoreGuard<coreGetSynciv>::call)},
        {"glGetUniformBlockIndex", reinterpret_cast<PROC>(CoreGuard<coreGetUniformBlockIndex>::call)},
        {"glGetUniformLocation", reinterpret_cast<PROC>(CoreGuard<coreGetUniformLocation>::call)},
            {"glGetUniformfv", reinterpret_cast<PROC>(CoreGuard<coreGetUniformfv>::call)},
            {"glGetVertexArrayiv", reinterpret_cast<PROC>(CoreGuard<coreGetVertexArrayiv>::call)},
        {"glGetVertexAttribPointerv", reinterpret_cast<PROC>(CoreGuard<coreGetVertexAttribPointerv>::call)},
            {"glGetVertexAttribiv", reinterpret_cast<PROC>(CoreGuard<coreGetVertexAttribiv>::call)},
            {"glInvalidateFramebuffer", reinterpret_cast<PROC>(CoreGuard<coreInvalidateFramebuffer>::call)},
        {"glInvalidateNamedFramebufferData", reinterpret_cast<PROC>(CoreGuard<coreInvalidateNamedFramebufferData>::call)},
        {"glInvalidateNamedFramebufferSubData", reinterpret_cast<PROC>(CoreGuard<coreInvalidateNamedFramebufferSubData>::call)},
        {"glInvalidateSubFramebuffer", reinterpret_cast<PROC>(CoreGuard<coreInvalidateSubFramebuffer>::call)},
            {"glIsProgram", reinterpret_cast<PROC>(CoreGuard<coreIsProgram>::call)},
        {"glIsQuery", reinterpret_cast<PROC>(CoreGuard<coreIsQuery>::call)},
        {"glIsSampler", reinterpret_cast<PROC>(CoreGuard<coreIsSampler>::call)},
        {"glIsShader", reinterpret_cast<PROC>(CoreGuard<coreIsShader>::call)},
        {"glIsSync", reinterpret_cast<PROC>(CoreGuard<coreIsSync>::call)},
            {"glIsTransformFeedback", reinterpret_cast<PROC>(CoreGuard<coreIsTransformFeedback>::call)},
            {"glIsVertexArray", reinterpret_cast<PROC>(CoreGuard<coreIsVertexArray>::call)},
        {"glLinkProgram", reinterpret_cast<PROC>(CoreGuard<coreLinkProgram>::call)},
            {"glMapBuffer", reinterpret_cast<PROC>(CoreGuard<coreMapBuffer>::call)},
        {"glMapBufferRange", reinterpret_cast<PROC>(CoreGuard<coreMapBufferRange>::call)},
            {"glMapNamedBufferRange", reinterpret_cast<PROC>(CoreGuard<coreMapNamedBufferRange>::call)},
            {"glMemoryBarrier", reinterpret_cast<PROC>(CoreGuard<coreMemoryBarrier>::call)},
            {"glMultiDrawArraysIndirect", reinterpret_cast<PROC>(CoreGuard<coreMultiDrawArraysIndirect>::call)},
            {"glMultiDrawArraysIndirectCount", reinterpret_cast<PROC>(CoreGuard<coreMultiDrawArraysIndirectCount>::call)},
        {"glMultiDrawElementsBaseVertex", reinterpret_cast<PROC>(CoreGuard<coreMultiDrawElementsBaseVertex>::call)},
            {"glMultiDrawElementsIndirect", reinterpret_cast<PROC>(CoreGuard<coreMultiDrawElementsIndirect>::call)},
            {"glMultiDrawElementsIndirectCount", reinterpret_cast<PROC>(CoreGuard<coreMultiDrawElementsIndirectCount>::call)},
            {"glNamedBufferData", reinterpret_cast<PROC>(CoreGuard<coreNamedBufferData>::call)},
            {"glNamedBufferStorage", reinterpret_cast<PROC>(CoreGuard<coreNamedBufferStorage>::call)},
            {"glNamedBufferSubData", reinterpret_cast<PROC>(CoreGuard<coreNamedBufferSubData>::call)},
            {"glObjectLabel", reinterpret_cast<PROC>(CoreGuard<coreObjectLabel>::call)},
            {"glObjectPtrLabel", reinterpret_cast<PROC>(CoreGuard<coreObjectPtrLabel>::call)},
            {"glPauseTransformFeedback", reinterpret_cast<PROC>(CoreGuard<corePauseTransformFeedback>::call)},
            {"glPolygonOffsetClamp", reinterpret_cast<PROC>(CoreGuard<corePolygonOffsetClamp>::call)},
            {"glPopDebugGroup", reinterpret_cast<PROC>(CoreGuard<corePopDebugGroup>::call)},
        {"glPrimitiveRestartIndex", reinterpret_cast<PROC>(CoreGuard<corePrimitiveRestartIndex>::call)},
            {"glProgramUniform1i", reinterpret_cast<PROC>(CoreGuard<coreProgramUniform1i>::call)},
            {"glProgramUniform1iv", reinterpret_cast<PROC>(CoreGuard<coreProgramUniform1iv>::call)},
            {"glProgramUniform3f", reinterpret_cast<PROC>(CoreGuard<coreProgramUniform3f>::call)},
            {"glProgramUniform3fv", reinterpret_cast<PROC>(CoreGuard<coreProgramUniform3fv>::call)},
            {"glProgramUniform4f", reinterpret_cast<PROC>(CoreGuard<coreProgramUniform4f>::call)},
            {"glProgramUniform4fv", reinterpret_cast<PROC>(CoreGuard<coreProgramUniform4fv>::call)},
            {"glPushDebugGroup", reinterpret_cast<PROC>(CoreGuard<corePushDebugGroup>::call)},
        {"glQueryCounter", reinterpret_cast<PROC>(CoreGuard<coreQueryCounter>::call)},
        {"glRenderbufferStorage", reinterpret_cast<PROC>(CoreGuard<coreRenderbufferStorage>::call)},
        {"glRenderbufferStorageMultisample", reinterpret_cast<PROC>(CoreGuard<coreRenderbufferStorageMultisample>::call)},
            {"glResumeTransformFeedback", reinterpret_cast<PROC>(CoreGuard<coreResumeTransformFeedback>::call)},
        {"glSamplerParameterIiv", reinterpret_cast<PROC>(CoreGuard<coreSamplerParameterIiv>::call)},
        {"glSamplerParameterIuiv", reinterpret_cast<PROC>(CoreGuard<coreSamplerParameterIuiv>::call)},
        {"glSamplerParameterf", reinterpret_cast<PROC>(CoreGuard<coreSamplerParameterf>::call)},
        {"glSamplerParameterfv", reinterpret_cast<PROC>(CoreGuard<coreSamplerParameterfv>::call)},
        {"glSamplerParameteri", reinterpret_cast<PROC>(CoreGuard<coreSamplerParameteri>::call)},
        {"glSamplerParameteriv", reinterpret_cast<PROC>(CoreGuard<coreSamplerParameteriv>::call)},
        {"glShaderSource", reinterpret_cast<PROC>(CoreGuard<coreShaderSource>::call)},
            {"glShaderStorageBlockBinding", reinterpret_cast<PROC>(CoreGuard<coreShaderStorageBlockBinding>::call)},
        {"glTexImage3D", reinterpret_cast<PROC>(CoreGuard<coreTexImage3D>::call)},
            {"glTexStorage2D", reinterpret_cast<PROC>(CoreGuard<coreTexStorage2D>::call)},
            {"glTexStorage3D", reinterpret_cast<PROC>(CoreGuard<coreTexStorage3D>::call)},
            {"glTexSubImage3D", reinterpret_cast<PROC>(CoreGuard<coreTexSubImage3D>::call)},
            {"glTextureStorage2D", reinterpret_cast<PROC>(CoreGuard<coreTextureStorage2D>::call)},
            {"glTextureStorage3D", reinterpret_cast<PROC>(CoreGuard<coreTextureStorage3D>::call)},
            {"glTextureView", reinterpret_cast<PROC>(CoreGuard<coreTextureView>::call)},
        {"glTransformFeedbackVaryings", reinterpret_cast<PROC>(CoreGuard<coreTransformFeedbackVaryings>::call)},
        {"glUniform1i", reinterpret_cast<PROC>(CoreGuard<coreUniform1i>::call)},
            {"glUniform1iv", reinterpret_cast<PROC>(CoreGuard<coreUniform1iv>::call)},
        {"glUniform3f", reinterpret_cast<PROC>(CoreGuard<coreUniform3f>::call)},
            {"glUniform3fv", reinterpret_cast<PROC>(CoreGuard<coreUniform3fv>::call)},
        {"glUniform4f", reinterpret_cast<PROC>(CoreGuard<coreUniform4f>::call)},
            {"glUniform4fv", reinterpret_cast<PROC>(CoreGuard<coreUniform4fv>::call)},
        {"glUniformBlockBinding", reinterpret_cast<PROC>(CoreGuard<coreUniformBlockBinding>::call)},
        {"glUnmapBuffer", reinterpret_cast<PROC>(CoreGuard<coreUnmapBuffer>::call)},
            {"glUnmapNamedBuffer", reinterpret_cast<PROC>(CoreGuard<coreUnmapNamedBuffer>::call)},
        {"glUseProgram", reinterpret_cast<PROC>(CoreGuard<coreUseProgram>::call)},
            {"glVertexArrayAttribBinding", reinterpret_cast<PROC>(CoreGuard<coreVertexArrayAttribBinding>::call)},
            {"glVertexArrayAttribFormat", reinterpret_cast<PROC>(CoreGuard<coreVertexArrayAttribFormat>::call)},
        {"glVertexArrayAttribIFormat", reinterpret_cast<PROC>(CoreGuard<coreVertexArrayAttribIFormat>::call)},
            {"glVertexArrayBindingDivisor", reinterpret_cast<PROC>(CoreGuard<coreVertexArrayBindingDivisor>::call)},
            {"glVertexArrayElementBuffer", reinterpret_cast<PROC>(CoreGuard<coreVertexArrayElementBuffer>::call)},
            {"glVertexArrayVertexBuffer", reinterpret_cast<PROC>(CoreGuard<coreVertexArrayVertexBuffer>::call)},
            {"glVertexArrayVertexBuffers", reinterpret_cast<PROC>(CoreGuard<coreVertexArrayVertexBuffers>::call)},
            {"glVertexAttribBinding", reinterpret_cast<PROC>(CoreGuard<coreVertexAttribBinding>::call)},
            {"glVertexAttribDivisor", reinterpret_cast<PROC>(CoreGuard<coreVertexAttribDivisor>::call)},
            {"glVertexAttribFormat", reinterpret_cast<PROC>(CoreGuard<coreVertexAttribFormat>::call)},
        {"glVertexAttribIFormat", reinterpret_cast<PROC>(CoreGuard<coreVertexAttribIFormat>::call)},
        {"glVertexAttribIPointer", reinterpret_cast<PROC>(CoreGuard<coreVertexAttribIPointer>::call)},
        {"glVertexAttribPointer", reinterpret_cast<PROC>(CoreGuard<coreVertexAttribPointer>::call)},
            {"glVertexBindingDivisor", reinterpret_cast<PROC>(CoreGuard<coreVertexBindingDivisor>::call)},
        {"glWaitSync", reinterpret_cast<PROC>(CoreGuard<coreWaitSync>::call)},
        };
        const auto *entry = std::lower_bound(std::begin(core_procs), std::end(core_procs), name,
            [](const Entry &item, const char *key) { return strcmp(item.name, key) < 0; });
        if (entry != std::end(core_procs) && !strcmp(entry->name, name)) return entry->address;
    }
#if OSVGPU_INTERNAL_INTEROP_BACKING
    if (!strcmp(name, "glBufferSubData")) return surface_guarded_proc<coreBufferSubData>();
    if (!strcmp(name, "glGetBufferSubData")) return surface_guarded_proc<coreGetBufferSubData>();
#endif
    if (!strcmp(name, "glDeleteBuffers")) return surface_guarded_proc<coreDeleteBuffers>();
    if (!strcmp(name, "glIsBuffer")) return surface_guarded_proc<coreIsBuffer>();
    if (!strcmp(name, "glGenBuffers")) return surface_guarded_proc<coreGenBuffers>();
    if (!strcmp(name, "glBindBuffer")) return surface_guarded_proc<coreBindBuffer>();
    if (!strcmp(name, "glBufferData")) return surface_guarded_proc<coreBufferData>();
    if (!strcmp(name, "wglCreateExperimentalContextOSVGPU")) return reinterpret_cast<PROC>(create_experimental_context);
    if (!strcmp(name, "wglCreateContextAttribsARB")) return reinterpret_cast<PROC>(create_attrib_context);
    if (!current->core) {
        if (!strcmp(name, "glFogCoordfEXT"))
            return surface_guarded_proc<fog_coord_scalar<GLfloat>>();
        if (!strcmp(name, "glFogCoordfvEXT"))
            return surface_guarded_proc<fog_coord_vector<GLfloat>>();
        if (!strcmp(name, "glFogCoorddEXT"))
            return surface_guarded_proc<fog_coord_scalar<GLdouble>>();
        if (!strcmp(name, "glFogCoorddvEXT"))
            return surface_guarded_proc<fog_coord_vector<GLdouble>>();
        if (!strcmp(name, "glFogCoordPointerEXT"))
            return surface_guarded_proc<fog_coord_pointer>();
    }
    if (!strcmp(name, "wglGetExtensionsStringARB"))
        return reinterpret_cast<PROC>(wgl_extensions);
    if (!strcmp(name, "wglGetExtensionsStringEXT"))
        return reinterpret_cast<PROC>(wgl_extensions_ext);
    if (!strcmp(name, "wglSwapIntervalEXT"))
        return reinterpret_cast<PROC>(wgl_swap_interval);
    if (!strcmp(name, "wglGetSwapIntervalEXT"))
        return reinterpret_cast<PROC>(wgl_get_swap_interval);
    if (!strcmp(name, "wglChoosePixelFormatARB") || !strcmp(name, "wglChoosePixelFormatEXT"))
        return reinterpret_cast<PROC>(choose_pixel_format);
    if (!strcmp(name, "wglGetPixelFormatAttribivARB") || !strcmp(name, "wglGetPixelFormatAttribivEXT"))
        return reinterpret_cast<PROC>(get_pixel_format_attributes<int>);
    if (!strcmp(name, "wglGetPixelFormatAttribfvARB") || !strcmp(name, "wglGetPixelFormatAttribfvEXT"))
        return reinterpret_cast<PROC>(get_pixel_format_attributes<FLOAT>);
    SetLastError(ERROR_INVALID_FUNCTION);
    return nullptr;
}
ICD void APIENTRY DrvSetCallbackProcs(INT, PROC *) {}
ICD BOOL APIENTRY DrvSwapBuffers(HDC dc)
{
    if (in_surface_setup) {
        SetLastError(ERROR_BUSY);
        return FALSE;
    }
    const auto entry_serial = binding_serial;
    drain_pending_retirement();
    if (binding_serial != entry_serial) {
        SetLastError(ERROR_BUSY);
        return FALSE;
    }
    RetiredDrawables retired;
    auto *context = current;
    if (!context || WindowFromDC(dc) != context->drawable->window ||
        GetPixelFormat(dc) != context->pixel_format) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (context->drawing) {
        SetLastError(ERROR_INVALID_OPERATION);
        return FALSE;
    }

    // Present can wait for the window thread. A reentrant WGL call can
    // replace current, so keep this context and its drawable association
    // alive until Present returns without holding either driver lock.
    AcquireSRWLockExclusive(&contexts_lock);
    if (context->swapping) {
        ReleaseSRWLockExclusive(&contexts_lock);
        SetLastError(ERROR_BUSY);
        return FALSE;
    }
    context->swapping = true;
    ReleaseSRWLockExclusive(&contexts_lock);

    auto *backend = context->backend;
    auto *drawable = context->drawable;
    IDXGISwapChain *swap = nullptr;
    UINT swap_interval = 1;
    DWORD status;
    {
        BackendLock backing(backend, drawable, context->handle);
        status = prepare_surface_status();
        if (status == ERROR_SUCCESS && !drawable->has_pixels)
            status = ERROR_INVALID_OPERATION;
        if (status == ERROR_SUCCESS) {
            drawable->immediate->OMSetRenderTargets(0, nullptr, nullptr);
            drawable->immediate->CopyResource(drawable->front_pending, drawable->target);
            drawable->immediate->Flush();
            drawable->presenting = true;
            swap = drawable->swap;
            swap_interval = window_swap_interval(drawable->window);
            swap->AddRef();
        }
    }
    if (swap) {
        status = static_cast<DWORD>(swap->Present(swap_interval, 0));
        swap->Release();
    }

    AcquireSRWLockExclusive(&contexts_lock);
    if (swap) {
        {
            BackendLock backing(backend);
            drawable->observe_status(status);
            if (status == ERROR_SUCCESS) {
                drawable->immediate->CopyResource(drawable->front, drawable->front_pending);
                drawable->has_front_pixels = true;
            }
            drawable->presenting = false;
        }
        retire_drawables(backend, retired);
    }
    context->swapping = false;
    ReleaseSRWLockExclusive(&contexts_lock);
    retired.drain();
    if (status != ERROR_SUCCESS)
        SetLastError(status);
    return status == ERROR_SUCCESS;
}

ICD BOOL APIENTRY DrvCopyContext(osvgpu_gl_context_handle, osvgpu_gl_context_handle, UINT) { return FALSE; }
ICD BOOL APIENTRY DrvShareLists(osvgpu_gl_context_handle source_handle,
                                osvgpu_gl_context_handle dest_handle)
{
    if (in_surface_setup) {
        SetLastError(ERROR_BUSY);
        return FALSE;
    }
    AcquireSRWLockExclusive(&contexts_lock);
    Context *source = *find_context(source_handle);
    Context *dest = *find_context(dest_handle);
    DWORD error = ERROR_SUCCESS;
    ListSpace *previous = nullptr;
    if (!source || !dest) {
        error = ERROR_INVALID_HANDLE;
    } else if (source->pixel_format != dest->pixel_format) {
        error = ERROR_INVALID_PIXEL_FORMAT;
    } else if (source->list_space != dest->list_space) {
        if (dest->bound && dest != current) {
            error = ERROR_BUSY;
        } else if (dest->list_space->shared || dest->list_space->lists ||
                   dest->list_space->textures || !dest->list_space->fences.empty()) {
            // Joining a namespace must not abandon a previous one in use.
            error = ERROR_INVALID_OPERATION;
        } else {
            // The destination is private and cannot be executing on another thread.
            previous = dest->list_space;
            InterlockedIncrement(&source->list_space->refs);
            source->list_space->shared = true;
            dest->list_space = source->list_space;
        }
    }
    ReleaseSRWLockExclusive(&contexts_lock);
    if (previous)
        previous->release();
    if (error)
        SetLastError(error);
    return error == ERROR_SUCCESS;
}
ICD BOOL APIENTRY DrvDescribeLayerPlane(HDC, INT, INT, UINT, LPLAYERPLANEDESCRIPTOR)
{
    return FALSE;
}
ICD int APIENTRY DrvGetLayerPaletteEntries(HDC, INT, INT, INT, COLORREF *) { return 0; }
ICD int APIENTRY DrvSetLayerPaletteEntries(HDC, INT, INT, INT, const COLORREF *) { return 0; }
ICD BOOL APIENTRY DrvRealizeLayerPalette(HDC, INT, BOOL) { return FALSE; }
ICD BOOL APIENTRY DrvSwapLayerBuffers(HDC, UINT) { return FALSE; }
