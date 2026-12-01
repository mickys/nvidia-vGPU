/* SPDX-License-Identifier: MIT */
/* The screen stream's capture (card #305, first piece): what the miniport has
 * to check before it converts a surface into a caller's NVENC picture, and the
 * launch of each of the colour pass's two programs. No kernel call and no
 * hardware access.
 *
 * NOTHING IN THE MINIPORT INCLUDES THIS YET: the channel that would run the
 * launches and the escape that would ask for them do not exist.
 * tests/test_capture_program.c runs it on the host.
 *
 * Include after osvgpu/capture_program.h, osvgpu/escape.h,
 * osvgpu/wddm_compute_general.h and osvgpu_wddm_capture_native.inc. The caller
 * links src/capture_program.c. */

/* A bound on the bytes read and on the bytes written, so that every offset the
 * programs compute fits 32 bits. */
#define OSVGPU_CAPTURE_MAX_BYTES (UINT64_C(1) << 30)
#define OSVGPU_CAPTURE_MAX_PICTURE_PITCH 65536u

/* The surface to convert, as the miniport's own records describe it. */
typedef struct osvgpu_capture_surface {
    uint64_t gpu_va, bytes;
    uint32_t width, height, pitch, format, flags;
} osvgpu_capture_surface;

/* The picture to write: the caller's buffer from where the picture starts, and
 * the pitch and chroma offset of the encoder's input layout. The pitch and the
 * chroma offset are the caller's values. */
typedef struct osvgpu_capture_picture {
    uint64_t gpu_va, bytes, chroma_offset;
    uint32_t pitch;
} osvgpu_capture_picture;

typedef struct osvgpu_capture_checked {
    /* What the parameter buffer must hold at the launch. */
    struct osvgpu_capture_parameters parameters;
    /* What the two launches read and write. */
    struct osvgpu_wddm_compute_range source, picture;
} osvgpu_capture_checked;

/* A plane of NVENC's block-linear input: whole rows of 16 (nvenc_in_plane_size). */
static inline uint64_t osvgpu_capture_plane_bytes(uint32_t pitch, uint32_t rows)
{
    return (uint64_t)pitch * ((rows + 15u) / 16u * 16u);
}

static inline int osvgpu_capture_check(const osvgpu_capture_surface *surface,
    const osvgpu_capture_picture *picture, osvgpu_capture_checked *output)
{
    uint32_t groups[3];
    if (!surface || !picture || !output)
        return OSVGPU_ERR_ARGUMENT;
    /* Linear, and blue in the low byte; the fourth byte is not read. */
    if (surface->flags || (surface->format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM &&
                           surface->format != OSVGPU_DXGI_FORMAT_BGRX8_UNORM))
        return OSVGPU_ERR_FORMAT;
    /* The programs' sizes. This also bounds width and height by 16384. */
    if (!osvgpu_capture_groups(OSVGPU_CAPTURE_LUMA, surface->width, surface->height, groups))
        return OSVGPU_ERR_RANGE;
    const uint64_t read = (uint64_t)surface->pitch * surface->height;
    if ((surface->pitch & 3u) || surface->pitch < surface->width * 4u ||
        read > surface->bytes || read > OSVGPU_CAPTURE_MAX_BYTES)
        return OSVGPU_ERR_RANGE;
    if ((picture->pitch & 63u) || picture->pitch < surface->width ||
        picture->pitch > OSVGPU_CAPTURE_MAX_PICTURE_PITCH)
        return OSVGPU_ERR_RANGE;
    const uint64_t luma = osvgpu_capture_plane_bytes(picture->pitch, surface->height);
    const uint64_t chroma = osvgpu_capture_plane_bytes(picture->pitch, surface->height / 2u);
    /* The chroma plane starts on a 1 KiB tile, after the luma plane. */
    if ((picture->chroma_offset & 1023u) || picture->chroma_offset < luma ||
        picture->chroma_offset > OSVGPU_CAPTURE_MAX_BYTES)
        return OSVGPU_ERR_RANGE;
    const uint64_t written = picture->chroma_offset + chroma;
    if (written > OSVGPU_CAPTURE_MAX_BYTES || written > picture->bytes)
        return OSVGPU_ERR_RANGE;
    const struct osvgpu_wddm_compute_range source = {surface->gpu_va, read};
    const struct osvgpu_wddm_compute_range target = {picture->gpu_va, written};
    if (!osvgpu_wddm_compute_range_valid(source, 4) ||
        !osvgpu_wddm_compute_range_valid(target, 256) ||
        osvgpu_wddm_compute_ranges_overlap(source, target))
        return OSVGPU_ERR_RANGE;
    output->parameters = (struct osvgpu_capture_parameters){
        surface->pitch / 4u, picture->pitch, (uint32_t)(picture->chroma_offset / 4u)};
    output->source = source;
    output->picture = target;
    return OSVGPU_OK;
}

/* One plane's launch through the general compute builder. `program` holds the
 * plane's carried code, `parameters` the words of checked->parameters and
 * `control` the launch's own page. checked and launch are written only on
 * success. */
static inline int osvgpu_capture_build_launch(enum osvgpu_capture_plane plane,
    const osvgpu_capture_surface *surface, const osvgpu_capture_picture *picture,
    struct osvgpu_wddm_compute_range program, struct osvgpu_wddm_compute_range parameters,
    struct osvgpu_wddm_compute_range control, uint32_t completion_payload,
    osvgpu_capture_checked *checked, struct osvgpu_wddm_compute_launch *launch)
{
    osvgpu_capture_checked accepted;
    uint32_t groups[3];
    if (!checked || !launch)
        return OSVGPU_ERR_ARGUMENT;
    const int status = osvgpu_capture_check(surface, picture, &accepted);
    if (status != OSVGPU_OK)
        return status;
    if (!osvgpu_capture_groups(plane, surface->width, surface->height, groups))
        return OSVGPU_ERR_ARGUMENT;
    /* The general builder keeps the views clear of the program and the control
     * page; it does not compare one view with another. */
    if (!osvgpu_wddm_compute_range_valid(parameters, 4) ||
        parameters.bytes < sizeof(accepted.parameters) ||
        osvgpu_wddm_compute_ranges_overlap(parameters, accepted.picture))
        return OSVGPU_ERR_RANGE;
    const osvgpu_capture_native_program *carried = &osvgpu_capture_native_programs[plane];
    if (carried->slots != 3)
        return OSVGPU_ERR_FORMAT;
    struct osvgpu_wddm_compute_general packet = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(packet), .operation = OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL,
        .code_bytes = carried->code_bytes, .gprs = carried->gprs,
        .grid = {groups[0], groups[1], groups[2]},
        .local = {carried->local[0], carried->local[1], carried->local[2]},
        .bindings = carried->slots,
    };
    struct osvgpu_wddm_compute_range views[3];
    for (uint32_t slot = 0; slot < 3; ++slot) {
        /* Binding 0 the source, 1 the picture, 2 the parameters
         * (osvgpu/capture_program.h). */
        switch (carried->slot_binding[slot]) {
        case 0:
            views[slot] = accepted.source;
            packet.buffer[slot].access = OSVGPU_SPIRV_COMPUTE_READ;
            break;
        case 1:
            views[slot] = accepted.picture;
            packet.buffer[slot].access = OSVGPU_SPIRV_COMPUTE_WRITE;
            break;
        case 2:
            views[slot] = (struct osvgpu_wddm_compute_range){
                parameters.va, sizeof(accepted.parameters)};
            packet.buffer[slot].access = OSVGPU_SPIRV_COMPUTE_READ;
            break;
        default:
            return OSVGPU_ERR_FORMAT;
        }
        packet.buffer[slot].bytes = (uint32_t)views[slot].bytes;
    }
    const int built = osvgpu_build_wddm_compute_general(&packet, views, 3, program, control,
        completion_payload, launch);
    if (built == OSVGPU_OK)
        *checked = accepted;
    return built;
}
