#ifndef NM3_TRANSPORT_H
#define NM3_TRANSPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct nm2a_rm_endpoint;
struct nm3_transport;
enum nm3_map_kind { NM3_MAP_GART, NM3_MAP_LOCAL, NM3_MAP_REGISTERS };
struct nm3_host_map {
    void *address;
    size_t size;
    const struct nm3_transport *owner;
    uint64_t generation;
    uint32_t ticket;
};
#pragma GCC visibility push(hidden)
bool nm3_transport_open(struct nm3_transport **out, const struct nm2a_rm_endpoint *ep, uint64_t generation);
bool nm3_transport_card(struct nm3_transport *t, uint32_t *gpu_id);
bool nm3_transport_alloc(struct nm3_transport *t, uint32_t parent, uint32_t *object, uint32_t cls, void *params);
bool nm3_transport_ctrl(struct nm3_transport *t, uint32_t object, uint32_t cmd, void *params, size_t bytes);
bool nm3_transport_free(struct nm3_transport *t, uint32_t parent, uint32_t object);
bool nm3_transport_map_dma(struct nm3_transport *t, uint32_t device, uint32_t virt, uint32_t phys, uint64_t offset, uint64_t length, uint32_t flags, uint64_t *dma);
bool nm3_transport_unmap_dma(struct nm3_transport *t, uint32_t device, uint32_t virt, uint32_t phys, uint32_t flags, uint64_t dma);
bool nm3_transport_map_cpu(struct nm3_transport *t, uint32_t device, uint32_t memory, uint64_t offset, uint64_t length, enum nm3_map_kind kind, uint32_t flags, struct nm3_host_map *out);
bool nm3_transport_unmap_cpu(struct nm3_transport *t, struct nm3_host_map *map);
bool nm3_transport_idle_disable(struct nm3_transport *t, uint32_t device, uint32_t subdevice, uint32_t channel, uint64_t generation, uint32_t timeout_us, bool *idle, bool *disabled);
bool nm3_transport_close(struct nm3_transport **t);
#pragma GCC visibility pop
#endif
