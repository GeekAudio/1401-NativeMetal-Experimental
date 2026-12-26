struct allocation_type {
    uint32_t cls, parent;
    size_t bytes;
};

static const struct allocation_type allocations[] = {
    { NV01_ROOT_CLIENT, 0, 0 },
    { NV01_DEVICE_0, NV01_ROOT_CLIENT, sizeof(NV0080_ALLOC_PARAMETERS) },
    { NV20_SUBDEVICE_0, NV01_DEVICE_0, sizeof(NV2080_ALLOC_PARAMETERS) },
    { TURING_USERMODE_A, NV20_SUBDEVICE_0, 0 },
    { FERMI_VASPACE_A, NV01_DEVICE_0, sizeof(NV_VASPACE_ALLOCATION_PARAMETERS) },
    { NV01_MEMORY_SYSTEM, NV01_DEVICE_0, sizeof(NV_MEMORY_ALLOCATION_PARAMS) },
    { NV01_MEMORY_LOCAL_USER, NV01_DEVICE_0, sizeof(NV_MEMORY_ALLOCATION_PARAMS) },
    { NV50_MEMORY_VIRTUAL, NV01_DEVICE_0, sizeof(NV_MEMORY_ALLOCATION_PARAMS) },
    { NV01_CONTEXT_DMA, NV01_DEVICE_0, sizeof(NV_CONTEXT_DMA_ALLOCATION_PARAMS) },
    { KEPLER_CHANNEL_GROUP_A, NV01_DEVICE_0, sizeof(NV_CHANNEL_GROUP_ALLOCATION_PARAMETERS) },
    { FERMI_CONTEXT_SHARE_A, KEPLER_CHANNEL_GROUP_A, sizeof(NV_CTXSHARE_ALLOCATION_PARAMETERS) },
    { AMPERE_CHANNEL_GPFIFO_A, KEPLER_CHANNEL_GROUP_A, sizeof(NV_CHANNEL_ALLOC_PARAMS) },
    { AMPERE_DMA_COPY_A, AMPERE_CHANNEL_GPFIFO_A, 0 },
    { AMPERE_DMA_COPY_B, AMPERE_CHANNEL_GPFIFO_A, 0 },
    { FERMI_TWOD_A, AMPERE_CHANNEL_GPFIFO_A, 0 },
    { AMPERE_B, AMPERE_CHANNEL_GPFIFO_A, 0 },
    { KEPLER_INLINE_TO_MEMORY_B, AMPERE_CHANNEL_GPFIFO_A, 0 },
    { AMPERE_COMPUTE_B, AMPERE_CHANNEL_GPFIFO_A, 0 }
};

static bool memory_type(uint32_t cls)
{
    return cls == NV01_MEMORY_SYSTEM || cls == NV01_MEMORY_LOCAL_USER || cls == NV50_MEMORY_VIRTUAL;
}

static bool is_our_allocation(struct nm3_transport *t, uint32_t cls, uint32_t parent, const void *params)
{
    if (memory_type(cls)) {
        const NV_MEMORY_ALLOCATION_PARAMS *p = params;
        return p->owner == t->root && p->size != 0 &&
               (cls != NV50_MEMORY_VIRTUAL || is_class(t, p->hVASpace, FERMI_VASPACE_A));
    }
    if (cls == NV01_DEVICE_0)
        return ((const NV0080_ALLOC_PARAMETERS *)params)->hClientShare == t->root;
    if (cls == NV01_CONTEXT_DMA) {
        const NV_CONTEXT_DMA_ALLOCATION_PARAMS *p = params;
        struct object *mem = lookup(t, p->hMemory);
        return mem && mem->cls == NV01_MEMORY_SYSTEM && mem->parent == parent &&
               p->offset <= p->limit && p->limit < mem->span;
    }
    if (cls == KEPLER_CHANNEL_GROUP_A)
        return is_class(t, ((const NV_CHANNEL_GROUP_ALLOCATION_PARAMETERS *)params)->hVASpace, FERMI_VASPACE_A);
    if (cls == FERMI_CONTEXT_SHARE_A)
        return is_class(t, ((const NV_CTXSHARE_ALLOCATION_PARAMETERS *)params)->hVASpace, FERMI_VASPACE_A);
    if (cls == AMPERE_CHANNEL_GPFIFO_A) {
        const NV_CHANNEL_ALLOC_PARAMS *p = params;
        struct object *share = lookup(t, p->hContextShare);
        struct object *userd = lookup(t, p->hUserdMemory[0]);
        struct object *group = lookup(t, parent);
        struct object *error = lookup(t, p->hObjectError);
        struct object *fifo = NULL;
        for (size_t i = 0; i < t->used; i++) {
            const struct object *v = &t->objects[i];
            if (v->id && v->cls == NV50_MEMORY_VIRTUAL && v->phys &&
                v->dma == p->gpFifoOffset && (uint64_t)p->gpFifoEntries * 8 <= v->bound_bytes)
                fifo = lookup(t, v->phys);
        }
        for (size_t i = 1; i < sizeof(p->hUserdMemory) / sizeof(p->hUserdMemory[0]); i++)
            if (p->hUserdMemory[i] || p->userdOffset[i])
                return false;
        return fifo && group && error && error->cls == NV01_CONTEXT_DMA &&
               fifo->cls == NV01_MEMORY_SYSTEM && fifo->parent == group->parent &&
               error->parent == group->parent && p->gpFifoEntries == 0x8000 && !p->hVASpace && share &&
               !p->hHandleVASpace && !p->hObjectBuffer && !p->userdOffset[0] &&
               p->engineType == NV2080_ENGINE_TYPE_GRAPHICS &&
               p->flags == DRF_DEF(OS04, _FLAGS, _PRIVILEGED_CHANNEL, _TRUE) &&
               share->parent == parent && share->cls == FERMI_CONTEXT_SHARE_A &&
               userd && (userd->cls == NV01_MEMORY_LOCAL_USER || userd->cls == NV01_MEMORY_SYSTEM) &&
               userd->parent == group->parent && userd->span >= 0x80000 &&
               userd != fifo && error->backing != userd->id && error->backing != fifo->id;
    }
    return true;
}

bool nm3_transport_alloc(struct nm3_transport *t, uint32_t parent, uint32_t *object,
                         uint32_t cls, void *params)
{
    if (!t || t->phase != active || !object || *object || t->used == object_count)
        return stop(t);
    if (!memory_type(cls))
        for (size_t i = 0; i < t->used; i++)
            if (t->objects[i].cls == cls)
                return stop(t);
    const struct allocation_type *type = NULL;
    for (size_t i = 0; i < sizeof(allocations) / sizeof(allocations[0]); i++)
        if (allocations[i].cls == cls)
            type = &allocations[i];
    if (!type || (type->bytes != 0) != (params != NULL) ||
        (type->parent ? !is_class(t, parent, type->parent) : (parent || t->root)) ||
        !is_our_allocation(t, cls, parent, params))
        return stop(t);
    void *nested = NULL;
    if (params) {
        nested = malloc(type->bytes);
        if (!nested)
            return stop(t);
        memcpy(nested, params, type->bytes);
    }
    NVOS21_PARAMETERS request = { .hRoot = t->root, .hObjectParent = parent, .hClass = cls,
                                  .pAllocParms = nested, .status = UINT32_MAX }, reply;
    bool ok = call(t, &t->ctl, NV_ESC_RM_ALLOC, &request, &reply, sizeof(request)) &&
              reply.hRoot == request.hRoot && reply.hObjectParent == parent && reply.hClass == cls &&
              reply.pAllocParms == nested && reply.paramsSize == request.paramsSize &&
              reply.status == NV_OK && reply.hObjectNew && reply.hObjectNew != UINT32_MAX &&
              !lookup(t, reply.hObjectNew);
    if (ok) {
        struct object *o = &t->objects[t->used++];
        *o = (struct object){ .id = reply.hObjectNew, .cls = cls, .parent = parent };
        if (memory_type(cls)) {
            const NV_MEMORY_ALLOCATION_PARAMS *r = nested, *in = params;
            ok = r->owner == in->owner && r->hVASpace == in->hVASpace &&
                 r->size >= in->size && r->size != 0;
            o->span = r->size;
            if (cls == NV50_MEMORY_VIRTUAL) {
                o->va = r->offset;
                ok = ok && o->va >= UINT64_C(0x200000000) && !(o->va & 4095) &&
                     o->span <= UINT64_MAX - o->va;
            }
        }
        if (cls == NV01_CONTEXT_DMA)
            o->backing = ((const NV_CONTEXT_DMA_ALLOCATION_PARAMS *)params)->hMemory;
        if (cls == NV01_ROOT_CLIENT)
            t->root = o->id;
        if (ok) {
            if (nested)
                memcpy(params, nested, type->bytes);
            *object = o->id;
        }
    }
    free(nested);
    return ok || stop(t);
}

struct control_type {
    uint32_t cmd, cls;
    size_t bytes;
};

static const struct control_type controls[] = {
    { NV0000_CTRL_CMD_GPU_GET_ID_INFO_V2, NV01_ROOT_CLIENT, sizeof(NV0000_CTRL_GPU_GET_ID_INFO_V2_PARAMS) },
    { NV2080_CTRL_CMD_MC_GET_ARCH_INFO, NV20_SUBDEVICE_0, sizeof(NV2080_CTRL_MC_GET_ARCH_INFO_PARAMS) },
    { NV0080_CTRL_CMD_GPU_GET_CLASSLIST_V2, NV01_DEVICE_0, sizeof(NV0080_CTRL_GPU_GET_CLASSLIST_V2_PARAMS) },
    { NV0080_CTRL_CMD_GR_GET_INFO_V2, NV01_DEVICE_0, sizeof(NV0080_CTRL_GR_GET_INFO_V2_PARAMS) },
    { NV2080_CTRL_CMD_FB_GET_INFO_V2, NV20_SUBDEVICE_0, sizeof(NV2080_CTRL_FB_GET_INFO_V2_PARAMS) },
    { NVA06F_CTRL_CMD_BIND, AMPERE_CHANNEL_GPFIFO_A, sizeof(NVA06F_CTRL_BIND_PARAMS) },
    { NVA06F_CTRL_CMD_GPFIFO_SCHEDULE, AMPERE_CHANNEL_GPFIFO_A, sizeof(NVA06F_CTRL_GPFIFO_SCHEDULE_PARAMS) },
    { NVC36F_CTRL_CMD_GPFIFO_SET_WORK_SUBMIT_TOKEN_NOTIF_INDEX, AMPERE_CHANNEL_GPFIFO_A, sizeof(NVC36F_CTRL_GPFIFO_SET_WORK_SUBMIT_TOKEN_NOTIF_INDEX_PARAMS) },
    { NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN, AMPERE_CHANNEL_GPFIFO_A, sizeof(NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN_PARAMS) }
};

static bool control(struct nm3_transport *t, uint32_t object, uint32_t cmd,
                    void *params, size_t bytes, bool input_only)
{
    void *nested = malloc(bytes);
    if (!nested)
        return stop(t);
    memcpy(nested, params, bytes);
    if (cmd == NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN)
        ((NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN_PARAMS *)nested)->workSubmitToken = UINT32_MAX;
    NVOS54_PARAMETERS request = { .hClient = t->root, .hObject = object, .cmd = cmd,
                                  .params = nested, .paramsSize = (NvU32)bytes, .status = UINT32_MAX }, reply;
    bool ok = call(t, &t->ctl, NV_ESC_RM_CONTROL, &request, &reply, sizeof(request)) &&
              reply.hClient == t->root && reply.hObject == object && reply.cmd == cmd &&
              reply.flags == request.flags && reply.params == nested && reply.paramsSize == bytes &&
              reply.status == NV_OK;
    if (ok && input_only)
        ok = memcmp(params, nested, bytes) == 0;
    if (ok && cmd == NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN)
        ok = ((NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN_PARAMS *)nested)->workSubmitToken != UINT32_MAX;
    if (ok && cmd == NV0000_CTRL_CMD_GPU_GET_ID_INFO_V2)
        ok = ((NV0000_CTRL_GPU_GET_ID_INFO_V2_PARAMS *)nested)->gpuId == t->gpu_id;
    if (ok)
        memcpy(params, nested, bytes);
    free(nested);
    return ok || stop(t);
}

bool nm3_transport_ctrl(struct nm3_transport *t, uint32_t object, uint32_t cmd, void *params, size_t bytes)
{
    if (!t || t->phase != active || !params ||
        (cmd == NV0000_CTRL_CMD_GPU_GET_ID_INFO_V2 &&
         (!t->card_read || bytes != sizeof(NV0000_CTRL_GPU_GET_ID_INFO_V2_PARAMS) ||
          ((NV0000_CTRL_GPU_GET_ID_INFO_V2_PARAMS *)params)->gpuId != t->gpu_id)))
        return stop(t);
    for (size_t i = 0; i < sizeof(controls) / sizeof(controls[0]); i++)
        if (cmd == controls[i].cmd && bytes == controls[i].bytes && is_class(t, object, controls[i].cls))
            return control(t, object, cmd, params, bytes, cmd == NVA06F_CTRL_CMD_BIND ||
                           cmd == NVA06F_CTRL_CMD_GPFIFO_SCHEDULE ||
                           cmd == NVC36F_CTRL_CMD_GPFIFO_SET_WORK_SUBMIT_TOKEN_NOTIF_INDEX);
    return stop(t);
}

bool nm3_transport_idle_disable(struct nm3_transport *t, uint32_t device, uint32_t subdevice, uint32_t channel,
                                uint64_t generation, uint32_t timeout_us, bool *idle, bool *disabled)
{
    if (idle)
        *idle = false;
    if (disabled)
        *disabled = false;
    if (!t || t->phase != active || t->generation != generation || !timeout_us || !idle ||
        !disabled || idle == disabled || !is_class(t, device, NV01_DEVICE_0) ||
        !is_class(t, subdevice, NV20_SUBDEVICE_0) || !is_class(t, channel, AMPERE_CHANNEL_GPFIFO_A))
        return stop(t);
    struct object *group = lookup(t, lookup(t, channel)->parent);
    if (!group || group->cls != KEPLER_CHANNEL_GROUP_A || group->parent != device ||
        lookup(t, subdevice)->parent != device || lookup(t, device)->parent != t->root)
        return stop(t);
    t->phase = draining;
    const NvU32 engines = NVOS30_FLAGS_IDLE_PUSH_BUFFER | NVOS30_FLAGS_IDLE_CACHE1 | NVOS30_FLAGS_IDLE_ALL_ENGINES;
    NV0080_CTRL_FIFO_IDLE_CHANNELS_PARAMS idle_req = {
        .numChannels = 1, .hChannels = {channel}, .timeout = timeout_us,
        .flags = DRF_NUM(OS30, _FLAGS, _IDLE, engines) | DRF_DEF(OS30, _FLAGS, _CHANNEL, _LIST) |
                 DRF_DEF(OS30, _FLAGS, _BEHAVIOR, _SLEEP)
    };
    if (!control(t, device, NV0080_CTRL_CMD_FIFO_IDLE_CHANNELS, &idle_req, sizeof(idle_req), true))
        return false;
    *idle = true;
    NV2080_CTRL_FIFO_DISABLE_CHANNELS_PARAMS disable_req = {
        .bDisable = NV_TRUE, .numChannels = 1, .bOnlyDisableScheduling = NV_FALSE, .bRewindGpPut = NV_FALSE,
        .pRunlistPreemptEvent = NULL, .hClientList = {t->root}, .hChannelList = {channel}
    };
    if (!control(t, subdevice, NV2080_CTRL_CMD_FIFO_DISABLE_CHANNELS, &disable_req, sizeof(disable_req), true))
        return false;
    *disabled = true;
    t->phase = retired;
    return true;
}

bool nm3_transport_free(struct nm3_transport *t, uint32_t parent, uint32_t object)
{
    if (!t || t->phase != retired)
        return stop(t);
    struct object *o = lookup(t, object);
    if (!o || o->parent != parent || o->phys)
        return stop(t);
    for (size_t i = 0; i < t->used; i++)
        if (t->objects[i].id && (t->objects[i].phys == object || t->objects[i].parent == object ||
                                 t->objects[i].backing == object))
            return stop(t);
    for (size_t i = 0; i < t->mapped; i++)
        if (t->maps[i].memory == object || t->maps[i].device == object)
            return stop(t);
    NVOS00_PARAMETERS request = { .hRoot = t->root, .hObjectOld = object, .status = UINT32_MAX }, reply;
    if (!call(t, &t->ctl, NV_ESC_RM_FREE, &request, &reply, sizeof(request)) ||
        reply.hRoot != t->root || reply.hObjectOld != object ||
        reply.hObjectParent != request.hObjectParent || reply.status != NV_OK)
        return stop(t);
    if (o->cls == NV01_ROOT_CLIENT)
        t->root = 0;
    *o = (struct object){0};
    return true;
}
