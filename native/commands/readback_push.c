#include "readback_push.h"
#include "completion.h"

#include "class/cla06fsubch.h"
#include "ga102_methods.h"
#include "class/clc6b5.h"
#include "class/clc7b5.h"
#include <string.h>

static bool valid_mapping(const struct nvmtl_buffer_allocation *bo,
                          struct nvmtl_address_space space, uint64_t required)
{
    const uint64_t max_address = ((uint64_t)DRF_MASK(NVC7B5_OFFSET_IN_UPPER_UPPER) << 32) | UINT32_MAX;
    return bo->space.id == space.id && bo->space.generation == space.generation &&
           bo->bytes >= required && bo->gpu_va && bo->gpu_va <= max_address &&
           bo->bytes - 1 <= max_address - bo->gpu_va;
}

static bool valid_readback(const struct nvmtl_fixture_readback *batch)
{
    if (!batch || !batch->space.id || !batch->space.generation ||
        batch->color_layout != NVMTL_TARGET_PITCH_RGBA8_8X8_SINGLE_SAMPLE ||
        batch->color_row_bytes < 32)
        return false;
    uint64_t color_extent = 7 * (uint64_t)batch->color_row_bytes + 32;
    if (batch->color_offset > UINT64_MAX - color_extent)
        return false;
    const struct nvmtl_buffer_allocation *buffers[] = {
        &batch->y, &batch->color, &batch->y_readback, &batch->rgba_readback, &batch->timeline
    };
    const uint64_t required[] = {NM_COMPLETION_Y_BYTES, batch->color_offset + color_extent, NM_COMPLETION_Y_BYTES,
                                 NM_COMPLETION_RGBA_BYTES, sizeof(uint64_t)};
    for (size_t i = 0; i < sizeof buffers / sizeof buffers[0]; i++) {
        if (!valid_mapping(buffers[i], batch->space, required[i]))
            return false;
        for (size_t j = 0; j < i; j++) {
            const struct nvmtl_buffer_allocation *a = buffers[i], *b = buffers[j];
            if (a->gpu_va <= b->gpu_va + (b->bytes - 1) &&
                b->gpu_va <= a->gpu_va + (a->bytes - 1))
                return false;
        }
    }
    return true;
}

static void encode_pitch_copy(uint32_t *words, uint64_t src, uint64_t dst, uint32_t src_pitch,
                              uint32_t dst_pitch, uint32_t width, uint32_t rows)
{
    const uint32_t launch = DRF_DEF(C7B5, _LAUNCH_DMA, _DATA_TRANSFER_TYPE, _NON_PIPELINED) |
                            DRF_DEF(C7B5, _LAUNCH_DMA, _FLUSH_ENABLE, _TRUE) |
                            DRF_DEF(C7B5, _LAUNCH_DMA, _SRC_MEMORY_LAYOUT, _PITCH) |
                            DRF_DEF(C7B5, _LAUNCH_DMA, _DST_MEMORY_LAYOUT, _PITCH) |
                            DRF_DEF(C7B5, _LAUNCH_DMA, _MULTI_LINE_ENABLE, _TRUE);
    words[0] = ga102_inc_method(NVA06F_SUBCHANNEL_COPY_ENGINE, NVC7B5_OFFSET_IN_UPPER, 8);
    words[1] = (uint32_t)(src >> 32);
    words[2] = (uint32_t)src;
    words[3] = (uint32_t)(dst >> 32);
    words[4] = (uint32_t)dst;
    words[5] = src_pitch;
    words[6] = dst_pitch;
    words[7] = width;
    words[8] = rows;
    words[9] = ga102_immediate_method(NVA06F_SUBCHANNEL_COPY_ENGINE, NVC7B5_LAUNCH_DMA, launch);
}

size_t nvmtl_encode_fixture_readback(uint32_t *words, size_t capacity_words,
                                     uint32_t fifo_class, uint32_t bound_copy_class,
                                     const struct nvmtl_fixture_readback *batch, uint64_t base)
{
    if (!words || capacity_words < NVMTL_FIXTURE_READBACK_WORDS ||
        (bound_copy_class != AMPERE_DMA_COPY_A && bound_copy_class != AMPERE_DMA_COPY_B) ||
        !base || base > UINT64_MAX - 3 || !valid_readback(batch))
        return 0;
    uint32_t packet[NVMTL_FIXTURE_READBACK_WORDS];
    size_t count = ga102_push_acquire64(packet, GA102_ACQUIRE64_WORDS, fifo_class,
                                        batch->timeline.gpu_va, base + 2);
    if (count != GA102_ACQUIRE64_WORDS)
        return 0;

    encode_pitch_copy(packet + count, batch->y.gpu_va, batch->y_readback.gpu_va,
                      NM_COMPLETION_Y_BYTES, NM_COMPLETION_Y_BYTES, NM_COMPLETION_Y_BYTES, 1);
    count += 10;
    encode_pitch_copy(packet + count, batch->color.gpu_va + batch->color_offset,
                      batch->rgba_readback.gpu_va + NM_COMPLETION_GUARD_BYTES,
                      batch->color_row_bytes, 256, 32, 8);
    count += 10;
    if (ga102_push_release_sysmem64(packet + count, GA102_RELEASE_SYSMEM64_WORDS, fifo_class,
                                    batch->timeline.gpu_va, base + 3) != GA102_RELEASE_SYSMEM64_WORDS)
        return 0;
    memcpy(words, packet, sizeof packet);
    return NVMTL_FIXTURE_READBACK_WORDS;
}
