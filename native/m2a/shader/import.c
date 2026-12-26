#include "../m2a.h"

#include <CommonCrypto/CommonDigest.h>
#include <string.h>

#if !defined(__x86_64__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "M2a v1 requires little-endian x86_64"
#endif

static const char layout[] = "r13-nak_shader_info";

static const uint8_t meta_sha[CC_SHA256_DIGEST_LENGTH] = {
    0x3d, 0x19, 0xd1, 0x96, 0xf1, 0xa7, 0x7f, 0x1b,
    0xc3, 0x91, 0x8f, 0x99, 0xfb, 0x29, 0x60, 0x3a,
    0x7a, 0xf8, 0xcb, 0x42, 0xd0, 0xa8, 0x3b, 0x13,
    0x6a, 0xaf, 0xd8, 0xea, 0x4f, 0x74, 0xb5, 0x39,
};

static const uint8_t code_sha[CC_SHA256_DIGEST_LENGTH] = {
    0xd0, 0xa8, 0xce, 0x34, 0x8f, 0x7b, 0xef, 0x4a,
    0xe4, 0x87, 0xe9, 0xa5, 0x92, 0xa6, 0xd0, 0x1b,
    0x22, 0xd3, 0xf4, 0xa7, 0xd8, 0xed, 0x1e, 0xf3,
    0xaa, 0xc2, 0x1a, 0x00, 0x05, 0x40, 0xef, 0xd0,
};

static const uint8_t air_sha[CC_SHA256_DIGEST_LENGTH] = {
    0x05, 0xc6, 0x51, 0x42, 0x1b, 0xf1, 0x27, 0xad,
    0x5c, 0x7e, 0x67, 0xf1, 0xc3, 0x91, 0x32, 0x98,
    0x25, 0x86, 0xbe, 0xe3, 0xa3, 0x26, 0x2a, 0x5f,
    0x79, 0xf2, 0x19, 0xe8, 0x50, 0x5e, 0x26, 0x3f,
};

static const uint8_t nir_sha[CC_SHA256_DIGEST_LENGTH] = {
    0xc4, 0x8c, 0x57, 0x28, 0x28, 0x13, 0xde, 0x59,
    0xd0, 0x49, 0x4b, 0x6f, 0x42, 0xcf, 0xbc, 0x51,
    0x1a, 0x8e, 0x4d, 0x59, 0x7b, 0xd9, 0xfc, 0xba,
    0x1f, 0xd5, 0xa2, 0x21, 0x34, 0xf8, 0x35, 0xec,
};

static const struct ga102_compute_metadata approved = {
    .nak_layout = layout, .stage = NVMTL_NATIVE_COMPUTE, .sm = 86,
    .compute_class = 0xc7c0, .eng3d_class = 0xc797,
    .registers = 24, .barriers = 0, .max_warps_per_sm = 48,
    .shared_bytes = 0, .local_bytes = 0, .scratch_bytes = 0, .slm_size = 0, .crs_size = 0,
    .local_size = {32, 1, 1}, .qmd_bytes = GA102_COMPUTE_QMD_BYTES, .qmd_alignment = 256,
    .num_instrs = 15, .code_alignment = 128, .code_bytes = NVMTL_COMPUTE_CODE_BYTES,
    .entry_offset = 0,
    .bindings = {
        {.metal_index = 0, .resource = NVMTL_FIXTURE_X, .cbuf = 1, .offset_bytes = 0},
        {.metal_index = 1, .resource = NVMTL_FIXTURE_Y, .cbuf = 1, .offset_bytes = 8}
    }
};

static bool valid_range(const void *ptr, size_t size)
{
    return ptr && size && size - 1 <= UINTPTR_MAX - (uintptr_t)ptr;
}

static bool separate_input(const void *ptr, size_t size, const struct nm2a_shader *out)
{
    uintptr_t a = (uintptr_t)ptr;
    uintptr_t b = (uintptr_t)out;
    return valid_range(ptr, size) && (a <= b ? b - a >= size : a - b >= sizeof(*out));
}

static bool same_metadata(const struct ga102_compute_metadata *m)
{
    for (size_t i = 0; i < 2; ++i) {
        const struct nvmtl_global64_binding *a = &m->bindings[i], *b = &approved.bindings[i];
        if (a->metal_index != b->metal_index || a->resource != b->resource ||
            a->cbuf != b->cbuf || a->offset_bytes != b->offset_bytes)
            return false;
    }
    return strncmp(m->nak_layout, layout, sizeof(layout)) == 0 &&
           m->stage == approved.stage && m->sm == approved.sm &&
           m->compute_class == approved.compute_class && m->eng3d_class == approved.eng3d_class &&
           m->registers == approved.registers && m->barriers == approved.barriers &&
           m->max_warps_per_sm == approved.max_warps_per_sm &&
           m->shared_bytes == approved.shared_bytes && m->local_bytes == approved.local_bytes &&
           m->scratch_bytes == approved.scratch_bytes && m->slm_size == approved.slm_size &&
           m->crs_size == approved.crs_size &&
           memcmp(m->local_size, approved.local_size, sizeof(approved.local_size)) == 0 &&
           m->qmd_bytes == approved.qmd_bytes && m->qmd_alignment == approved.qmd_alignment &&
           m->num_instrs == approved.num_instrs && m->code_alignment == approved.code_alignment &&
           m->code_bytes == approved.code_bytes && m->entry_offset == approved.entry_offset;
}

static bool same_input(const struct nvmtl_compute_fixture *src)
{
    const uint8_t *data = src->x_input;
    if (src->x_bytes == NVMTL_COMPUTE_BUFFER_BYTES) {
        for (size_t i = 0; i < NVMTL_COMPUTE_GUARD_BYTES; ++i) {
            if (data[i] != 0xa5 || data[NVMTL_COMPUTE_GUARD_BYTES + NVMTL_COMPUTE_DATA_BYTES + i] != 0xa5)
                return false;
        }
        data += NVMTL_COMPUTE_GUARD_BYTES;
    }
    for (uint32_t i = 0; i < NVMTL_COMPUTE_DATA_BYTES / sizeof(uint32_t); ++i) {
        uint32_t expected = src->seed + i;
        for (unsigned byte = 0; byte < 4; ++byte) {
            if (data[4 * i + byte] != (uint8_t)(expected >> (8 * byte)))
                return false;
        }
    }
    return true;
}

bool nm2a_import(const struct nvmtl_compute_fixture *src, struct nm2a_shader *out)
{
    if (!valid_range(out, sizeof(*out)) || (uintptr_t)out % _Alignof(struct nm2a_shader) ||
        !separate_input(src, sizeof(*src), out) || (uintptr_t)src % _Alignof(struct nvmtl_compute_fixture))
        return false;

    const struct ga102_compute_metadata *m = src->metadata;
    if (src->code_bytes != NVMTL_COMPUTE_CODE_BYTES || src->meta_bytes != NM2A_META ||
        (src->x_bytes != NVMTL_COMPUTE_DATA_BYTES && src->x_bytes != NVMTL_COMPUTE_BUFFER_BYTES) ||
        (src->seed != 0 && src->seed != UINT32_C(0xfffffff0)) ||
        !separate_input(m, sizeof(*m), out) || (uintptr_t)m % _Alignof(struct ga102_compute_metadata) ||
        !separate_input(src->meta_json, src->meta_bytes, out) ||
        !separate_input(src->code, src->code_bytes, out) ||
        !separate_input(src->x_input, src->x_bytes, out) ||
        !separate_input(m->nak_layout, sizeof(layout), out) || !same_metadata(m) || !same_input(src))
        return false;

    struct nm2a_shader shader;
    memset(&shader, 0, sizeof(shader));
    shader.abi = NM2A_ABI;
    shader.bytes = sizeof(shader);
    memcpy(shader.entry, "c_main", sizeof("c_main"));
    memcpy(&shader.info, &approved, sizeof(approved));
    uint8_t digest[CC_SHA256_DIGEST_LENGTH];
    memcpy(shader.meta, src->meta_json, sizeof(shader.meta));
    memcpy(shader.code, src->code, sizeof(shader.code));
    if (!CC_SHA256(shader.meta, sizeof(shader.meta), digest) || memcmp(digest, meta_sha, sizeof(digest)) ||
        !CC_SHA256(shader.code, sizeof(shader.code), shader.code_sha256) ||
        memcmp(shader.code_sha256, code_sha, sizeof(code_sha)))
        return false;
    memcpy(shader.air_sha256, air_sha, sizeof(air_sha));
    memcpy(shader.nir_sha256, nir_sha, sizeof(nir_sha));
    memcpy(out, &shader, sizeof(shader));
    return true;
}
