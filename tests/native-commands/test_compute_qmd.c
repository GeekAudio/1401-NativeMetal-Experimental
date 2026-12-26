#include "compute_qmd.h"
#include "clc7c0qmd.h"
#include "drf.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); exit(1); } } while (0)
#define FIELD(words, name) NVVAL_MW_GET_X(words, NVC7C0_QMDV03_00_##name)

static const uint32_t grid[3] = {2, 1, 1};
static const uint64_t program_va = UINT64_C(0x1234568000);
static const uint64_t cbuf1_va = UINT64_C(0x2345678000);
static const struct ga102_compute_metadata fixture = {
    .nak_layout = "r13-nak_shader_info", .stage = NVMTL_NATIVE_COMPUTE, .sm = 86,
    .compute_class = 0xc7c0, .eng3d_class = 0xc797, .registers = 24, .max_warps_per_sm = 48,
    .local_size = {32, 1, 1}, .qmd_bytes = 256, .qmd_alignment = 256,
    .num_instrs = 15, .code_alignment = 128, .code_bytes = 240,
    .bindings = {{0, NVMTL_FIXTURE_X, 1, 0}, {1, NVMTL_FIXTURE_Y, 1, 8}}
};

static void decode(const uint32_t *qmd, uint64_t program, uint64_t cbuf, uint32_t cbuf_size)
{
    CHECK(FIELD(qmd, QMD_MAJOR_VERSION) == 3 && FIELD(qmd, QMD_VERSION) == 0);
    CHECK(FIELD(qmd, PROGRAM_ADDRESS_LOWER) == (uint32_t)program);
    CHECK(FIELD(qmd, PROGRAM_ADDRESS_UPPER) == program >> 32);
    CHECK(FIELD(qmd, CTA_RASTER_WIDTH) == 2 && FIELD(qmd, CTA_RASTER_HEIGHT) == 1 &&
          FIELD(qmd, CTA_RASTER_DEPTH) == 1);
    CHECK(FIELD(qmd, CTA_THREAD_DIMENSION0) == 32 && FIELD(qmd, CTA_THREAD_DIMENSION1) == 1 &&
          FIELD(qmd, CTA_THREAD_DIMENSION2) == 1);
    CHECK(FIELD(qmd, REGISTER_COUNT_V) == 24 && FIELD(qmd, BARRIER_COUNT) == 0);
    CHECK(FIELD(qmd, SHARED_MEMORY_SIZE) == 0 && FIELD(qmd, SHADER_LOCAL_MEMORY_LOW_SIZE) == 0 &&
          FIELD(qmd, SHADER_LOCAL_MEMORY_HIGH_SIZE) == 0);
    CHECK(FIELD(qmd, MIN_SM_CONFIG_SHARED_MEM_SIZE) == 1 && FIELD(qmd, TARGET_SM_CONFIG_SHARED_MEM_SIZE) == 1 &&
          FIELD(qmd, MAX_SM_CONFIG_SHARED_MEM_SIZE) == 26);
    for (unsigned i = 0; i < 8; ++i)
        CHECK(FIELD(qmd, CONSTANT_BUFFER_VALID(i)) == (i == 1));
    CHECK(FIELD(qmd, CONSTANT_BUFFER_ADDR_LOWER(1)) == (uint32_t)cbuf);
    CHECK(FIELD(qmd, CONSTANT_BUFFER_ADDR_UPPER(1)) == cbuf >> 32);
    CHECK((FIELD(qmd, CONSTANT_BUFFER_SIZE_SHIFTED4(1)) << 4) == cbuf_size);
}

static void rejected(const struct ga102_compute_metadata *meta, const uint32_t *groups,
                     uint64_t program, uint64_t cbuf, uint64_t cbuf_size, size_t capacity)
{
    uint8_t output[GA102_COMPUTE_QMD_BYTES + 2];
    memset(output, 0x5a, sizeof(output));
    CHECK(ga102_build_compute_qmd(meta, groups, program, cbuf, cbuf_size, output + 1, capacity) == 0);
    for (size_t i = 0; i < sizeof(output); ++i)
        CHECK(output[i] == 0x5a);
}

static void test_rejections(void)
{
    const uint64_t limit = UINT64_C(1) << 49;
    const uint32_t invalid_grid[] = {2, 2, 1};
    CHECK(ga102_build_compute_qmd(&fixture, grid, program_va, cbuf1_va, 64, NULL, 256) == 0);
    rejected(NULL, grid, program_va, cbuf1_va, 64, 256);
    rejected(&fixture, NULL, program_va, cbuf1_va, 64, 256);
    rejected(&fixture, invalid_grid, program_va, cbuf1_va, 64, 256);
    rejected(&fixture, grid, program_va, cbuf1_va, 64, 255);
    rejected(&fixture, grid, 0, cbuf1_va, 64, 256);
    rejected(&fixture, grid, program_va + 64, cbuf1_va, 64, 256);
    rejected(&fixture, grid, limit - 128, cbuf1_va, 64, 256);
    rejected(&fixture, grid, UINT64_MAX - 127, cbuf1_va, 64, 256);
    rejected(&fixture, grid, program_va, 0, 64, 256);
    rejected(&fixture, grid, program_va, cbuf1_va + 16, 64, 256);
    rejected(&fixture, grid, program_va, limit - 64, 128, 256);
    rejected(&fixture, grid, program_va, cbuf1_va, 0, 256);
    rejected(&fixture, grid, program_va, cbuf1_va, 16, 256);
    rejected(&fixture, grid, program_va, cbuf1_va, 65536 + 64, 256);
    rejected(&fixture, grid, program_va, cbuf1_va, UINT64_MAX - 63, 256);
    rejected(&fixture, grid, program_va, program_va + 192, 64, 256);

    struct ga102_compute_metadata bad;
#define BAD(member, value) do { bad = fixture; bad.member = (value); \
    rejected(&bad, grid, program_va, cbuf1_va, 64, 256); } while (0)
    BAD(nak_layout, NULL);
    BAD(nak_layout, "other");
    BAD(stage, NVMTL_NATIVE_VERTEX);
    BAD(sm, 80);
    BAD(compute_class, 0xc6c0);
    BAD(eng3d_class, 0xc697);
    BAD(registers, 256);
    BAD(barriers, 32);
    BAD(max_warps_per_sm, 0);
    BAD(max_warps_per_sm, 49);
    BAD(local_size[0], 0);
    BAD(shared_bytes, 1);
    BAD(local_bytes, 1);
    BAD(scratch_bytes, 1);
    BAD(slm_size, 1);
    BAD(crs_size, 1);
    BAD(qmd_bytes, 384);
    BAD(qmd_alignment, 128);
    BAD(num_instrs, UINT32_MAX);
    BAD(code_alignment, 16);
    BAD(entry_offset, 16);
    BAD(code_bytes, 239);
    BAD(bindings[0].cbuf, 0);
    BAD(bindings[1].offset_bytes, 0);
    BAD(bindings[0].resource, NVMTL_FIXTURE_Y);
    BAD(bindings[1].metal_index, 0);
#undef BAD
}

int main(int argc, char **argv)
{
    uint32_t words[GA102_COMPUTE_QMD_BYTES / 4];
    if (argc == 2) {
        FILE *input = fopen(argv[1], "rb");
        CHECK(input && fread(words, 1, sizeof(words), input) == sizeof(words));
        CHECK(fgetc(input) == EOF && !ferror(input));
        CHECK(fclose(input) == 0);
        decode(words, program_va, cbuf1_va, 64);
        printf("QMD %" PRIu64 ".%" PRIu64 " program=%#" PRIx64 " CB1=%#" PRIx64 " (%" PRIu64
               " bytes) grid=%" PRIu64 ",%" PRIu64 ",%" PRIu64 " local=%" PRIu64 ",%" PRIu64
               ",%" PRIu64 " GPRs=%" PRIu64 " barriers=%" PRIu64 "\n",
               FIELD(words, QMD_MAJOR_VERSION), FIELD(words, QMD_VERSION),
               FIELD(words, PROGRAM_ADDRESS_UPPER) << 32 | FIELD(words, PROGRAM_ADDRESS_LOWER),
               FIELD(words, CONSTANT_BUFFER_ADDR_UPPER(1)) << 32 | FIELD(words, CONSTANT_BUFFER_ADDR_LOWER(1)),
               FIELD(words, CONSTANT_BUFFER_SIZE_SHIFTED4(1)) << 4, FIELD(words, CTA_RASTER_WIDTH),
               FIELD(words, CTA_RASTER_HEIGHT), FIELD(words, CTA_RASTER_DEPTH),
               FIELD(words, CTA_THREAD_DIMENSION0), FIELD(words, CTA_THREAD_DIMENSION1),
               FIELD(words, CTA_THREAD_DIMENSION2), FIELD(words, REGISTER_COUNT_V), FIELD(words, BARRIER_COUNT));
        puts("PASS C7C0 QMD 3.0 independent field decode of supplied artifact");
        return 0;
    }
    CHECK(argc == 1);
    uint8_t storage[GA102_COMPUTE_QMD_BYTES + 2];
    memset(storage, 0xa5, sizeof(storage));
    CHECK(ga102_build_compute_qmd(&fixture, grid, program_va, cbuf1_va, 64, storage + 1, 256) == 256);
    CHECK(storage[0] == 0xa5 && storage[257] == 0xa5);
    memcpy(words, storage + 1, sizeof(words));
    decode(words, program_va, cbuf1_va, 64);
    const uint64_t limit = UINT64_C(1) << 49;
    CHECK(ga102_build_compute_qmd(&fixture, grid, limit - 256, limit - 65792,
                                  65536, words, sizeof(words)) == sizeof(words));
    decode(words, limit - 256, limit - 65792, 65536);
    test_rejections();
    puts("PASS GA102 QMD builder, 49-bit address bounds, CB1 limits, failure preserves output");
    return 0;
}
