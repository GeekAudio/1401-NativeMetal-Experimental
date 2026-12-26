#include "../rm_v2.h"

#include <CommonCrypto/CommonDigest.h>
#include <string.h>

enum { V3_RECEIPT_BYTES = 4916, COMPUTE_NIR_BYTES = 1522 };

static const uint8_t v3_receipt_sha256[CC_SHA256_DIGEST_LENGTH] = {
    0x42, 0x47, 0x79, 0x3c, 0x17, 0xe2, 0x08, 0xdf,
    0x8e, 0xdb, 0x62, 0x2c, 0x2a, 0x8e, 0x81, 0xdb,
    0x26, 0x04, 0x93, 0x00, 0xf1, 0x53, 0xe0, 0xe0,
    0x4d, 0x60, 0x23, 0xcf, 0x89, 0xbc, 0x52, 0xc2,
};

static const struct ga102_compute_metadata c_main = {
    .nak_layout = "r13-nak_shader_info", .stage = NVMTL_NATIVE_COMPUTE,
    .sm = 86, .compute_class = 0xc7c0, .eng3d_class = 0xc797,
    .registers = 24, .max_warps_per_sm = 48, .local_size = {32, 1, 1},
    .qmd_bytes = GA102_COMPUTE_QMD_BYTES, .qmd_alignment = 256,
    .num_instrs = 15, .code_alignment = 128, .code_bytes = NVMTL_COMPUTE_CODE_BYTES,
    .bindings = {{0, NVMTL_FIXTURE_X, 1, 0}, {1, NVMTL_FIXTURE_Y, 1, 8}}
};

struct span {
    const void *ptr;
    size_t bytes;
};

static bool disjoint_span(const struct span *spans, size_t i)
{
    uintptr_t address = (uintptr_t)spans[i].ptr;
    size_t bytes = spans[i].bytes;
    if (!address || !bytes || bytes - 1 > UINTPTR_MAX - address)
        return false;
    for (size_t j = 0; j < i; ++j) {
        uintptr_t other = (uintptr_t)spans[j].ptr;
        if (address >= other ? address - other < spans[j].bytes : other - address < bytes)
            return false;
    }
    return true;
}

bool nm2a_rm_import(const struct nm2a_rm_evidence *e, uint32_t seed, const uint8_t *x,
                    size_t x_bytes, struct nm2a_shader *out)
{
    const struct span objects[] = {{e, sizeof(*e)}, {out, sizeof(*out)}};
    if ((uintptr_t)e % _Alignof(struct nm2a_rm_evidence) || (uintptr_t)out % _Alignof(struct nm2a_shader) ||
        !disjoint_span(objects, 0) || !disjoint_span(objects, 1))
        return false;

    if (e->abi != NM2A_RM_ABI || e->bytes != sizeof(*e) || e->receipt_bytes != V3_RECEIPT_BYTES ||
        e->meta_bytes != NM2A_META || e->code_bytes != NVMTL_COMPUTE_CODE_BYTES ||
        e->nir_bytes != COMPUTE_NIR_BYTES ||
        (x_bytes != NVMTL_COMPUTE_DATA_BYTES && x_bytes != NVMTL_COMPUTE_BUFFER_BYTES))
        return false;
    const struct span spans[] = {
        objects[0], objects[1], {x, x_bytes}, {e->receipt, e->receipt_bytes},
        {e->meta, e->meta_bytes}, {e->code, e->code_bytes}, {e->nir, e->nir_bytes}
    };
    for (size_t i = 2; i < sizeof(spans) / sizeof(spans[0]); ++i) {
        if (!disjoint_span(spans, i))
            return false;
    }

    uint8_t digest[CC_SHA256_DIGEST_LENGTH];
    if (!CC_SHA256(e->receipt, V3_RECEIPT_BYTES, digest) ||
        memcmp(digest, v3_receipt_sha256, sizeof(digest)))
        return false;

    const struct nvmtl_compute_fixture fixture = {
        .metadata = &c_main, .meta_json = e->meta, .meta_bytes = e->meta_bytes,
        .code = e->code, .code_bytes = e->code_bytes,
        .seed = seed, .x_input = x, .x_bytes = x_bytes
    };
    struct nm2a_shader shader;
    if (!nm2a_import(&fixture, &shader) || !CC_SHA256(e->nir, COMPUTE_NIR_BYTES, digest) ||
        memcmp(digest, shader.nir_sha256, sizeof(digest)))
        return false;
    memcpy(out, &shader, sizeof(shader));
    return true;
}
