#include "compute_qmd.h"

#include "nak.h"
#include "nv_device_info.h"
#include "clc797.h"
#include "clc7c0.h"
#include "clc7c0qmd.h"
#include "drf.h"

#include <string.h>

static bool fixture_binding(const struct nvmtl_global64_binding *binding,
                            uint32_t index, enum nvmtl_fixture_buffer resource)
{
    return binding->metal_index == index && binding->resource == resource &&
           binding->cbuf == 1 && binding->offset_bytes == index * sizeof(uint64_t);
}

static bool supported_metadata(const struct ga102_compute_metadata *m)
{
    return m && m->nak_layout && strcmp(m->nak_layout, "r13-nak_shader_info") == 0 &&
           m->stage == NVMTL_NATIVE_COMPUTE && m->sm == 86 &&
           m->compute_class == AMPERE_COMPUTE_B && m->eng3d_class == AMPERE_B &&
           m->registers > 0 && m->registers <= UINT8_MAX &&
           m->barriers <= DRF_MASK(DRF_MW(NVC7C0_QMDV03_00_BARRIER_COUNT)) &&
           m->max_warps_per_sm > 0 && m->max_warps_per_sm <= 48 &&
           m->shared_bytes == 0 && m->local_bytes == 0 && m->scratch_bytes == 0 &&
           m->slm_size == 0 && m->crs_size == 0 &&
           m->local_size[0] == 32 && m->local_size[1] == 1 && m->local_size[2] == 1 &&
           m->qmd_bytes == GA102_COMPUTE_QMD_BYTES && m->qmd_alignment == NAK_QMD_ALIGN_B &&
           m->code_alignment == 128 && m->entry_offset == 0 && m->num_instrs > 0 &&
           m->code_bytes == (uint64_t)m->num_instrs * 16 &&
           fixture_binding(&m->bindings[0], 0, NVMTL_FIXTURE_X) &&
           fixture_binding(&m->bindings[1], 1, NVMTL_FIXTURE_Y);
}

static bool valid_range(uint64_t va, uint64_t size, uint64_t alignment, uint64_t high_mask)
{
    const uint64_t last_address = (high_mask << 32) | UINT32_MAX;
    return va && va % alignment == 0 && size && va <= last_address && size - 1 <= last_address - va;
}

size_t ga102_build_compute_qmd(const struct ga102_compute_metadata *meta,
                               const uint32_t grid[3], uint64_t program_va,
                               uint64_t cbuf1_va, uint64_t cbuf1_bytes,
                               void *output, size_t output_capacity)
{
    if (!supported_metadata(meta) || !output || output_capacity < GA102_COMPUTE_QMD_BYTES ||
        !grid || grid[0] != 2 || grid[1] != 1 || grid[2] != 1)
        return 0;

    const uint64_t program_high = DRF_MASK(DRF_MW(NVC7C0_QMDV03_00_PROGRAM_ADDRESS_UPPER));
    const uint64_t cbuf_high = DRF_MASK(DRF_MW(NVC7C0_QMDV03_00_CONSTANT_BUFFER_ADDR_UPPER(1)));
    if (!valid_range(program_va, meta->code_bytes, meta->code_alignment, program_high) ||
        !valid_range(cbuf1_va, cbuf1_bytes, 64, cbuf_high) ||
        cbuf1_bytes % 64 || cbuf1_bytes > 65536 ||
        (program_va < cbuf1_va + cbuf1_bytes && cbuf1_va < program_va + meta->code_bytes))
        return 0;

    const struct nv_device_info device = {
        .type = NV_DEVICE_TYPE_DIS, .sm = 86, .cls_compute = AMPERE_COMPUTE_B, .cls_eng3d = AMPERE_B,
        .max_warps_per_mp = 48, .max_smem_per_wg_kB = 100,
        .sm_smem_sizes_kB = {0, 8, 16, 32, 64, 100}, .sm_smem_size_count = 6
    };
    const struct nak_shader_info shader = {
        .stage = MESA_SHADER_COMPUTE, .sm = device.sm,
        .num_gprs = meta->registers, .num_control_barriers = meta->barriers,
        .max_warps_per_sm = meta->max_warps_per_sm, .num_instrs = meta->num_instrs,
        .cs.local_size = {meta->local_size[0], meta->local_size[1], meta->local_size[2]}
    };
    const struct nak_qmd_info launch = {
        .addr = program_va, .global_size = {grid[0], grid[1], grid[2]}, .num_cbufs = 1,
        .cbufs = {{.index = 1, .size = (uint32_t)cbuf1_bytes, .addr = cbuf1_va}}
    };
    uint32_t qmd[GA102_COMPUTE_QMD_BYTES / sizeof(uint32_t)];
    if (nak_qmd_size_B(&device) != sizeof(qmd))
        return 0;
    nak_fill_qmd(&device, &shader, &launch, qmd, sizeof(qmd));
    memcpy(output, qmd, sizeof(qmd));
    return sizeof(qmd);
}
