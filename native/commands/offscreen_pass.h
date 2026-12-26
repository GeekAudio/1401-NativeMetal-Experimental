#ifndef NVMTL_OFFSCREEN_PASS_H
#define NVMTL_OFFSCREEN_PASS_H

#include "graphics_push.h"
#include "readback_push.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { NVMTL_OFFSCREEN_PASS_MAX_WORDS = 256 };

struct nvmtl_offscreen_pass {
    struct nvmtl_fixture_readback target;
    struct nvmtl_program_location vertex;
    struct nvmtl_program_location fragment;
    struct nvmtl_buffer_allocation vertex_storage;
    struct nvmtl_buffer_allocation fragment_storage;
    struct nvmtl_buffer_allocation vertex_cbuf1;
    struct nvmtl_buffer_allocation fragment_cbuf1;
};

size_t nvmtl_offscreen_pass_word_count(void);
size_t nvmtl_encode_offscreen_pass(uint32_t *words, size_t capacity_words, uint32_t fifo_class,
                                   uint32_t graphics_class, const struct nvmtl_offscreen_pass *pass,
                                   uint64_t base);

#ifdef __cplusplus
}
#endif

#endif
