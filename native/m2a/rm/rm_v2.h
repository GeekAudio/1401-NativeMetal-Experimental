#ifndef NM2A_RM_V2_H
#define NM2A_RM_V2_H

#include "../m2a.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    NM2A_RM_ABI = 2,
    NM2A_RM_MOCK = 0x4d4f434b,
    NM2A_RM_DISABLED = 15,
    NM2A_RM_SLAB = 4096,
    NM2A_RM_PAGE = 4096
};

struct nm2a_rm_evidence {
    uint32_t abi, bytes;
    const uint8_t *receipt, *meta, *code, *nir;
    size_t receipt_bytes, meta_bytes, code_bytes, nir_bytes;
};

struct nm2a_rm_endpoint {
    uint64_t accelerator, parent;
    uint32_t vendor, device;
};

struct nm2a_rm_mapping {
    struct nvmtl_compute_bo_view view;
    uint64_t virtual_id, va_span, cpu_span;
    size_t requested;
    enum nm2a_role role;
    bool sysmem;
};

enum nm2a_rm_step {
    NM2A_RM_UNCERTAIN,
    NM2A_RM_OK,
    NM2A_RM_REFUSED
};

struct nm2a_rm_ops {
    uint32_t abi, bytes, backend;
    enum nm2a_rm_step (*begin)(void *, const struct nm2a_rm_endpoint *, struct nm2a_device *);
    enum nm2a_rm_step (*allocate)(void *, enum nm2a_role, size_t, size_t, bool, struct nm2a_rm_mapping *);
    enum nm2a_rm_step (*seal)(void *, const struct nm2a_job *);
    enum nm2a_rm_step (*release)(void *, const struct nm2a_rm_mapping *);
    enum nm2a_rm_step (*end)(void *);
};

bool nm2a_rm_import(const struct nm2a_rm_evidence *e, uint32_t seed, const uint8_t *x,
                    size_t x_bytes, struct nm2a_shader *out);

#if defined(NM2A_RM_MOCK_ONLY)
const struct nm2a_rm_ops *nm2a_rm_mock_ops(void);
void *nm2a_rm_mock_new(unsigned layout);
bool nm2a_rm_mock_delete(void *owner);
#endif

#ifdef __cplusplus
}
#endif
#endif
