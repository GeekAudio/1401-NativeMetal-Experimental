#ifndef NVMTL_NATIVE_COMPUTE_QMD_H
#define NVMTL_NATIVE_COMPUTE_QMD_H

#include "bindings.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { GA102_COMPUTE_QMD_BYTES = 256 };

struct ga102_compute_metadata {
    const char *nak_layout;
    enum nvmtl_native_stage stage;
    uint32_t sm, compute_class, eng3d_class;
    uint32_t registers, barriers, max_warps_per_sm;
    uint32_t shared_bytes, local_bytes, scratch_bytes, slm_size, crs_size;
    uint32_t local_size[3];
    uint32_t qmd_bytes, qmd_alignment;
    uint32_t num_instrs, code_alignment;
    uint64_t code_bytes, entry_offset;
    struct nvmtl_global64_binding bindings[2];
};

size_t ga102_build_compute_qmd(const struct ga102_compute_metadata *meta,
                               const uint32_t grid[3], uint64_t program_va,
                               uint64_t cbuf1_va, uint64_t cbuf1_bytes,
                               void *output, size_t output_capacity);

#ifdef __cplusplus
}
#endif

#endif
