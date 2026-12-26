#ifndef NM3_IMAGE_DISPATCH_H
#define NM3_IMAGE_DISPATCH_H

#include "../managed.h"
#include <string.h>

static bool nm3_dispatch_matches(const struct nm3_memory *m)
{
    static const uint32_t init[] = {
        0x20012000, 0x0000c7c0,
        0x200220a8, 0, 0xfe000000,
        0x200221ec, 0, 0xff000000,
        0x800020a6, 0x80002509, 0x80002091, 0x90112087
    };
    _Static_assert(sizeof(init) == NVMTL_COMPUTE_INIT_WORDS * sizeof(uint32_t), "compute init length");
    _Static_assert(NM2A_WORDS == 82, "dispatch length");

    if (!m || m->job.base != NM3_BASE)
        return false;
    const struct nm2a_device *device = &m->job.device;
    const struct nvmtl_compute_bo_view *v = m->job.bo;
    struct nvmtl_compute_batch batch = {
        .space = {device->id.space, device->id.generation},
        .fifo_class = device->fifo, .bound_compute_class = device->compute, .base = NM3_BASE,
        .program = v[NM2A_PROGRAM], .cbuf1 = v[NM2A_CB1], .qmd = v[NM2A_QMD],
        .x = v[NM2A_X], .y = v[NM2A_Y], .timeline = v[NM2A_TIMELINE], .push = v[NM2A_PUSH]
    };
    batch.program.cpu_base = m->stage.cpu_base;
    batch.program.mapped_bytes = m->stage.mapped_bytes;

    uint32_t expected[NM2A_WORDS];
    memcpy(expected, init, sizeof(init));
    const size_t launch = NVMTL_COMPUTE_INIT_WORDS;
    const size_t flush = launch + GA102_LAUNCH_QMD_WORDS;
    const size_t release = flush + NVMTL_COMPUTE_SHADER_FLUSH_WORDS;
    expected[flush] = UINT32_C(0x80142087);
    if (ga102_push_launch_qmd(expected + launch, GA102_LAUNCH_QMD_WORDS, device->fifo,
                              device->compute, batch.qmd.allocation.gpu_va) != GA102_LAUNCH_QMD_WORDS ||
        ga102_push_release_sysmem64(expected + release, GA102_RELEASE_SYSMEM64_WORDS, device->fifo,
                                    batch.timeline.allocation.gpu_va, NM3_BASE + 1) != GA102_RELEASE_SYSMEM64_WORDS ||
        nvmtl_encode_compute_readback(expected + NVMTL_COMPUTE_BATCH_WORDS, NVMTL_COMPUTE_READBACK_WORDS,
                                      device->fifo, device->copy, &batch, &v[NM2A_COPY]) != NVMTL_COMPUTE_READBACK_WORDS)
        return false;
    return memcmp(expected, batch.push.cpu_base, sizeof(expected)) == 0;
}

#endif
