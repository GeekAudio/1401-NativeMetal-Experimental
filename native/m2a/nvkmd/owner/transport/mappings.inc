bool nm3_transport_map_dma(struct nm3_transport *t, uint32_t device, uint32_t virt, uint32_t phys,
                           uint64_t offset, uint64_t length, uint32_t flags, uint64_t *dma)
{
    if (!t || t->phase != active || !dma || *dma || offset || !length || (length & 4095) ||
        !is_class(t, device, NV01_DEVICE_0))
        return stop(t);
    struct object *v = lookup(t, virt), *p = lookup(t, phys);
    if (!v || v->cls != NV50_MEMORY_VIRTUAL || v->parent != device || v->phys || !p || p->parent != device ||
        (p->cls != NV01_MEMORY_SYSTEM && p->cls != NV01_MEMORY_LOCAL_USER) || length > v->span || length > p->span)
        return stop(t);
    uint32_t expected = DRF_DEF(OS46, _FLAGS, _PAGE_KIND, _VIRTUAL) |
                        (p->cls == NV01_MEMORY_SYSTEM ? DRF_DEF(OS46, _FLAGS, _CACHE_SNOOP, _ENABLE) :
                                                       DRF_DEF(OS46, _FLAGS, _CACHE_SNOOP, _DISABLE));
    if (flags != expected)
        return stop(t);
    NVOS46_PARAMETERS request = { .hClient = t->root, .hDevice = device, .hDma = virt, .hMemory = phys,
                                  .offset = offset, .length = length, .flags = flags, .status = UINT32_MAX }, reply;
    if (!call(t, &t->ctl, NV_ESC_RM_MAP_MEMORY_DMA, &request, &reply, sizeof(request)) ||
        reply.status != NV_OK || reply.hClient != t->root || reply.hDevice != device ||
        reply.hDma != virt || reply.hMemory != phys || reply.offset != offset || reply.length != length ||
        reply.flags != flags || reply.flags2 != request.flags2 || reply.kindOverride != request.kindOverride ||
        reply.dmaOffset != v->va)
        return stop(t);
    v->phys = phys;
    v->dma = reply.dmaOffset;
    v->bound_bytes = length;
    *dma = reply.dmaOffset;
    return true;
}

bool nm3_transport_unmap_dma(struct nm3_transport *t, uint32_t device, uint32_t virt, uint32_t phys,
                             uint32_t flags, uint64_t dma)
{
    if (!t || t->phase != retired || flags)
        return stop(t);
    struct object *v = lookup(t, virt);
    if (!v || v->cls != NV50_MEMORY_VIRTUAL || v->parent != device || !phys || v->phys != phys ||
        v->dma != dma || !dma || !lookup(t, phys))
        return stop(t);
    NVOS47_PARAMETERS request = { .hClient = t->root, .hDevice = device, .hDma = virt, .hMemory = phys,
                                  .dmaOffset = dma, .status = UINT32_MAX }, reply;
    if (!call(t, &t->ctl, NV_ESC_RM_UNMAP_MEMORY_DMA, &request, &reply, sizeof(request)) ||
        reply.status != NV_OK || reply.hClient != t->root || reply.hDevice != device ||
        reply.hDma != virt || reply.hMemory != phys || reply.dmaOffset != dma ||
        reply.flags != request.flags || reply.size != request.size)
        return stop(t);
    v->phys = 0;
    v->dma = 0;
    v->bound_bytes = 0;
    return true;
}

static bool is_map_target(struct nm3_transport *t, uint32_t device, uint32_t memory, uint64_t length,
                          enum nm3_map_kind kind, uint32_t flags)
{
    struct object *subdev = lookup(t, device), *mem = lookup(t, memory);
    if (!subdev || subdev->cls != NV20_SUBDEVICE_0 || !mem)
        return false;
    switch (kind) {
    case NM3_MAP_REGISTERS:
        return mem->parent == device && mem->cls == TURING_USERMODE_A && !flags && length == 4096;
    case NM3_MAP_LOCAL:
        return mem->parent == subdev->parent && mem->cls == NV01_MEMORY_LOCAL_USER &&
               length <= mem->span && !flags;
    case NM3_MAP_GART:
        return mem->parent == subdev->parent && mem->cls == NV01_MEMORY_SYSTEM &&
               length <= mem->span && flags == DRF_DEF(OS33, _FLAGS, _MAPPING, _DIRECT);
    }
    return false;
}

bool nm3_transport_map_cpu(struct nm3_transport *t, uint32_t device, uint32_t memory,
                           uint64_t offset, uint64_t length, enum nm3_map_kind kind,
                           uint32_t flags, struct nm3_host_map *out)
{
    if (!t || t->phase != active || !out || out->address || out->size || out->ticket || out->generation ||
        out->owner || offset || !length || length > SIZE_MAX || (length & 4095) || t->mapped == map_count ||
        !is_map_target(t, device, memory, length, kind, flags))
        return stop(t);
    for (size_t i = 0; i < t->mapped; i++)
        if (t->maps[i].memory == memory)
            return stop(t);
    struct mapping *m = &t->maps[t->mapped++];
    m->device = device;
    m->memory = memory;
    m->view.ticket = (uint32_t)t->mapped;
    m->token = UINT32_C(0x80000000) | m->view.ticket;
    if (!fresh(t, &m->conn, kind == NM3_MAP_GART ? 0 : 1))
        return false;
    uint64_t caps = 0;
    uint32_t count = 1;
    if (IOConnectCallScalarMethod(m->conn.port, map_caps, NULL, 0, &caps, &count) != KERN_SUCCESS ||
        count != 1 || !(caps & 1))
        return stop(t);
    nv_ioctl_nvos33_parameters_with_fd request = {
        .params = { .hClient = t->root, .hDevice = device, .hMemory = memory, .offset = offset,
                    .length = length, .flags = flags, .status = UINT32_MAX }, .fd = m->conn.fd
    }, reply;
    if (!call(t, &t->ctl, NV_ESC_RM_MAP_MEMORY, &request, &reply, sizeof(request)) ||
        reply.params.status != NV_OK || reply.fd != m->conn.fd || reply.params.hClient != t->root ||
        reply.params.hDevice != device || reply.params.hMemory != memory || reply.params.offset != offset ||
        reply.params.length != length || reply.params.flags != flags ||
        (uintptr_t)reply.params.pLinearAddress == UINTPTR_MAX)
        return stop(t);
    m->rm_mapped = true;
    m->stub = reply.params.pLinearAddress;
    mach_vm_address_t address = 0;
    mach_vm_size_t span = 0;
    IOOptionBits options = kIOMapAnywhere | (kind == NM3_MAP_LOCAL ? kIOMapWriteCombineCache : 0);
    if (IOConnectMapMemory64(m->conn.port, m->token, mach_task_self(), &address, &span, options) != KERN_SUCCESS)
        return stop(t);
    m->vm_mapped = true;
    m->token_live = true;
    m->view.address = (void *)(uintptr_t)address;
    m->view.size = (size_t)span;
    m->view.owner = t;
    m->view.generation = t->generation;
    if (!address || span < length || span > SIZE_MAX || span > UINTPTR_MAX - address ||
        (address & 4095) || (span & 4095))
        return stop(t);
    for (size_t i = 0; i + 1 < t->mapped; i++) {
        const struct nm3_host_map *v = &t->maps[i].view;
        uintptr_t other = (uintptr_t)v->address;
        if (address < other + v->size && other < address + span)
            return stop(t);
    }
    *out = m->view;
    return true;
}

bool nm3_transport_unmap_cpu(struct nm3_transport *t, struct nm3_host_map *view)
{
    if (!t || t->phase != retired || !view || !view->ticket || view->ticket > t->mapped ||
        view->owner != t || view->generation != t->generation)
        return stop(t);
    struct mapping *m = &t->maps[view->ticket - 1];
    if (!m->memory || !m->rm_mapped || !m->vm_mapped || !m->token_live ||
        view->address != m->view.address || view->size != m->view.size ||
        m->view.owner != t || m->view.generation != t->generation || m->view.ticket != view->ticket)
        return stop(t);
    if (IOConnectUnmapMemory64(m->conn.port, m->token, mach_task_self(),
                               (mach_vm_address_t)(uintptr_t)view->address) != KERN_SUCCESS)
        return stop(t);
    m->vm_mapped = false;
    if (!scalar(&m->conn, forget_token, m->token))
        return stop(t);
    m->token_live = false;
    NVOS34_PARAMETERS request = { .hClient = t->root, .hDevice = m->device, .hMemory = m->memory,
                                  .pLinearAddress = m->stub, .status = UINT32_MAX }, reply;
    if (!call(t, &t->ctl, NV_ESC_RM_UNMAP_MEMORY, &request, &reply, sizeof(request)) ||
        reply.status != NV_OK || reply.hClient != t->root || reply.hDevice != m->device ||
        reply.hMemory != m->memory || reply.flags != request.flags || reply.pLinearAddress != m->stub)
        return stop(t);
    m->rm_mapped = false;
    if (!drop(t, &m->conn))
        return false;
    *m = (struct mapping){0};
    *view = (struct nm3_host_map){0};
    return true;
}
