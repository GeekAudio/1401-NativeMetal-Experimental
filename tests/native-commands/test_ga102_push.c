#include "ga102_push.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))
#define CHECK(condition) do { if (!(condition)) fail(#condition, __LINE__); } while (0)

enum { ampere_channel = 0xc56f, ampere_compute_b = 0xc7c0 };
static const uint64_t timeline_va = UINT64_C(0xabcdef0120);
static const uint64_t value = UINT64_C(0xfedcba9876543210);
static const uint64_t va_limit = UINT64_C(1) << 40;
static const uint32_t sentinel = UINT32_C(0xa5a5a5a5);

static void fail(const char *condition, int line)
{
    fprintf(stderr, "line %d: %s\n", line, condition);
    exit(EXIT_FAILURE);
}

static void check_untouched(const uint32_t *words, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        CHECK(words[i] == sentinel);
}

typedef size_t (*timeline_encoder)(uint32_t *, size_t, uint32_t, uint64_t, uint64_t);

static void test_timeline(timeline_encoder encode, const uint32_t *expected, size_t expected_count)
{
    uint32_t storage[GA102_RELEASE_SYSMEM64_WORDS + 2];
    uint32_t *words = storage + 1;
    memset(storage, 0xa5, sizeof(storage));

    CHECK(encode(NULL, expected_count, ampere_channel, timeline_va, value) == 0);
    for (size_t cap = 0; cap < expected_count; ++cap)
        CHECK(encode(words, cap, ampere_channel, timeline_va, value) == 0);
    CHECK(encode(words, expected_count, 0xc46f, timeline_va, value) == 0);
    CHECK(encode(words, expected_count, ampere_channel, 0, value) == 0);
    CHECK(encode(words, expected_count, ampere_channel, timeline_va + 4, value) == 0);
    CHECK(encode(words, expected_count, ampere_channel, va_limit, value) == 0);
    CHECK(encode(words, expected_count, ampere_channel, UINT64_MAX - 7, value) == 0);
    CHECK(encode(words, expected_count, ampere_channel, timeline_va, 0) == 0);
    check_untouched(storage, COUNT(storage));

    CHECK(encode(words, expected_count, ampere_channel, timeline_va, value) == expected_count);
    CHECK(memcmp(words, expected, expected_count * sizeof(*words)) == 0);
    CHECK(storage[0] == sentinel);
    check_untouched(words + expected_count, COUNT(storage) - 1 - expected_count);

    CHECK(encode(words, expected_count, ampere_channel, va_limit - 8, UINT64_MAX) == expected_count);
}

static void test_gpfifo(void)
{
    uint32_t storage[4];
    uint32_t *words = storage + 1;
    const uint64_t addr = UINT64_C(0xab12345678);
    const uint64_t max_bytes = UINT64_C(0x7ffffc);
    memset(storage, 0xa5, sizeof(storage));

    CHECK(ga102_encode_gpfifo_entry(NULL, 2, ampere_channel, addr, 4, false) == 0);
    for (size_t cap = 0; cap < 2; ++cap)
        CHECK(ga102_encode_gpfifo_entry(words, cap, ampere_channel, addr, 4, false) == 0);
    CHECK(ga102_encode_gpfifo_entry(words, 2, 0xc46f, addr, 4, false) == 0);
    CHECK(ga102_encode_gpfifo_entry(words, 2, ampere_channel, 0, 4, false) == 0);
    CHECK(ga102_encode_gpfifo_entry(words, 2, ampere_channel, addr + 1, 4, false) == 0);
    CHECK(ga102_encode_gpfifo_entry(words, 2, ampere_channel, addr, 0, false) == 0);
    CHECK(ga102_encode_gpfifo_entry(words, 2, ampere_channel, addr, 5, false) == 0);
    CHECK(ga102_encode_gpfifo_entry(words, 2, ampere_channel, addr, max_bytes + 4, false) == 0);
    CHECK(ga102_encode_gpfifo_entry(words, 2, ampere_channel, addr, UINT64_MAX - 3, false) == 0);
    CHECK(ga102_encode_gpfifo_entry(words, 2, ampere_channel, va_limit, 4, false) == 0);
    CHECK(ga102_encode_gpfifo_entry(words, 2, ampere_channel, va_limit - 4, 8, false) == 0);
    check_untouched(storage, COUNT(storage));

    CHECK(ga102_encode_gpfifo_entry(words, 2, ampere_channel, addr, 56, true) == 2);
    CHECK(words[0] == 0x12345678 && words[1] == 0x800038ab);
    CHECK(ga102_encode_gpfifo_entry(words, 2, ampere_channel, addr, 56, false) == 2);
    CHECK(words[0] == 0x12345678 && words[1] == 0x000038ab);
    CHECK(ga102_encode_gpfifo_entry(words, 2, ampere_channel, va_limit - max_bytes, max_bytes, false) == 2);
    CHECK(words[0] == 0xff800004 && words[1] == 0x7ffffcff);
    CHECK(ga102_encode_gpfifo_entry(words, 2, ampere_channel, va_limit - 4, 4, true) == 2);
    CHECK(words[0] == 0xfffffffc && words[1] == 0x800004ff);
    CHECK(storage[0] == sentinel && storage[3] == sentinel);
}

static void test_launch_qmd(void)
{
    uint32_t storage[5];
    uint32_t *words = storage + 1;
    const uint64_t addr = UINT64_C(0xabcdef0100);
    memset(storage, 0xa5, sizeof(storage));

    CHECK(ga102_push_launch_qmd(NULL, 3, ampere_channel, ampere_compute_b, addr) == 0);
    for (size_t cap = 0; cap < 3; ++cap)
        CHECK(ga102_push_launch_qmd(words, cap, ampere_channel, ampere_compute_b, addr) == 0);
    CHECK(ga102_push_launch_qmd(words, 3, 0xc46f, ampere_compute_b, addr) == 0);
    CHECK(ga102_push_launch_qmd(words, 3, ampere_channel, 0xc6c0, addr) == 0);
    CHECK(ga102_push_launch_qmd(words, 3, ampere_channel, ampere_compute_b, 0) == 0);
    CHECK(ga102_push_launch_qmd(words, 3, ampere_channel, ampere_compute_b, addr + 128) == 0);
    CHECK(ga102_push_launch_qmd(words, 3, ampere_channel, ampere_compute_b, va_limit) == 0);
    check_untouched(storage, COUNT(storage));

    CHECK(ga102_push_launch_qmd(words, 3, ampere_channel, ampere_compute_b, addr) == 3);
    CHECK(words[0] == 0x200120ad && words[1] == 0xabcdef01 && words[2] == 0x800320b0);
    CHECK(ga102_push_launch_qmd(words, 3, ampere_channel, ampere_compute_b, va_limit - 256) == 3);
    CHECK(words[0] == 0x200120ad && words[1] == UINT32_MAX && words[2] == 0x800320b0);
    CHECK(storage[0] == sentinel && storage[4] == sentinel);
}

int main(void)
{
    static const uint32_t acquire[] = {
        0x20050017, 0xcdef0120, 0x000000ab, 0x76543210, 0xfedcba98, 0x01001002
    };
    static const uint32_t release[] = {
        0x8000001e,
        0x2004000a, 0, 0, 0, 0x28000000,
        0x2004000a, 0, 0, 0, 0x70000000,
        0x2004000a, 0, 0, 0, 0x28000000,
        0x20050017, 0xcdef0120, 0x000000ab, 0x76543210, 0xfedcba98, 0x01100001,
        0x20010008, 0
    };
    CHECK(COUNT(acquire) == GA102_ACQUIRE64_WORDS);
    CHECK(COUNT(release) == GA102_RELEASE_SYSMEM64_WORDS);
    test_timeline(ga102_push_acquire64, acquire, COUNT(acquire));
    test_timeline(ga102_push_release_sysmem64, release, COUNT(release));
    test_gpfifo();
    test_launch_qmd();
    puts("PASS GA102 offline word encoding: acquire64, release_sysmem64, GPFIFO, launch QMD");
    return EXIT_SUCCESS;
}
