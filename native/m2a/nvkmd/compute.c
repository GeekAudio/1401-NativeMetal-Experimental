#include "policy.h"
#include "../encode.h"
#include <CommonCrypto/CommonDigest.h>

_Static_assert(NM2A_WORDS == 82 && NM3_UPLOAD_WORDS == 13 &&
               NVMTL_COMPUTE_CODE_BYTES + NM2A_TAIL <= NM3_IMAGE_BYTES, "packet ABI");
enum { PAGE_BYTES = 4096, SLOTS = 0x8000, SPAN = NVMTL_COMPUTE_BUFFER_BYTES };
/* A failed generation is never made available to a new request. */
static bool consumed;
static struct nm3_owner *owner;
static struct nm3_memory live;

static bool same_id(const struct nm2a_id *a, const struct nm2a_id *b)
{
    return a->registry == b->registry && a->space == b->space &&
           a->channel == b->channel && a->generation == b->generation && a->chain == b->chain;
}

static bool overlap(uint64_t a, uint64_t n, uint64_t b, uint64_t m)
{
    return a <= b ? b - a < n : a - b < m;
}

static bool valid_memory(const struct nm3_memory *m)
{
    const struct nm2a_device *d = &m->job.device;
    const struct nm2a_id *id = &d->id;
    if (m->abi != NM3_ABI || m->bytes != sizeof(*m) || m->job.base != NM3_BASE || m->job.seed ||
        id->registry != nm3_policy.endpoint.accelerator || !id->space || !id->channel ||
        !id->generation || !id->chain || !m->tsg || !m->ctxshare || m->tsg == m->ctxshare ||
        m->tsg == id->channel || m->ctxshare == id->channel || d->pci != 0x2206 || d->sm != 86 ||
        d->fifo != 0xc56f || d->compute != 0xc7c0 || (d->copy != 0xc6b5 && d->copy != 0xc7b5) ||
        !m->queue_sem_id || !m->queue_sem_va || m->queue_sem_va % 8 ||
        m->queue_sem_va > (UINT64_C(1) << 40) - sizeof(uint64_t)) return false;
    const struct nvmtl_compute_bo_view *v[NM2A_COUNT + 2];
    for (unsigned i = 0; i < NM2A_COUNT; i++) v[i] = &m->job.bo[i];
    v[NM2A_COUNT] = &m->stage;
    v[NM2A_COUNT + 1] = &m->upload;
    for (unsigned i = 0; i < NM2A_COUNT + 2; i++) {
        const struct nvmtl_buffer_allocation *a = &v[i]->allocation;
        bool narrow = i == NM2A_QMD || i == NM2A_PUSH || i == NM2A_TIMELINE || i == NM2A_COUNT + 1;
        uint64_t limit = UINT64_C(1) << (narrow ? 40 : 49);
        if (!v[i]->bo_id || v[i]->bo_id == m->queue_sem_id || v[i]->offset ||
            a->space.id != id->space || a->space.generation != id->generation ||
            !a->gpu_va || a->gpu_va % PAGE_BYTES || a->bytes < PAGE_BYTES ||
            a->gpu_va >= limit || a->bytes > limit - a->gpu_va ||
            overlap(a->gpu_va, a->bytes, m->queue_sem_va, 8)) return false;
        if (i == NM2A_PROGRAM) {
            if (v[i]->cpu_base || v[i]->mapped_bytes) return false;
        } else if (!v[i]->cpu_base || (uintptr_t)v[i]->cpu_base % 8 ||
                   v[i]->mapped_bytes < PAGE_BYTES || v[i]->mapped_bytes > a->bytes ||
                   (uintptr_t)v[i]->cpu_base > UINTPTR_MAX - v[i]->mapped_bytes) return false;
        for (unsigned k = 0; k < i; k++) {
            const struct nvmtl_buffer_allocation *b = &v[k]->allocation;
            if (v[i]->bo_id == v[k]->bo_id || overlap(a->gpu_va, a->bytes, b->gpu_va, b->bytes) ||
                (i != NM2A_PROGRAM && k != NM2A_PROGRAM &&
                 overlap((uintptr_t)v[i]->cpu_base, v[i]->mapped_bytes,
                         (uintptr_t)v[k]->cpu_base, v[k]->mapped_bytes))) return false;
        }
    }
    return true;
}

static bool point_ok(const struct nm3_memory *m, const struct nm3_point *p,
                     unsigned phase, uint32_t put)
{
    return same_id(&p->id, &m->job.device.id) && p->phase == phase &&
           p->queue_sem_id == m->queue_sem_id && p->queue_sem_va == m->queue_sem_va &&
           p->target == phase && p->completed == p->target && !p->notifier && p->visible &&
           p->slots == 2 && p->put_before == put && p->put_after == (put + 2) % SLOTS &&
           p->put_touched && p->doorbell && p->readback == p->put_after && p->get == p->put_after;
}

static uint64_t timeline(const struct nm3_memory *m)
{
    return __atomic_load_n((const uint64_t *)(const void *)m->job.bo[NM2A_TIMELINE].cpu_base,
                           __ATOMIC_ACQUIRE);
}

/* Digest of the independently checked M1 result, including both guards. */
static bool valid_copy(const struct nm3_memory *m, const uint8_t *x, uint8_t result[SPAN])
{
    static const uint8_t golden[CC_SHA256_DIGEST_LENGTH] = {
        0xd2,0x42,0x9a,0x3d,0xa9,0xb1,0x60,0xae,0x60,0x04,0x1f,0xf9,0x62,0xa5,0x6a,0xa9,
        0xa7,0x48,0x05,0xde,0x76,0xd6,0xda,0xcc,0xb7,0xec,0xb8,0x17,0xd9,0x78,0xa2,0xa8
    };
    const struct nvmtl_compute_bo_view *v = m->job.bo;
    uint8_t digest[sizeof(golden)];
    if (timeline(m) != NM3_BASE + 2) return false;
    memcpy(result, v[NM2A_COPY].cpu_base, SPAN);
    return !memcmp(x, v[NM2A_X].cpu_base, SPAN) && !memcmp(result, v[NM2A_Y].cpu_base, SPAN) &&
           CC_SHA256(result, SPAN, digest) && !memcmp(digest, golden, sizeof(golden)) &&
           timeline(m) == NM3_BASE + 2;
}

static bool close_clean(const struct nm3_memory *m)
{
    struct nm3_end end = {0};
    struct nm2a_id id = m->job.device.id;
    return nm3_freeze_and_close(&owner, m, &end) && !owner &&
           same_id(&end.id, &id) && end.idle && end.disabled && end.released && end.closed;
}

int nm3_compute(const struct nm2a_rm_endpoint *ep, const struct nm2a_rm_evidence *e,
                const uint8_t x[SPAN], uint8_t out[SPAN])
{
    if (nm3_policy.abi != NM3_ABI || !nm3_policy.allow_device) return NM3_BLOCKED;
    struct nm2a_shader s;
    if (!ep || !x || !out || overlap((uintptr_t)x, SPAN, (uintptr_t)out, SPAN) ||
        ep->accelerator != nm3_policy.endpoint.accelerator || ep->parent != nm3_policy.endpoint.parent ||
        ep->vendor != 0x10de || ep->device != 0x2206 ||
        !nm2a_rm_import(e, 0, x, SPAN, &s)) return 16;
    if (__atomic_exchange_n(&consumed, true, __ATOMIC_ACQ_REL)) return 17;
    if (!nm3_open(&owner, ep, &live) || !owner || !valid_memory(&live)) return 18;

    /* Encode against the resident address. Only the temporary encoder view writes staging. */
    struct nm3_memory fixed;
    memcpy(&fixed, &live, sizeof(fixed));
    struct nm2a_job image = fixed.job;
    image.bo[NM2A_PROGRAM].cpu_base = fixed.stage.cpu_base;
    image.bo[NM2A_PROGRAM].mapped_bytes = fixed.stage.mapped_bytes;
    memset(fixed.stage.cpu_base, 0, NM3_IMAGE_BYTES);
    if (!nm2a_encode(&image, &s, x + NVMTL_COMPUTE_GUARD_BYTES) ||
        !nm3_prepare_image(&live, &s) || timeline(&fixed) != NM3_BASE ||
        memcmp(&fixed, &live, sizeof(live))) {
        if (!memcmp(&fixed, &live, sizeof(live)) && close_clean(&live)) return 19;
        return 23;
    }
    uint8_t dispatch[NM2A_WORDS * 4], qmd[GA102_COMPUTE_QMD_BYTES], table[NVMTL_COMPUTE_CB1_BYTES];
    const struct nvmtl_compute_bo_view *b = fixed.job.bo;
    memcpy(dispatch, b[NM2A_PUSH].cpu_base, sizeof(dispatch));
    memcpy(qmd, b[NM2A_QMD].cpu_base, sizeof(qmd));
    memcpy(table, b[NM2A_CB1].cpu_base, sizeof(table));

    struct nm3_point upload = {0}, dispatch_end = {0};
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (!nm3_exec_sync(owner, &live, NM3_UPLOAD, &upload) ||
        memcmp(&fixed, &live, sizeof(live)) || !point_ok(&fixed, &upload, NM3_UPLOAD, 0) ||
        timeline(&fixed) != NM3_BASE || memcmp(dispatch, b[NM2A_PUSH].cpu_base, sizeof(dispatch)) ||
        memcmp(qmd, b[NM2A_QMD].cpu_base, sizeof(qmd)) ||
        memcmp(table, b[NM2A_CB1].cpu_base, sizeof(table)) ||
        memcmp(fixed.stage.cpu_base, s.code, sizeof(s.code)) ||
        memcmp(b[NM2A_X].cpu_base, x, SPAN)) return 20;
    if (!nm3_exec_sync(owner, &live, NM3_DISPATCH, &dispatch_end) ||
        memcmp(&fixed, &live, sizeof(live)) ||
        !point_ok(&fixed, &dispatch_end, NM3_DISPATCH, upload.put_after)) return 21;
    uint8_t result[SPAN];
    if (!valid_copy(&fixed, x, result) || memcmp(table, b[NM2A_CB1].cpu_base, sizeof(table)))
        return 22;
    if (!close_clean(&live)) return 23;
    memcpy(out, result, SPAN);
    return 0;
}
