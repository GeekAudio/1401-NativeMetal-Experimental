#define NM_COMPLETION_RM_INTERNAL
#include "completion.h"

#include <errno.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>

static enum nm_completion_result health_result(enum nm_rm_completion_health health)
{
    switch (health) {
    case NM_RM_LIVE: return NM_COMPLETION_READY;
    case NM_RM_RETIRED_CHANNEL: return NM_COMPLETION_STALE_CHANNEL;
    case NM_RM_FAULTED: return NM_COMPLETION_CHANNEL_FAULT;
    case NM_RM_FALLBACK_USED: return NM_COMPLETION_FALLBACK;
    case NM_RM_DEADLINE: return NM_COMPLETION_TIMEOUT;
    default: return NM_COMPLETION_TRANSPORT_ERROR;
    }
}

static bool monotonic_ns(uint64_t *out)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        return false;
    *out = (uint64_t)now.tv_sec * UINT64_C(1000000000) + (uint64_t)now.tv_nsec;
    return true;
}

static bool same_identity(const struct nm_rm_completion_identity *a, const struct nm_rm_completion_identity *b)
{
    return a->device_registry_id == b->device_registry_id && a->channel == b->channel &&
           a->generation == b->generation && a->chain_id == b->chain_id &&
           a->semaphore_id == b->semaphore_id && a->semaphore_gpu_va == b->semaphore_gpu_va;
}

static bool valid_posted_chain(const struct nm_rm_pinned_chain *p)
{
    const struct nm_rm_completion_identity *id = &p->identity;
    if (!p->lease || !p->error_notifier || !p->gpu_sequence || !id->device_registry_id ||
        !id->channel || !id->generation || !id->chain_id || !id->semaphore_id || !id->semaphore_gpu_va ||
        id->semaphore_gpu_va % sizeof(uint64_t) || (uintptr_t)p->gpu_sequence % _Alignof(uint64_t) ||
        (uintptr_t)p->error_notifier % _Alignof(uint16_t) || !p->base || p->base > UINT64_MAX - 3 ||
        p->value_before_first_submit != p->base)
        return false;
    for (size_t i = 0; i < 3; ++i) {
        const struct nm_rm_posted_stage *s = &p->posted[i];
        if (!same_identity(id, &s->identity) || s->stage != (enum nm_rm_completion_stage)(NM_RM_COMPUTE + i) ||
            !s->submit_serial || s->release_gpu_va != id->semaphore_gpu_va || s->release_value != p->base + i + 1)
            return false;
        if (i == 0 && s->wait_value == 0) {
            if (s->wait_gpu_va != 0)
                return false;
        } else if (s->wait_value != p->base + i || s->wait_gpu_va != id->semaphore_gpu_va) {
            return false;
        }
        if (i > 0) {
            const struct nm_rm_posted_stage *prev = &p->posted[i - 1];
            if (s->submit_serial < prev->submit_serial ||
                (s->submit_serial == prev->submit_serial && s->command_index <= prev->command_index))
                return false;
        }
    }
    return true;
}

static bool ranges_overlap(uint64_t a, uint64_t a_bytes, uint64_t b, uint64_t b_bytes)
{
    return a <= b ? b - a < a_bytes : a - b < b_bytes;
}

static bool readback_sources(const struct nm_rm_pinned_chain *p, const uint8_t *source[2],
                             const struct nm_completion_readbacks *out)
{
    const size_t sizes[] = {NM_COMPLETION_Y_BYTES, NM_COMPLETION_RGBA_BYTES};
    uint64_t starts[2];
    for (size_t i = 0; i < 2; ++i) {
        const struct nm_rm_copy_destination *dst = &p->copy_destinations[i];
        const struct nm_rm_readback_mapping *map = &p->readback_mappings[i];
        if (!map->address || !dst->bo_id || dst->bo_id != map->bo_id ||
            dst->data_offset < NM_COMPLETION_GUARD_BYTES)
            return false;
        starts[i] = dst->data_offset - NM_COMPLETION_GUARD_BYTES;
        if (starts[i] < map->mapped_bo_offset || sizes[i] > map->mapped_bytes ||
            map->mapped_bytes > UINT64_MAX - map->mapped_bo_offset ||
            map->mapped_bytes > UINTPTR_MAX - (uintptr_t)map->address)
            return false;
        uint64_t offset = starts[i] - map->mapped_bo_offset;
        if (offset > map->mapped_bytes - sizes[i])
            return false;
        source[i] = map->address + (size_t)offset;
        if (ranges_overlap((uintptr_t)source[i], sizes[i], (uintptr_t)p->gpu_sequence, sizeof(uint64_t)) ||
            ranges_overlap((uintptr_t)source[i], sizes[i], (uintptr_t)p->error_notifier, sizeof(uint16_t)))
            return false;
        if (out && ranges_overlap((uintptr_t)out, sizeof(*out), (uintptr_t)map->address, map->mapped_bytes))
            return false;
    }
    if (out && (ranges_overlap((uintptr_t)out, sizeof(*out), (uintptr_t)p->gpu_sequence, sizeof(uint64_t)) ||
                ranges_overlap((uintptr_t)out, sizeof(*out), (uintptr_t)p->error_notifier, sizeof(uint16_t))))
        return false;
    return !ranges_overlap((uintptr_t)source[0], sizes[0], (uintptr_t)source[1], sizes[1]) &&
           (p->copy_destinations[0].bo_id != p->copy_destinations[1].bo_id ||
            !ranges_overlap(starts[0], sizes[0], starts[1], sizes[1]));
}

static enum nm_completion_result observe(const struct nm_rm_completion_transport *rm,
                                         const struct nm_rm_pinned_chain *p, uint64_t deadline,
                                         uint64_t *last, bool first, uint64_t *observed_at)
{
    struct nm_rm_live_channel live = {0};
    enum nm_completion_result result = health_result(rm->read_live_channel(p->lease, deadline, &live));
    if (result != NM_COMPLETION_READY)
        return result;
    if (!same_identity(&p->identity, &live.identity))
        return NM_COMPLETION_STALE_CHANNEL;
    if (live.last_posted_serial < p->posted[2].submit_serial)
        return NM_COMPLETION_INVALID_CHAIN;
    uint64_t value = __atomic_load_n(p->gpu_sequence, __ATOMIC_ACQUIRE);
    uint16_t notifier = __atomic_load_n(p->error_notifier, __ATOMIC_ACQUIRE);
    if (!monotonic_ns(observed_at))
        return NM_COMPLETION_TRANSPORT_ERROR;
    if (first || *last != value || notifier != p->notifier_at_registration) {
        rm->record_observation(p->lease, *observed_at, value, notifier);
        if (!monotonic_ns(observed_at))
            return NM_COMPLETION_TRANSPORT_ERROR;
    }
    if (notifier != p->notifier_at_registration)
        return NM_COMPLETION_CHANNEL_FAULT;
    if (value < *last || value > p->base + 3)
        return NM_COMPLETION_OUT_OF_SEQUENCE;
    *last = value;
    return *observed_at < deadline ? NM_COMPLETION_READY : NM_COMPLETION_TIMEOUT;
}

static enum nm_completion_result wait_pinned(const struct nm_rm_completion_transport *rm,
                                            const struct nm_rm_pinned_chain *p, uint64_t deadline,
                                            const struct nm_completion_readbacks *out,
                                            struct nm_completion_readbacks *staging)
{
    const uint8_t *source[2];
    if (!valid_posted_chain(p) || !readback_sources(p, source, out))
        return NM_COMPLETION_INVALID_CHAIN;
    if (p->notifier_at_registration == UINT16_MAX)
        return NM_COMPLETION_CHANNEL_FAULT;
    if (p->notifier_at_registration != 0)
        return NM_COMPLETION_TRANSPORT_ERROR;
    uint64_t value = p->base;
    uint64_t now;
    bool first = true;
    for (;;) {
        enum nm_completion_result result = observe(rm, p, deadline, &value, first, &now);
        if (result != NM_COMPLETION_READY)
            return result;
        if (value == p->base + 3)
            break;
        first = false;
        uint64_t remaining = deadline - now;
        struct timespec pause = {0, (long)(remaining < 100000 ? remaining : 100000)};
        if (nanosleep(&pause, NULL) != 0 && errno != EINTR)
            return NM_COMPLETION_TRANSPORT_ERROR;
    }
    enum nm_rm_completion_health health = rm->acquire_both_readbacks_for_cpu(p->lease, deadline);
    if (health == NM_RM_IO_ERROR)
        return NM_COMPLETION_VISIBILITY_ERROR;
    enum nm_completion_result result = health_result(health);
    if (result != NM_COMPLETION_READY)
        return result;
    result = observe(rm, p, deadline, &value, false, &now);
    if (result != NM_COMPLETION_READY || !out)
        return result;
    memcpy(staging->y, source[0], sizeof(staging->y));
    memcpy(staging->rgba, source[1], sizeof(staging->rgba));
    return observe(rm, p, deadline, &value, false, &now);
}

static enum nm_completion_result wait_readbacks(const struct nm_rm_completion_transport *rm,
                                               const struct nm_rm_submission_chain *chain,
                                               uint64_t timeout_ns, struct nm_completion_readbacks *out)
{
    if (!chain || !timeout_ns)
        return NM_COMPLETION_INVALID_ARGUMENT;
    if (!rm)
        return NM_COMPLETION_UNAVAILABLE;
    if (!rm->pin_posted_chain || !rm->read_live_channel || !rm->acquire_both_readbacks_for_cpu ||
        !rm->record_observation || !rm->finish_readback)
        return NM_COMPLETION_TRANSPORT_ERROR;
    uint64_t start;
    bool clock_valid = monotonic_ns(&start);
    if (clock_valid && timeout_ns > UINT64_MAX - start)
        return NM_COMPLETION_INVALID_ARGUMENT;
    uint64_t deadline = clock_valid ? start + timeout_ns : 0;
    struct nm_rm_pinned_chain pinned = {0};
    enum nm_completion_result result = rm->pin_posted_chain(chain, deadline, &pinned);
    if (result != NM_COMPLETION_READY)
        return result;
    if (!pinned.lease)
        return NM_COMPLETION_INVALID_CHAIN;
    struct nm_completion_readbacks staging;
    result = clock_valid ? wait_pinned(rm, &pinned, deadline, out, &staging) : NM_COMPLETION_TRANSPORT_ERROR;
    return rm->finish_readback(pinned.lease, deadline, result, out, &staging, sizeof(staging));
}

static const struct nm_rm_completion_transport *linked_transport(void)
{
#ifdef NM_COMPLETION_WITH_RM
    return nm_rm_completion_transport();
#else
    return NULL;
#endif
}

enum nm_completion_result nm_completion_wait_readback(const struct nm_rm_submission_chain *chain,
                                                     uint64_t timeout_ns)
{
    return wait_readbacks(linked_transport(), chain, timeout_ns, NULL);
}

enum nm_completion_result nm_completion_copy_readbacks(const struct nm_rm_submission_chain *chain,
                                                      uint64_t timeout_ns, struct nm_completion_readbacks *out)
{
    if (!out)
        return NM_COMPLETION_INVALID_ARGUMENT;
    return wait_readbacks(linked_transport(), chain, timeout_ns, out);
}

#ifdef NM_COMPLETION_OFFLINE_TEST
enum nm_completion_result nm_completion_test_wait_readback(const struct nm_rm_completion_transport *rm,
                                                          const struct nm_rm_submission_chain *chain,
                                                          uint64_t timeout_ns, struct nm_completion_readbacks *out)
{
    return wait_readbacks(rm, chain, timeout_ns, out);
}
#endif
