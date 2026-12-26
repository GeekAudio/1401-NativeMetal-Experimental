#ifndef NVMTL_NATIVE_READBACK_PUSH_H
#define NVMTL_NATIVE_READBACK_PUSH_H

#include "bindings.h"
#include "ga102_push.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    NVMTL_FIXTURE_READBACK_WORDS = GA102_ACQUIRE64_WORDS + 20 + GA102_RELEASE_SYSMEM64_WORDS
};

enum nvmtl_fixture_target_layout {
    NVMTL_TARGET_UNSUPPORTED,
    NVMTL_TARGET_PITCH_RGBA8_8X8_SINGLE_SAMPLE
};

struct nvmtl_fixture_readback {
    struct nvmtl_address_space space;
    struct nvmtl_buffer_allocation y;
    struct nvmtl_buffer_allocation color;
    struct nvmtl_buffer_allocation y_readback;
    struct nvmtl_buffer_allocation rgba_readback;
    struct nvmtl_buffer_allocation timeline;
    uint64_t color_offset;
    uint32_t color_row_bytes;
    enum nvmtl_fixture_target_layout color_layout;
};

size_t nvmtl_encode_fixture_readback(uint32_t *words, size_t capacity_words,
                                     uint32_t fifo_class, uint32_t bound_copy_class,
                                     const struct nvmtl_fixture_readback *batch, uint64_t base);

#ifdef __cplusplus
}
#endif

#endif
