#include "graphics_push.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    const struct nvmtl_address_space space = {1, 2};
    struct nvmtl_buffer_allocation cb = {space, 0x1234567800, 64};
    struct nvmtl_program_location p = {space, NVMTL_NATIVE_VERTEX, 24, 352, 0x0900003000,
                                      0x0900003000, 0x0900003000, 0x0900003080, 0x0900003080};
    uint32_t words[NVMTL_GRAPHICS_STAGE_WORDS];
    const uint32_t vs[] = {0x80110810, 0x20030815, 9, 0x3000, 2, 0x20020813, 24, 0,
                           0x200308e0, 64, 0x12, 0x34567800, 0x80110904, 0x90000369};
    const uint32_t fs[] = {0x80510850, 0x20030855, 9, 0x3000, 3, 0x20020853, 24, 4,
                           0x200308e0, 64, 0x12, 0x34567800, 0x80110924, 0x90000369};
    const uint32_t tri[] = {0x8004065c, 0x8000050d, 0x80000446, 0x8000050e,
                            0x20020098, 512, 1, 0x2002009c, 0, 3};
    assert(nvmtl_encode_graphics_stage(words, 14, 0xc56f, 0xc797, &p, cb) == 14);
    assert(!memcmp(words, vs, sizeof vs));
    p.stage = NVMTL_NATIVE_FRAGMENT;
    p.image_bytes = 544;
    assert(nvmtl_encode_graphics_stage(words, 14, 0xc56f, 0xc797, &p, cb) == 14);
    assert(!memcmp(words, fs, sizeof fs));
    assert(nvmtl_encode_bound_triangle(words, 14, 0xc56f, 0xc797) == 10);
    assert(!memcmp(words, tri, sizeof tri));
    memset(words, 0xa5, sizeof words);
    assert(!nvmtl_encode_bound_triangle(words, 9, 0xc56f, 0xc797));
    assert(!nvmtl_encode_bound_triangle(words, 10, 0xc56f, 0));
    assert(!nvmtl_encode_graphics_stage(words, 13, 0xc56f, 0xc797, &p, cb));
    cb.bytes = 63;
    assert(!nvmtl_encode_graphics_stage(words, 14, 0xc56f, 0xc797, &p, cb));
    cb.bytes = 64;
    cb.gpu_va = UINT64_C(1) << 40;
    assert(!nvmtl_encode_graphics_stage(words, 14, 0xc56f, 0xc797, &p, cb));
    cb.gpu_va = p.header_gpu_va;
    assert(!nvmtl_encode_graphics_stage(words, 14, 0xc56f, 0xc797, &p, cb));
    for (size_t i = 0; i < 14; i++)
        assert(words[i] == 0xa5a5a5a5);
    puts("PASS GA102 VS/FS, stage-specific CB1 and triangle draw words");
}
