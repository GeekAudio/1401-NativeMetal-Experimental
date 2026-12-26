#ifndef NVMTL_NATIVE_PROGRAM_IMAGE_H
#define NVMTL_NATIVE_PROGRAM_IMAGE_H

#include "bindings.h"

#ifdef __cplusplus
extern "C" {
#endif

struct nvmtl_program_source {
    enum nvmtl_native_stage stage;
    uint32_t sm;
    uint32_t registers;
    size_t code_alignment;
    size_t entry_offset;
    size_t upload_header_offset;
    size_t upload_code_offset;
    const uint8_t *header;
    size_t header_bytes;
    const uint8_t *code;
    size_t code_bytes;
};

struct nvmtl_program_location {
    struct nvmtl_address_space space;
    enum nvmtl_native_stage stage;
    uint32_t registers;
    size_t image_bytes;
    uint64_t image_gpu_va;
    uint64_t program_gpu_va;
    uint64_t header_gpu_va;
    uint64_t code_gpu_va;
    uint64_t entry_gpu_va;
};

enum nvmtl_program_result {
    NVMTL_PROGRAM_OK,
    NVMTL_PROGRAM_BAD_ARGUMENT,
    NVMTL_PROGRAM_BAD_TARGET,
    NVMTL_PROGRAM_BAD_LAYOUT,
    NVMTL_PROGRAM_BAD_ALIGNMENT,
    NVMTL_PROGRAM_OUT_OF_RANGE,
    NVMTL_PROGRAM_OVERLAP
};

enum nvmtl_program_result nvmtl_pack_program_image(
    const struct nvmtl_program_source *source, struct nvmtl_buffer_allocation allocation,
    size_t allocation_offset, void *image, size_t image_capacity, struct nvmtl_program_location *location);

#ifdef __cplusplus
}
#endif

#endif
