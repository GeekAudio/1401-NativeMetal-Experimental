#include "offscreen_pass.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static const uint64_t base = UINT64_C(0x00000002ffffffff);

static struct nvmtl_offscreen_pass fixture(void)
{
    struct nvmtl_address_space space = {11, 3};
    struct nvmtl_offscreen_pass pass = {
        .target = {
            .space = space, .y = {space, 0x110000, 768}, .color = {space, UINT64_C(0x1234000000), 4096},
            .timeline = {space, UINT64_C(0x2345000000), 8}, .y_readback = {space, 0x220000, 768},
            .rgba_readback = {space, 0x330000, 2560}, .color_offset = 256, .color_row_bytes = 256,
            .color_layout = NVMTL_TARGET_PITCH_RGBA8_8X8_SINGLE_SAMPLE
        },
        .vertex = {space, NVMTL_NATIVE_VERTEX, 24, 352, 0x440000, 0x440000, 0x440000, 0x440080, 0x440080},
        .fragment = {space, NVMTL_NATIVE_FRAGMENT, 24, 544, 0x550000, 0x550000, 0x550000, 0x550080, 0x550080},
        .vertex_storage = {space, 0x440000, 512}, .fragment_storage = {space, 0x550000, 768},
        .vertex_cbuf1 = {space, 0x660000, 64}, .fragment_cbuf1 = {space, 0x770000, 64}
    };
    return pass;
}

static const uint32_t *sequence(const uint32_t *words, size_t count, const uint32_t *values, size_t length)
{
    assert(length && length <= count);
    for (size_t i = 0; i <= count - length; ++i)
        if (memcmp(words + i, values, length * sizeof(*words)) == 0)
            return words + i;
    return NULL;
}

struct method_value {
    uint32_t method;
    uint32_t value;
};

static void check_state(const uint32_t *words, size_t count)
{
    static const struct method_value fields[] = {
        {0x037c, 1}, {0x0744, 0}, {0x0a18, 0x6420}, {0x0dac, 0x1b02}, {0x0db0, 0x1b02},
        {0x0fb8, 0}, {0x0fbc, 1}, {0x0fc0, 1}, {0x0fc4, 1}, {0x0fc8, 1},
        {0x114c, 0}, {0x11e0, 0x88888888}, {0x11e4, 0x88888888}, {0x11e8, 0x88888888}, {0x11ec, 0x88888888},
        {0x121c, 1}, {0x12cc, 0}, {0x12e8, 0}, {0x1360, 0}, {0x1380, 0}, {0x13ac, 0},
        {0x1534, 1}, {0x1538, 0}, {0x1558, 1}, {0x15b8, 0}, {0x15cc, 0}, {0x15d0, 0},
        {0x1918, 0}, {0x1924, 0}, {0x194c, 0}, {0x19c4, 0}, {0x19e0, 0}, {0x1a00, 0x1111}, {0x2a00, 0}
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        uint32_t reg[2] = {0x20010000u | fields[i].method / 4, fields[i].value};
        assert(sequence(words, count, reg, 2));
    }
}

static void check_words(const uint32_t *words, size_t count)
{
    static const uint32_t acquire[] = {0x20050017, 0x45000000, 0x23, 0, 3, 0x01001002, 0x80110369};
    static const uint32_t target[] = {0x20090200, 0x12, 0x34000100, 256, 8, 0xd5, 0x1000, 1, 0, 0};
    static const uint32_t viewport[] = {
        0x20060280, 0x40800000, 0xc0800000, 0x3f800000, 0x40800000, 0x40800000, 0,
        0x20040300, 0x80000, 0x80000, 0, 0x3f800000, 0x20030380, 1, 0x80000, 0x80000,
        0x200203fd, 0x80000, 0x80000
    };
    static const uint32_t clear[] = {
        0x8010043e, 0x2002035b, 0x80000, 0x80000, 0x20040360, 0x3de8e8e9, 0x3e74f4f5,
        0x3ee2e2e3, 0x3f800000, 0x803c0674
    };
    static const uint32_t stages_draw[] = {
        0x80110810, 0x20030815, 0, 0x440000, 2, 0x20020813, 24, 0, 0x200308e0, 64, 0, 0x660000,
        0x80110904, 0x90000369,
        0x80510850, 0x20030855, 0, 0x550000, 3, 0x20020853, 24, 4, 0x200308e0, 64, 0, 0x770000,
        0x80110924, 0x90000369,
        0x8004065c, 0x8000050d, 0x80000446, 0x8000050e, 0x20020098, 512, 1,
        0x2002009c, 0, 3, 0x80000044
    };
    static const uint32_t release[] = {
        0x8000001e, 0x2004000a, 0, 0, 0, 0x28000000, 0x2004000a, 0, 0, 0, 0x70000000,
        0x2004000a, 0, 0, 0, 0x28000000, 0x20050017, 0x45000000, 0x23, 1, 3, 0x01100001, 0x20010008, 0
    };
    size_t acq_len = sizeof(acquire) / sizeof(*acquire);
    assert(!memcmp(words, acquire, sizeof(acquire)) && !memcmp(words + acq_len, target, sizeof(target)));
    size_t release_index = count - sizeof(release) / sizeof(*release);
    assert(!memcmp(words + release_index, release, sizeof(release)));
    const uint32_t *vp = sequence(words, count, viewport, sizeof(viewport) / sizeof(*viewport));
    assert(vp && vp > words + acq_len);
    const uint32_t *clear_start = vp + sizeof(viewport) / sizeof(*viewport);
    const uint32_t *draw_start = clear_start + sizeof(clear) / sizeof(*clear);
    assert(draw_start + sizeof(stages_draw) / sizeof(*stages_draw) == words + release_index);
    assert(!memcmp(clear_start, clear, sizeof(clear)));
    assert(!memcmp(draw_start, stages_draw, sizeof(stages_draw)));
    check_state(words + acq_len + sizeof(target) / sizeof(*target),
                (size_t)(vp - words) - acq_len - sizeof(target) / sizeof(*target));
}

static unsigned rejects;
static void reject(struct nvmtl_offscreen_pass *pass, uint32_t fifo, uint32_t graphics, uint64_t b, size_t capacity)
{
    uint32_t words[NVMTL_OFFSCREEN_PASS_MAX_WORDS];
    memset(words, 0xa5, sizeof(words));
    assert(nvmtl_encode_offscreen_pass(words, capacity, fifo, graphics, pass, b) == 0);
    for (size_t i = 0; i < NVMTL_OFFSCREEN_PASS_MAX_WORDS; ++i)
        assert(words[i] == 0xa5a5a5a5);
    *pass = fixture();
    ++rejects;
}

int main(int argc, char **argv)
{
    struct nvmtl_offscreen_pass pass = fixture();
    const uint32_t fifo = 0xc56f, gfx = 0xc797;
    size_t n = nvmtl_offscreen_pass_word_count();
    assert(n <= NVMTL_OFFSCREEN_PASS_MAX_WORDS);
    uint32_t words[NVMTL_OFFSCREEN_PASS_MAX_WORDS + 2];
    memset(words, 0xa5, sizeof(words));
    assert(nvmtl_encode_offscreen_pass(words + 1, n, fifo, gfx, &pass, base) == n);
    assert(words[0] == 0xa5a5a5a5 && words[n+1] == 0xa5a5a5a5);
    check_words(words + 1, n);
    if (argc > 1) {
        assert(argc == 3 && strcmp(argv[1], "--dump") == 0);
        FILE *out = fopen(argv[2], "wb");
        assert(out && fwrite(words + 1, sizeof(*words), n, out) == n && fclose(out) == 0);
    }
    reject(&pass, 0, gfx, base, n);
    reject(&pass, fifo, 0xc597, base, n);
    reject(&pass, fifo, gfx, base, n-1);
    reject(&pass, fifo, gfx, 0, n);
    reject(&pass, fifo, gfx, UINT64_MAX - 2, n);
    pass.target.color_row_bytes = 32;
    reject(&pass, fifo, gfx, base, n);
    pass.target.color_offset++;
    reject(&pass, fifo, gfx, base, n);
    pass.target.color.bytes = pass.target.color_offset + 8 * pass.target.color_row_bytes - 1;
    reject(&pass, fifo, gfx, base, n);
    pass.target.color_layout = NVMTL_TARGET_UNSUPPORTED;
    reject(&pass, fifo, gfx, base, n);
    pass.target.color.gpu_va = UINT64_C(1) << 40;
    reject(&pass, fifo, gfx, base, n);
    pass.target.timeline.gpu_va += 4;
    reject(&pass, fifo, gfx, base, n);
    pass.target.timeline.gpu_va = pass.target.color.gpu_va;
    reject(&pass, fifo, gfx, base, n);
    pass.vertex_cbuf1.gpu_va = pass.target.y.gpu_va;
    reject(&pass, fifo, gfx, base, n);
    pass.vertex.stage = NVMTL_NATIVE_FRAGMENT;
    reject(&pass, fifo, gfx, base, n);
    pass.fragment_cbuf1.space.generation++;
    reject(&pass, fifo, gfx, base, n);
    pass.fragment.image_bytes = 128;
    reject(&pass, fifo, gfx, base, n);
    pass.target.color_offset = UINT64_MAX;
    reject(&pass, fifo, gfx, base, n);
    pass.target.color.gpu_va = UINT64_MAX - 1024;
    reject(&pass, fifo, gfx, base, n);
    pass.target.color_row_bytes = UINT32_C(0x10000000);
    reject(&pass, fifo, gfx, base, n);
    pass.target.rgba_readback.bytes--;
    reject(&pass, fifo, gfx, base, n);
    pass.vertex_storage.bytes = 511;
    reject(&pass, fifo, gfx, base, n);
    pass.fragment_storage.bytes = 767;
    reject(&pass, fifo, gfx, base, n);
    pass.vertex_storage.space.generation++;
    reject(&pass, fifo, gfx, base, n);
    pass.fragment_cbuf1.gpu_va = pass.vertex.image_gpu_va + 384;
    reject(&pass, fifo, gfx, base, n);
    pass.vertex_storage.gpu_va = pass.vertex.image_gpu_va - 128;
    pass.vertex_storage.bytes = 128 + 511;
    reject(&pass, fifo, gfx, base, n);
    pass.fragment_storage = pass.vertex_storage;
    pass.vertex_storage.bytes = pass.fragment_storage.bytes = 1280;
    uint64_t next = pass.vertex.image_gpu_va + 384;
    pass.fragment.image_gpu_va = pass.fragment.program_gpu_va = pass.fragment.header_gpu_va = next;
    pass.fragment.code_gpu_va = pass.fragment.entry_gpu_va = next + 128;
    reject(&pass, fifo, gfx, base, n);
    pass.fragment_storage = pass.vertex_storage;
    pass.vertex_storage.bytes = pass.fragment_storage.bytes = 512 + 768;
    next = pass.vertex.image_gpu_va + 512;
    pass.fragment.image_gpu_va = pass.fragment.program_gpu_va = pass.fragment.header_gpu_va = next;
    pass.fragment.code_gpu_va = pass.fragment.entry_gpu_va = next + 128;
    assert(nvmtl_encode_offscreen_pass(words + 1, n, fifo, gfx, &pass, base) == n);
    pass = fixture();
    pass.target.color_row_bytes = 128;
    pass.target.color_offset = 0;
    pass.target.color.bytes = 8 * 128;
    assert(nvmtl_encode_offscreen_pass(words + 1, n, fifo, gfx, &pass, UINT64_MAX - 3) == n);
    printf("PASS C797 offscreen packet: %zu words, draw and clear golden words, %u atomic rejection cases\n", n, rejects);
    return 0;
}
