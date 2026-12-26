#ifndef NM2A_ENCODE_H
#define NM2A_ENCODE_H

#include "m2a.h"
#include <string.h>

static inline bool nm2a_encode(const struct nm2a_job *j, const struct nm2a_shader *s, const uint8_t x[256])
{
    const struct nvmtl_compute_bo_view *v = j->bo;
    const struct nvmtl_compute_batch batch = {
        .space = {j->device.id.space, j->device.id.generation},
        .fifo_class = j->device.fifo, .bound_compute_class = j->device.compute, .base = j->base,
        .program = v[NM2A_PROGRAM], .cbuf1 = v[NM2A_CB1], .qmd = v[NM2A_QMD],
        .x = v[NM2A_X], .y = v[NM2A_Y], .timeline = v[NM2A_TIMELINE], .push = v[NM2A_PUSH]
    };
    const struct nvmtl_compute_fixture fixture = {
        &s->info, s->meta, sizeof(s->meta), s->code, sizeof(s->code), j->seed, x, 256
    };
    struct nvmtl_compute_record record;
    uint32_t copy[NVMTL_COMPUTE_READBACK_WORDS];
    __atomic_store_n((uint64_t *)(void *)batch.timeline.cpu_base, j->base, __ATOMIC_RELEASE);
    if (!nvmtl_record_fixture_compute(&fixture, &batch, &record) ||
        record.push_words != NVMTL_COMPUTE_BATCH_WORDS || record.release_value != j->base + 1 ||
        memcmp(record.code_sha256, s->code_sha256, 32) ||
        nvmtl_encode_compute_readback(copy, NVMTL_COMPUTE_READBACK_WORDS, j->device.fifo,
                                     j->device.copy, &batch, &v[NM2A_COPY]) != NVMTL_COMPUTE_READBACK_WORDS)
        return false;
    memset(batch.program.cpu_base + sizeof(s->code), 0, NM2A_TAIL);
    memset(v[NM2A_COPY].cpu_base, 0x5a, NVMTL_COMPUTE_BUFFER_BYTES);
    memcpy(batch.push.cpu_base + record.push_words * sizeof(uint32_t), copy, sizeof(copy));
    return true;
}

#endif
