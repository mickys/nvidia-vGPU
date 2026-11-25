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
    std::wprintf(L"HARNESS_MODULE path=%ls base=%p\n", self_path, self);
    static_assert(OSVGPU_GL_PIXEL_STORE_F == 249, "Windows ICD PixelStoref ordinal");
    static_assert(OSVGPU_GL_PIXEL_STORE_I == 250, "Windows ICD PixelStorei ordinal");
    static_assert(pixel_mapfv_ordinal == 251, "neighboring PixelMapfv ordinal from ICD table");
    auto *ctx = new Context(nullptr, 1); ctx->list_space = new ListSpace; current = ctx;
    const auto &table = dispatch();
    check(table.count == 336 && table.slots[249] && table.slots[250], "pixel store dispatch slots");
    auto sf = reinterpret_cast<void (APIENTRY *)(GLenum, GLfloat)>(table.slots[249]);
    auto si = reinterpret_cast<void (APIENTRY *)(GLenum, GLint)>(table.slots[250]);
    GLint value = -1;
    auto query = [&] { get_state<GLint>(GL_PACK_ROW_LENGTH, &value); };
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
    const GLubyte bitmap_bits[] = {0x00, 0x02};
    sf(GL_UNPACK_ROW_LENGTH,8.0f); sf(GL_UNPACK_SKIP_ROWS,1.0f); sf(GL_UNPACK_SKIP_PIXELS,1.0f); sf(GL_UNPACK_LSB_FIRST,1.0f);
    new_list(5,GL_COMPILE); bitmap(1,1,0,0,0,0,bitmap_bits); end_list();
    auto **bitmap_list = find_list(5);
    check(bitmap_list && *bitmap_list && (*bitmap_list)->count == 1 && (*bitmap_list)->commands[0].bitmap && (*bitmap_list)->commands[0].bitmap[0] == 0x80, "bitmap LSB_FIRST uses float pixel-store address and bit order");
    sf(GL_UNPACK_LSB_FIRST,0.0f); new_list(6,GL_COMPILE); bitmap(1,1,0,0,0,0,bitmap_bits); end_list();
    auto **msb_list = find_list(6);
    check(msb_list && *msb_list && (*msb_list)->commands[0].bitmap && (*msb_list)->commands[0].bitmap[0] == 0, "bitmap MSB_FIRST reverses source bit selection");

    current = nullptr; delete ctx; std::puts("PASS float pixel store conversions, state, stacks, lists, errors; ordinals 249/250; PixelMapfv neighbor 251");
}
