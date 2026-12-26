#ifndef NM3_MANAGED_H
#define NM3_MANAGED_H
#if defined(NM2A_RM_MOCK_ONLY) || defined(NM2A_RM_QUEUE_MOCK) || defined(NM2A_RM_TESTING)
#error incompatible execution model
#endif
#include "../rm/rm_v2.h"
#ifdef __cplusplus
extern "C" {
#endif
enum { NM3_ABI = 0x0301, NM3_UPLOAD = 1, NM3_DISPATCH = 2,
       NM3_IMAGE_BYTES = 2304, NM3_UPLOAD_WORDS = 13, NM3_BLOCKED = 15 };
#define NM3_BASE UINT64_C(0x1234ffffffff)
struct nm3_owner;
/* Host visibility of PROGRAM is never implied. All views use offset zero.
 * PROGRAM has cpu_base=NULL/mapped_bytes=0. stage and upload are separate GART BOs.
 * All other roles CPU-visible. No handle/VA aliases, no borrowed context. */
struct nm3_memory {
    uint32_t abi, bytes;
    struct nm2a_job job;
    struct nvmtl_compute_bo_view stage, upload;
    uint64_t tsg, ctxshare, queue_sem_id, queue_sem_va;
};
struct nm3_point {
    struct nm2a_id id;
    uint64_t queue_sem_id, queue_sem_va, target, completed;
    uint32_t phase, put_before, put_after, readback, get, slots, notifier;
    bool put_touched, doorbell, visible;
};
struct nm3_end {
    struct nm2a_id id;
    bool idle, disabled, released, closed;
};
/* 03. No implicit retry or cleanup on uncertainty. A non-NULL owner is held.
 * exec_sync submits only memory.upload[13] or job.bo[PUSH][82] + NVKMD tail.
 * freeze_and_close invalidates the owner only on acknowledged full teardown. */
bool nm3_open(struct nm3_owner **owner, const struct nm2a_rm_endpoint *ep, struct nm3_memory *m);
bool nm3_exec_sync(struct nm3_owner *owner, const struct nm3_memory *m, unsigned phase,
                   struct nm3_point *point);
bool nm3_freeze_and_close(struct nm3_owner **owner, const struct nm3_memory *m, struct nm3_end *end);
/* 02. Check the encoded job and prepare the r13 mode-2 upload. Only upload.cpu_base
 * may be written here. The validated program image is in stage, never PROGRAM. */
bool nm3_prepare_image(const struct nm3_memory *m, const struct nm2a_shader *s);
/* 01. Private synchronous one-shot, no caller-selected backend or device toggle. */
int nm3_compute(const struct nm2a_rm_endpoint *ep, const struct nm2a_rm_evidence *e,
                const uint8_t x[768], uint8_t out[768]);
#ifdef __cplusplus
}
#endif
#endif
