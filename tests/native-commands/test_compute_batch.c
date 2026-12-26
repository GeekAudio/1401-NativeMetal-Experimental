#include "compute_batch.h"
#include "class/cla06fsubch.h"
#include "class/clc56f.h"
#include "class/clc7b5.h"
#include "class/clc7c0.h"
#include "clc7c0qmd.h"
#include "drf.h"
#include <CommonCrypto/CommonDigest.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); exit(1); } } while (0)
#define FIELD(words, name) NVVAL_MW_GET_X(words, NVC7C0_QMDV03_00_##name)

enum { ROWS = 7, ROW_BYTES = 1792 };
static _Alignas(256) uint8_t storage[ROWS][ROW_BYTES];
static uint8_t meta[2334], code[NVMTL_COMPUTE_CODE_BYTES], input[2][256];
static const struct ga102_compute_metadata reviewed = {
    .nak_layout = "r13-nak_shader_info", .stage = NVMTL_NATIVE_COMPUTE, .sm = 86,
    .compute_class = 0xc7c0, .eng3d_class = 0xc797, .registers = 24, .max_warps_per_sm = 48,
    .local_size = {32, 1, 1}, .qmd_bytes = 256, .qmd_alignment = 256,
    .num_instrs = 15, .code_alignment = 128, .code_bytes = 240,
    .bindings = {{0, NVMTL_FIXTURE_X, 1, 0}, {1, NVMTL_FIXTURE_Y, 1, 8}}
};

static void read_exact(const char *dir, const char *name, uint8_t *data, size_t size)
{
    char path[4096];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, name);
    CHECK(n > 0 && (size_t)n < sizeof(path));
    FILE *f = fopen(path, "rb");
    CHECK(f && fread(data, 1, size, f) == size && fgetc(f) == EOF && !ferror(f));
    CHECK(fclose(f) == 0);
}

static struct nvmtl_compute_bo_view view(size_t index, size_t offset)
{
    struct nvmtl_compute_bo_view v = {
        .allocation = {{17, 4}, UINT64_C(0x1200000000) + index * UINT64_C(0x10000), ROW_BYTES},
        .bo_id = 41 + index, .cpu_base = storage[index], .mapped_bytes = ROW_BYTES, .offset = offset
    };
    return v;
}

static struct nvmtl_compute_batch setup(void)
{
    struct nvmtl_compute_batch b = {
        .space = {17, 4}, .base = UINT64_C(0x1234ffffffff), .fifo_class = 0xc56f,
        .bound_compute_class = 0xc7c0, .program = view(0, 128), .cbuf1 = view(1, 64),
        .qmd = view(2, 256), .x = view(3, 32), .y = view(4, 32),
        .timeline = view(5, 0), .push = view(6, 16)
    };
    memset(storage, 0x77, sizeof(storage));
    memcpy(b.timeline.cpu_base, &b.base, sizeof(b.base));
    return b;
}

static struct nvmtl_compute_fixture fixture(void)
{
    struct nvmtl_compute_fixture f = {
        .metadata = &reviewed, .meta_json = meta, .meta_bytes = sizeof(meta),
        .code = code, .code_bytes = sizeof(code), .seed = 0, .x_input = input[0], .x_bytes = 256
    };
    return f;
}

static uint64_t va(struct nvmtl_compute_bo_view v)
{
    return v.allocation.gpu_va + v.offset;
}

static uint64_t read64(const void *p)
{
    uint64_t word;
    memcpy(&word, p, sizeof(word));
    return word;
}

static void all_bytes(const uint8_t *p, size_t count, uint8_t value)
{
    for (size_t i = 0; i < count; ++i)
        CHECK(p[i] == value);
}

static uint32_t method(uint32_t word)
{
    return (word & 0x1fffu) << 2;
}

static void check_command(const struct nvmtl_compute_batch *b, const struct nvmtl_compute_record *r)
{
    uint32_t p[NVMTL_COMPUTE_BATCH_WORDS];
    memcpy(p, b->push.cpu_base + b->push.offset, sizeof(p));
    CHECK(r->launch_word_offset == 12 && r->release_word_offset == 16 && r->push_words == 40);
    CHECK(method(p[0]) == NVC7C0_SET_OBJECT && p[1] == AMPERE_COMPUTE_B);
    CHECK(method(p[2]) == NVC7C0_SET_SHADER_SHARED_MEMORY_WINDOW_A && p[3] == 0 && p[4] == 0xfe000000);
    CHECK(method(p[5]) == NVC7C0_SET_SHADER_LOCAL_MEMORY_WINDOW_A && p[6] == 0 && p[7] == 0xff000000);
    CHECK(method(p[8]) == NVC7C0_INVALIDATE_SKED_CACHES);
    CHECK(method(p[9]) == NVC7C0_INVALIDATE_SAMPLER_CACHE_NO_WFI);
    CHECK(method(p[10]) == NVC7C0_INVALIDATE_TEXTURE_HEADER_CACHE_NO_WFI);
    CHECK(method(p[11]) == NVC7C0_INVALIDATE_SHADER_CACHES && ((p[11] >> 16) & 0x1fff) == 0x1011);
    CHECK(method(p[12]) == NVC7C0_SEND_PCAS_A && ((uint64_t)p[13] << 8) == r->qmd_va);
    CHECK(method(p[14]) == NVC7C0_SEND_SIGNALING_PCAS2_B && ((p[14] >> 16) & 0x1fff) == 3);
    CHECK(method(p[15]) == NVC7C0_INVALIDATE_SHADER_CACHES && ((p[15] >> 16) & 0x1fff) == 0x14);
    const unsigned headers[] = {0, 2, 5, 8, 9, 10, 11, 12, 14, 15};
    for (size_t i = 0; i < sizeof(headers) / sizeof(headers[0]); ++i)
        CHECK(((p[headers[i]] >> 13) & 7) == NVA06F_SUBCHANNEL_COMPUTE);
    const uint32_t *tail = p + r->release_word_offset;
    CHECK(method(tail[0]) == NVC56F_WFI && method(tail[1]) == NVC56F_MEM_OP_A);
    CHECK(method(tail[6]) == NVC56F_MEM_OP_A && method(tail[11]) == NVC56F_MEM_OP_A);
    CHECK(method(tail[16]) == NVC56F_SEM_ADDR_LO);
    CHECK((((uint64_t)tail[18] << 32) | tail[17]) == va(b->timeline));
    CHECK((((uint64_t)tail[20] << 32) | tail[19]) == b->base + 1);
    CHECK(method(tail[22]) == NVC56F_NON_STALL_INTERRUPT);
}

static void check_qmd(const struct nvmtl_compute_batch *b)
{
    uint32_t q[64];
    memcpy(q, b->qmd.cpu_base + b->qmd.offset, sizeof(q));
    CHECK(FIELD(q, QMD_MAJOR_VERSION) == 3 && FIELD(q, QMD_VERSION) == 0);
    CHECK(((FIELD(q, PROGRAM_ADDRESS_UPPER) << 32) | FIELD(q, PROGRAM_ADDRESS_LOWER)) == va(b->program));
    CHECK(((FIELD(q, CONSTANT_BUFFER_ADDR_UPPER(1)) << 32) | FIELD(q, CONSTANT_BUFFER_ADDR_LOWER(1))) == va(b->cbuf1));
    CHECK((FIELD(q, CONSTANT_BUFFER_SIZE_SHIFTED4(1)) << 4) == 64);
    for (unsigned i = 0; i < 8; ++i)
        CHECK(FIELD(q, CONSTANT_BUFFER_VALID(i)) == (i == 1));
    CHECK(FIELD(q, CTA_RASTER_WIDTH) == 2 && FIELD(q, CTA_RASTER_HEIGHT) == 1 && FIELD(q, CTA_RASTER_DEPTH) == 1);
    CHECK(FIELD(q, CTA_THREAD_DIMENSION0) == 32 && FIELD(q, CTA_THREAD_DIMENSION1) == 1 && FIELD(q, CTA_THREAD_DIMENSION2) == 1);
    CHECK(FIELD(q, REGISTER_COUNT_V) == 24 && FIELD(q, BARRIER_COUNT) == 0);
}

static void valid(unsigned case_id)
{
    struct nvmtl_compute_batch b = setup();
    struct nvmtl_compute_fixture f = fixture();
    uint8_t guarded[768];
    uint8_t digest[32];
    struct nvmtl_compute_record r;
    if (case_id) {
        memset(guarded, 0xa5, sizeof(guarded));
        memcpy(guarded + 256, input[1], 256);
        f.x_input = guarded;
        f.x_bytes = sizeof(guarded);
        f.seed = UINT32_C(0xfffffff0);
    }
    CHECK(nvmtl_record_fixture_compute(&f, &b, &r));
    CHECK(r.space.id == b.space.id && r.space.generation == b.space.generation && r.seed == f.seed);
    CHECK(r.program_va == va(b.program) && r.qmd_va == va(b.qmd) && r.cbuf1_va == va(b.cbuf1));
    CHECK(r.release_value == b.base + 1 && r.release_va == va(b.timeline) && r.push_va == va(b.push));
    CHECK(r.x_data_va == va(b.x) + 256 && r.y_data_va == va(b.y) + 256);
    CHECK(read64(b.timeline.cpu_base) == b.base);
    CHECK(CC_SHA256(code, sizeof(code), digest) && memcmp(digest, r.code_sha256, 32) == 0);
    CHECK(memcmp(b.program.cpu_base + b.program.offset, code, sizeof(code)) == 0);
    CHECK(read64(b.cbuf1.cpu_base + b.cbuf1.offset) == r.x_data_va);
    CHECK(read64(b.cbuf1.cpu_base + b.cbuf1.offset + 8) == r.y_data_va);
    all_bytes(b.cbuf1.cpu_base + b.cbuf1.offset + 16, 48, 0);
    CHECK(memcmp(b.x.cpu_base + b.x.offset + 256, input[case_id], 256) == 0);
    all_bytes(b.y.cpu_base + b.y.offset + 256, 256, 0xcd);
    all_bytes(b.x.cpu_base + b.x.offset, 256, 0xa5);
    all_bytes(b.y.cpu_base + b.y.offset, 256, 0xa5);
    all_bytes(b.x.cpu_base + b.x.offset + 512, 256, 0xa5);
    all_bytes(b.y.cpu_base + b.y.offset + 512, 256, 0xa5);
    const size_t starts[] = {128, 64, 256, 32, 32, 0, 16};
    const size_t counts[] = {240, 64, 256, 768, 768, 8, 160};
    for (size_t i = 0; i < ROWS; ++i) {
        all_bytes(storage[i], starts[i], 0x77);
        all_bytes(storage[i] + starts[i] + counts[i], ROW_BYTES - starts[i] - counts[i], 0x77);
    }
    check_qmd(&b);
    check_command(&b, &r);
    printf("PASS seed=%08" PRIx32 " words=%zu launch=%zu release=%zu F1=%" PRIu64 " initial=%" PRIu64
           " code_sha256=", r.seed, r.push_words, r.launch_word_offset, r.release_word_offset, r.release_value, b.base);
    for (size_t i = 0; i < sizeof(r.code_sha256); ++i) printf("%02x", r.code_sha256[i]);
    putchar('\n');
}

static void rejected(const struct nvmtl_compute_fixture *f, const struct nvmtl_compute_batch *b)
{
    uint8_t snapshot[sizeof(storage)];
    struct nvmtl_compute_record r;
    memset(&r, 0xa7, sizeof(r));
    memcpy(snapshot, storage, sizeof(snapshot));
    CHECK(!nvmtl_record_fixture_compute(f, b, &r));
    CHECK(memcmp(snapshot, storage, sizeof(snapshot)) == 0);
    all_bytes((const uint8_t *)&r, sizeof(r), 0xa7);
}

static void negative(void)
{
    const struct nvmtl_compute_batch original = setup();
    struct nvmtl_compute_batch b;
    struct nvmtl_compute_fixture f = fixture();
    struct ga102_compute_metadata m = reviewed;
#define BAD_VIEW(member, value) do { b = original; b.member = (value); rejected(&f, &b); } while (0)
    BAD_VIEW(x.bo_id, 0);
    BAD_VIEW(y.bo_id, original.x.bo_id);
    BAD_VIEW(x.cpu_base, original.y.cpu_base);
    BAD_VIEW(y.allocation.gpu_va, original.x.allocation.gpu_va);
    BAD_VIEW(program.allocation.space.generation, 3);
    BAD_VIEW(qmd.allocation.space.id, 8);
    BAD_VIEW(cbuf1.offset, 1);
    BAD_VIEW(program.offset, 1);
    BAD_VIEW(qmd.offset, 32);
    BAD_VIEW(qmd.allocation.gpu_va, UINT64_C(1) << 40);
    BAD_VIEW(push.allocation.gpu_va, UINT64_C(1) << 40);
    BAD_VIEW(x.allocation.gpu_va, UINT64_MAX - 2);
    BAD_VIEW(x.allocation.bytes, 799);
    BAD_VIEW(y.mapped_bytes, 799);
    BAD_VIEW(push.mapped_bytes, 175);
    BAD_VIEW(push.offset, SIZE_MAX);
    BAD_VIEW(timeline.offset, 8);
    BAD_VIEW(base, original.base + 1);
    BAD_VIEW(base, 0);
    BAD_VIEW(base, UINT64_MAX - 2);
    BAD_VIEW(fifo_class, 0xc36f);
    BAD_VIEW(bound_compute_class, 0xc6c0);
#undef BAD_VIEW
    b = original;
    f.seed = UINT32_C(0xfffffff0);
    rejected(&f, &b);
    f.seed = 7;
    rejected(&f, &b);
    f = fixture();
    f.metadata = &m;
    m.registers = 16;
    rejected(&f, &b);
    m = reviewed;
    m.bindings[1].offset_bytes = 16;
    rejected(&f, &b);
    f = fixture();
    uint8_t corrupt[768];
    memcpy(corrupt, code, sizeof(code));
    corrupt[8] ^= 1;
    f.code = corrupt;
    rejected(&f, &b);
    f = fixture();
    meta[0] ^= 1;
    rejected(&f, &b);
    meta[0] ^= 1;
    memset(corrupt, 0xa5, sizeof(corrupt));
    memcpy(corrupt + 256, input[0], 256);
    corrupt[767] = 0;
    f.x_input = corrupt;
    f.x_bytes = sizeof(corrupt);
    rejected(&f, &b);
    f = fixture();
    uint8_t snapshot[sizeof(storage)];
    memcpy(snapshot, storage, sizeof(snapshot));
    CHECK(!nvmtl_record_fixture_compute(&f, &b, (void *)b.timeline.cpu_base));
    CHECK(memcmp(snapshot, storage, sizeof(snapshot)) == 0);
    puts("PASS rejected profile, inputs, guards, ownership, mappings, overlaps, classes, base and stale initial value");
}

static void check_compute_copy(const uint32_t *p, const struct nvmtl_compute_batch *b,
                               const struct nvmtl_compute_bo_view *dst, uint32_t copy_class)
{
    uint64_t timeline = va(b->timeline);
    CHECK(p[0] == 0x20050017 && (((uint64_t)p[2] << 32) | p[1]) == timeline);
    CHECK((((uint64_t)p[4] << 32) | p[3]) == b->base + 1 && p[5] == 0x01001002);
    CHECK(method(p[6]) == NVC56F_SET_OBJECT && p[7] == copy_class);
    CHECK(method(p[8]) == NVC7B5_OFFSET_IN_UPPER && ((p[8] >> 16) & 0x1fff) == 8);
    CHECK((((uint64_t)p[9] << 32) | p[10]) == va(b->y));
    CHECK((((uint64_t)p[11] << 32) | p[12]) == va(*dst));
    CHECK(p[13] == 768 && p[14] == 768 && p[15] == 768 && p[16] == 1);
    CHECK(method(p[17]) == NVC7B5_LAUNCH_DMA && (p[17] >> 29) == 4 &&
          ((p[17] >> 16) & 0x1fff) == 0x386);
    const unsigned on_ce[] = {6, 8, 17};
    for (size_t i = 0; i < sizeof(on_ce) / sizeof(on_ce[0]); ++i)
        CHECK(((p[on_ce[i]] >> 13) & 7) == NVA06F_SUBCHANNEL_COPY_ENGINE);
    const uint32_t *tail = p + 18;
    CHECK(tail[0] == 0x8000001e && tail[5] == 0x28000000 && tail[10] == 0x70000000 &&
          tail[15] == 0x28000000 && tail[16] == 0x20050017);
    CHECK((((uint64_t)tail[18] << 32) | tail[17]) == timeline);
    CHECK((((uint64_t)tail[20] << 32) | tail[19]) == b->base + 2);
    CHECK(tail[21] == 0x01100001 && tail[22] == 0x20010008 && tail[23] == 0);
}

static void compute_copy(void)
{
    struct nvmtl_compute_batch b = setup();
    struct nvmtl_compute_fixture f = fixture();
    struct nvmtl_compute_record record;
    CHECK(nvmtl_record_fixture_compute(&f, &b, &record));
    _Alignas(16) uint8_t destination[ROW_BYTES];
    memset(destination, 0x5e, sizeof(destination));
    struct nvmtl_compute_bo_view dst = {
        .allocation = {b.space, UINT64_C(0x1200080000), sizeof(destination)},
        .bo_id = 80, .cpu_base = destination, .mapped_bytes = sizeof(destination), .offset = 12
    };
    uint8_t saved[sizeof(storage)];
    memcpy(saved, storage, sizeof(saved));
    uint32_t protected_words[NVMTL_COMPUTE_READBACK_WORDS + 2];
    uint32_t *p = protected_words + 1;
    uint32_t classes[] = {0xc6b5, 0xc7b5};
    for (size_t i = 0; i < sizeof(classes) / sizeof(classes[0]); ++i) {
        memset(protected_words, 0x5a, sizeof(protected_words));
        CHECK(nvmtl_encode_compute_readback(p, 42, b.fifo_class, classes[i], &b, &dst) == 42);
        check_compute_copy(p, &b, &dst, classes[i]);
        CHECK(protected_words[0] == 0x5a5a5a5a && protected_words[43] == 0x5a5a5a5a);
    }
    memset(protected_words, 0x5a, sizeof(protected_words));
    for (size_t cap = 0; cap < NVMTL_COMPUTE_READBACK_WORDS; ++cap)
        CHECK(!nvmtl_encode_compute_readback(p, cap, b.fifo_class, classes[0], &b, &dst));
    CHECK(!nvmtl_encode_compute_readback(p, 42, b.fifo_class, 0x90b5, &b, &dst));
    CHECK(!nvmtl_encode_compute_readback(p, 42, 0xc46f, classes[0], &b, &dst));
    CHECK(!nvmtl_encode_compute_readback((void *)destination, 42, b.fifo_class, classes[0], &b, &dst));
    CHECK(!nvmtl_encode_compute_readback((void *)b.timeline.cpu_base, 42, b.fifo_class, classes[0], &b, &dst));
    const struct nvmtl_compute_bo_view original = dst;
#define REJECT_DEST(member, value) do { dst = original; dst.member = (value); \
    CHECK(!nvmtl_encode_compute_readback(p, 42, b.fifo_class, classes[0], &b, &dst)); } while (0)
    REJECT_DEST(bo_id, 0);
    REJECT_DEST(bo_id, b.y.bo_id);
    REJECT_DEST(allocation.space.id, 5);
    REJECT_DEST(allocation.space.generation, 5);
    REJECT_DEST(allocation.gpu_va, va(b.y) + 768);
    REJECT_DEST(allocation.gpu_va, (UINT64_C(1) << 49) - 768);
    REJECT_DEST(allocation.bytes, 779);
    REJECT_DEST(mapped_bytes, 779);
    REJECT_DEST(cpu_base, b.push.cpu_base);
    REJECT_DEST(offset, SIZE_MAX);
    REJECT_DEST(offset, 2);
#undef REJECT_DEST
    dst = original;
    b.base++;
    CHECK(!nvmtl_encode_compute_readback(p, 42, b.fifo_class, classes[0], &b, &dst));
    all_bytes((const uint8_t *)protected_words, sizeof(protected_words), 0x5a);
    all_bytes(destination, sizeof(destination), 0x5e);
    CHECK(memcmp(saved, storage, sizeof(saved)) == 0);
    puts("PASS compute-only copy words=42 wait=0 bind=6 copy=8 release=18 bytes=768 F1->F2; mappings untouched");
}

int main(int argc, char **argv)
{
    CHECK(argc == 1 || argc == 3);
    const char *handoff = argc == 3 ? argv[1] : getenv("GA102_PROFILE_HANDOFF");
    const char *inputs = argc == 3 ? argv[2] : "tests/native-metal-v1/fixture";
    CHECK(handoff);
    read_exact(handoff, "compute/meta.json", meta, sizeof(meta));
    read_exact(handoff, "compute/code.bin", code, sizeof(code));
    read_exact(inputs, "00000000.x", input[0], sizeof(input[0]));
    read_exact(inputs, "fffffff0.x", input[1], sizeof(input[1]));
    valid(0);
    valid(1);
    negative();
    compute_copy();
    puts("PASS live-shaped BO recording; offline mappings, zero submissions");
    return 0;
}
