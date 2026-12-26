#include "queue.h"
#include "../resources/resources.h"
#include "../transport/transport.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "nvos.h"
#include "nvmisc.h"
#include "class/cl0002.h"
#include "class/cl9067.h"
#include "class/cla06c.h"
#include "class/cla16f.h"
#include "class/clc361.h"
#include "class/clc56f.h"
#include "class/clc6b5.h"
#include "class/clc7b5.h"
#include "class/clc7c0.h"
#include "class/clc797.h"
#include "class/cl902d.h"
#include "class/cla140.h"
#include "class/cl2080_notification.h"
#include "alloc/alloc_channel.h"
#include "ctrl/ctrla06f/ctrla06fgpfifo.h"
#include "ctrl/ctrlc36f.h"
#include "nv_push.h"
#include "nv_push_clc36f.h"
#include "nv_push_clc86f.h"

#define SUBC_NVC36F 0

_Static_assert(NM3_UPLOAD_WORDS == 13 && NM2A_WORDS == 82, "frozen application entries");

_Static_assert(offsetof(KeplerBControlGPFifo, GPGet) == 0x88, "USERD GET");
_Static_assert(offsetof(KeplerBControlGPFifo, GPPut) == 0x8c, "USERD PUT");
_Static_assert(NVC56F_WFI == NVC86F_WFI && NVC56F_MEM_OP_A == NVC86F_MEM_OP_A &&
               NVC56F_MEM_OP_C == NVC86F_MEM_OP_C && NVC56F_MEM_OP_D == NVC86F_MEM_OP_D &&
               NVC56F_MEM_OP_D_OPERATION_MEMBAR == NVC86F_MEM_OP_D_OPERATION_MEMBAR &&
               NVC56F_MEM_OP_D_OPERATION_L2_SYSMEM_INVALIDATE ==
               NVC86F_MEM_OP_D_OPERATION_L2_SYSMEM_INVALIDATE, "GA102 host MEM_OP");
_Static_assert(NVC36F_SEM_ADDR_LO == NVC56F_SEM_ADDR_LO && NVC36F_SEM_EXECUTE == NVC56F_SEM_EXECUTE &&
               NVC36F_SEM_EXECUTE_PAYLOAD_SIZE_64BIT == NVC56F_SEM_EXECUTE_PAYLOAD_SIZE_64BIT &&
               NVC36F_SEM_EXECUTE_RELEASE_WFI_EN == NVC56F_SEM_EXECUTE_RELEASE_WFI_EN, "GA102 semaphore");
_Static_assert(DRF_SHIFT(NVC56F_GP_ENTRY1_GET_HI) == 0 && DRF_MASK(NVC56F_GP_ENTRY1_GET_HI) == 0xff &&
               DRF_SHIFT(NVC56F_GP_ENTRY1_LENGTH) == 10 && DRF_MASK(NVC56F_GP_ENTRY1_LENGTH) == 0x1fffff &&
               NVC56F_GP_ENTRY1_SYNC_PROCEED == 0 &&
               DRF_SHIFT(NVA16F_GP_ENTRY1_LENGTH) == DRF_SHIFT(NVC56F_GP_ENTRY1_LENGTH), "GA102 ring entry");

enum resource_id { DMA, TSG, SHARE, CHANNEL, COPY, TWOD, THREED, M2MF, COMPUTE, OBJECTS };
enum queue_state { HELD, AVAILABLE, FROZEN };

struct nm3q_queue {
    struct nm3_transport *t;
    struct nm3r_device *resources;
    const struct nm3r_profile *profile;
    const struct nm3r_bo *notifier, *userd, *fifo, *tail, *sem, *timeline;
    NvHandle object[OBJECTS], parent[OBJECTS];
    uint32_t token, gpPut;
    uint64_t generation, wSeq;
    struct nv_push push;
    uint32_t *segStart;
    enum queue_state state;
    struct nm3_memory submitted;
};

struct nm3q_segment {
    uint64_t addr;
    uint32_t size_B;
    bool no_prefetch;
};

#include "m1_packets.inc"

static bool usable(const struct nm3r_bo *bo, size_t bytes, unsigned va_bits)
{
    uint64_t limit = UINT64_C(1) << va_bits;
    return bo && bo->phys && bo->virt && bo->phys != bo->virt && bo->cpu &&
           !((uintptr_t)bo->cpu % 4096) && bo->cpu_span >= bytes && bo->span >= bytes &&
           bo->va && !(bo->va % 4096) && bo->va < limit && bo->span <= limit - bo->va;
}

static bool same_identity(const struct nm3q_queue *q)
{
    return nm3r_profile(q->resources) == q->profile && q->profile->generation == q->generation &&
           q->profile->t == q->t && q->object[CHANNEL] == q->submitted.job.device.id.channel;
}

static bool owned_view(const struct nm3q_queue *q, const struct nvmtl_compute_bo_view *v, unsigned role)
{
    const struct nm3r_bo *b = nm3r_bo(q->resources, role);
    return b && v->bo_id == b->phys && v->allocation.space.id == q->profile->hVaSpace &&
           v->allocation.space.generation == q->generation && !v->offset && v->allocation.gpu_va == b->va &&
           v->allocation.bytes == b->span && v->cpu_base == b->cpu && v->mapped_bytes == b->cpu_span;
}

static bool same_memory(const struct nm3q_queue *q, const struct nm3_memory *m)
{
    const struct nm3_memory *s = &q->submitted;
    if (!m || !same_identity(q) || m->abi != s->abi || m->bytes != s->bytes ||
        m->tsg != s->tsg || m->ctxshare != s->ctxshare || m->queue_sem_id != s->queue_sem_id ||
        m->queue_sem_va != s->queue_sem_va || m->job.base != s->job.base || m->job.seed != s->job.seed ||
        m->job.device.id.registry != s->job.device.id.registry || m->job.device.id.space != s->job.device.id.space ||
        m->job.device.id.channel != s->job.device.id.channel || m->job.device.id.chain != s->job.device.id.chain ||
        m->job.device.id.generation != q->generation || m->job.device.pci != s->job.device.pci ||
        m->job.device.sm != s->job.device.sm || m->job.device.fifo != s->job.device.fifo ||
        m->job.device.copy != s->job.device.copy || m->job.device.compute != s->job.device.compute ||
        !owned_view(q, &m->stage, NM3R_STAGE) || !owned_view(q, &m->upload, NM3R_UPLOAD)) return false;
    for (unsigned i = 0; i < NM2A_COUNT; ++i)
        if (!owned_view(q, &m->job.bo[i], i)) return false;
    return true;
}

static bool open_object(struct nm3q_queue *q, enum resource_id id, NvHandle parent,
                        NvU32 cls, void *params)
{
    if (!parent || q->object[id] || !nm3_transport_alloc(q->t, parent, &q->object[id], cls, params))
        return false;
    q->parent[id] = parent;
    return q->object[id] != 0;
}

static NvU32 read_put(const struct nm3q_queue *q)
{
    volatile KeplerBControlGPFifo *userd = q->userd->cpu;
    return userd->GPPut;
}

static NvU32 read_get(const struct nm3q_queue *q)
{
    volatile KeplerBControlGPFifo *userd = q->userd->cpu;
    return userd->GPGet;
}

static NvU32 read_error(const struct nm3q_queue *q)
{
    NvNotification *n = q->notifier->cpu;
    return __atomic_load_n(&n[NV_CHANNELGPFIFO_NOTIFICATION_TYPE_ERROR].status, __ATOMIC_ACQUIRE);
}

static NvU32 read_token(const struct nm3q_queue *q)
{
    NvNotification *n = q->notifier->cpu;
    return __atomic_load_n(&n[NV_CHANNELGPFIFO_NOTIFICATION_TYPE_WORK_SUBMIT_TOKEN].info32, __ATOMIC_ACQUIRE);
}

static uint64_t sequence(const struct nm3r_bo *b)
{
    return __atomic_load_n((const uint64_t *)b->cpu, __ATOMIC_ACQUIRE);
}

static bool healthy(const struct nm3q_queue *q)
{
    return same_identity(q) && read_error(q) == 0 && read_token(q) == q->token;
}

static bool before_put(const struct nm3q_queue *q, uint32_t previous)
{
    return healthy(q) && read_get(q) == previous && read_put(q) == previous &&
           sequence(q->sem) == previous / 2 && sequence(q->timeline) == NM3_BASE;
}

static bool init_ring(struct nm3q_queue *q)
{
    uint32_t *entries = q->fifo->cpu;
    NvNotification *n = q->notifier->cpu;
    memset(entries, 0, 0x40000);
    *(volatile uint64_t *)q->sem->cpu = 0;
    n[NV_CHANNELGPFIFO_NOTIFICATION_TYPE_WORK_SUBMIT_TOKEN].info32 = UINT32_MAX;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (read_get(q) || read_put(q) || sequence(q->sem) || read_error(q) || read_token(q) != UINT32_MAX)
        return false;
    for (size_t i = 0; i < 0x40000 / sizeof *entries; ++i)
        if (((volatile uint32_t *)entries)[i]) return false;
    return true;
}

static bool open_context(struct nm3q_queue *q)
{
    const struct nm3r_profile *profile = q->profile;
    const NvU32 engineType = NV2080_ENGINE_TYPE_GRAPHICS;
#include "m1_resources.inc"
    const NvU32 dma_flags = ctxDmaParams.flags;
    if (!open_object(q, DMA, profile->hDevice, NV01_CONTEXT_DMA, &ctxDmaParams) ||
        ctxDmaParams.hMemory != q->notifier->phys || ctxDmaParams.hSubDevice || ctxDmaParams.offset ||
        ctxDmaParams.limit != q->notifier->span - 1 || ctxDmaParams.flags != dma_flags ||
        !open_object(q, TSG, profile->hDevice, KEPLER_CHANNEL_GROUP_A, &tp) ||
        tp.hVASpace != profile->hVaSpace || tp.engineType != engineType ||
        !open_object(q, SHARE, q->object[TSG], FERMI_CONTEXT_SHARE_A, &cp) ||
        cp.hVASpace != profile->hVaSpace || cp.flags != NV_CTXSHARE_ALLOCATION_FLAGS_SUBCONTEXT_SYNC ||
        cp.subctxId)
        return false;
#include "m1_channel.inc"
    if (!open_object(q, CHANNEL, q->object[TSG], profile->fifo_class, &createChannelParams))
        return false;
    if (createChannelParams.hObjectError != q->object[DMA] ||
        createChannelParams.gpFifoOffset != q->fifo->va || createChannelParams.gpFifoEntries != 0x8000 ||
        createChannelParams.hContextShare != q->object[SHARE] || createChannelParams.hVASpace ||
        createChannelParams.hUserdMemory[0] != q->userd->phys || createChannelParams.userdOffset[0] ||
        createChannelParams.engineType != engineType ||
        createChannelParams.flags != DRF_DEF(OS04, _FLAGS, _PRIVILEGED_CHANNEL, _TRUE))
        return false;
    NvHandle channel = q->object[CHANNEL];
    if (!nm3_transport_ctrl(q->t, channel, NVA06F_CTRL_CMD_BIND, &bindParams, sizeof bindParams) ||
        bindParams.engineType != engineType ||
        !nm3_transport_ctrl(q->t, channel, NVA06F_CTRL_CMD_GPFIFO_SCHEDULE, &scheduleParams, sizeof scheduleParams) ||
        !scheduleParams.bEnable || scheduleParams.bSkipSubmit || scheduleParams.bSkipEnable ||
        !nm3_transport_ctrl(q->t, channel, NVC36F_CTRL_CMD_GPFIFO_SET_WORK_SUBMIT_TOKEN_NOTIF_INDEX,
                            &notifParams, sizeof notifParams) ||
        notifParams.index != NV_CHANNELGPFIFO_NOTIFICATION_TYPE_WORK_SUBMIT_TOKEN)
        return false;
    NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN_PARAMS token = {.workSubmitToken = UINT32_MAX};
    if (!nm3_transport_ctrl(q->t, channel, NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN,
                            &token, sizeof token) || token.workSubmitToken == UINT32_MAX ||
        read_token(q) != token.workSubmitToken) return false;
    q->token = token.workSubmitToken;
#include "m1_children.inc"
}

bool nm3q_open(struct nm3q_queue **out, struct nm3r_device *r, struct nm3_transport *t,
               uint64_t generation, struct nm3_memory *m)
{
    if (!out || *out || !r || !t || !m || !generation || !m->job.device.id.registry ||
        !m->job.device.id.chain || m->job.seed || m->job.base != NM3_BASE)
        return false;
    const struct nm3r_profile *profile = nm3r_profile(r);
    if (!profile || profile->t != t || profile->generation != generation || !profile->usermode ||
        profile->usermode_bytes < NVC361_NOTIFY_CHANNEL_PENDING + sizeof(NvU32) ||
        !profile->hClient || !profile->hDevice || !profile->hSubdevice || !profile->hVaSpace ||
        profile->fifo_class != AMPERE_CHANNEL_GPFIFO_A || profile->compute_class != AMPERE_COMPUTE_B ||
        (profile->copy_class != AMPERE_DMA_COPY_A && profile->copy_class != AMPERE_DMA_COPY_B))
        return false;
    struct nm3q_queue *q = calloc(1, sizeof *q);
    if (!q) return false;
    *out = q;
    q->resources = r;
    q->profile = profile;
    q->generation = generation;
    q->t = t;
    q->notifier = nm3r_bo(r, NM3R_NOTIFIER);
    q->userd = nm3r_bo(r, NM3R_USERD);
    q->fifo = nm3r_bo(r, NM3R_FIFO);
    q->tail = nm3r_bo(r, NM3R_TAIL);
    q->sem = nm3r_bo(r, NM3R_SEM);
    q->timeline = nm3r_bo(r, NM2A_TIMELINE);
    if (!usable(q->notifier, 0x1000, 49) || !usable(q->userd, 0x80000, 49) ||
        !usable(q->fifo, 0x40000, 49) || !usable(q->tail, 0x10000, 40) ||
        !usable(q->sem, 0x1000, 40) || !usable(q->timeline, 0x1000, 40) ||
        q->notifier->local || q->fifo->local || q->tail->local || q->sem->local || q->timeline->local ||
        q->sem->phys == q->timeline->phys || q->sem->va == q->timeline->va ||
        q->sem->cpu == q->timeline->cpu || !init_ring(q) || !open_context(q))
        return false;
    m->job.device.id.space = profile->hVaSpace;
    m->job.device.id.generation = generation;
    m->job.device.id.channel = q->object[CHANNEL];
    m->job.device.pci = 0x2206;
    m->job.device.sm = 86;
    m->job.device.fifo = profile->fifo_class;
    m->job.device.compute = profile->compute_class;
    m->job.device.copy = profile->copy_class;
    m->tsg = q->object[TSG];
    m->ctxshare = q->object[SHARE];
    m->queue_sem_id = q->sem->phys;
    m->queue_sem_va = q->sem->va;
    if (!nm3r_job(q->resources, m))
        return false;
    q->submitted = *m;
    if (!healthy(q) || read_get(q) || read_put(q) || sequence(q->sem))
        return false;
    q->state = AVAILABLE;
    return true;
}

static bool entry_matches(const struct nm3q_queue *ctx, uint32_t slot, const struct nm3q_segment *seg)
{
    volatile uint32_t *words = (volatile uint32_t *)ctx->fifo->cpu + 2 * slot;
    return words[0] == (uint32_t)seg->addr &&
           words[1] == ((uint32_t)(seg->addr >> 32) | ((seg->size_B / 4) << 10));
}

static bool publish(struct nm3q_queue *ctx, struct nm3_point *p, const struct nm3q_segment *app)
{
    uint32_t before = ctx->gpPut;
    volatile KeplerBControlGPFifo *userD = ctx->userd->cpu;
    ctx->segStart = (uint32_t *)ctx->tail->cpu + before / 2 * (0x10000 / 4 / 64);
    nv_push_init(&ctx->push, ctx->segStart, 0x10000 / 4 / 64, BITFIELD_BIT(SUBC_NV9097));
    write_gp_fifo_entry(ctx, app);
#include "m1_publish.inc"
    p->doorbell = true;
    return true;
}

static bool completed(struct nm3q_queue *q, struct nm3_point *p)
{
    const uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    uint32_t last_get = p->put_before;
    uint64_t last_completed = p->target - 1;
    for (;;) {
        p->completed = sequence(q->sem);
        p->get = read_get(q);
        p->notifier = read_error(q);
        if (p->completed < last_completed || p->completed > p->target ||
            p->get < last_get || p->get > p->put_after || p->notifier ||
            read_put(q) != p->put_after || !healthy(q) ||
            clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start >= UINT64_C(5000000000))
            return false;
        if (p->completed == p->target && p->get == p->put_after) {
            uint64_t value = p->phase == NM3_UPLOAD ? NM3_BASE : NM3_BASE + 2;
            p->visible = sequence(q->timeline) == value && healthy(q);
            return p->visible;
        }
        last_get = p->get;
        last_completed = p->completed;
        const struct timespec delay = {.tv_nsec = 50000};
        nanosleep(&delay, NULL);
    }
}

bool nm3q_exec(struct nm3q_queue *q, const struct nm3_memory *m, unsigned phase, struct nm3_point *p)
{
    if (!q || q->state != AVAILABLE) return false;
    q->state = HELD;
    if (!p || !same_memory(q, m) || phase != q->wSeq + 1 ||
        (phase != NM3_UPLOAD && phase != NM3_DISPATCH) || q->gpPut != q->wSeq * 2 ||
        !before_put(q, q->gpPut)) return false;
    const struct nm3r_bo *user = nm3r_bo(q->resources, phase == NM3_UPLOAD ? NM3R_UPLOAD : NM2A_PUSH);
    const struct nvmtl_compute_bo_view *v = phase == NM3_UPLOAD ? &m->upload : &m->job.bo[NM2A_PUSH];
    struct nm3q_segment app = {.addr = v->allocation.gpu_va,
        .size_B = 4 * (phase == NM3_UPLOAD ? NM3_UPLOAD_WORDS : NM2A_WORDS)};
    if (!usable(user, 0x1000, 40) || user->phys != v->bo_id || user->va != app.addr ||
        user->cpu != v->cpu_base || v->offset || v->mapped_bytes < app.size_B)
        return false;
    *p = (struct nm3_point){.id = m->job.device.id, .queue_sem_id = q->sem->phys,
        .queue_sem_va = q->sem->va, .phase = phase, .target = phase, .put_before = read_put(q)};
    if (p->put_before != q->gpPut || !publish(q, p, &app) || !completed(q, p))
        return false;
    q->state = AVAILABLE;
    return true;
}

bool nm3q_freeze(struct nm3q_queue *q, struct nm3_end *end)
{
    if (!q || q->state != AVAILABLE) return false;
    q->state = HELD;
    if (!end || !healthy(q) || (q->wSeq != 0 && q->wSeq != 2) || sequence(q->sem) != q->wSeq ||
        q->gpPut != 2 * q->wSeq || read_get(q) != q->gpPut || read_put(q) != q->gpPut ||
        (q->wSeq && sequence(q->timeline) != NM3_BASE + 2))
        return false;
    *end = (struct nm3_end){.id = q->submitted.job.device.id};
    if (!nm3_transport_idle_disable(q->t, q->profile->hDevice, q->profile->hSubdevice,
                                    q->object[CHANNEL], q->generation, 100000,
                                    &end->idle, &end->disabled) || !end->idle || !end->disabled ||
        !same_identity(q) || read_error(q))
        return false;
    q->state = FROZEN;
    return true;
}

bool nm3q_release(struct nm3q_queue **owner)
{
    if (!owner || !*owner || (*owner)->state != FROZEN) return false;
    struct nm3q_queue *q = *owner;
    q->state = HELD;
    for (unsigned n = OBJECTS; n; --n) {
        unsigned i = n - 1;
        if (!q->object[i] || !nm3_transport_free(q->t, q->parent[i], q->object[i]))
            return false;
        q->object[i] = 0;
    }
    free(q);
    *owner = NULL;
    return true;
}
