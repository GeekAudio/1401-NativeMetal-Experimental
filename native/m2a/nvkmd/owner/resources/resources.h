#ifndef NM3_RESOURCES_H
#define NM3_RESOURCES_H

#include "../../managed.h"

struct nm3_transport;
struct nm3r_device;

enum nm3r_role {
    NM3R_STAGE = NM2A_COUNT, NM3R_UPLOAD, NM3R_NOTIFIER, NM3R_USERD,
    NM3R_FIFO, NM3R_TAIL, NM3R_SEM, NM3R_COUNT
};

struct nm3r_profile {
    struct nm3_transport *t;
    uint64_t generation;
    uint32_t hClient, hDevice, hSubdevice, hVaSpace;
    uint32_t fifo_class, compute_class, copy_class;
    void *usermode;
    size_t usermode_bytes;
};

struct nm3r_bo {
    uint32_t phys, virt;
    uint64_t va;
    size_t span;
    void *cpu;
    size_t cpu_span;
    bool local;
};

bool nm3r_open(struct nm3r_device **out, struct nm3_transport *t, uint64_t generation);
const struct nm3r_profile *nm3r_profile(const struct nm3r_device *d);
const struct nm3r_bo *nm3r_bo(const struct nm3r_device *d, unsigned role);
bool nm3r_job(struct nm3r_device *d, struct nm3_memory *memory);
bool nm3r_release(struct nm3r_device **owner);

#endif
