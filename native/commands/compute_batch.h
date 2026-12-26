#ifndef NVMTL_COMPUTE_BATCH_H
#define NVMTL_COMPUTE_BATCH_H

#include "compute_qmd.h"
#include "ga102_push.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    NVMTL_COMPUTE_CODE_BYTES = 240,
    NVMTL_COMPUTE_CB1_BYTES = 64,
    NVMTL_COMPUTE_GUARD_BYTES = 256,
    NVMTL_COMPUTE_DATA_BYTES = 256,
    NVMTL_COMPUTE_BUFFER_BYTES = 768,
    NVMTL_COMPUTE_INIT_WORDS = 12,
    NVMTL_COMPUTE_SHADER_FLUSH_WORDS = 1,
    NVMTL_COMPUTE_BATCH_WORDS = NVMTL_COMPUTE_INIT_WORDS + GA102_LAUNCH_QMD_WORDS +
                               NVMTL_COMPUTE_SHADER_FLUSH_WORDS + GA102_RELEASE_SYSMEM64_WORDS,
    NVMTL_COMPUTE_READBACK_WORDS = GA102_ACQUIRE64_WORDS + 2 + 10 + GA102_RELEASE_SYSMEM64_WORDS
};

struct nvmtl_compute_bo_view {
    struct nvmtl_buffer_allocation allocation;
    uint64_t bo_id;
    uint8_t *cpu_base;
    size_t mapped_bytes;
    size_t offset;
};

struct nvmtl_compute_fixture {
    const struct ga102_compute_metadata *metadata;
    const uint8_t *meta_json;
    size_t meta_bytes;
    const uint8_t *code;
    size_t code_bytes;
    uint32_t seed;
    const uint8_t *x_input;
    size_t x_bytes;
};

struct nvmtl_compute_batch {
    struct nvmtl_address_space space;
    uint32_t fifo_class;
    uint32_t bound_compute_class;
    uint64_t base;
    struct nvmtl_compute_bo_view program, cbuf1, qmd, x, y, timeline, push;
};

struct nvmtl_compute_record {
    struct nvmtl_address_space space;
    uint64_t program_va, cbuf1_va, qmd_va, x_data_va, y_data_va;
    uint64_t push_va, release_va, release_value;
    size_t push_words, launch_word_offset, release_word_offset;
    uint32_t seed;
    uint8_t code_sha256[32];
};

bool nvmtl_record_fixture_compute(const struct nvmtl_compute_fixture *fixture,
                                  const struct nvmtl_compute_batch *batch,
                                  struct nvmtl_compute_record *record);

size_t nvmtl_encode_compute_readback(uint32_t *words, size_t capacity_words, uint32_t fifo_class,
                                     uint32_t bound_copy_class, const struct nvmtl_compute_batch *compute,
                                     const struct nvmtl_compute_bo_view *y_copy);

#ifdef __cplusplus
}
#endif

#endif
