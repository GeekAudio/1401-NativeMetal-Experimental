#include "offscreen_pass.h"

#include "completion.h"
#include "ga102_methods.h"
#include "class/cla06fsubch.h"
#include "class/clc797.h"
#include <string.h>

#ifndef NVC797_SET_MESH_CONTROL
#define NVC797_SET_MESH_CONTROL 0x114c
#endif
#ifndef NVC797_SET_VARIABLE_PIXEL_RATE_SHADING_CONTROL
#define NVC797_SET_VARIABLE_PIXEL_RATE_SHADING_CONTROL(i) (0x2a00 + (i) * 16)
#endif

struct register_value {
    uint32_t method;
    uint32_t value;
};

static const struct register_value raster[] = {
    {NVC797_SET_RENDER_ENABLE_C, NVC797_SET_RENDER_ENABLE_C_MODE_TRUE},
    {NVC797_SET_RASTER_ENABLE, 1},
    {NVC797_SET_MESH_CONTROL, 0},
    {NVC797_SET_STREAM_OUTPUT, 0},
    {NVC797_SET_USER_CLIP_ENABLE, 0},
    {NVC797_SET_WINDOW_CLIP_ENABLE, 0},
    {NVC797_SET_CLIP_ID_TEST, 0},
    {NVC797_SET_WINDOW_ORIGIN, NVC797_SET_WINDOW_ORIGIN_MODE_UPPER_LEFT},
    {NVC797_SET_WINDOW_OFFSET_X, 0}, {NVC797_SET_WINDOW_OFFSET_Y, 0},
    {NVC797_SET_VIEWPORT_PIXEL, NVC797_SET_VIEWPORT_PIXEL_CENTER_AT_HALF_INTEGERS},
    {NVC797_SET_VIEWPORT_SCALE_OFFSET, NVC797_SET_VIEWPORT_SCALE_OFFSET_ENABLE_TRUE},
    {NVC797_SET_VIEWPORT_CLIP_CONTROL,
     DRF_DEF(C797, _SET_VIEWPORT_CLIP_CONTROL, _MIN_Z_ZERO_MAX_Z_ONE, _TRUE) |
     DRF_DEF(C797, _SET_VIEWPORT_CLIP_CONTROL, _PIXEL_MIN_Z, _CLAMP) |
     DRF_DEF(C797, _SET_VIEWPORT_CLIP_CONTROL, _PIXEL_MAX_Z, _CLAMP) |
     DRF_DEF(C797, _SET_VIEWPORT_CLIP_CONTROL, _GEOMETRY_CLIP, _FRUSTUM_XYZ_CLIP) |
     DRF_DEF(C797, _SET_VIEWPORT_CLIP_CONTROL, _GEOMETRY_GUARDBAND_Z, _SCALE_1)},
    {NVC797_SET_VIEWPORT_COORDINATE_SWIZZLE(0),
     DRF_DEF(C797, _SET_VIEWPORT_COORDINATE_SWIZZLE, _X, _POS_X) |
     DRF_DEF(C797, _SET_VIEWPORT_COORDINATE_SWIZZLE, _Y, _POS_Y) |
     DRF_DEF(C797, _SET_VIEWPORT_COORDINATE_SWIZZLE, _Z, _POS_Z) |
     DRF_DEF(C797, _SET_VIEWPORT_COORDINATE_SWIZZLE, _W, _POS_W)},
    {NVC797_SET_ANTI_ALIAS, NVC797_SET_ANTI_ALIAS_SAMPLES_MODE_1X1},
    {NVC797_SET_ANTI_ALIAS_RASTER, NVC797_SET_ANTI_ALIAS_RASTER_SAMPLES_MODE_1X1},
    {NVC797_SET_ANTI_ALIAS_ENABLE, NVC797_SET_ANTI_ALIAS_ENABLE_V_TRUE},
    {NVC797_SET_ANTI_ALIAS_ALPHA_CONTROL, 0},
    {NVC797_SET_COVERAGE_TO_COLOR, 0},
    {NVC797_SET_VARIABLE_PIXEL_RATE_SHADING_CONTROL(0), 0},
    {NVC797_SET_ANTI_ALIAS_SAMPLE_POSITIONS(0), UINT32_C(0x88888888)},
    {NVC797_SET_ANTI_ALIAS_SAMPLE_POSITIONS(1), UINT32_C(0x88888888)},
    {NVC797_SET_ANTI_ALIAS_SAMPLE_POSITIONS(2), UINT32_C(0x88888888)},
    {NVC797_SET_ANTI_ALIAS_SAMPLE_POSITIONS(3), UINT32_C(0x88888888)},
    {NVC797_SET_SAMPLE_MASK_X0_Y0, 1}, {NVC797_SET_SAMPLE_MASK_X1_Y0, 1},
    {NVC797_SET_SAMPLE_MASK_X0_Y1, 1}, {NVC797_SET_SAMPLE_MASK_X1_Y1, 1},
    {NVC797_SET_FRONT_POLYGON_MODE, NVC797_SET_FRONT_POLYGON_MODE_V_FILL},
    {NVC797_SET_BACK_POLYGON_MODE, NVC797_SET_BACK_POLYGON_MODE_V_FILL},
    {NVC797_OGL_SET_CULL, 0},
    {NVC797_SET_RT_LAYER, NVC797_SET_RT_LAYER_CONTROL_V_SELECTS_LAYER},
    {NVC797_SET_ZT_SELECT, 0}, {NVC797_SET_STENCIL_TEST, 0}, {NVC797_SET_DEPTH_TEST, 0},
    {NVC797_SET_DEPTH_WRITE, 0}, {NVC797_SET_DEPTH_BOUNDS_TEST, 0}, {NVC797_SET_ALPHA_TEST, 0},
    {NVC797_SET_API_MANDATED_EARLY_Z, 0}, {NVC797_SET_POST_Z_PS_IMASK, 0},
    {NVC797_SET_CT_SELECT, DRF_NUM(C797, _SET_CT_SELECT, _TARGET_COUNT, 1)},
    {NVC797_SET_COLOR_COMPRESSION(0), 0}, {NVC797_SET_SRGB_WRITE, 0},
    {NVC797_SET_CT_MRT_ENABLE, 1}, {NVC797_SET_SINGLE_CT_WRITE_CONTROL, 1},
    {NVC797_SET_SINGLE_ROP_CONTROL, 0}, {NVC797_SET_BLEND_STATE_PER_TARGET, 1},
    {NVC797_SET_BLEND(0), 0}, {NVC797_SET_LOGIC_OP, 0},
    {NVC797_SET_CT_WRITE(0), DRF_DEF(C797, _SET_CT_WRITE, _R_ENABLE, _TRUE) |
                              DRF_DEF(C797, _SET_CT_WRITE, _G_ENABLE, _TRUE) |
                              DRF_DEF(C797, _SET_CT_WRITE, _B_ENABLE, _TRUE) |
                              DRF_DEF(C797, _SET_CT_WRITE, _A_ENABLE, _TRUE)}
};

static const uint32_t disabled_stages[] = {
    NVC797_SET_PIPELINE_SHADER_TYPE_VERTEX_CULL_BEFORE_FETCH,
    NVC797_SET_PIPELINE_SHADER_TYPE_TESSELLATION_INIT,
    NVC797_SET_PIPELINE_SHADER_TYPE_TESSELLATION, NVC797_SET_PIPELINE_SHADER_TYPE_GEOMETRY
};

enum {
    target_words = 10, viewport_words = 7 + 5 + 4 + 3, clear_words = 1 + 3 + 5 + 1,
    raster_count = sizeof(raster) / sizeof(raster[0]),
    disabled_stage_count = sizeof(disabled_stages) / sizeof(disabled_stages[0]),
    total_words = GA102_ACQUIRE64_WORDS + 1 + target_words + raster_count * 2 + disabled_stage_count +
                  viewport_words + clear_words + 2 * NVMTL_GRAPHICS_STAGE_WORDS +
                  NVMTL_TRIANGLE_DRAW_WORDS + 1 + GA102_RELEASE_SYSMEM64_WORDS
};

_Static_assert(total_words <= NVMTL_OFFSCREEN_PASS_MAX_WORDS, "offscreen packet capacity");

size_t nvmtl_offscreen_pass_word_count(void)
{
    return total_words;
}

static uint32_t inc(uint32_t method, uint32_t count)
{
    return ga102_inc_method(NVA06F_SUBCHANNEL_3D, method, count);
}

static uint32_t immediate(uint32_t method, uint32_t data)
{
    return ga102_immediate_method(NVA06F_SUBCHANNEL_3D, method, data);
}

static uint32_t float_bits(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static bool prefetched_range(const struct nvmtl_program_location *program,
                             struct nvmtl_buffer_allocation mapping, struct nvmtl_buffer_allocation *range)
{
    if (mapping.space.id != program->space.id || mapping.space.generation != program->space.generation ||
        !mapping.gpu_va || !mapping.bytes || mapping.bytes - 1 > UINT64_MAX - mapping.gpu_va ||
        program->image_gpu_va < mapping.gpu_va || !program->image_bytes || program->image_bytes > UINT64_MAX - 255)
        return false;
    uint64_t offset = program->image_gpu_va - mapping.gpu_va;
    uint64_t padded = ((uint64_t)program->image_bytes + 255) & ~UINT64_C(255);
    uint64_t max_va = ((uint64_t)DRF_MASK(NVC797_SET_PIPELINE_PROGRAM_ADDRESS_A_UPPER) << 32) | UINT32_MAX;
    if (offset > mapping.bytes || padded > mapping.bytes - offset ||
        program->image_gpu_va > max_va || padded - 1 > max_va - program->image_gpu_va)
        return false;
    *range = (struct nvmtl_buffer_allocation){mapping.space, program->image_gpu_va, padded};
    return true;
}

static bool validate_ranges(const struct nvmtl_offscreen_pass *p)
{
    const struct nvmtl_fixture_readback *t = &p->target;
    if (!t->space.id || !t->space.generation ||
        t->color_layout != NVMTL_TARGET_PITCH_RGBA8_8X8_SINGLE_SAMPLE ||
        !t->color_row_bytes || t->color_row_bytes % 128 ||
        t->color_row_bytes > DRF_MASK(NVC797_SET_COLOR_TARGET_WIDTH_V) ||
        p->vertex.stage != NVMTL_NATIVE_VERTEX || p->fragment.stage != NVMTL_NATIVE_FRAGMENT)
        return false;
    struct nvmtl_buffer_allocation vs, fs;
    if (!prefetched_range(&p->vertex, p->vertex_storage, &vs) ||
        !prefetched_range(&p->fragment, p->fragment_storage, &fs))
        return false;
    const struct nvmtl_buffer_allocation ranges[] = {
        t->color, t->timeline, t->y, t->y_readback, t->rgba_readback, p->vertex_cbuf1, p->fragment_cbuf1, vs, fs
    };
    for (size_t i = 0; i < sizeof(ranges) / sizeof(ranges[0]); ++i) {
        const struct nvmtl_buffer_allocation *a = &ranges[i];
        if (!a->gpu_va || !a->bytes || a->bytes - 1 > UINT64_MAX - a->gpu_va ||
            a->space.id != t->space.id || a->space.generation != t->space.generation)
            return false;
        for (size_t j = 0; j < i; ++j) {
            const struct nvmtl_buffer_allocation *b = &ranges[j];
            if (a->gpu_va <= b->gpu_va + (b->bytes - 1) && b->gpu_va <= a->gpu_va + (a->bytes - 1))
                return false;
        }
    }
    uint64_t surface_bytes = UINT64_C(8) * t->color_row_bytes;
    if (t->color_offset > t->color.bytes || surface_bytes > t->color.bytes - t->color_offset ||
        t->timeline.bytes < sizeof(uint64_t) || t->y.bytes < NM_COMPLETION_Y_BYTES ||
        t->y_readback.bytes < NM_COMPLETION_Y_BYTES || t->rgba_readback.bytes < NM_COMPLETION_RGBA_BYTES)
        return false;
    uint64_t rt = t->color.gpu_va + t->color_offset;
    uint64_t max_rt = ((uint64_t)DRF_MASK(NVC797_SET_COLOR_TARGET_A_OFFSET_UPPER) << 32) | UINT32_MAX;
    return rt % 128 == 0 && rt <= max_rt && surface_bytes - 1 <= max_rt - rt;
}

static void encode_target(uint32_t *w, const struct nvmtl_fixture_readback *t)
{
    uint64_t rt = t->color.gpu_va + t->color_offset;
    w[0] = inc(NVC797_SET_COLOR_TARGET_A(0), 9);
    w[1] = (uint32_t)(rt >> 32);
    w[2] = (uint32_t)rt;
    w[3] = t->color_row_bytes;
    w[4] = 8;
    w[5] = NVC797_SET_COLOR_TARGET_FORMAT_V_A8B8G8R8;
    w[6] = DRF_DEF(C797, _SET_COLOR_TARGET_MEMORY, _LAYOUT, _PITCH) |
           DRF_DEF(C797, _SET_COLOR_TARGET_MEMORY, _THIRD_DIMENSION_CONTROL, _THIRD_DIMENSION_DEFINES_ARRAY_SIZE);
    w[7] = 1;
    w[8] = 0;
    w[9] = 0;
}

static void encode_viewport(uint32_t *w)
{
    w[0] = inc(NVC797_SET_VIEWPORT_SCALE_X(0), 6);
    w[1] = float_bits(4.0f); w[2] = float_bits(-4.0f); w[3] = float_bits(1.0f);
    w[4] = float_bits(4.0f); w[5] = float_bits(4.0f); w[6] = float_bits(0.0f);
    w[7] = inc(NVC797_SET_VIEWPORT_CLIP_HORIZONTAL(0), 4);
    w[8] = DRF_NUM(C797, _SET_VIEWPORT_CLIP_HORIZONTAL, _WIDTH, 8);
    w[9] = DRF_NUM(C797, _SET_VIEWPORT_CLIP_VERTICAL, _HEIGHT, 8);
    w[10] = float_bits(0.0f); w[11] = float_bits(1.0f);
    w[12] = inc(NVC797_SET_SCISSOR_ENABLE(0), 3);
    w[13] = NVC797_SET_SCISSOR_ENABLE_V_TRUE;
    w[14] = DRF_NUM(C797, _SET_SCISSOR_HORIZONTAL, _XMAX, 8);
    w[15] = DRF_NUM(C797, _SET_SCISSOR_VERTICAL, _YMAX, 8);
    w[16] = inc(NVC797_SET_SURFACE_CLIP_HORIZONTAL, 2);
    w[17] = DRF_NUM(C797, _SET_SURFACE_CLIP_HORIZONTAL, _WIDTH, 8);
    w[18] = DRF_NUM(C797, _SET_SURFACE_CLIP_VERTICAL, _HEIGHT, 8);
}

static void encode_clear(uint32_t *w)
{
    w[0] = immediate(NVC797_SET_CLEAR_SURFACE_CONTROL, DRF_DEF(C797, _SET_CLEAR_SURFACE_CONTROL, _USE_CLEAR_RECT, _TRUE));
    w[1] = inc(NVC797_SET_CLEAR_RECT_HORIZONTAL, 2);
    w[2] = DRF_NUM(C797, _SET_CLEAR_RECT_HORIZONTAL, _XMAX, 8);
    w[3] = DRF_NUM(C797, _SET_CLEAR_RECT_VERTICAL, _YMAX, 8);
    w[4] = inc(NVC797_SET_COLOR_CLEAR_VALUE(0), 4);
    w[5] = float_bits(29.0f / 255.0f);
    w[6] = float_bits(61.0f / 255.0f);
    w[7] = float_bits(113.0f / 255.0f);
    w[8] = float_bits(1.0f);
    w[9] = immediate(NVC797_CLEAR_SURFACE, DRF_DEF(C797, _CLEAR_SURFACE, _R_ENABLE, _TRUE) |
                     DRF_DEF(C797, _CLEAR_SURFACE, _G_ENABLE, _TRUE) | DRF_DEF(C797, _CLEAR_SURFACE, _B_ENABLE, _TRUE) |
                     DRF_DEF(C797, _CLEAR_SURFACE, _A_ENABLE, _TRUE));
}

size_t nvmtl_encode_offscreen_pass(uint32_t *words, size_t capacity_words, uint32_t fifo_class,
                                   uint32_t graphics_class, const struct nvmtl_offscreen_pass *pass, uint64_t base)
{
    if (!words || capacity_words < total_words || !pass || !base || base > UINT64_MAX - 3 ||
        fifo_class != AMPERE_CHANNEL_GPFIFO_A || graphics_class != AMPERE_B || !validate_ranges(pass))
        return 0;
    uint32_t packet[total_words];
    uint32_t *w = packet;
    uint64_t sem = pass->target.timeline.gpu_va;
    if (ga102_push_acquire64(w, GA102_ACQUIRE64_WORDS, fifo_class, sem, base + 1) != GA102_ACQUIRE64_WORDS)
        return 0;
    w += GA102_ACQUIRE64_WORDS;
    *w++ = immediate(NVC797_INVALIDATE_SHADER_CACHES_NO_WFI,
                     DRF_DEF(C797, _INVALIDATE_SHADER_CACHES_NO_WFI, _GLOBAL_DATA, _TRUE) |
                     DRF_DEF(C797, _INVALIDATE_SHADER_CACHES_NO_WFI, _INSTRUCTION, _TRUE));
    encode_target(w, &pass->target);
    w += target_words;
    for (size_t i = 0; i < raster_count; ++i) {
        *w++ = inc(raster[i].method, 1);
        *w++ = raster[i].value;
    }
    for (size_t i = 0; i < disabled_stage_count; ++i) {
        uint32_t stage = disabled_stages[i];
        *w++ = immediate(NVC797_SET_PIPELINE_SHADER(stage), DRF_NUM(C797, _SET_PIPELINE_SHADER, _TYPE, stage));
    }
    encode_viewport(w);
    w += viewport_words;
    encode_clear(w);
    w += clear_words;
    if (nvmtl_encode_graphics_stage(w, NVMTL_GRAPHICS_STAGE_WORDS, fifo_class, graphics_class,
                                    &pass->vertex, pass->vertex_cbuf1) != NVMTL_GRAPHICS_STAGE_WORDS)
        return 0;
    w += NVMTL_GRAPHICS_STAGE_WORDS;
    if (nvmtl_encode_graphics_stage(w, NVMTL_GRAPHICS_STAGE_WORDS, fifo_class, graphics_class,
                                    &pass->fragment, pass->fragment_cbuf1) != NVMTL_GRAPHICS_STAGE_WORDS)
        return 0;
    w += NVMTL_GRAPHICS_STAGE_WORDS;
    if (nvmtl_encode_bound_triangle(w, NVMTL_TRIANGLE_DRAW_WORDS, fifo_class, graphics_class) != NVMTL_TRIANGLE_DRAW_WORDS)
        return 0;
    w += NVMTL_TRIANGLE_DRAW_WORDS;
    *w++ = immediate(NVC797_WAIT_FOR_IDLE, 0);
    if (ga102_push_release_sysmem64(w, GA102_RELEASE_SYSMEM64_WORDS, fifo_class, sem, base + 2) != GA102_RELEASE_SYSMEM64_WORDS)
        return 0;
    memcpy(words, packet, sizeof(packet));
    return total_words;
}
