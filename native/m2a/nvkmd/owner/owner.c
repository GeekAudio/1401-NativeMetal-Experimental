#include "../policy.h"
#include "../managed.h"
#include "queue/queue.h"
#include "resources/resources.h"
#include "transport/transport.h"

#include <mach/mach_time.h>
#include <pthread.h>
#include <string.h>

enum owner_state {
    OWNER_UNUSED, OWNER_OPENING, OWNER_READY, OWNER_UPLOADED, OWNER_DISPATCHED,
    OWNER_CLOSING, OWNER_FAILED, OWNER_CLOSED
};

struct nm3_owner {
    enum owner_state state;
    struct nm3_transport *transport;
    struct nm3r_device *device;
    struct nm3q_queue *queue;
    struct nm3_memory live;
};

static pthread_mutex_t owner_lock = PTHREAD_MUTEX_INITIALIZER;
static struct nm3_owner single_owner;

static bool fixed_endpoint(const struct nm2a_rm_endpoint *ep)
{
    return nm3_policy.allow_device && ep && ep->accelerator && ep->parent &&
           ep->accelerator == nm3_policy.endpoint.accelerator &&
           ep->parent == nm3_policy.endpoint.parent &&
           ep->vendor == 0x10de && ep->device == 0x2206;
}

static bool matches_live(const struct nm3_owner *o, const struct nm3_memory *m)
{
    return m && memcmp(&o->live, m, sizeof(*m)) == 0;
}

bool nm3_open(struct nm3_owner **out, const struct nm2a_rm_endpoint *ep,
              struct nm3_memory *m)
{
    if (!out || !m || !fixed_endpoint(ep))
        return false;
    pthread_mutex_lock(&owner_lock);
    struct nm3_owner *o = &single_owner;
    if (*out || o->state != OWNER_UNUSED) {
        pthread_mutex_unlock(&owner_lock);
        return false;
    }

    o->state = OWNER_OPENING;
    *out = o;
    const uint64_t generation = mach_absolute_time();
    struct nm3_memory *live = &o->live;
    live->abi = NM3_ABI;
    live->bytes = sizeof(*live);
    live->job.base = NM3_BASE;
    live->job.device.id.registry = ep->accelerator;
    live->job.device.id.generation = generation;
    live->job.device.id.chain = generation;
    bool ok = generation != 0 &&
              nm3_transport_open(&o->transport, ep, generation) &&
              nm3r_open(&o->device, o->transport, generation) &&
              nm3q_open(&o->queue, o->device, o->transport, generation, live);
    if (ok)
        memcpy(m, live, sizeof(*m));
    o->state = ok ? OWNER_READY : OWNER_FAILED;
    pthread_mutex_unlock(&owner_lock);
    return ok;
}

bool nm3_exec_sync(struct nm3_owner *o, const struct nm3_memory *m, unsigned phase,
                   struct nm3_point *p)
{
    if (o != &single_owner)
        return false;
    pthread_mutex_lock(&owner_lock);
    bool permitted = (o->state == OWNER_READY && phase == NM3_UPLOAD) ||
                     (o->state == OWNER_UPLOADED && phase == NM3_DISPATCH);
    if (p)
        memset(p, 0, sizeof(*p));
    bool ok = permitted && p && matches_live(o, m) && nm3q_exec(o->queue, &o->live, phase, p);
    if (ok)
        o->state = phase == NM3_UPLOAD ? OWNER_UPLOADED : OWNER_DISPATCHED;
    else if (o->state != OWNER_CLOSED && o->state != OWNER_UNUSED)
        o->state = OWNER_FAILED;
    pthread_mutex_unlock(&owner_lock);
    return ok;
}

bool nm3_freeze_and_close(struct nm3_owner **owner, const struct nm3_memory *m,
                          struct nm3_end *end)
{
    if (!owner)
        return false;
    pthread_mutex_lock(&owner_lock);
    struct nm3_owner *o = *owner;
    if (end)
        memset(end, 0, sizeof(*end));
    if (o != &single_owner || o->state == OWNER_UNUSED || o->state == OWNER_CLOSED) {
        pthread_mutex_unlock(&owner_lock);
        return false;
    }
    bool permitted = o->state == OWNER_READY || o->state == OWNER_DISPATCHED;
    o->state = OWNER_CLOSING;
    bool ok = permitted && end && matches_live(o, m);
    if (ok) {
        end->id = o->live.job.device.id;
        ok = nm3q_freeze(o->queue, end) && end->idle && end->disabled;
    }
    if (ok) {
        ok = nm3q_release(&o->queue) && nm3r_release(&o->device);
        end->released = ok;
    }
    if (ok) {
        ok = nm3_transport_close(&o->transport);
        end->closed = ok;
    }
    if (ok) {
        memset(&o->live, 0, sizeof(o->live));
        *owner = NULL;
    }
    o->state = ok ? OWNER_CLOSED : OWNER_FAILED;
    pthread_mutex_unlock(&owner_lock);
    return ok;
}
