#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <cstring>
#include <cwchar>
#include "../src/um/osvgpu_gl_icd.cpp"
static constexpr int pixel_mapfv_ordinal = 251;
static void check(bool ok, const char *why) { if (!ok) { std::fprintf(stderr, "%s\n", why); std::exit(1); } }
int main() {
    HMODULE self = nullptr; WCHAR self_path[MAX_PATH] = {};
    check(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&main), &self) && GetModuleFileNameW(self, self_path, MAX_PATH), "native harness module identity");
    std::wprintf(L"HARNESS_MODULE pid=%lu path=%ls base=%p\n",
                 static_cast<unsigned long>(GetCurrentProcessId()), self_path, self);
    static_assert(OSVGPU_GL_PIXEL_STORE_F == 249, "Windows ICD PixelStoref ordinal");
    static_assert(OSVGPU_GL_PIXEL_STORE_I == 250, "Windows ICD PixelStorei ordinal");
    static_assert(OSVGPU_GL_PIXEL_TRANSFER_F == 247, "Windows ICD PixelTransferf ordinal");
    static_assert(OSVGPU_GL_PIXEL_TRANSFER_I == 248, "Windows ICD PixelTransferi ordinal");
    static_assert(pixel_mapfv_ordinal == 251, "PixelMapfv ICD ordinal");
    static_assert(OSVGPU_GL_PIXEL_MAP_USV == 252 && OSVGPU_GL_PIXEL_MAP_UIV == 253,
                  "PixelMap integer ICD ordinals");
    static_assert(OSVGPU_GL_GET_PIXEL_MAP_FV == 271 && OSVGPU_GL_GET_PIXEL_MAP_UIV == 272 &&
                  OSVGPU_GL_GET_PIXEL_MAP_USV == 273, "GetPixelMap ICD ordinals");
    auto *ctx = new Context(nullptr, 1); ctx->list_space = new ListSpace; current = ctx;
    const auto &table = dispatch();
    check(table.count == 336 && table.slots[249] && table.slots[250], "pixel store dispatch slots");
    check(table.slots[247] && table.slots[248], "pixel transfer dispatch slots");
    auto sf = reinterpret_cast<void (APIENTRY *)(GLenum, GLfloat)>(table.slots[249]);
    auto si = reinterpret_cast<void (APIENTRY *)(GLenum, GLint)>(table.slots[250]);
    auto tf = reinterpret_cast<void (APIENTRY *)(GLenum, GLfloat)>(table.slots[247]);
    auto ti = reinterpret_cast<void (APIENTRY *)(GLenum, GLint)>(table.slots[248]);
    auto pmf = reinterpret_cast<void (APIENTRY *)(GLenum, GLsizei, const GLfloat *)>(table.slots[251]);
    auto pmus = reinterpret_cast<void (APIENTRY *)(GLenum, GLsizei, const GLushort *)>(table.slots[252]);
    auto pmui = reinterpret_cast<void (APIENTRY *)(GLenum, GLsizei, const GLuint *)>(table.slots[253]);
    auto gpmf = reinterpret_cast<void (APIENTRY *)(GLenum, GLfloat *)>(table.slots[271]);
    auto gpmui = reinterpret_cast<void (APIENTRY *)(GLenum, GLuint *)>(table.slots[272]);
    auto gpmus = reinterpret_cast<void (APIENTRY *)(GLenum, GLushort *)>(table.slots[273]);
    for (unsigned ordinal : {251u,252u,253u,271u,272u,273u})
        check(table.slots[ordinal] != nullptr, "PixelMap/GetPixelMap ordinal is dispatched");
    GLboolean initial[2] = {9,9};
    get_state(GL_MAP_COLOR,initial);
    check(initial[0]==GL_FALSE && initial[1]==9,"initial MAP_COLOR is false with scalar arity");
    initial[0]=9;get_state(GL_MAP_STENCIL,initial);
    check(initial[0]==GL_FALSE && initial[1]==9,"initial MAP_STENCIL is false with scalar arity");
    push_attrib(GL_PIXEL_MODE_BIT);tf(GL_MAP_COLOR,1);ti(GL_MAP_STENCIL,1);pop_attrib();
    get_state(GL_MAP_COLOR,initial);check(initial[0]==GL_FALSE,"pixel-mode pop restores initial MAP_COLOR false");
    get_state(GL_MAP_STENCIL,initial);check(initial[0]==GL_FALSE,"pixel-mode pop restores initial MAP_STENCIL false");
    GLint map_limit = 0; get_state(GL_MAX_PIXEL_MAP_TABLE, &map_limit);
    check(map_limit >= 32 && map_limit == max_pixel_map_table, "pixel map maximum query is at least the GL minimum");
    const GLenum map_names[] = {GL_PIXEL_MAP_I_TO_I, GL_PIXEL_MAP_S_TO_S,
        GL_PIXEL_MAP_I_TO_R, GL_PIXEL_MAP_I_TO_G, GL_PIXEL_MAP_I_TO_B, GL_PIXEL_MAP_I_TO_A,
        GL_PIXEL_MAP_R_TO_R, GL_PIXEL_MAP_G_TO_G, GL_PIXEL_MAP_B_TO_B, GL_PIXEL_MAP_A_TO_A};
    const GLenum map_sizes[] = {GL_PIXEL_MAP_I_TO_I_SIZE, GL_PIXEL_MAP_S_TO_S_SIZE,
        GL_PIXEL_MAP_I_TO_R_SIZE, GL_PIXEL_MAP_I_TO_G_SIZE, GL_PIXEL_MAP_I_TO_B_SIZE,
        GL_PIXEL_MAP_I_TO_A_SIZE, GL_PIXEL_MAP_R_TO_R_SIZE, GL_PIXEL_MAP_G_TO_G_SIZE,
        GL_PIXEL_MAP_B_TO_B_SIZE, GL_PIXEL_MAP_A_TO_A_SIZE};
    for (unsigned i = 0; i < 10; ++i) {
        GLint size_query = 77; get_state(map_sizes[i], &size_query);
        check(size_query == 1, "each pixel map starts with size one");
        GLfloat default_value[2] = {-1, 77}; gpmf(map_names[i], default_value);
        check(ctx->error == GL_NO_ERROR && default_value[0] == 0 && default_value[1] == 77,
              "each pixel map starts with one zero entry and writes its declared arity");
    }
    const GLfloat colors_f[] = {-1.0f, 0.25f, 0.75f, 2.0f};
    const GLfloat colors_expected[] = {0.0f, 0.25f, 0.75f, 1.0f};
    const GLuint colors_u[] = {0u, 0x80000000u, 0xffffffffu, 0x40000000u};
    const GLushort colors_s[] = {0, 32768, 65535, 16384};
    const GLushort colors_expected_s[] = {0, 32768, 65535, 16384};
    const GLenum color_maps[] = {GL_PIXEL_MAP_R_TO_R, GL_PIXEL_MAP_G_TO_G,
        GL_PIXEL_MAP_B_TO_B, GL_PIXEL_MAP_A_TO_A};
    for (GLenum map : color_maps) {
        pmf(map, 4, colors_f);
        GLfloat got_f[5] = {-9,-9,-9,-9,77}; gpmf(map, got_f);
        check(std::memcmp(got_f, colors_expected, sizeof(colors_expected)) == 0 && got_f[4] == 77,
              "fv clamps color entries and GetPixelMapfv writes exactly map size");
        pmui(map, 4, colors_u);
        GLuint got_u[5] = {}; got_u[4] = 0x12345678; gpmui(map, got_u);
        check(got_u[0] == 0 && got_u[2] == UINT_MAX && got_u[4] == 0x12345678,
              "uiv color map input normalization and unsigned query");
        pmus(map, 4, colors_s);
        GLushort got_s[5] = {}; got_s[4] = 0x1234; gpmus(map, got_s);
        check(std::memcmp(got_s, colors_expected_s, sizeof(colors_expected_s)) == 0 && got_s[4] == 0x1234,
              "usv color map input normalization and output arity");
    }
    const GLuint index_u[] = {0, 0x40000000u, 0x80000000u, 0xffffffffu};
    const GLushort index_s[] = {0, 3, 255, 65535};
    const GLenum index_maps[] = {GL_PIXEL_MAP_I_TO_I, GL_PIXEL_MAP_S_TO_S,
        GL_PIXEL_MAP_I_TO_R, GL_PIXEL_MAP_I_TO_G, GL_PIXEL_MAP_I_TO_B, GL_PIXEL_MAP_I_TO_A};
    const GLfloat index_f[] = {0.0f, 1.25f, 2.5f, 3.5f};
    for (GLenum map : index_maps) {
        pmf(map, 4, index_f);
        GLfloat float_entries[4] = {}; gpmf(map, float_entries);
        if (map == GL_PIXEL_MAP_I_TO_I)
            check(float_entries[0] == 0.0f && float_entries[1] == 1.25f &&
                  float_entries[2] == 2.5f && float_entries[3] == 3.5f,
                  "fv stores fixed-point I_TO_I values");
        else if (map == GL_PIXEL_MAP_S_TO_S)
            check(float_entries[0] == 0.0f && float_entries[1] == 1.0f &&
                  float_entries[2] == 3.0f && float_entries[3] == 4.0f,
                  "fv rounds stencil map entries to nearest integer");
        else
            check(float_entries[0] == 0.0f && float_entries[1] == 1.0f &&
                  float_entries[2] == 1.0f && float_entries[3] == 1.0f,
                  "fv clamps index-to-color map entries");
        pmui(map, 4, index_u);
        GLuint got[5] = {}; got[4] = 0x87654321; gpmui(map, got);
        check(got[0] == 0 && got[1] == 0x40000000u && got[2] == 0x80000000u &&
              got[3] == 0xffffffffu && got[4] == 0x87654321,
              "uiv map conversion and exact unsigned query");
        pmus(map, 4, index_s);
        GLushort got_short[4] = {}; gpmus(map, got_short);
        check(std::memcmp(got_short, index_s, sizeof(index_s)) == 0,
              "usv index entries preserve integer values");
        GLfloat got_float[4] = {}; gpmf(map, got_float);
        const GLfloat expected_float = map == GL_PIXEL_MAP_I_TO_I ? 3.0f :
            map == GL_PIXEL_MAP_S_TO_S ? 3.0f : 3.0f / 65535.0f;
        check(got_float[0] == 0 && got_float[1] == expected_float,
              "fv getter returns stored integer or normalized color value");
    }
    // A non-power-of-two RGBA map is legal; every index-addressed map rejects it.
    pmf(GL_PIXEL_MAP_R_TO_R, 3, colors_f);
    check(ctx->error == GL_NO_ERROR, "RGBA map accepts non-power-of-two size");
    const GLenum indexed_maps[] = {GL_PIXEL_MAP_I_TO_I, GL_PIXEL_MAP_S_TO_S, GL_PIXEL_MAP_I_TO_R,
        GL_PIXEL_MAP_I_TO_G, GL_PIXEL_MAP_I_TO_B, GL_PIXEL_MAP_I_TO_A};
    for (GLenum map : indexed_maps) {
        pmf(map, 3, colors_f);
        check(ctx->error == GL_INVALID_VALUE, "index-addressed map rejects non-power-of-two size"); ctx->error = GL_NO_ERROR;
    }
    pmf(GL_PIXEL_MAP_R_TO_R, 0, colors_f); check(ctx->error == GL_INVALID_VALUE, "map rejects zero size"); ctx->error = GL_NO_ERROR;
    pmf(GL_PIXEL_MAP_R_TO_R, max_pixel_map_table + 1, colors_f); check(ctx->error == GL_INVALID_VALUE, "map rejects size above queried maximum"); ctx->error = GL_NO_ERROR;
    pmf(GL_TEXTURE_2D, 1, colors_f); check(ctx->error == GL_INVALID_ENUM, "map rejects invalid enum"); ctx->error = GL_NO_ERROR;
    pmf(GL_PIXEL_MAP_R_TO_R, 1, nullptr); check(ctx->error == GL_INVALID_VALUE, "map rejects null input"); ctx->error = GL_NO_ERROR;
    GLfloat query_dummy[2] = {};
    gpmf(GL_TEXTURE_2D, query_dummy); check(ctx->error == GL_INVALID_ENUM, "map query rejects invalid enum"); ctx->error = GL_NO_ERROR;
    gpmf(GL_PIXEL_MAP_R_TO_R, nullptr); check(ctx->error == GL_INVALID_VALUE, "map query rejects null output"); ctx->error = GL_NO_ERROR;
    ctx->drawing = true; pmf(GL_PIXEL_MAP_R_TO_R, 1, colors_f);
    check(ctx->error == GL_INVALID_OPERATION, "PixelMap rejects calls inside primitive"); ctx->drawing = false; ctx->error = GL_NO_ERROR;
    ctx->drawing = true; gpmf(GL_PIXEL_MAP_R_TO_R, query_dummy);
    check(ctx->error == GL_INVALID_OPERATION, "GetPixelMap rejects calls inside primitive"); ctx->drawing = false; ctx->error = GL_NO_ERROR;
    // Display lists copy PixelMap input at issue; PixelMap state is not an attribute group.
    GLfloat list_map_input[] = {0.0f, 0.2f, 0.4f, 0.6f};
    const GLdouble list_map_before = ctx->pixel_maps[6].values[1];
    GLfloat immediate_list_query[4] = {};
    new_list(33, GL_COMPILE); pmf(GL_PIXEL_MAP_R_TO_R, 4, list_map_input);
    gpmf(GL_PIXEL_MAP_R_TO_R, immediate_list_query); end_list();
    check(ctx->pixel_maps[6].values[1] == list_map_before &&
          immediate_list_query[1] == static_cast<GLfloat>(list_map_before),
          "PixelMap is deferred while GetPixelMap executes immediately in GL_COMPILE");
    list_map_input[1] = 1.0f; call_list(33);
    check(static_cast<GLfloat>(ctx->pixel_maps[6].values[1]) == 0.2f, "display list owns copied PixelMap values");
    const GLfloat attr_map_update[] = {0.0f,0.9f,0.8f,0.7f};
    const GLdouble pixel_map_before_attrib = ctx->pixel_maps[6].values[1];
    push_attrib(GL_PIXEL_MODE_BIT); ti(GL_MAP_COLOR, 1);
    pmf(GL_PIXEL_MAP_R_TO_R, 4, attr_map_update); pop_attrib();
    get_state(GL_MAP_COLOR, initial); check(initial[0] == GL_FALSE, "PIXEL_MODE_BIT restores MAP_COLOR false");
    check(ctx->pixel_maps[6].values[1] == pixel_map_before_attrib,
          "PIXEL_MODE_BIT restores all PixelMap tables");
    GLfloat compile_execute_values[] = {0.0f,0.3f,0.6f,1.0f};
    new_list(35, GL_COMPILE_AND_EXECUTE);
    pmf(GL_PIXEL_MAP_R_TO_R, 4, compile_execute_values);
    check(static_cast<GLfloat>(ctx->pixel_maps[6].values[1]) == 0.3f,
          "PixelMap executes immediately in GL_COMPILE_AND_EXECUTE");
    end_list(); compile_execute_values[1] = 1.0f; call_list(35);
    check(static_cast<GLfloat>(ctx->pixel_maps[6].values[1]) == 0.3f,
          "GL_COMPILE_AND_EXECUTE list retains copied PixelMap input");
    ti(GL_MAP_COLOR, 1);
    check(ctx->pixel_transfer.map_color, "pixel map enable state is context-local");
    auto *other_context = new Context(nullptr, 2); other_context->list_space = new ListSpace;
    current = other_context;
    check(!current->pixel_transfer.map_color && current->pixel_maps[6].size == 1 &&
          current->pixel_maps[6].values[0] == 0, "pixel maps and enable state are per-context");
    current = ctx; delete other_context;
    ti(GL_MAP_COLOR, 0);

    GLint value = -1;
    auto query = [&] { get_state<GLint>(GL_PACK_ROW_LENGTH, &value); };

    // Independent numeric oracle for transfer scalar state and legal pname types.
    const GLenum float_names[] = {GL_RED_SCALE, GL_RED_BIAS, GL_GREEN_SCALE, GL_GREEN_BIAS,
        GL_BLUE_SCALE, GL_BLUE_BIAS, GL_ALPHA_SCALE, GL_ALPHA_BIAS, GL_DEPTH_SCALE,
        GL_DEPTH_BIAS};
    const GLfloat float_defaults[] = {1,0,1,0,1,0,1,0,1,0};
    for (unsigned i = 0; i < 10; ++i) {
        GLfloat got = -7.0f;
        get_state<GLfloat>(float_names[i], &got);
        check(got == float_defaults[i], "pixel-transfer float default query");
        const GLfloat set_value = static_cast<GLfloat>(i) * 0.25f - 1.0f;
        tf(float_names[i], set_value);
        get_state<GLfloat>(float_names[i], &got);
        check(got == set_value && ctx->error == GL_NO_ERROR, "pixel-transfer float round-trip");
    }
    ti(GL_INDEX_SHIFT, -3); ti(GL_INDEX_OFFSET, 5); ti(GL_MAP_COLOR, 0); ti(GL_MAP_STENCIL, -2);
    GLint transfer_value = 0;
    get_state<GLint>(GL_INDEX_SHIFT, &transfer_value); check(transfer_value == -3, "index shift signed integer");
    get_state<GLint>(GL_INDEX_OFFSET, &transfer_value); check(transfer_value == 5, "index offset signed integer");
    GLboolean transfer_boolean = GL_TRUE;
    get_state<GLboolean>(GL_MAP_COLOR, &transfer_boolean);
    check(transfer_boolean == GL_FALSE, "map color false query");
    get_state<GLboolean>(GL_MAP_STENCIL, &transfer_boolean);
    check(transfer_boolean == GL_TRUE, "map stencil boolean query");
    tf(GL_INDEX_SHIFT, 2.5f); get_state<GLint>(GL_INDEX_SHIFT, &transfer_value);
    check(transfer_value == 3, "pixel-transfer float integer pname rounds half up");
    tf(GL_INDEX_OFFSET, std::numeric_limits<float>::infinity());
    check(ctx->error == GL_INVALID_VALUE && ctx->pixel_transfer.index_offset == 5, "pixel-transfer integer conversion rejects infinity and preserves state"); ctx->error = GL_NO_ERROR;
    tf(GL_TEXTURE_2D, 1.0f); check(ctx->error == GL_INVALID_ENUM, "pixel-transfer invalid pname"); ctx->error = GL_NO_ERROR;
    tf(GL_ZOOM_X, 2.0f); check(ctx->error == GL_INVALID_ENUM, "pixel zoom pname is not PixelTransfer state"); ctx->error = GL_NO_ERROR;
    ctx->drawing = true; tf(GL_RED_SCALE, 99); check(ctx->error == GL_INVALID_OPERATION && ctx->pixel_transfer.red_scale == -1.0f, "pixel transfer rejects inside primitive"); ctx->drawing = false; ctx->error = GL_NO_ERROR;
    tf(GL_RED_SCALE, 2.0f); ti(GL_INDEX_SHIFT, 7);
    push_attrib(GL_PIXEL_MODE_BIT); tf(GL_RED_SCALE, 9.0f); ti(GL_INDEX_SHIFT, -8); pop_attrib();
    check(ctx->pixel_transfer.red_scale == 2.0f && ctx->pixel_transfer.index_shift == 7, "pixel mode attribute restores transfer state");
    new_list(30, GL_COMPILE); tf(GL_RED_SCALE, 11.0f); ti(GL_INDEX_SHIFT, 12); end_list();
    check(ctx->pixel_transfer.red_scale == 2.0f && ctx->pixel_transfer.index_shift == 7,
          "pixel transfer state is deferred in GL_COMPILE");
    tf(GL_RED_SCALE, 4.0f); call_list(30);
    check(ctx->pixel_transfer.red_scale == 11.0f && ctx->pixel_transfer.index_shift == 12,
          "float and integer pixel transfer commands replay from display list");
    new_list(32, GL_COMPILE_AND_EXECUTE); tf(GL_RED_SCALE, 3.0f); end_list();
    check(ctx->pixel_transfer.red_scale == 3.0f, "pixel transfer executes in GL_COMPILE_AND_EXECUTE");
    // GL_RGBA upload applies scale/bias with color lookup disabled.
    tf(GL_RED_SCALE, 2.0f); tf(GL_RED_BIAS, 0.1f); tf(GL_GREEN_SCALE, 0.5f);
    tf(GL_GREEN_BIAS, 0.0f); tf(GL_BLUE_SCALE, 1.0f); tf(GL_BLUE_BIAS, -0.1f);
    tf(GL_ALPHA_SCALE, 1.0f); tf(GL_ALPHA_BIAS, 0.0f); ti(GL_MAP_COLOR, 0);
    const GLubyte transfer_pixel[] = {64,128,200,77};
    bind_texture(GL_TEXTURE_2D, 330); tex_image2d(GL_TEXTURE_2D,0,GL_RGBA,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,transfer_pixel);
    const GLubyte transfer_expected[] = {154,64,174,77};
    check(ctx->error == GL_NO_ERROR && std::memcmp(ctx->texture().levels[0].rgba, transfer_expected, 4) == 0,
          "RGBA texture transfer scale-bias numeric dataflow");
    new_list(31, GL_COMPILE); bind_texture(GL_TEXTURE_2D,332);
    tex_image2d(GL_TEXTURE_2D,0,GL_RGBA,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,transfer_pixel); end_list();
    tf(GL_RED_SCALE,4.0f);
    call_list(31);
    const GLubyte list_transfer_expected[] = {255,64,174,77};
    check(ctx->error == GL_NO_ERROR && std::memcmp(ctx->texture().levels[0].rgba, list_transfer_expected, 4) == 0,
          "display-list texture upload uses execution-time transfer state");
    tex_sub_image2d(GL_TEXTURE_2D,0,0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,transfer_pixel);
    check(ctx->error == GL_NO_ERROR && std::memcmp(ctx->texture().levels[0].rgba, list_transfer_expected, 4) == 0,
          "texture subimage applies transfer scale-bias");
    tf(GL_RED_SCALE,1); tf(GL_RED_BIAS,0); tf(GL_GREEN_SCALE,1); tf(GL_GREEN_BIAS,0);
    tf(GL_BLUE_SCALE,1); tf(GL_BLUE_BIAS,0); tf(GL_ALPHA_SCALE,1); tf(GL_ALPHA_BIAS,0);
    ti(GL_MAP_COLOR, 0); bind_texture(GL_TEXTURE_2D,331);
    tex_image2d(GL_TEXTURE_2D,0,GL_RGBA,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,transfer_pixel);
    check(std::memcmp(ctx->texture().levels[0].rgba, transfer_pixel, 4) == 0, "identity scale-bias with mapping disabled preserves RGBA");
    tf(GL_ALPHA_SCALE, 0); tf(GL_ALPHA_BIAS, 0.25f);
    const GLubyte rgb_source[] = {31,63,127};
    bind_texture(GL_TEXTURE_2D,333);tex_image2d(GL_TEXTURE_2D,0,GL_RGB,1,1,0,GL_RGB,GL_UNSIGNED_BYTE,rgb_source);
    check(ctx->error==GL_NO_ERROR && ctx->texture().levels[0].rgba[3]==255,"RGB internal format discards transferred alpha");
    tex_sub_image2d(GL_TEXTURE_2D,0,0,0,1,1,GL_RGB,GL_UNSIGNED_BYTE,rgb_source);
    check(ctx->error==GL_NO_ERROR && ctx->texture().levels[0].rgba[3]==255,"RGB subimage discards transferred alpha");
    bind_texture(GL_TEXTURE_2D,334);tex_image2d(GL_TEXTURE_2D,0,GL_RGBA,1,1,0,GL_RGB,GL_UNSIGNED_BYTE,rgb_source);
    check(ctx->error==GL_NO_ERROR && ctx->texture().levels[0].rgba[3]==64,"RGBA internal format retains transferred implicit input alpha");

    // Independent boundary oracle: scale/bias, clamp, nearest map address, then table value.
    tf(GL_RED_SCALE,1); tf(GL_RED_BIAS,0); tf(GL_GREEN_SCALE,1); tf(GL_GREEN_BIAS,0);
    tf(GL_BLUE_SCALE,1); tf(GL_BLUE_BIAS,0); tf(GL_ALPHA_SCALE,1); tf(GL_ALPHA_BIAS,0);
    const GLfloat red_map[] = {0.0f,0.2f,0.6f,1.0f};
    const GLfloat green_map[] = {0.0f,0.25f,0.5f,1.0f};
    const GLfloat blue_map[] = {0.0f,0.3f,0.7f,1.0f};
    const GLfloat alpha_map[] = {0.0f,0.4f,0.8f,1.0f};
    pmf(GL_PIXEL_MAP_R_TO_R,4,red_map); pmf(GL_PIXEL_MAP_G_TO_G,4,green_map);
    pmf(GL_PIXEL_MAP_B_TO_B,4,blue_map); pmf(GL_PIXEL_MAP_A_TO_A,4,alpha_map);
    ti(GL_MAP_COLOR,1);
    const GLubyte boundary_source[] = {85,127,128,255};
    bind_texture(GL_TEXTURE_2D,335);
    tex_image2d(GL_TEXTURE_2D,0,GL_RGBA,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,boundary_source);
    const GLubyte boundary_expected[] = {51,64,178,255};
    check(ctx->error==GL_NO_ERROR &&
          std::memcmp(ctx->texture().levels[0].rgba,boundary_expected,4)==0,
          "RGBA lookup uses post-scale/bias clamp and nearest table boundary");
    bind_texture(GL_TEXTURE_2D,336);
    tex_image2d(GL_TEXTURE_2D,0,GL_RGB,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,boundary_source);
    check(ctx->error==GL_NO_ERROR && ctx->texture().levels[0].rgba[3]==255,
          "RGB storage keeps implicit alpha one after alpha map lookup");

    // COLOR_INDEX texture uploads require I_TO_RGBA tables, index shift/offset,
    // and power-of-two address masking. MAP_COLOR does not gate this conversion.
    const GLfloat i_to_r[] = {0.0f,0.25f,0.5f,1.0f};
    const GLfloat i_to_g[] = {0.0f,0.5f,1.0f,0.25f};
    const GLfloat i_to_b[] = {1.0f,0.75f,0.25f,0.0f};
    const GLfloat i_to_a[] = {1.0f,0.8f,0.4f,0.0f};
    pmf(GL_PIXEL_MAP_I_TO_R,4,i_to_r); pmf(GL_PIXEL_MAP_I_TO_G,4,i_to_g);
    pmf(GL_PIXEL_MAP_I_TO_B,4,i_to_b); pmf(GL_PIXEL_MAP_I_TO_A,4,i_to_a);
    ti(GL_MAP_COLOR,0); ti(GL_INDEX_SHIFT,1); ti(GL_INDEX_OFFSET,1);
    const GLubyte index_source[] = {2};
    bind_texture(GL_TEXTURE_2D,337);
    tex_image2d(GL_TEXTURE_2D,0,GL_RGBA,1,1,0,GL_COLOR_INDEX,GL_UNSIGNED_BYTE,index_source);
    const GLubyte index_expected[] = {64,128,191,204};
    check(ctx->error==GL_NO_ERROR &&
          std::memcmp(ctx->texture().levels[0].rgba,index_expected,4)==0,
          "color-index upload applies shifted and masked I_TO_RGBA lookup");
    new_list(34,GL_COMPILE); bind_texture(GL_TEXTURE_2D,338);
    tex_image2d(GL_TEXTURE_2D,0,GL_RGBA,1,1,0,GL_COLOR_INDEX,GL_UNSIGNED_BYTE,index_source); end_list();
    const GLfloat changed_i_to_r[] = {0.0f,0.5f,0.5f,1.0f};
    pmf(GL_PIXEL_MAP_I_TO_R,4,changed_i_to_r); call_list(34);
    const GLubyte list_index_expected[] = {128,128,191,204};
    check(ctx->error==GL_NO_ERROR &&
          std::memcmp(ctx->texture().levels[0].rgba,list_index_expected,4)==0,
          "display-list indexed texture transfer uses execution-time map state");

    // ReadPixels supports S8 stencil readback; verify the same transfer helper
    // used by that path, while depth and DrawPixels remain unsupported.
    const GLfloat stencil_map[] = {0.0f,10.0f,20.0f,30.0f};
    pmf(GL_PIXEL_MAP_S_TO_S,4,stencil_map); ti(GL_MAP_STENCIL,1);
    ti(GL_INDEX_SHIFT,1); ti(GL_INDEX_OFFSET,1);
    check(apply_stencil_index_transfer(2,ctx->pixel_transfer)==10,
          "stencil readback applies shifted and masked S_TO_S lookup");

    // Reset state so the existing pixel-store oracle below remains independent.
    ctx->pixel_transfer = PixelTransferState{};
    sf(GL_PACK_ROW_LENGTH, 1.5f); query(); check(value == 2 && ctx->error == GL_NO_ERROR, "positive half rounds up");
    const GLenum integer_names[] = {GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS, GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_ROWS, GL_UNPACK_SKIP_PIXELS};
    const GLfloat float_values[] = {8.0f, 6.0f, 2.0f, 3.0f, 2.0f, 5.0f, 1.0f, 2.0f};
    for (unsigned i = 0; i < 8; ++i) { sf(integer_names[i], float_values[i]); check(ctx->error == GL_NO_ERROR, "valid pack/unpack integer pname"); }
    check(ctx->pack.alignment == 8 && ctx->pack.row_length == 6 && ctx->pack.skip_rows == 2 && ctx->pack.skip_pixels == 3 && ctx->unpack.alignment == 2 && ctx->unpack.row_length == 5 && ctx->unpack.skip_rows == 1 && ctx->unpack.skip_pixels == 2, "all eight integer pixel-store pnames");
    sf(GL_PACK_ALIGNMENT,4); sf(GL_PACK_ROW_LENGTH,0); sf(GL_PACK_SKIP_ROWS,0); sf(GL_PACK_SKIP_PIXELS,0);
    sf(GL_UNPACK_ALIGNMENT,4); sf(GL_UNPACK_ROW_LENGTH,0); sf(GL_UNPACK_SKIP_ROWS,0); sf(GL_UNPACK_SKIP_PIXELS,0);
    sf(GL_PACK_ROW_LENGTH, 2.5f); query(); check(value == 3 && ctx->error == GL_NO_ERROR, "second half rounds up");
    sf(GL_PACK_SWAP_BYTES, -1.0f); sf(GL_PACK_LSB_FIRST, 1.0f);
    sf(GL_UNPACK_SWAP_BYTES, 2.0f); sf(GL_UNPACK_LSB_FIRST, -3.0f);
    check(ctx->pack.swap_bytes && ctx->pack.lsb_first && ctx->unpack.swap_bytes && ctx->unpack.lsb_first && ctx->error == GL_NO_ERROR, "all four boolean pixel-store pnames");
    sf(GL_PACK_SWAP_BYTES, 0.0f); sf(GL_PACK_LSB_FIRST, 0.0f);
    sf(GL_UNPACK_SWAP_BYTES, 0.0f); sf(GL_UNPACK_LSB_FIRST, 0.0f);
    check(!ctx->pack.swap_bytes && !ctx->pack.lsb_first && !ctx->unpack.swap_bytes && !ctx->unpack.lsb_first, "all boolean zero values");
    sf(GL_UNPACK_LSB_FIRST, std::numeric_limits<float>::quiet_NaN()); check(ctx->unpack.lsb_first && ctx->error == GL_NO_ERROR, "NaN nonzero boolean");
    sf(GL_PACK_ROW_LENGTH, std::numeric_limits<float>::quiet_NaN()); check(ctx->error == GL_INVALID_VALUE && ctx->pack.row_length == 3, "NaN integer rejection preserves state"); ctx->error = GL_NO_ERROR;
    sf(GL_PACK_SKIP_ROWS, std::numeric_limits<float>::infinity()); check(ctx->error == GL_INVALID_VALUE && ctx->pack.skip_rows == 0, "infinite value rejection"); ctx->error = GL_NO_ERROR;
    sf(GL_PACK_SKIP_ROWS, 2147483648.0f); check(ctx->error == GL_INVALID_VALUE && ctx->pack.skip_rows == 0, "positive overflow rejection"); ctx->error = GL_NO_ERROR;
    sf(GL_PACK_SKIP_ROWS, -1.0f); check(ctx->error == GL_INVALID_VALUE && ctx->pack.skip_rows == 0, "negative integer rejection"); ctx->error = GL_NO_ERROR;
    sf(GL_PACK_ALIGNMENT, 3.0f); check(ctx->error == GL_INVALID_VALUE && ctx->pack.alignment == 4, "alignment range and preserve"); ctx->error = GL_NO_ERROR;
    sf(GL_PACK_ALIGNMENT,4.0f); sf(GL_PACK_ROW_LENGTH,5.0f); sf(GL_PACK_SKIP_ROWS,1.0f); sf(GL_PACK_SKIP_PIXELS,1.0f);
    read_pixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,reinterpret_cast<GLvoid *>(std::numeric_limits<ULONG_PTR>::max()-27));
    check(ctx->error == GL_INVALID_OPERATION, "float pack addressing rejects overflowing client span before backend setup"); ctx->error = GL_NO_ERROR;
    sf(GL_PACK_ROW_LENGTH,3.0f); sf(GL_PACK_SKIP_ROWS,0.0f); sf(GL_PACK_SKIP_PIXELS,0.0f);
    sf(GL_TEXTURE_2D, 1.0f); check(ctx->error == GL_INVALID_ENUM && ctx->pack.alignment == 4, "invalid pname"); ctx->error = GL_NO_ERROR;
    si(GL_PACK_ROW_LENGTH, 7); sf(GL_PACK_ROW_LENGTH, 3.0f); ctx->drawing = true; ctx->primitive = GL_POINTS; sf(GL_PACK_ROW_LENGTH, 9.0f); check(ctx->error == GL_INVALID_OPERATION && ctx->pack.row_length == 3, "inside primitive error and unchanged state"); ctx->drawing = false; ctx->error = GL_NO_ERROR;
    push_client_attrib(GL_CLIENT_PIXEL_STORE_BIT); sf(GL_PACK_ROW_LENGTH, 11.0f); pop_client_attrib(); check(ctx->pack.row_length == 3 && ctx->error == GL_NO_ERROR, "client pixel store stack restore");
    new_list(4, GL_COMPILE); sf(GL_PACK_ROW_LENGTH, 13.0f); end_list(); check(ctx->pack.row_length == 13 && ctx->error == GL_NO_ERROR, "immediate client state in list compilation"); sf(GL_PACK_ROW_LENGTH, 17.0f); call_list(4); check(ctx->pack.row_length == 17 && ctx->error == GL_NO_ERROR, "client state change is not replayed from list");
    // Compare actual tex_image2d addressing from float setters with the integer baseline.
    GLubyte guarded[48]; for (auto &b : guarded) b = 0xa5;
    const GLubyte pixels[] = {10,20,30,40,50,60,70,80,90,100,110,120};
    std::memcpy(guarded + 19, pixels, 6); std::memcpy(guarded + 35, pixels + 6, 6);
    // FLOAT path rounds 4.5 to row length 5 and 0.5 to skip row 1/pixel 1.
    sf(GL_UNPACK_ALIGNMENT,4.0f); sf(GL_UNPACK_ROW_LENGTH,4.5f); sf(GL_UNPACK_SKIP_ROWS,0.5f); sf(GL_UNPACK_SKIP_PIXELS,0.5f);
    bind_texture(GL_TEXTURE_2D, 31); tex_image2d(GL_TEXTURE_2D,0,GL_RGB,2,2,0,GL_RGB,GL_UNSIGNED_BYTE,guarded);
    check(ctx->error == GL_NO_ERROR, "float addressed RGB texture upload");
    const GLubyte expected[] = {10,20,30,255,40,50,60,255,70,80,90,255,100,110,120,255};
    check(std::memcmp(ctx->texture().levels[0].rgba, expected, sizeof(expected)) == 0, "float upload exact TextureLevel.rgba");
    check(guarded[18] == 0xa5 && guarded[25] == 0xa5 && guarded[34] == 0xa5 && guarded[41] == 0xa5, "guarded upload leaves source padding untouched");
    sf(GL_UNPACK_ROW_LENGTH,0); sf(GL_UNPACK_SKIP_ROWS,0); sf(GL_UNPACK_SKIP_PIXELS,0);
    std::memcpy(guarded + 19, pixels, 6); std::memcpy(guarded + 35, pixels + 6, 6);
    si(GL_UNPACK_ALIGNMENT,4); si(GL_UNPACK_ROW_LENGTH,5); si(GL_UNPACK_SKIP_ROWS,1); si(GL_UNPACK_SKIP_PIXELS,1);
    bind_texture(GL_TEXTURE_2D,32); tex_image2d(GL_TEXTURE_2D,0,GL_RGB,2,2,0,GL_RGB,GL_UNSIGNED_BYTE,guarded);
    check(ctx->error == GL_NO_ERROR && std::memcmp(ctx->texture().levels[0].rgba, expected, sizeof(expected)) == 0, "integer baseline TextureLevel.rgba matches float upload");
    // Bitmap consumes the same float-set UNPACK_LSB_FIRST and address state.
    const GLubyte bitmap_bits[] = {0x00, 0x80, 0x80, 0x80, 0x02, 0x80, 0x80, 0x80};
    check(ctx->unpack.alignment == 4, "bitmap oracle uses four-byte padded rows");
    sf(GL_UNPACK_ROW_LENGTH,8.0f); sf(GL_UNPACK_SKIP_ROWS,1.0f); sf(GL_UNPACK_SKIP_PIXELS,1.0f); sf(GL_UNPACK_LSB_FIRST,1.0f);
    new_list(5,GL_COMPILE); bitmap(1,1,0,0,0,0,bitmap_bits); end_list();
    auto **bitmap_list = find_list(5);
    check(bitmap_list && *bitmap_list && (*bitmap_list)->count == 1 && (*bitmap_list)->commands[0].bitmap && (*bitmap_list)->commands[0].bitmap[0] == 0x80, "bitmap LSB_FIRST uses float pixel-store address and bit order");
    sf(GL_UNPACK_LSB_FIRST,0.0f); new_list(6,GL_COMPILE); bitmap(1,1,0,0,0,0,bitmap_bits); end_list();
    auto **msb_list = find_list(6);
    check(msb_list && *msb_list && (*msb_list)->commands[0].bitmap && (*msb_list)->commands[0].bitmap[0] == 0, "bitmap MSB_FIRST reverses source bit selection");

    current = nullptr; delete ctx; std::puts("PASS pixel store/transfer/maps; PixelTransfer 247/248; PixelStore 249/250; PixelMap 251-253; GetPixelMap 271-273");
}
