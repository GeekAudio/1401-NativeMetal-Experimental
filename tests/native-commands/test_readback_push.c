#include "readback_push.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    struct nvmtl_address_space space = {19, 2};
    struct nvmtl_fixture_readback batch = {
        space, {space, 0x100010000, 768}, {space, 0x200030000, 4096}, {space, 0x300050000, 768},
        {space, 0x400070000, 2560}, {space, 0x500090000, 16},
        128, 64, NVMTL_TARGET_PITCH_RGBA8_8X8_SINGLE_SAMPLE
    };
    const uint64_t base = UINT64_C(0x76543210fffffffe);
    uint32_t words[NVMTL_FIXTURE_READBACK_WORDS + 1];
    uint32_t fence[GA102_RELEASE_SYSMEM64_WORDS];
    memset(words, 0xa5, sizeof words);
    for (uint32_t cls = 0xc6b5; cls <= 0xc7b5; cls += 0x100) {
        assert(nvmtl_encode_fixture_readback(words, NVMTL_FIXTURE_READBACK_WORDS, 0xc56f,
                                             cls, &batch, base) == NVMTL_FIXTURE_READBACK_WORDS);
        assert(words[NVMTL_FIXTURE_READBACK_WORDS] == 0xa5a5a5a5u);
    }
    assert(ga102_push_acquire64(fence, GA102_ACQUIRE64_WORDS, 0xc56f, batch.timeline.gpu_va,
                                base + 2) == GA102_ACQUIRE64_WORDS);
    assert(memcmp(words, fence, GA102_ACQUIRE64_WORDS * sizeof words[0]) == 0);
    const uint32_t expected_copy[] = {
        0x20088100, 1, 0x00010000, 3, 0x00050000, 768, 768, 768, 1, 0x838680c0,
        0x20088100, 2, 0x00030080, 4, 0x00070100, 64, 256, 32, 8, 0x838680c0
    };
    assert(memcmp(words + GA102_ACQUIRE64_WORDS, expected_copy, sizeof expected_copy) == 0);
    assert(ga102_push_release_sysmem64(fence, GA102_RELEASE_SYSMEM64_WORDS, 0xc56f,
                                       batch.timeline.gpu_va, base + 3) == GA102_RELEASE_SYSMEM64_WORDS);
    assert(memcmp(words + GA102_ACQUIRE64_WORDS + 20, fence, sizeof fence) == 0);
    uint32_t sentinel[NVMTL_FIXTURE_READBACK_WORDS + 1];
    memset(words, 0xcd, sizeof words);
    memcpy(sentinel, words, sizeof words);
    assert(!nvmtl_encode_fixture_readback(words, NVMTL_FIXTURE_READBACK_WORDS - 1, 0xc56f, 0xc7b5, &batch, base));
    assert(!nvmtl_encode_fixture_readback(words, NVMTL_FIXTURE_READBACK_WORDS, 0, 0xc7b5, &batch, base));
    assert(!nvmtl_encode_fixture_readback(words, NVMTL_FIXTURE_READBACK_WORDS, 0xc56f, 0, &batch, base));
    assert(!nvmtl_encode_fixture_readback(words, NVMTL_FIXTURE_READBACK_WORDS, 0xc56f, 0xc7b5, &batch, UINT64_MAX - 2));
    struct nvmtl_fixture_readback invalid = batch;
    invalid.color_layout = NVMTL_TARGET_UNSUPPORTED;
    assert(!nvmtl_encode_fixture_readback(words, NVMTL_FIXTURE_READBACK_WORDS, 0xc56f, 0xc7b5, &invalid, base));
    invalid = batch;
    invalid.color_offset = UINT64_MAX - 80;
    assert(!nvmtl_encode_fixture_readback(words, NVMTL_FIXTURE_READBACK_WORDS, 0xc56f, 0xc7b5, &invalid, base));
    invalid = batch;
    invalid.color.bytes = batch.color_offset + 7u * batch.color_row_bytes + 31;
    assert(!nvmtl_encode_fixture_readback(words, NVMTL_FIXTURE_READBACK_WORDS, 0xc56f, 0xc7b5, &invalid, base));
    invalid = batch;
    invalid.rgba_readback.space.generation++;
    assert(!nvmtl_encode_fixture_readback(words, NVMTL_FIXTURE_READBACK_WORDS, 0xc56f, 0xc7b5, &invalid, base));
    invalid = batch;
    invalid.rgba_readback.bytes--;
    assert(!nvmtl_encode_fixture_readback(words, NVMTL_FIXTURE_READBACK_WORDS, 0xc56f, 0xc7b5, &invalid, base));
    invalid = batch;
    invalid.timeline.gpu_va = invalid.y.gpu_va;
    assert(!nvmtl_encode_fixture_readback(words, NVMTL_FIXTURE_READBACK_WORDS, 0xc56f, 0xc7b5, &invalid, base));
    invalid = batch;
    invalid.y.gpu_va = (UINT64_C(1) << 49) - 1;
    assert(!nvmtl_encode_fixture_readback(words, NVMTL_FIXTURE_READBACK_WORDS, 0xc56f, 0xc7b5, &invalid, base));
    assert(memcmp(words, sentinel, sizeof words) == 0);
    puts("PASS F2 acquire, guarded y snapshot, pitched RGBA copy and F3 release words (no submission)");
}
