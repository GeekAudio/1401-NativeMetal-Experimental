#ifndef NM_COMMANDS_COMPLETION_H
#define NM_COMMANDS_COMPLETION_H

#include <stddef.h>
#include <stdint.h>

#if defined(NM_COMPLETION_OFFLINE_TEST) && defined(NM_COMPLETION_WITH_RM)
#error "offline completion tests and the RM transport require separate builds"
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct nm_rm_submission_chain;

enum {
    NM_COMPLETION_GUARD_BYTES = 256,
    NM_COMPLETION_Y_BYTES = 256 + 256 + 256,
    NM_COMPLETION_RGBA_BYTES = 256 + 8 * 256 + 256
};

struct nm_completion_readbacks {
    uint8_t y[NM_COMPLETION_Y_BYTES];
    uint8_t rgba[NM_COMPLETION_RGBA_BYTES];
};

enum nm_completion_result {
    NM_COMPLETION_READY,
    NM_COMPLETION_INVALID_ARGUMENT,
    NM_COMPLETION_UNAVAILABLE,
    NM_COMPLETION_INVALID_CHAIN,
    NM_COMPLETION_STALE_CHANNEL,
    NM_COMPLETION_CHANNEL_FAULT,
    NM_COMPLETION_FALLBACK,
    NM_COMPLETION_OUT_OF_SEQUENCE,
    NM_COMPLETION_TIMEOUT,
    NM_COMPLETION_TRANSPORT_ERROR,
    NM_COMPLETION_VISIBILITY_ERROR
};

enum nm_completion_result nm_completion_wait_readback(
    const struct nm_rm_submission_chain *chain, uint64_t timeout_ns);
enum nm_completion_result nm_completion_copy_readbacks(
    const struct nm_rm_submission_chain *chain, uint64_t timeout_ns, struct nm_completion_readbacks *out);

#if defined(NM_COMPLETION_RM_INTERNAL) || defined(NM_COMPLETION_OFFLINE_TEST)

struct nm_rm_completion_identity {
    uint64_t device_registry_id;
    uint64_t channel;
    uint64_t generation;
    uint64_t chain_id;
    uint64_t semaphore_id;
    uint64_t semaphore_gpu_va;
};

enum nm_rm_completion_stage {
    NM_RM_COMPUTE = 1,
    NM_RM_RENDER,
    NM_RM_COPY
};

struct nm_rm_posted_stage {
    struct nm_rm_completion_identity identity;
    enum nm_rm_completion_stage stage;
    uint64_t submit_serial;
    uint64_t command_index;
    uint64_t wait_gpu_va;
    uint64_t wait_value;
    uint64_t release_gpu_va;
    uint64_t release_value;
};

struct nm_rm_copy_destination {
    uint64_t bo_id;
    uint64_t data_offset;
};

struct nm_rm_readback_mapping {
    uint64_t bo_id;
    uint64_t mapped_bo_offset;
    const uint8_t *address;
    size_t mapped_bytes;
};

struct nm_rm_pinned_chain {
    void *lease;
    struct nm_rm_completion_identity identity;
    uint64_t base;
    uint64_t value_before_first_submit;
    uint16_t notifier_at_registration;
    const volatile uint16_t *error_notifier;
    const volatile uint64_t *gpu_sequence;
    struct nm_rm_posted_stage posted[3];
    struct nm_rm_copy_destination copy_destinations[2];
    struct nm_rm_readback_mapping readback_mappings[2];
};

struct nm_rm_live_channel {
    struct nm_rm_completion_identity identity;
    uint64_t last_posted_serial;
};

enum nm_rm_completion_health {
    NM_RM_LIVE = 1,
    NM_RM_RETIRED_CHANNEL,
    NM_RM_FAULTED,
    NM_RM_FALLBACK_USED,
    NM_RM_DEADLINE,
    NM_RM_IO_ERROR
};

struct nm_rm_completion_transport {
    enum nm_completion_result (*pin_posted_chain)(const struct nm_rm_submission_chain *chain,
                                                    uint64_t deadline_ns, struct nm_rm_pinned_chain *pinned);
    enum nm_rm_completion_health (*read_live_channel)(void *lease, uint64_t deadline_ns,
                                                     struct nm_rm_live_channel *channel);
    enum nm_rm_completion_health (*acquire_both_readbacks_for_cpu)(void *lease, uint64_t deadline_ns);
    void (*record_observation)(void *lease, uint64_t monotonic_ns, uint64_t value, uint16_t notifier);
    enum nm_completion_result (*finish_readback)(void *lease, uint64_t deadline_ns,
                                                enum nm_completion_result result, void *out,
                                                const void *staging, size_t bytes);
};

const struct nm_rm_completion_transport *nm_rm_completion_transport(void);

#ifdef NM_COMPLETION_OFFLINE_TEST
enum nm_completion_result nm_completion_test_wait_readback(
    const struct nm_rm_completion_transport *transport, const struct nm_rm_submission_chain *chain,
    uint64_t timeout_ns, struct nm_completion_readbacks *out);
#endif
#endif

#ifdef __cplusplus
}
#endif
#endif
