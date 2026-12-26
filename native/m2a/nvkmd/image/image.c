#include "../managed.h"
#include "../../../commands/ga102_methods.h"
#include "class/cla06fsubch.h"
#include "class/clc6b5.h"
#include "class/clc7b5.h"
#include "class/clc7c0.h"
#include <CommonCrypto/CommonDigest.h>
#include <string.h>
#include "dispatch.h"

#if !defined(__x86_64__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "managed compute requires little-endian x86_64"
#endif

enum { STAGE = NM2A_COUNT, UPLOAD, VIEW_COUNT };

_Static_assert(NVMTL_COMPUTE_CODE_BYTES == 240 && NM3_IMAGE_BYTES == 2304 &&
               NM3_UPLOAD_WORDS == 13 && NM2A_RM_PAGE >= NM3_IMAGE_BYTES, "mode 2 layout");

static bool overlap(uint64_t left, uint64_t left_bytes, uint64_t right, uint64_t right_bytes)
{
    return left <= right ? right - left < left_bytes : left - right < right_bytes;
}

static bool valid_owner(const struct nm3_memory *m)
{
    const struct nm2a_device *d = &m->job.device;
    return m->abi == NM3_ABI && m->bytes == sizeof(*m) &&
           m->job.base == NM3_BASE && m->job.seed == 0 &&
           d->id.registry && d->id.space && d->id.channel && d->id.generation && d->id.chain &&
           m->tsg && m->ctxshare && m->tsg != m->ctxshare &&
           m->tsg != d->id.channel && m->ctxshare != d->id.channel &&
           m->queue_sem_id && m->queue_sem_va && m->queue_sem_va % sizeof(uint64_t) == 0 &&
           m->queue_sem_va <= (UINT64_C(1) << 40) - sizeof(uint64_t) &&
           d->pci == 0x2206 && d->sm == 86 && d->fifo == AMPERE_CHANNEL_GPFIFO_A &&
           d->compute == AMPERE_COMPUTE_B &&
           (d->copy == AMPERE_DMA_COPY_A || d->copy == AMPERE_DMA_COPY_B);
}

static bool valid_views(const struct nm3_memory *m, const struct nm2a_shader *s)
{
    const struct nvmtl_compute_bo_view *views[VIEW_COUNT];
    for (size_t i = 0; i < NM2A_COUNT; ++i)
        views[i] = &m->job.bo[i];
    views[STAGE] = &m->stage;
    views[UPLOAD] = &m->upload;
    const struct nm2a_id *id = &m->job.device.id;

    for (size_t i = 0; i < VIEW_COUNT; ++i) {
        const struct nvmtl_compute_bo_view *v = views[i];
        const struct nvmtl_buffer_allocation *a = &v->allocation;
        bool narrow = i == NM2A_QMD || i == NM2A_PUSH || i == NM2A_TIMELINE || i == UPLOAD;
        uint64_t limit = UINT64_C(1) << (narrow ? 40 : 49);
        if (!v->bo_id || v->bo_id == m->queue_sem_id || v->offset ||
            a->space.id != id->space || a->space.generation != id->generation ||
            !a->gpu_va || a->gpu_va % NM2A_RM_PAGE || a->bytes < NM2A_RM_PAGE ||
            a->gpu_va >= limit || a->bytes > limit - a->gpu_va ||
            overlap(a->gpu_va, a->bytes, m->queue_sem_va, sizeof(uint64_t)))
            return false;

        uintptr_t cpu = (uintptr_t)v->cpu_base;
        if (i == NM2A_PROGRAM) {
            if (cpu || v->mapped_bytes)
                return false;
        } else if (!cpu || cpu % _Alignof(uint64_t) || v->mapped_bytes < NM2A_RM_PAGE ||
                   v->mapped_bytes > a->bytes || v->mapped_bytes - 1 > UINTPTR_MAX - cpu ||
                   overlap(cpu, v->mapped_bytes, (uintptr_t)m, sizeof(*m)) ||
                   overlap(cpu, v->mapped_bytes, (uintptr_t)s, sizeof(*s)) ||
                   overlap(cpu, v->mapped_bytes, (uintptr_t)s->info.nak_layout,
                           sizeof("r13-nak_shader_info"))) {
            return false;
        }
        for (size_t j = 0; j < i; ++j) {
            const struct nvmtl_compute_bo_view *w = views[j];
            if (v->bo_id == w->bo_id ||
                overlap(a->gpu_va, a->bytes, w->allocation.gpu_va, w->allocation.bytes) ||
                (cpu && w->cpu_base && overlap(cpu, v->mapped_bytes, (uintptr_t)w->cpu_base,
                                               w->mapped_bytes)))
                return false;
        }
    }
    return true;
}

static bool staged_shader_matches(const struct nm3_memory *m, const struct nm2a_shader *s)
{
    static const char entry[sizeof(s->entry)] = "c_main";
    static const uint8_t code_sha[CC_SHA256_DIGEST_LENGTH] = {
        0xd0, 0xa8, 0xce, 0x34, 0x8f, 0x7b, 0xef, 0x4a, 0xe4, 0x87, 0xe9, 0xa5,
        0x92, 0xa6, 0xd0, 0x1b, 0x22, 0xd3, 0xf4, 0xa7, 0xd8, 0xed, 0x1e, 0xf3,
        0xaa, 0xc2, 0x1a, 0x00, 0x05, 0x40, 0xef, 0xd0
    };
    static const uint8_t zero_tail[NM3_IMAGE_BYTES - NVMTL_COMPUTE_CODE_BYTES];
    const uint8_t *image = m->stage.cpu_base;
    const struct ga102_compute_metadata *info = &s->info;
    uint8_t digest[CC_SHA256_DIGEST_LENGTH];
    return s->abi == NM2A_ABI && s->bytes == sizeof(*s) && !memcmp(s->entry, entry, sizeof(entry)) &&
           info->registers == 24 && info->barriers == 0 && info->max_warps_per_sm == 48 &&
           info->num_instrs == 15 && info->code_bytes == sizeof(s->code) &&
           !memcmp(s->code_sha256, code_sha, sizeof(code_sha)) &&
           CC_SHA256(image, sizeof(s->code), digest) && !memcmp(digest, code_sha, sizeof(digest)) &&
           !memcmp(image, s->code, sizeof(s->code)) &&
           !memcmp(image + sizeof(s->code), zero_tail, sizeof(zero_tail));
}

static bool seed_zero_matches(const uint8_t *x)
{
    for (size_t i = 0; i < NVMTL_COMPUTE_GUARD_BYTES; ++i)
        if (x[i] != 0xa5 || x[NVMTL_COMPUTE_GUARD_BYTES + NVMTL_COMPUTE_DATA_BYTES + i] != 0xa5)
            return false;
    for (size_t i = 0; i < NVMTL_COMPUTE_DATA_BYTES / sizeof(uint32_t); ++i) {
        uint32_t word;
        memcpy(&word, x + NVMTL_COMPUTE_GUARD_BYTES + i * sizeof(word), sizeof(word));
        if (word != i)
            return false;
    }
    return true;
}

static bool launch_layout_matches(const struct nm2a_job *j, const struct ga102_compute_metadata *info)
{
    const struct nvmtl_compute_bo_view *v = j->bo;
    const uint64_t cb1[NVMTL_COMPUTE_CB1_BYTES / sizeof(uint64_t)] = {
        v[NM2A_X].allocation.gpu_va + NVMTL_COMPUTE_GUARD_BYTES,
        v[NM2A_Y].allocation.gpu_va + NVMTL_COMPUTE_GUARD_BYTES
    };
    const uint32_t grid[] = {2, 1, 1};
    uint32_t qmd[GA102_COMPUTE_QMD_BYTES / sizeof(uint32_t)];
    return !memcmp(cb1, v[NM2A_CB1].cpu_base, sizeof(cb1)) &&
           ga102_build_compute_qmd(info, grid, v[NM2A_PROGRAM].allocation.gpu_va,
                                   v[NM2A_CB1].allocation.gpu_va, sizeof(cb1), qmd,
                                   sizeof(qmd)) == sizeof(qmd) &&
           !memcmp(qmd, v[NM2A_QMD].cpu_base, sizeof(qmd));
}

bool nm3_prepare_image(const struct nm3_memory *m, const struct nm2a_shader *s)
{
    if (!m || !s || (uintptr_t)m % _Alignof(struct nm3_memory) ||
        (uintptr_t)s % _Alignof(struct nm2a_shader) || !s->info.nak_layout ||
        !valid_owner(m) || !valid_views(m, s) || !staged_shader_matches(m, s) ||
        !seed_zero_matches(m->job.bo[NM2A_X].cpu_base) ||
        !launch_layout_matches(&m->job, &s->info) || !nm3_dispatch_matches(m))
        return false;

    const uint32_t subchannel = NVA06F_SUBCHANNEL_COPY_ENGINE;
    const uint64_t src = m->stage.allocation.gpu_va;
    const uint64_t dst = m->job.bo[NM2A_PROGRAM].allocation.gpu_va;
    const uint32_t launch =
        DRF_DEF(C7B5, _LAUNCH_DMA, _DATA_TRANSFER_TYPE, _NON_PIPELINED) |
        DRF_DEF(C7B5, _LAUNCH_DMA, _FLUSH_ENABLE, _TRUE) |
        DRF_DEF(C7B5, _LAUNCH_DMA, _FLUSH_TYPE, _SYS) |
        DRF_DEF(C7B5, _LAUNCH_DMA, _SRC_MEMORY_LAYOUT, _PITCH) |
        DRF_DEF(C7B5, _LAUNCH_DMA, _DST_MEMORY_LAYOUT, _PITCH) |
        DRF_DEF(C7B5, _LAUNCH_DMA, _MULTI_LINE_ENABLE, _FALSE);
    const uint32_t upload[] = {
        ga102_inc_method(subchannel, NVC56F_SET_OBJECT, 1), m->job.device.copy,
        ga102_inc_method(subchannel, NVC7B5_OFFSET_IN_UPPER, 8),
        (uint32_t)(src >> 32), (uint32_t)src, (uint32_t)(dst >> 32), (uint32_t)dst,
        NM3_IMAGE_BYTES, NM3_IMAGE_BYTES, NM3_IMAGE_BYTES, 1,
        ga102_inc_method(subchannel, NVC7B5_LAUNCH_DMA, 1), launch
    };
    _Static_assert(sizeof(upload) == NM3_UPLOAD_WORDS * sizeof(uint32_t), "upload packet");
    memcpy(m->upload.cpu_base, upload, sizeof(upload));
    return true;
}
