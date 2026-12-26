#include "bindings.h"

#include <stdbool.h>

struct binding_write {
    uint8_t *destination;
    uint64_t va;
    uint64_t allocation_start;
    uint64_t allocation_end;
};

static const size_t guard_bytes = 256;

static bool fixture_stage_resources(enum nvmtl_native_stage stage,
                                    const enum nvmtl_fixture_buffer **indices,
                                    size_t *count)
{
    static const enum nvmtl_fixture_buffer compute[] = {NVMTL_FIXTURE_X, NVMTL_FIXTURE_Y};
    static const enum nvmtl_fixture_buffer vertex[] = {NVMTL_FIXTURE_VERTICES};
    static const enum nvmtl_fixture_buffer fragment[] = {NVMTL_FIXTURE_Y};
    switch (stage) {
    case NVMTL_NATIVE_COMPUTE: *indices = compute; *count = 2; return true;
    case NVMTL_NATIVE_VERTEX: *indices = vertex; *count = 1; return true;
    case NVMTL_NATIVE_FRAGMENT: *indices = fragment; *count = 1; return true;
    }
    return false;
}

static enum nvmtl_binding_result resolve_resource(const struct nvmtl_buffer_allocation *bo,
                                                   struct nvmtl_address_space space,
                                                   enum nvmtl_fixture_buffer resource,
                                                   struct binding_write *write)
{
    const size_t length = resource == NVMTL_FIXTURE_VERTICES ? 24 : 256;
    const size_t alignment = resource == NVMTL_FIXTURE_VERTICES ? 8 : 4;
    if (bo->space.id != space.id || bo->space.generation != space.generation)
        return NVMTL_BINDINGS_BAD_ADDRESS_SPACE;
    if (!bo->gpu_va || bo->bytes < guard_bytes + length + guard_bytes ||
        bo->gpu_va > UINT64_MAX - (bo->bytes - 1) || bo->gpu_va % alignment)
        return NVMTL_BINDINGS_BAD_RESOURCE;
    write->va = bo->gpu_va + guard_bytes;
    write->allocation_start = bo->gpu_va;
    write->allocation_end = bo->gpu_va + (bo->bytes - 1);
    return NVMTL_BINDINGS_OK;
}

static enum nvmtl_binding_result resolve_cbuf(const struct nvmtl_global64_binding *binding,
                                               const struct nvmtl_cbuf_image *images,
                                               size_t image_count, uint8_t **destination)
{
    const struct nvmtl_cbuf_image *selected = NULL;
    for (size_t i = 0; i < image_count; i++) {
        if (images[i].cbuf == binding->cbuf) {
            if (selected)
                return NVMTL_BINDINGS_BAD_LAYOUT;
            selected = &images[i];
        }
    }
    if (!selected || !selected->bytes)
        return NVMTL_BINDINGS_BAD_LAYOUT;
    if (selected->size < 8 || selected->size - 1 > UINTPTR_MAX - (uintptr_t)selected->bytes ||
        binding->offset_bytes > selected->size - 8)
        return NVMTL_BINDINGS_OUT_OF_RANGE;
    *destination = selected->bytes + binding->offset_bytes;
    return NVMTL_BINDINGS_OK;
}

enum nvmtl_binding_result nvmtl_pack_fixture_bindings(
    enum nvmtl_native_stage stage, struct nvmtl_address_space space,
    const struct nvmtl_buffer_allocation resources[NVMTL_FIXTURE_BUFFER_COUNT],
    const struct nvmtl_global64_binding *bindings, size_t binding_count,
    const struct nvmtl_cbuf_image *images, size_t image_count)
{
    const enum nvmtl_fixture_buffer *expected;
    size_t expected_count;
    struct binding_write writes[2] = {0};
    if (!fixture_stage_resources(stage, &expected, &expected_count) ||
        !resources || !bindings || !images || binding_count != expected_count)
        return NVMTL_BINDINGS_BAD_LAYOUT;
    if (!space.id || !space.generation)
        return NVMTL_BINDINGS_BAD_ADDRESS_SPACE;

    for (size_t i = 0; i < binding_count; i++) {
        const struct nvmtl_global64_binding *binding = &bindings[i];
        if (binding->metal_index >= expected_count ||
            expected[binding->metal_index] != binding->resource)
            return NVMTL_BINDINGS_BAD_LAYOUT;
        enum nvmtl_binding_result result = resolve_resource(
            &resources[binding->resource], space, binding->resource, &writes[i]);
        if (result != NVMTL_BINDINGS_OK)
            return result;
        result = resolve_cbuf(binding, images, image_count, &writes[i].destination);
        if (result != NVMTL_BINDINGS_OK)
            return result;

        for (size_t j = 0; j < i; j++) {
            if (bindings[j].metal_index == binding->metal_index)
                return NVMTL_BINDINGS_BAD_LAYOUT;
            uintptr_t a = (uintptr_t)writes[i].destination;
            uintptr_t b = (uintptr_t)writes[j].destination;
            if ((a >= b ? a - b : b - a) < 8 ||
                (writes[i].allocation_start <= writes[j].allocation_end &&
                 writes[j].allocation_start <= writes[i].allocation_end))
                return NVMTL_BINDINGS_OVERLAP;
        }
    }

    for (size_t i = 0; i < binding_count; i++) {
        for (size_t byte = 0; byte < 8; byte++)
            writes[i].destination[byte] = (uint8_t)(writes[i].va >> (byte * 8));
    }
    return NVMTL_BINDINGS_OK;
}
