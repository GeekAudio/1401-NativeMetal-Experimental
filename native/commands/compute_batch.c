#include "compute_batch.h"
#include "ga102_methods.h"

#include "class/cla06fsubch.h"
#include "class/clc6b5.h"
#include "class/clc7b5.h"
#include "class/clc7c0.h"
#include <CommonCrypto/CommonDigest.h>
#include <string.h>

enum region_index { PROGRAM, CB1, QMD, X, Y, TIMELINE, PUSH, REGION_COUNT };

struct region {
    uint64_t va;
    uint8_t *cpu;
    size_t bytes;
};

static bool overlaps(uint64_t left, size_t left_bytes, uint64_t right, size_t right_bytes)
{
    return left <= right ? right - left < left_bytes : left - right < right_bytes;
}

static bool host_range(const void *p, size_t n)
{
    return p && n && n - 1 <= UINTPTR_MAX - (uintptr_t)p;
}

static bool matches_sha(const uint8_t *bytes, size_t count, const char *hex, uint8_t digest[32])
{
    static const char digits[] = "0123456789abcdef";
    if (!host_range(bytes, count) || count > UINT32_MAX || !CC_SHA256(bytes, (CC_LONG)count, digest))
        return false;
    for (unsigned i = 0; i < CC_SHA256_DIGEST_LENGTH; ++i) {
        if (hex[2 * i] != digits[digest[i] >> 4] || hex[2 * i + 1] != digits[digest[i] & 15])
            return false;
    }
    return true;
}

static bool fixture_input(const struct nvmtl_compute_fixture *fixture, uint8_t *x, uint8_t *code,
                          uint8_t code_digest[32])
{
    static const char meta_sha[] = "3d19d196f1a77f1bc3918f99fb29603a7af8cb42d0a83b136aafd8ea4f74b539";
    static const char code_sha[] = "d0a8ce348f7bef4ae487e9a592a6d01b22d3f4a7d8ed1ef3aac21a000540efd0";
    static const char first_x[] = "fea7b32778ecbdd7adee1941e98c89cf96bbc762f5f1beb0be24e36a456fbbc5";
    static const char second_x[] = "3ecf0cf01992d16379eafdc55b64f0a129ded76e7dfff6bad6d62cdf4309508b";
    const struct ga102_compute_metadata *m = fixture->metadata;
    uint8_t digest[32];
    if (!m || m->registers != 24 || m->barriers != 0 || m->max_warps_per_sm != 48 ||
        m->num_instrs != 15 || m->code_bytes != NVMTL_COMPUTE_CODE_BYTES ||
        fixture->code_bytes != NVMTL_COMPUTE_CODE_BYTES || fixture->meta_bytes != 2334 ||
        (fixture->x_bytes != NVMTL_COMPUTE_DATA_BYTES && fixture->x_bytes != NVMTL_COMPUTE_BUFFER_BYTES) ||
        (fixture->seed != 0 && fixture->seed != UINT32_C(0xfffffff0)) ||
        !host_range(fixture->x_input, fixture->x_bytes) || !host_range(fixture->code, fixture->code_bytes) ||
        !matches_sha(fixture->meta_json, fixture->meta_bytes, meta_sha, digest))
        return false;
    memcpy(code, fixture->code, NVMTL_COMPUTE_CODE_BYTES);
    if (!matches_sha(code, NVMTL_COMPUTE_CODE_BYTES, code_sha, code_digest))
        return false;
    const uint8_t *payload = fixture->x_input;
    if (fixture->x_bytes == NVMTL_COMPUTE_BUFFER_BYTES) {
        for (size_t i = 0; i < NVMTL_COMPUTE_GUARD_BYTES; ++i) {
            if (payload[i] != 0xa5 || payload[NVMTL_COMPUTE_GUARD_BYTES + NVMTL_COMPUTE_DATA_BYTES + i] != 0xa5)
                return false;
        }
        payload += NVMTL_COMPUTE_GUARD_BYTES;
    }
    memset(x, 0xa5, NVMTL_COMPUTE_BUFFER_BYTES);
    memcpy(x + NVMTL_COMPUTE_GUARD_BYTES, payload, NVMTL_COMPUTE_DATA_BYTES);
    return matches_sha(x + NVMTL_COMPUTE_GUARD_BYTES, NVMTL_COMPUTE_DATA_BYTES,
                       fixture->seed == 0 ? first_x : second_x, digest);
}

static bool resolve_view(const struct nvmtl_compute_bo_view *v, struct nvmtl_address_space space,
                         size_t bytes, size_t alignment, uint64_t limit, struct region *out)
{
    const struct nvmtl_buffer_allocation *a = &v->allocation;
    if (!v->bo_id || a->space.id != space.id || a->space.generation != space.generation ||
        !a->gpu_va || !a->bytes || a->bytes - 1 > UINT64_MAX - a->gpu_va ||
        !host_range(v->cpu_base, v->mapped_bytes) ||
        v->offset > a->bytes || bytes > a->bytes - v->offset ||
        v->offset > v->mapped_bytes || bytes > v->mapped_bytes - v->offset)
        return false;
    uint64_t va = a->gpu_va + v->offset;
    if (va % alignment || va >= limit || bytes > limit - va)
        return false;
    *out = (struct region){va, v->cpu_base + v->offset, bytes};
    return true;
}

static bool resolve_regions(const struct nvmtl_compute_batch *batch,
                            const struct nvmtl_compute_bo_view *destination, struct region *regions)
{
    const struct nvmtl_compute_bo_view *views[] = {
        &batch->program, &batch->cbuf1, &batch->qmd, &batch->x, &batch->y, &batch->timeline, &batch->push,
        destination
    };
    const size_t sizes[] = {NVMTL_COMPUTE_CODE_BYTES, NVMTL_COMPUTE_CB1_BYTES, GA102_COMPUTE_QMD_BYTES,
                            NVMTL_COMPUTE_BUFFER_BYTES, NVMTL_COMPUTE_BUFFER_BYTES, sizeof(uint64_t),
                            NVMTL_COMPUTE_BATCH_WORDS * sizeof(uint32_t), NVMTL_COMPUTE_BUFFER_BYTES};
    const size_t alignment[] = {128, 64, 256, 4, 4, 8, 4, 4};
    if (!batch->space.id || !batch->space.generation || batch->timeline.offset)
        return false;
    for (size_t i = 0; i < REGION_COUNT + (size_t)(destination != NULL); ++i) {
        const struct nvmtl_compute_bo_view *v = views[i];
        const size_t size = sizes[i];
        struct region *r = &regions[i];
        uint64_t limit = (i == QMD || i == PUSH) ? UINT64_C(1) << 40 : UINT64_C(1) << 49;
        if (!resolve_view(v, batch->space, size, alignment[i], limit, r))
            return false;
        for (size_t j = 0; j < i; ++j) {
            if (i == REGION_COUNT &&
                (overlaps(v->allocation.gpu_va, v->allocation.bytes, views[j]->allocation.gpu_va,
                          views[j]->allocation.bytes) ||
                 overlaps((uintptr_t)v->cpu_base, v->mapped_bytes, (uintptr_t)views[j]->cpu_base,
                          views[j]->mapped_bytes)))
                return false;
            if (overlaps(r->va, size, regions[j].va, regions[j].bytes) ||
                overlaps((uintptr_t)r->cpu, size, (uintptr_t)regions[j].cpu, regions[j].bytes) ||
                (v->bo_id == views[j]->bo_id &&
                 (i == REGION_COUNT || overlaps(v->offset, size, views[j]->offset, regions[j].bytes))))
                return false;
        }
    }
    return (uintptr_t)regions[TIMELINE].cpu % _Alignof(uint64_t) == 0;
}

static void initialize_compute(uint32_t *words)
{
    const uint32_t sc = NVA06F_SUBCHANNEL_COMPUTE;
    words[0] = ga102_inc_method(sc, NVC7C0_SET_OBJECT, 1);
    words[1] = DRF_NUM(C7C0, _SET_OBJECT, _CLASS_ID, AMPERE_COMPUTE_B);
    words[2] = ga102_inc_method(sc, NVC7C0_SET_SHADER_SHARED_MEMORY_WINDOW_A, 2);
    words[3] = 0;
    words[4] = UINT32_C(0xfe000000);
    words[5] = ga102_inc_method(sc, NVC7C0_SET_SHADER_LOCAL_MEMORY_WINDOW_A, 2);
    words[6] = 0;
    words[7] = UINT32_C(0xff000000);
    words[8] = ga102_immediate_method(sc, NVC7C0_INVALIDATE_SKED_CACHES, 0);
    words[9] = ga102_immediate_method(sc, NVC7C0_INVALIDATE_SAMPLER_CACHE_NO_WFI,
                                     DRF_DEF(C7C0, _INVALIDATE_SAMPLER_CACHE_NO_WFI, _LINES, _ALL));
    words[10] = ga102_immediate_method(sc, NVC7C0_INVALIDATE_TEXTURE_HEADER_CACHE_NO_WFI,
                                      DRF_DEF(C7C0, _INVALIDATE_TEXTURE_HEADER_CACHE_NO_WFI, _LINES, _ALL));
    words[11] = ga102_immediate_method(sc, NVC7C0_INVALIDATE_SHADER_CACHES,
                                      DRF_DEF(C7C0, _INVALIDATE_SHADER_CACHES, _INSTRUCTION, _TRUE) |
                                      DRF_DEF(C7C0, _INVALIDATE_SHADER_CACHES, _DATA, _TRUE) |
                                      DRF_DEF(C7C0, _INVALIDATE_SHADER_CACHES, _CONSTANT, _TRUE));
}

static bool safe_outputs(const struct region *r, const struct nvmtl_compute_fixture *f,
                         const struct nvmtl_compute_batch *batch, struct nvmtl_compute_record *record)
{
    const void *inputs[] = {f, f->metadata, batch, f->meta_json, f->code};
    const size_t sizes[] = {sizeof(*f), sizeof(*f->metadata), sizeof(*batch), f->meta_bytes, f->code_bytes};
    if (!host_range(record, sizeof(*record)) ||
        overlaps((uintptr_t)record, sizeof(*record), (uintptr_t)f->x_input, f->x_bytes))
        return false;
    for (size_t j = 0; j < sizeof(inputs) / sizeof(inputs[0]); ++j) {
        if (overlaps((uintptr_t)record, sizeof(*record), (uintptr_t)inputs[j], sizes[j]))
            return false;
    }
    for (size_t i = 0; i < REGION_COUNT; ++i) {
        if (overlaps((uintptr_t)r[i].cpu, r[i].bytes, (uintptr_t)record, sizeof(*record)))
            return false;
        for (size_t j = 0; j < sizeof(inputs) / sizeof(inputs[0]); ++j) {
            if (overlaps((uintptr_t)r[i].cpu, r[i].bytes, (uintptr_t)inputs[j], sizes[j]))
                return false;
        }
        if (i != X && overlaps((uintptr_t)r[i].cpu, r[i].bytes, (uintptr_t)f->x_input, f->x_bytes))
            return false;
    }
    return true;
}

bool nvmtl_record_fixture_compute(const struct nvmtl_compute_fixture *fixture,
                                  const struct nvmtl_compute_batch *batch, struct nvmtl_compute_record *out)
{
    if (!fixture || !batch || !out || !batch->base || batch->base > UINT64_MAX - 3 ||
        batch->fifo_class != AMPERE_CHANNEL_GPFIFO_A || batch->bound_compute_class != AMPERE_COMPUTE_B)
        return false;
    struct region r[REGION_COUNT];
    struct nvmtl_compute_record record = {0};
    uint8_t x[NVMTL_COMPUTE_BUFFER_BYTES], code[NVMTL_COMPUTE_CODE_BYTES];
    if (!fixture_input(fixture, x, code, record.code_sha256) || !resolve_regions(batch, NULL, r) ||
        !safe_outputs(r, fixture, batch, out) ||
        __atomic_load_n((const uint64_t *)(const void *)r[TIMELINE].cpu, __ATOMIC_ACQUIRE) != batch->base)
        return false;

    const struct ga102_compute_metadata *m = fixture->metadata;
    uint8_t cb1[NVMTL_COMPUTE_CB1_BYTES] = {0};
    const struct nvmtl_cbuf_image image = {1, cb1, sizeof(cb1)};
    const struct nvmtl_buffer_allocation resources[NVMTL_FIXTURE_BUFFER_COUNT] = {
        [NVMTL_FIXTURE_X] = {batch->space, r[X].va, r[X].bytes},
        [NVMTL_FIXTURE_Y] = {batch->space, r[Y].va, r[Y].bytes}
    };
    const uint32_t grid[] = {2, 1, 1};
    uint32_t qmd[GA102_COMPUTE_QMD_BYTES / sizeof(uint32_t)];
    if (nvmtl_pack_fixture_bindings(NVMTL_NATIVE_COMPUTE, batch->space, resources, m->bindings, 2,
                                    &image, 1) != NVMTL_BINDINGS_OK ||
        ga102_build_compute_qmd(m, grid, r[PROGRAM].va, r[CB1].va, sizeof(cb1), qmd, sizeof(qmd)) != sizeof(qmd))
        return false;
    uint32_t push[NVMTL_COMPUTE_BATCH_WORDS];
    initialize_compute(push);
    const size_t launch = NVMTL_COMPUTE_INIT_WORDS;
    if (ga102_push_launch_qmd(push + launch, GA102_LAUNCH_QMD_WORDS, batch->fifo_class,
                              batch->bound_compute_class, r[QMD].va) != GA102_LAUNCH_QMD_WORDS)
        return false;
    const size_t flush = launch + GA102_LAUNCH_QMD_WORDS;
    push[flush] = ga102_immediate_method(NVA06F_SUBCHANNEL_COMPUTE, NVC7C0_INVALIDATE_SHADER_CACHES,
                                        DRF_DEF(C7C0, _INVALIDATE_SHADER_CACHES, _DATA, _TRUE) |
                                        DRF_DEF(C7C0, _INVALIDATE_SHADER_CACHES, _FLUSH_DATA, _TRUE));
    const size_t release = flush + NVMTL_COMPUTE_SHADER_FLUSH_WORDS;
    if (ga102_push_release_sysmem64(push + release, GA102_RELEASE_SYSMEM64_WORDS, batch->fifo_class,
                                    r[TIMELINE].va, batch->base + 1) != GA102_RELEASE_SYSMEM64_WORDS)
        return false;

    record.space = batch->space;
    record.program_va = r[PROGRAM].va;
    record.cbuf1_va = r[CB1].va;
    record.qmd_va = r[QMD].va;
    record.x_data_va = r[X].va + NVMTL_COMPUTE_GUARD_BYTES;
    record.y_data_va = r[Y].va + NVMTL_COMPUTE_GUARD_BYTES;
    record.push_va = r[PUSH].va;
    record.push_words = NVMTL_COMPUTE_BATCH_WORDS;
    record.launch_word_offset = launch;
    record.release_word_offset = release;
    record.release_va = r[TIMELINE].va;
    record.release_value = batch->base + 1;
    record.seed = fixture->seed;
    memcpy(r[PROGRAM].cpu, code, sizeof(code));
    memcpy(r[CB1].cpu, cb1, sizeof(cb1));
    memcpy(r[QMD].cpu, qmd, sizeof(qmd));
    memcpy(r[X].cpu, x, sizeof(x));
    memset(r[Y].cpu, 0xa5, r[Y].bytes);
    memset(r[Y].cpu + NVMTL_COMPUTE_GUARD_BYTES, 0xcd, NVMTL_COMPUTE_DATA_BYTES);
    memcpy(r[PUSH].cpu, push, sizeof(push));
    *out = record;
    return true;
}

size_t nvmtl_encode_compute_readback(uint32_t *words, size_t capacity_words, uint32_t fifo_class,
                                     uint32_t bound_copy_class, const struct nvmtl_compute_batch *compute,
                                     const struct nvmtl_compute_bo_view *y_copy)
{
    uint32_t packet[NVMTL_COMPUTE_READBACK_WORDS];
    struct region r[REGION_COUNT + 1];
    if (!compute || !y_copy || capacity_words < NVMTL_COMPUTE_READBACK_WORDS ||
        !host_range(words, sizeof(packet)) || (uintptr_t)words % _Alignof(uint32_t) ||
        fifo_class != AMPERE_CHANNEL_GPFIFO_A || fifo_class != compute->fifo_class ||
        compute->bound_compute_class != AMPERE_COMPUTE_B ||
        (bound_copy_class != AMPERE_DMA_COPY_A && bound_copy_class != AMPERE_DMA_COPY_B) ||
        !compute->base || compute->base > UINT64_MAX - 3 ||
        overlaps((uintptr_t)words, sizeof(packet), (uintptr_t)compute, sizeof(*compute)) ||
        overlaps((uintptr_t)words, sizeof(packet), (uintptr_t)y_copy, sizeof(*y_copy)) ||
        !resolve_regions(compute, y_copy, r))
        return 0;
    for (size_t i = 0; i < REGION_COUNT + 1; ++i) {
        if (overlaps((uintptr_t)words, sizeof(packet), (uintptr_t)r[i].cpu, r[i].bytes))
            return 0;
    }
    if (__atomic_load_n((const uint64_t *)(const void *)r[TIMELINE].cpu, __ATOMIC_ACQUIRE) != compute->base ||
        ga102_push_acquire64(packet, GA102_ACQUIRE64_WORDS, fifo_class,
                             r[TIMELINE].va, compute->base + 1) != GA102_ACQUIRE64_WORDS)
        return 0;
    const uint32_t sc = NVA06F_SUBCHANNEL_COPY_ENGINE;
    uint32_t *ce = packet + GA102_ACQUIRE64_WORDS;
    ce[0] = ga102_inc_method(sc, NVC56F_SET_OBJECT, 1);
    ce[1] = bound_copy_class;
    ce[2] = ga102_inc_method(sc, NVC7B5_OFFSET_IN_UPPER, 8);
    ce[3] = (uint32_t)(r[Y].va >> 32);
    ce[4] = (uint32_t)r[Y].va;
    ce[5] = (uint32_t)(r[REGION_COUNT].va >> 32);
    ce[6] = (uint32_t)r[REGION_COUNT].va;
    ce[7] = NVMTL_COMPUTE_BUFFER_BYTES;
    ce[8] = NVMTL_COMPUTE_BUFFER_BYTES;
    ce[9] = NVMTL_COMPUTE_BUFFER_BYTES;
    ce[10] = 1;
    const uint32_t launch = DRF_DEF(C7B5, _LAUNCH_DMA, _DATA_TRANSFER_TYPE, _NON_PIPELINED) |
                            DRF_DEF(C7B5, _LAUNCH_DMA, _FLUSH_ENABLE, _TRUE) |
                            DRF_DEF(C7B5, _LAUNCH_DMA, _FLUSH_TYPE, _SYS) |
                            DRF_DEF(C7B5, _LAUNCH_DMA, _SRC_MEMORY_LAYOUT, _PITCH) |
                            DRF_DEF(C7B5, _LAUNCH_DMA, _DST_MEMORY_LAYOUT, _PITCH) |
                            DRF_DEF(C7B5, _LAUNCH_DMA, _MULTI_LINE_ENABLE, _TRUE);
    ce[11] = ga102_immediate_method(sc, NVC7B5_LAUNCH_DMA, launch);
    if (ga102_push_release_sysmem64(ce + 12, GA102_RELEASE_SYSMEM64_WORDS, fifo_class,
                                    r[TIMELINE].va, compute->base + 2) != GA102_RELEASE_SYSMEM64_WORDS)
        return 0;
    memcpy(words, packet, sizeof(packet));
    return NVMTL_COMPUTE_READBACK_WORDS;
}
