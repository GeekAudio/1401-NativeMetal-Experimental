#include "../../native/commands/completion.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#ifndef NM_COMPLETION_OFFLINE_TEST
#error "build the completion test with NM_COMPLETION_OFFLINE_TEST"
#endif

struct fixture;

struct nm_rm_submission_chain {
    struct fixture *fixture;
};

struct fixture {
    struct nm_rm_submission_chain chain;
    struct nm_rm_pinned_chain pinned;
    struct nm_rm_live_channel live;
    enum nm_completion_result pin_result;
    enum nm_rm_completion_health sample_health;
    enum nm_rm_completion_health sync_health;
    uint64_t cpu_test_sequence;
    uint16_t cpu_test_notifier;
    uint64_t script[6];
    size_t script_count;
    size_t samples;
    size_t stale_on_sample;
    size_t fault_on_sample;
    size_t syncs;
    long sync_delay_ns;
    size_t unpins;
    size_t observations;
    uint64_t recorded[6];
    uint64_t last_time;
    uint64_t deadline;
    struct nm_completion_readbacks source;
    struct nm_completion_readbacks output;
};

static enum nm_completion_result test_pin(const struct nm_rm_submission_chain *chain, uint64_t deadline,
                                             struct nm_rm_pinned_chain *pinned)
{
    struct fixture *f = chain->fixture;
    f->deadline = deadline;
    *pinned = f->pinned;
    return f->pin_result;
}

static enum nm_rm_completion_health test_sample(void *lease, uint64_t deadline, struct nm_rm_live_channel *live)
{
    struct fixture *f = lease;
    assert(f->deadline == deadline);
    *live = f->live;
    if (f->samples < f->script_count)
        f->cpu_test_sequence = f->script[f->samples];
    ++f->samples;
    if (f->stale_on_sample == f->samples)
        ++live->identity.generation;
    if (f->fault_on_sample == f->samples)
        ++f->cpu_test_notifier;
    return f->sample_health;
}

static enum nm_rm_completion_health test_acquire(void *lease, uint64_t deadline)
{
    struct fixture *f = lease;
    assert(f->deadline == deadline && f->cpu_test_sequence == f->pinned.base + 3);
    ++f->syncs;
    if (f->sync_delay_ns > 0) {
        struct timespec pause = {0, f->sync_delay_ns};
        nanosleep(&pause, NULL);
    }
    return f->sync_health;
}

static void test_record(void *lease, uint64_t time, uint64_t value, uint16_t notifier)
{
    struct fixture *f = lease;
    assert(time >= f->last_time && notifier == f->cpu_test_notifier);
    f->last_time = time;
    if (f->observations < sizeof(f->recorded) / sizeof(f->recorded[0]))
        f->recorded[f->observations] = value;
    ++f->observations;
}

static enum nm_completion_result test_finish(void *lease, uint64_t deadline, enum nm_completion_result result,
                                             void *out, const void *staging, size_t bytes)
{
    struct fixture *f = lease;
    assert(f->deadline == deadline);
    if (result == NM_COMPLETION_READY && out)
        memcpy(out, staging, bytes);
    ++f->unpins;
    return result;
}

static const struct nm_rm_completion_transport test_transport = {
    test_pin, test_sample, test_acquire, test_record, test_finish
};

static void reset(struct fixture *f)
{
    memset(f, 0, sizeof(*f));
    f->chain.fixture = f;
    f->pinned.lease = f;
    f->pinned.identity = (struct nm_rm_completion_identity){9, 10, 1, 33, 44, 0x4000};
    f->pinned.base = 100;
    f->pinned.value_before_first_submit = 100;
    f->cpu_test_sequence = 100;
    f->pinned.notifier_at_registration = f->cpu_test_notifier;
    f->pinned.gpu_sequence = &f->cpu_test_sequence;
    f->pinned.error_notifier = &f->cpu_test_notifier;
    f->live.identity = f->pinned.identity;
    f->live.last_posted_serial = 112;
    for (size_t i = 0; i < 3; ++i) {
        struct nm_rm_posted_stage *s = &f->pinned.posted[i];
        s->identity = f->pinned.identity;
        s->stage = (enum nm_rm_completion_stage)(NM_RM_COMPUTE + i);
        s->submit_serial = 110 + i;
        s->wait_gpu_va = i == 0 ? 0 : s->identity.semaphore_gpu_va;
        s->wait_value = i == 0 ? 0 : 100 + i;
        s->release_gpu_va = s->identity.semaphore_gpu_va;
        s->release_value = 101 + i;
    }
    f->pinned.copy_destinations[0] = (struct nm_rm_copy_destination){50, 1280};
    f->pinned.copy_destinations[1] = (struct nm_rm_copy_destination){51, 256};
    f->pinned.readback_mappings[0] = (struct nm_rm_readback_mapping){50, 1024, f->source.y, sizeof(f->source.y)};
    f->pinned.readback_mappings[1] = (struct nm_rm_readback_mapping){51, 0, f->source.rgba, sizeof(f->source.rgba)};
    for (size_t i = 0; i < sizeof(f->source.y); ++i)
        f->source.y[i] = (uint8_t)(i * 17 + 7);
    for (size_t i = 0; i < sizeof(f->source.rgba); ++i)
        f->source.rgba[i] = (uint8_t)(i * 11 + 3);
    memset(&f->output, 0xcd, sizeof(f->output));
    f->pin_result = NM_COMPLETION_READY;
    f->sample_health = NM_RM_LIVE;
    f->sync_health = NM_RM_LIVE;
    f->script[0] = 103;
    f->script_count = 1;
}

static void run(struct fixture *f, uint64_t timeout_ns, enum nm_completion_result expected, size_t syncs)
{
    struct nm_completion_readbacks before = f->output;
    assert(nm_completion_test_wait_readback(&test_transport, &f->chain, timeout_ns, &f->output) == expected);
    assert(f->unpins == (size_t)(f->pin_result == NM_COMPLETION_READY && f->pinned.lease != NULL) && f->syncs == syncs);
    if (expected == NM_COMPLETION_READY)
        assert(memcmp(&f->output, &f->source, sizeof(f->output)) == 0);
    else
        assert(memcmp(&f->output, &before, sizeof(f->output)) == 0);
}

static const uint64_t budget_ns = 1000000000;
static unsigned cases;

static void check(struct fixture *f, enum nm_completion_result result, size_t syncs)
{
    run(f, budget_ns, result, syncs);
    ++cases;
    reset(f);
}

int main(void)
{
    struct fixture f;
    reset(&f);
    assert(nm_completion_wait_readback(&f.chain, budget_ns) == NM_COMPLETION_UNAVAILABLE);
    assert(nm_completion_copy_readbacks(&f.chain, budget_ns, &f.output) == NM_COMPLETION_UNAVAILABLE);
    assert(nm_completion_wait_readback(NULL, budget_ns) == NM_COMPLETION_INVALID_ARGUMENT);
    assert(nm_completion_copy_readbacks(&f.chain, budget_ns, NULL) == NM_COMPLETION_INVALID_ARGUMENT);
    assert(nm_completion_wait_readback(&f.chain, 0) == NM_COMPLETION_INVALID_ARGUMENT);
    assert(nm_completion_test_wait_readback(&test_transport, &f.chain, UINT64_MAX, NULL) == NM_COMPLETION_INVALID_ARGUMENT);
    struct nm_rm_completion_transport incomplete = test_transport;
    incomplete.read_live_channel = NULL;
    assert(nm_completion_test_wait_readback(&incomplete, &f.chain, budget_ns, NULL) == NM_COMPLETION_TRANSPORT_ERROR);

    run(&f, budget_ns, NM_COMPLETION_READY, 1);
    assert(f.observations == 1 && f.recorded[0] == 103);
    reset(&f);
    for (size_t i = 0; i < 4; ++i)
        f.script[i] = f.pinned.base + i;
    f.script_count = 4;
    run(&f, budget_ns, NM_COMPLETION_READY, 1);
    assert(f.observations == 4 && memcmp(f.script, f.recorded, sizeof(uint64_t) * 4) == 0);
    reset(&f);
    f.pinned.posted[1].submit_serial = f.pinned.posted[0].submit_serial;
    f.pinned.posted[1].command_index = 5;
    f.pinned.posted[0].wait_value = 100;
    f.pinned.posted[0].wait_gpu_va = f.pinned.identity.semaphore_gpu_va;
    check(&f, NM_COMPLETION_READY, 1);

    f.pin_result = NM_COMPLETION_FALLBACK;
    check(&f, NM_COMPLETION_FALLBACK, 0);
    f.sample_health = NM_RM_RETIRED_CHANNEL;
    check(&f, NM_COMPLETION_STALE_CHANNEL, 0);
    f.sample_health = NM_RM_FALLBACK_USED;
    check(&f, NM_COMPLETION_FALLBACK, 0);
    f.sample_health = NM_RM_FAULTED;
    check(&f, NM_COMPLETION_CHANNEL_FAULT, 0);
    f.pinned.notifier_at_registration = f.cpu_test_notifier = UINT16_MAX;
    check(&f, NM_COMPLETION_CHANNEL_FAULT, 0);
    f.pinned.notifier_at_registration = f.cpu_test_notifier = 7;
    check(&f, NM_COMPLETION_TRANSPORT_ERROR, 0);
    f.sample_health = NM_RM_IO_ERROR;
    check(&f, NM_COMPLETION_TRANSPORT_ERROR, 0);
    f.fault_on_sample = 1;
    check(&f, NM_COMPLETION_CHANNEL_FAULT, 0);
    f.fault_on_sample = 2;
    check(&f, NM_COMPLETION_CHANNEL_FAULT, 1);
    f.stale_on_sample = 3;
    check(&f, NM_COMPLETION_STALE_CHANNEL, 1);
    ++f.live.identity.channel;
    check(&f, NM_COMPLETION_STALE_CHANNEL, 0);
    ++f.live.identity.chain_id;
    check(&f, NM_COMPLETION_STALE_CHANNEL, 0);
    ++f.live.identity.semaphore_id;
    check(&f, NM_COMPLETION_STALE_CHANNEL, 0);
    ++f.live.identity.device_registry_id;
    check(&f, NM_COMPLETION_STALE_CHANNEL, 0);
    f.live.last_posted_serial = 110;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.base = UINT64_MAX - 2;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.base = 0;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.value_before_first_submit = 103;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.posted[2].wait_gpu_va += 8;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.posted[1].wait_value = 100;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.posted[0].release_value = 102;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.posted[2].release_gpu_va += 8;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.posted[2].submit_serial = f.pinned.posted[1].submit_serial;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.posted[1].identity.chain_id++;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.posted[1].stage = NM_RM_COPY;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.script[0] = 104;
    check(&f, NM_COMPLETION_OUT_OF_SEQUENCE, 0);
    f.script[0] = 102;
    f.script[1] = 101;
    f.script_count = 2;
    check(&f, NM_COMPLETION_OUT_OF_SEQUENCE, 0);
    f.script[0] = 99;
    check(&f, NM_COMPLETION_OUT_OF_SEQUENCE, 0);
    f.script[0] = 102;
    run(&f, 1000000, NM_COMPLETION_TIMEOUT, 0);
    reset(&f);
    f.sync_health = NM_RM_IO_ERROR;
    check(&f, NM_COMPLETION_VISIBILITY_ERROR, 1);
    f.sync_health = NM_RM_DEADLINE;
    check(&f, NM_COMPLETION_TIMEOUT, 1);
    f.sync_health = NM_RM_FALLBACK_USED;
    check(&f, NM_COMPLETION_FALLBACK, 1);
    f.sync_delay_ns = 10000000;
    run(&f, 5000000, NM_COMPLETION_TIMEOUT, 1);
    reset(&f);
    f.pinned.copy_destinations[0].bo_id++;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.copy_destinations[0].data_offset++;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.copy_destinations[0].data_offset = 42;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.readback_mappings[1].mapped_bytes--;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.readback_mappings[1].address = f.source.y;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.readback_mappings[0].address = f.output.y;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.readback_mappings[0].address = (const uint8_t *)&f.cpu_test_sequence;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.copy_destinations[1].bo_id = f.pinned.readback_mappings[1].bo_id = 50;
    check(&f, NM_COMPLETION_INVALID_CHAIN, 0);
    f.pinned.copy_destinations[1].bo_id = f.pinned.readback_mappings[1].bo_id = 50;
    f.pinned.copy_destinations[1].data_offset += 2048;
    f.pinned.readback_mappings[1].mapped_bo_offset = 2048;
    check(&f, NM_COMPLETION_READY, 1);
    assert(nm_completion_test_wait_readback(&test_transport, &f.chain, budget_ns, NULL) == NM_COMPLETION_READY);
    assert(f.syncs == 1 && f.unpins == 1);
    printf("completion offline tests passed (%u table cases plus entry-point, polling and timeout checks)\n", cases);
    return 0;
}
