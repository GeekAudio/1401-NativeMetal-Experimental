#ifndef NM3_QUEUE_H
#define NM3_QUEUE_H

#include "../../managed.h"

struct nm3q_queue;
struct nm3r_device;
struct nm3_transport;

bool nm3q_open(struct nm3q_queue **out, struct nm3r_device *r, struct nm3_transport *t,
               uint64_t generation, struct nm3_memory *m);
bool nm3q_exec(struct nm3q_queue *q, const struct nm3_memory *m, unsigned phase, struct nm3_point *p);
bool nm3q_freeze(struct nm3q_queue *q, struct nm3_end *end);
bool nm3q_release(struct nm3q_queue **q);
#endif
