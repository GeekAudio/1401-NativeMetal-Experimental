#ifndef NVMTL_GRAPHICS_PUSH_H
#define NVMTL_GRAPHICS_PUSH_H

#include "program_image.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { NVMTL_GRAPHICS_STAGE_WORDS = 14, NVMTL_TRIANGLE_DRAW_WORDS = 10 };

size_t nvmtl_encode_graphics_stage(uint32_t *words, size_t capacity_words, uint32_t fifo_class,
                                   uint32_t graphics_class, const struct nvmtl_program_location *program,
                                   struct nvmtl_buffer_allocation cbuf1);
size_t nvmtl_encode_bound_triangle(uint32_t *words, size_t capacity_words,
                                   uint32_t fifo_class, uint32_t graphics_class);

#ifdef __cplusplus
}
#endif

#endif
