#pragma once
#include <string.h>
#include "capture.h"
#include "gold.h"

static void put64(uint8_t *p, uint64_t value)
{
    memcpy(p, &value, 8);
}

static void initial(uint8_t x[768], uint8_t y[768], uint8_t cb[64], uint64_t xa, uint64_t ya)
{
    memset(x, 0xa5, 768);
    memset(y, 0xa5, 768);
    memcpy(x + 256, initial_x, 256);
    memset(y + 256, 0xcd, 256);
    memset(cb, 0, 64);
    put64(cb, xa + 256);
    put64(cb + 8, ya + 256);
}

static int buffers_ok(const uint8_t *x, const uint8_t *y, const uint8_t *cb,
                      uint64_t xa, uint64_t ya, int completed)
{
    uint8_t a[768], b[768], u[64];
    initial(a, b, u, xa, ya);
    if (completed) memcpy(b + 256, expected_y, 256);
    return !memcmp(x, a, sizeof a) && !memcmp(y, b, sizeof b) && !memcmp(cb, u, sizeof u);
}

static int addresses(const uint64_t *va, const uint64_t *size, const uint64_t *align, unsigned count)
{
    const uint64_t limit = 1ull << 49;
    for (unsigned i = 0; i < count; ++i) {
        if (!va[i] || va[i] % align[i] || va[i] >= limit || size[i] > limit - va[i]) return 0;
        for (unsigned j = 0; j < i; ++j)
            if (va[i] < va[j] + size[j] && va[j] < va[i] + size[i]) return 0;
    }
    return 1;
}

static int verified(const struct m1_capture *c, uint64_t xa, uint64_t ya, uint64_t ua)
{
    const uint64_t va[] = {xa, ya, ua, c->program, c->root_va, c->qmd_va, c->push_va, c->set_va};
    const uint64_t size[] = {768, 768, 64, 240+2048, 2048, 256, 12, 1};
    const uint64_t align[] = {4, 4, 64, 128, 64, 256, 4, 64};
    if (!addresses(va, size, align, 8) || c->qmd_va >= (1ull << 40) ||
        c->cb1_va != ua || c->root_va + 2048 != c->qmd_va || c->seen != 1 ||
        (c->mode != 1 && c->mode != 2) || c->prefetch != 2048 || c->available < 2288 ||
        memcmp(c->bytes, code, sizeof code)) return 0;
    uint8_t qmd[256], root[2048] = {0};
    memcpy(qmd, reference_qmd, 256);
    put64(qmd + 128, c->root_va | (128ull << 51));
    put64(qmd + 136, ua | (4ull << 51));
    put64(qmd + 192, c->program);
    root[12] = 2;
    root[16] = root[20] = 1;
    put64(root + 56, c->set_va);
    uint64_t d = (ua >> 4) | (4ull << 45);
    put64(root + 768, d & 0xffffffff);
    put64(root + 1024, d >> 32);
    const uint32_t pcas[] = {0x200120ad, (uint32_t)(c->qmd_va >> 8), 0x800320b0};
    return !memcmp(qmd, c->qmd, sizeof qmd) && !memcmp(root, c->root, sizeof root) &&
           !memcmp(c->words, pcas, sizeof pcas);
}
