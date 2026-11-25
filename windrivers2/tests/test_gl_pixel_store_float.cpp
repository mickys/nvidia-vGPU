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
    static_assert(pixel_mapfv_ordinal == 251, "neighboring PixelMapfv ordinal from ICD table");
    auto *ctx = new Context(nullptr, 1); ctx->list_space = new ListSpace; current = ctx;
    const auto &table = dispatch();
    check(table.count == 336 && table.slots[249] && table.slots[250], "pixel store dispatch slots");
    check(table.slots[247] && table.slots[248], "pixel transfer dispatch slots");
    auto sf = reinterpret_cast<void (APIENTRY *)(GLenum, GLfloat)>(table.slots[249]);
    auto si = reinterpret_cast<void (APIENTRY *)(GLenum, GLint)>(table.slots[250]);
    auto tf = reinterpret_cast<void (APIENTRY *)(GLenum, GLfloat)>(table.slots[247]);
    auto ti = reinterpret_cast<void (APIENTRY *)(GLenum, GLint)>(table.slots[248]);
    GLboolean initial[2] = {9,9};
    get_state(GL_MAP_COLOR,initial);
    check(initial[0]==GL_FALSE && initial[1]==9,"initial MAP_COLOR is false with scalar arity");
    initial[0]=9;get_state(GL_MAP_STENCIL,initial);
    check(initial[0]==GL_FALSE && initial[1]==9,"initial MAP_STENCIL is false with scalar arity");
    push_attrib(GL_PIXEL_MODE_BIT);tf(GL_MAP_COLOR,1);ti(GL_MAP_STENCIL,1);pop_attrib();
    get_state(GL_MAP_COLOR,initial);check(initial[0]==GL_FALSE,"pixel-mode pop restores initial MAP_COLOR false");
    get_state(GL_MAP_STENCIL,initial);check(initial[0]==GL_FALSE,"pixel-mode pop restores initial MAP_STENCIL false");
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
    // GL_RGBA upload applies normalized scale/bias per component before storage.
    tf(GL_RED_SCALE, 2.0f); tf(GL_RED_BIAS, 0.1f); tf(GL_GREEN_SCALE, 0.5f);
    tf(GL_GREEN_BIAS, 0.0f); tf(GL_BLUE_SCALE, 1.0f); tf(GL_BLUE_BIAS, -0.1f);
    tf(GL_ALPHA_SCALE, 1.0f); tf(GL_ALPHA_BIAS, 0.0f); ti(GL_MAP_COLOR, 1);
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

    current = nullptr; delete ctx; std::puts("PASS pixel store and pixel transfer state/dataflow; PixelTransfer ordinals 247/248; PixelStore 249/250; PixelMapfv neighbor 251");
}
