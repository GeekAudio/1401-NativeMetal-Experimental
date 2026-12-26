#ifndef NVMTL_NATIVE_BINDINGS_H
#define NVMTL_NATIVE_BINDINGS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum nvmtl_native_stage {
    NVMTL_NATIVE_COMPUTE,
    NVMTL_NATIVE_VERTEX,
    NVMTL_NATIVE_FRAGMENT
};

enum nvmtl_fixture_buffer {
    NVMTL_FIXTURE_X,
    NVMTL_FIXTURE_Y,
    NVMTL_FIXTURE_VERTICES,
    NVMTL_FIXTURE_BUFFER_COUNT
};

struct nvmtl_address_space {
    uint64_t id;
    uint64_t generation;
};

struct nvmtl_buffer_allocation {
    struct nvmtl_address_space space;
    uint64_t gpu_va;
    uint64_t bytes;
};

struct nvmtl_global64_binding {
    uint32_t metal_index;
    enum nvmtl_fixture_buffer resource;
    uint32_t cbuf;
    size_t offset_bytes;
};

struct nvmtl_cbuf_image {
    uint32_t cbuf;
    uint8_t *bytes;
    size_t size;
};

enum nvmtl_binding_result {
    NVMTL_BINDINGS_OK,
    NVMTL_BINDINGS_BAD_LAYOUT,
    NVMTL_BINDINGS_BAD_RESOURCE,
    NVMTL_BINDINGS_BAD_ADDRESS_SPACE,
    NVMTL_BINDINGS_OUT_OF_RANGE,
    NVMTL_BINDINGS_OVERLAP
};

enum nvmtl_binding_result nvmtl_pack_fixture_bindings(
    enum nvmtl_native_stage stage, struct nvmtl_address_space space,
    const struct nvmtl_buffer_allocation resources[NVMTL_FIXTURE_BUFFER_COUNT],
    const struct nvmtl_global64_binding *bindings, size_t binding_count,
    const struct nvmtl_cbuf_image *images, size_t image_count);

#ifdef __cplusplus
}
#endif

#endif
