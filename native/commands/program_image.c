#include "program_image.h"

#include <stdbool.h>
#include <string.h>

enum {
    sm86_instruction_bytes = 16,
    sm86_program_alignment = 128,
    sm86_graphics_header_bytes = 128
};

static bool within_host_range(const void *p, size_t bytes)
{
    return !bytes || (p && bytes - 1 <= UINTPTR_MAX - (uintptr_t)p);
}

static bool overlaps(const void *a, size_t a_bytes, const void *b, size_t b_bytes)
{
    uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
    return a_bytes && b_bytes && (x <= y ? y - x < a_bytes : x - y < b_bytes);
}

enum nvmtl_program_result nvmtl_pack_program_image(
    const struct nvmtl_program_source *s, struct nvmtl_buffer_allocation bo,
    size_t offset, void *image, size_t capacity, struct nvmtl_program_location *location)
{
    if (!s || !location || !image || !bo.space.id || !bo.space.generation || !bo.gpu_va)
        return NVMTL_PROGRAM_BAD_ARGUMENT;
    if (s->sm != 86 || (s->stage != NVMTL_NATIVE_COMPUTE && s->stage != NVMTL_NATIVE_VERTEX &&
                         s->stage != NVMTL_NATIVE_FRAGMENT))
        return NVMTL_PROGRAM_BAD_TARGET;

    const bool graphics = s->stage != NVMTL_NATIVE_COMPUTE;
    const size_t prefix = graphics ? sm86_graphics_header_bytes : 0;
    if (!s->code || !s->code_bytes || s->code_bytes % sm86_instruction_bytes ||
        s->registers < 4 || s->registers > UINT8_MAX ||
        s->header_bytes != prefix || (graphics && !s->header) || s->upload_header_offset ||
        s->upload_code_offset != prefix || s->entry_offset >= s->code_bytes ||
        (graphics && s->entry_offset != 0))
        return NVMTL_PROGRAM_BAD_LAYOUT;
    if (s->code_alignment < sm86_program_alignment || (s->code_alignment & (s->code_alignment - 1)))
        return NVMTL_PROGRAM_BAD_ALIGNMENT;
    if (s->code_bytes > SIZE_MAX - prefix)
        return NVMTL_PROGRAM_OUT_OF_RANGE;
    const size_t total = prefix + s->code_bytes;
    if (total > capacity || offset > bo.bytes || total > bo.bytes - offset ||
        bo.bytes - 1 > UINT64_MAX - bo.gpu_va ||
        !within_host_range(s->header, prefix) || !within_host_range(s->code, s->code_bytes) ||
        !within_host_range(image, total) || !within_host_range(location, sizeof(*location)))
        return NVMTL_PROGRAM_OUT_OF_RANGE;

    uint64_t base = bo.gpu_va + offset;
    uint64_t max_va = graphics ? (UINT64_C(1) << 40) - 1 : (UINT64_C(1) << 49) - 1;
    if (base > max_va || total - 1 > max_va - base)
        return NVMTL_PROGRAM_OUT_OF_RANGE;
    uint64_t code_va = base + prefix;
    uint64_t entry_va = code_va + s->entry_offset;
    if (base % sm86_program_alignment || code_va % s->code_alignment || entry_va % sm86_program_alignment)
        return NVMTL_PROGRAM_BAD_ALIGNMENT;
    if (overlaps(image, total, s->header, prefix) || overlaps(image, total, s->code, s->code_bytes) ||
        overlaps(image, total, s, sizeof(*s)) || overlaps(image, total, location, sizeof(*location)) ||
        overlaps(location, sizeof(*location), s, sizeof(*s)) ||
        overlaps(location, sizeof(*location), s->header, prefix) ||
        overlaps(location, sizeof(*location), s->code, s->code_bytes))
        return NVMTL_PROGRAM_OVERLAP;

    if (prefix)
        memcpy(image, s->header, prefix);
    memcpy((uint8_t *)image + prefix, s->code, s->code_bytes);
    *location = (struct nvmtl_program_location){
        .space = bo.space, .stage = s->stage, .registers = s->registers, .image_bytes = total,
        .image_gpu_va = base, .program_gpu_va = graphics ? base : entry_va,
        .header_gpu_va = graphics ? base : 0, .code_gpu_va = code_va, .entry_gpu_va = entry_va
    };
    return NVMTL_PROGRAM_OK;
}
