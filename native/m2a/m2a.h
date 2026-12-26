#ifndef NM2A_H
#define NM2A_H

#include "../commands/compute_batch.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    NM2A_ABI = 1,
    NM2A_CPU = 0x43505531,
    NM2A_META = 2334,
    NM2A_WORDS = NVMTL_COMPUTE_BATCH_WORDS + NVMTL_COMPUTE_READBACK_WORDS,
    NM2A_TAIL = 2048
};

enum nm2a_role {
    NM2A_PROGRAM, NM2A_CB1, NM2A_QMD, NM2A_X, NM2A_Y, NM2A_TIMELINE,
    NM2A_PUSH, NM2A_COPY, NM2A_COUNT
};

enum nm2a_status {
    NM2A_NEW, NM2A_BUSY, NM2A_CPU_COMPLETE, NM2A_INVALID, NM2A_OPEN_ERROR,
    NM2A_ALLOC_ERROR, NM2A_RECORD_ERROR, NM2A_FLUSH_ERROR, NM2A_PUBLISH_ERROR,
    NM2A_UNCERTAIN, NM2A_STALE, NM2A_FAULT, NM2A_TIMEOUT, NM2A_BAD_RESULT,
    NM2A_RETIRE_ERROR, NM2A_RELEASE_ERROR, NM2A_CLOSE_ERROR
};

enum nm2a_publication { NM2A_UNKNOWN, NM2A_NOT_POSTED, NM2A_POSTED };

struct nm2a_shader {
    uint32_t abi, bytes;
    char entry[16];
    uint8_t air_sha256[32], nir_sha256[32], code_sha256[32];
    struct ga102_compute_metadata info;
    uint8_t code[NVMTL_COMPUTE_CODE_BYTES], meta[NM2A_META];
};

struct nm2a_id {
    uint64_t registry, space, channel, generation, chain;
};

struct nm2a_device {
    struct nm2a_id id;
    uint32_t pci, sm, fifo, compute, copy;
};

struct nm2a_job {
    struct nm2a_device device;
    struct nvmtl_compute_bo_view bo[NM2A_COUNT];
    uint64_t base;
    uint32_t seed;
};

struct nm2a_sample {
    struct nm2a_id id;
    uint64_t semaphore_bo, semaphore_va, sequence;
    uint32_t notifier;
    bool visible;
};

struct nm2a_ops {
    uint32_t abi, bytes, backend;
    bool (*open)(void *, struct nm2a_device *);
    bool (*alloc)(void *, enum nm2a_role, size_t, size_t, struct nvmtl_compute_bo_view *);
    bool (*flush)(void *, const struct nm2a_job *);
    enum nm2a_publication (*publish)(void *, const struct nm2a_job *);
    bool (*observe)(void *, const struct nm2a_job *, struct nm2a_sample *);
    bool (*retire)(void *, const struct nm2a_job *);
    bool (*release)(void *, enum nm2a_role, const struct nvmtl_compute_bo_view *);
    bool (*close)(void *);
};

struct nm2a_run {
    enum nm2a_status status;
    enum nm2a_publication publication;
    uint32_t allocated, released, samples;
    bool opened, held, retired, closed;
    struct nm2a_job job;
    uint8_t readback[NVMTL_COMPUTE_BUFFER_BYTES];
};

bool nm2a_import(const struct nvmtl_compute_fixture *src, struct nm2a_shader *out);
const struct nm2a_ops *nm2a_cpu_ops(void);
void *nm2a_cpu_new(void);
bool nm2a_cpu_delete(void *ctx);
enum nm2a_status nm2a_execute(struct nm2a_run *run, const struct nm2a_ops *ops, void *ctx,
                               const struct nm2a_shader *shader, uint32_t seed,
                               const uint8_t x[256], const uint8_t expected_y[256]);

#ifdef __cplusplus
}
#endif
#endif
