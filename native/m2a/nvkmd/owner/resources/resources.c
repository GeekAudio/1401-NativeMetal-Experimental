#include "resources.h"
#include "../transport/transport.h"

#include "nvtypes.h"
#include "nvmisc.h"
#include "nvos.h"
#include "class/cl003e.h"
#include "class/cl0040.h"
#include "class/cl0080.h"
#include "class/cl2080.h"
#include "class/cl50a0.h"
#include "class/cl902d.h"
#include "class/cl90f1.h"
#include "class/cla140.h"
#include "class/clc461.h"
#include "class/clc56f.h"
#include "class/clc797.h"
#include "class/clc7b5.h"
#include "class/clc7c0.h"
#include "ctrl/ctrl0000/ctrl0000gpu.h"
#include "ctrl/ctrl0080/ctrl0080gpu.h"
#include "ctrl/ctrl0080/ctrl0080gr.h"
#include "ctrl/ctrl2080/ctrl2080fb.h"
#include "ctrl/ctrl2080/ctrl2080gr.h"
#include "ctrl/ctrl2080/ctrl2080mc.h"

#include <stdlib.h>

#include "nm3r_chip.inc"

enum nm3r_state { NM3R_OPENING, NM3R_READY, NM3R_EXPORTED, NM3R_STOPPED };

struct nm3r_range {
    uint64_t va_start, va_end;
};

struct nm3r_record {
    struct nm3r_bo bo;
    struct nm3_host_map mapping;
    uint64_t reserved, dma;
};

struct nm3r_device {
    struct nm3r_profile p;
    struct nm3r_range domain;
    struct nm3r_record records[NM3R_COUNT];
    struct nm3_host_map registers;
    uint32_t hUsermode;
    enum nm3r_state state;
    bool bar_covers_vram;
};

static bool has_class(const NV0080_CTRL_GPU_GET_CLASSLIST_V2_PARAMS *classes, NvU32 id)
{
    for (NvU32 i = 0; i < classes->numClasses; ++i)
        if (classes->classList[i] == id)
            return true;
    return false;
}

static bool query_profile(struct nm3r_device *d)
{
    struct nm3r_profile *pdev = &d->p;
    struct nm3_transport *t = pdev->t;
    NV2080_CTRL_MC_GET_ARCH_INFO_PARAMS arch = {0};
    NV0080_CTRL_GPU_GET_CLASSLIST_V2_PARAMS classes = {0};
#include "nm3r_sm.inc"
#include "nm3r_bars.inc"
    if (!nm3_transport_ctrl(t, pdev->hSubdevice, NV2080_CTRL_CMD_MC_GET_ARCH_INFO,
                            &arch, sizeof(arch)) ||
        arch.architecture != NV2080_CTRL_MC_ARCH_INFO_ARCHITECTURE_GA100 ||
        arch.implementation != NV2080_CTRL_MC_ARCH_INFO_IMPLEMENTATION_GA102 ||
        !nm3_transport_ctrl(t, pdev->hDevice, NV0080_CTRL_CMD_GR_GET_INFO_V2,
                            &grGetInfoParams, sizeof(grGetInfoParams)) ||
        grGetInfoParams.grInfoListSize != 3 ||
        grGetInfoParams.grInfoList[0].index != NV0080_CTRL_GR_INFO_INDEX_SM_VERSION ||
        grGetInfoParams.grInfoList[0].data != NV2080_CTRL_GR_INFO_SM_VERSION_8_6 ||
        nvkmd_nvrm_sm_for_chipset((uint16_t)(arch.architecture | arch.implementation),
                                  grGetInfoParams.grInfoList[0].data) != 86)
        return false;
    if (!nm3_transport_ctrl(t, pdev->hDevice, NV0080_CTRL_CMD_GPU_GET_CLASSLIST_V2,
                            &classes, sizeof(classes)) ||
        !classes.numClasses || classes.numClasses > NV0080_CTRL_GPU_CLASSLIST_MAX_SIZE)
        return false;
    const NvU32 required[] = { AMPERE_CHANNEL_GPFIFO_A, AMPERE_COMPUTE_B,
                                AMPERE_DMA_COPY_B, TURING_USERMODE_A, AMPERE_B,
                                FERMI_TWOD_A, KEPLER_INLINE_TO_MEMORY_B };
    for (size_t i = 0; i < sizeof(required) / sizeof(*required); ++i)
        if (!has_class(&classes, required[i]))
            return false;
    pdev->fifo_class = AMPERE_CHANNEL_GPFIFO_A;
    pdev->compute_class = AMPERE_COMPUTE_B;
    pdev->copy_class = AMPERE_DMA_COPY_B;
    if (!nm3_transport_ctrl(t, pdev->hSubdevice, NV2080_CTRL_CMD_FB_GET_INFO_V2,
                            &fbGetInfoParams, sizeof(fbGetInfoParams)) ||
        fbGetInfoParams.fbInfoListSize != 2 ||
        fbGetInfoParams.fbInfoList[0].index != NV2080_CTRL_FB_INFO_INDEX_RAM_SIZE ||
        fbGetInfoParams.fbInfoList[1].index != NV2080_CTRL_FB_INFO_INDEX_BAR1_SIZE ||
        !fbGetInfoParams.fbInfoList[0].data || !fbGetInfoParams.fbInfoList[1].data)
        return false;
    d->bar_covers_vram = fbGetInfoParams.fbInfoList[1].data >= fbGetInfoParams.fbInfoList[0].data;
    return true;
}

static bool map_valid(const struct nm3_host_map *m, const struct nm3r_profile *p, uint64_t n)
{
    return m->owner == p->t && m->generation == p->generation && m->ticket &&
           m->address && m->size == n && !((uintptr_t)m->address & 4095) &&
           (uintptr_t)m->address <= UINTPTR_MAX - m->size;
}

static bool create_domain(struct nm3r_device *d)
{
    struct nm3r_profile *p = &d->p;
    struct nm3r_range returned = {0};
    struct nm3r_range *pdev = &returned;
    struct nm3r_range *dev = &d->domain;
#include "nm3r_range.inc"
    if (!nm3_transport_alloc(p->t, p->hDevice, &p->hVaSpace, FERMI_VASPACE_A, &vaSpaceParams) ||
        vaSpaceParams.vaBase < UINT64_C(0x200000000) ||
        vaSpaceParams.vaSize <= vaSpaceParams.vaBase ||
        vaSpaceParams.vaSize > NVK_SPARSE_ADDR_SPACE_SIZE)
        return false;
    returned.va_start = vaSpaceParams.vaBase;
    returned.va_end = vaSpaceParams.vaSize;
#include "nm3r_limits.inc"
    return true;
}

static bool create_device(struct nm3r_device *d)
{
    struct nm3r_profile *pdev = &d->p;
    struct nm3_transport *t = pdev->t;
    uint32_t gpu;
    if (!nm3_transport_card(t, &gpu) ||
        !nm3_transport_alloc(t, 0, &pdev->hClient, NV01_ROOT_CLIENT, NULL))
        return false;
    NV0000_CTRL_GPU_GET_ID_INFO_V2_PARAMS idInfoParams = {
        .gpuId = gpu, .deviceInstance = UINT32_MAX, .subDeviceInstance = UINT32_MAX
    };
    if (!nm3_transport_ctrl(t, pdev->hClient, NV0000_CTRL_CMD_GPU_GET_ID_INFO_V2,
                            &idInfoParams, sizeof(idInfoParams)) ||
        idInfoParams.gpuId != gpu || idInfoParams.deviceInstance == UINT32_MAX ||
        idInfoParams.subDeviceInstance == UINT32_MAX)
        return false;
#include "nm3r_objects.inc"
    if (!nm3_transport_alloc(t, pdev->hClient, &pdev->hDevice, NV01_DEVICE_0, &ap0080) ||
        !nm3_transport_alloc(t, pdev->hDevice, &pdev->hSubdevice, NV20_SUBDEVICE_0, &ap2080) ||
        !query_profile(d) ||
        !nm3_transport_alloc(t, pdev->hSubdevice, &d->hUsermode, TURING_USERMODE_A, NULL) ||
        !nm3_transport_map_cpu(t, pdev->hSubdevice, d->hUsermode, 0, 4096,
                               NM3_MAP_REGISTERS, 0, &d->registers) ||
        !map_valid(&d->registers, pdev, 4096))
        return false;
    pdev->usermode = d->registers.address;
    pdev->usermode_bytes = d->registers.size;
    return create_domain(d);
}

static bool allocate_phys(struct nm3r_device *d, struct nm3r_record *r,
                          uint64_t size_B, uint64_t align_B)
{
    struct nm3r_profile *pdev = &d->p;
    const bool isSystemMem = !r->bo.local;
#include "nm3r_phys.inc"
    const NvU32 location = DRF_VAL(OS32, _ATTR, _LOCATION, params.attr);
    if (!nm3_transport_alloc(pdev->t, pdev->hDevice, &r->bo.phys, hClass, &params) ||
        params.owner != pdev->hClient || params.type != NVOS32_TYPE_IMAGE ||
        params.alignment != align_B || params.format != 0 ||
        DRF_VAL(OS32, _ATTR, _LOCATION, params.attr) != location ||
        params.size < size_B || params.size > SIZE_MAX || (params.size & 4095))
        return false;
    r->bo.span = (size_t)params.size;
    return true;
}

static bool allocate_va(struct nm3r_device *d, struct nm3r_record *r, uint64_t align_B,
                        uint64_t ceiling)
{
    struct nm3r_profile *pdev = &d->p;
    const uint64_t size_B = r->bo.span;
#include "nm3r_virt.inc"
    if (!nm3_transport_alloc(pdev->t, pdev->hDevice, &r->bo.virt, NV50_MEMORY_VIRTUAL, &params))
        return false;
    r->reserved = params.offset;
    if (params.owner != pdev->hClient || params.hVASpace != pdev->hVaSpace ||
        params.type != NVOS32_TYPE_IMAGE || params.size != size_B || params.format != 0 ||
        params.alignment != align_B || (params.offset & (align_B - 1)) ||
        params.offset < d->domain.va_start || params.offset >= d->domain.va_end ||
        size_B > d->domain.va_end - params.offset ||
        params.offset >= ceiling || size_B > ceiling - params.offset)
        return false;
    const bool isSystemMem = !r->bo.local;
#include "nm3r_dma.inc"
    if (!nm3_transport_map_dma(pdev->t, pdev->hDevice, r->bo.virt, r->bo.phys,
                               0, size_B, gpuMapFlags, &r->dma) || r->dma != r->reserved)
        return false;
    r->bo.va = r->dma;
    return true;
}

static bool disjoint(uint64_t a, size_t a_bytes, uint64_t b, size_t b_bytes)
{
    return a < b ? b - a >= a_bytes : a - b >= b_bytes;
}

static bool separate(const struct nm3r_device *d, unsigned role)
{
    const struct nm3r_bo *b = &d->records[role].bo;
    if (b->cpu && !disjoint((uintptr_t)b->cpu, b->cpu_span,
                            (uintptr_t)d->registers.address, d->registers.size))
        return false;
    for (unsigned i = 0; i < role; ++i) {
        const struct nm3r_bo *other = &d->records[i].bo;
        if (b->phys == other->phys || b->phys == other->virt ||
            b->virt == other->phys || b->virt == other->virt ||
            !disjoint(b->va, b->span, other->va, other->span) ||
            (b->cpu && other->cpu && !disjoint((uintptr_t)b->cpu, b->cpu_span,
                                               (uintptr_t)other->cpu, other->cpu_span)))
            return false;
    }
    return b->phys && b->virt && b->phys != b->virt;
}

static bool allocate_record(struct nm3r_device *d, unsigned role)
{
    struct nm3r_record *r = &d->records[role];
    r->bo.local = role == NM2A_PROGRAM || (role == NM3R_USERD && d->bar_covers_vram);
    uint64_t size = 4096, align = 4096;
    if (role == NM3R_USERD) { size = 0x80000; align = 0x10000; }
    if (role == NM3R_FIFO) size = 0x40000;
    if (role == NM3R_TAIL) size = 0x10000;
    if (r->bo.local && size < 65536) size = 65536;
    const uint64_t va_align = r->bo.local && align < 65536 ? 65536 : align;
    const bool low = role == NM2A_QMD || role == NM2A_PUSH || role == NM2A_TIMELINE ||
                     role == NM3R_UPLOAD || role == NM3R_TAIL || role == NM3R_SEM;
    if (!allocate_phys(d, r, size, align) ||
        !allocate_va(d, r, va_align, UINT64_C(1) << (low ? 40 : 49)))
        return false;
    if (role != NM2A_PROGRAM) {
        const enum nm3_map_kind kind = r->bo.local ? NM3_MAP_LOCAL : NM3_MAP_GART;
        const NvU32 flags = r->bo.local ? 0 : DRF_DEF(OS33, _FLAGS, _MAPPING, _DIRECT);
        if (!nm3_transport_map_cpu(d->p.t, d->p.hSubdevice, r->bo.phys, 0, r->bo.span,
                                   kind, flags, &r->mapping) ||
            !map_valid(&r->mapping, &d->p, r->bo.span))
            return false;
        r->bo.cpu = r->mapping.address;
        r->bo.cpu_span = r->mapping.size;
    }
    return separate(d, role);
}

bool nm3r_open(struct nm3r_device **out, struct nm3_transport *t, uint64_t generation)
{
    if (!out || *out || !t || !generation)
        return false;
    struct nm3r_device *d = calloc(1, sizeof(*d));
    if (!d)
        return false;
    *out = d;
    d->p.t = t;
    d->p.generation = generation;
    if (!create_device(d))
        return false;
    for (unsigned i = 0; i < NM3R_COUNT; ++i)
        if (!allocate_record(d, i))
            return false;
    d->state = NM3R_READY;
    return true;
}

const struct nm3r_profile *nm3r_profile(const struct nm3r_device *d)
{
    return d && (d->state == NM3R_READY || d->state == NM3R_EXPORTED) ? &d->p : NULL;
}

const struct nm3r_bo *nm3r_bo(const struct nm3r_device *d, unsigned role)
{
    return role < NM3R_COUNT && nm3r_profile(d) ? &d->records[role].bo : NULL;
}

static struct nvmtl_compute_bo_view view(const struct nm3r_device *d, unsigned index)
{
    const struct nm3r_bo *b = &d->records[index].bo;
    return (struct nvmtl_compute_bo_view) {
        .allocation = { .space = {d->p.hVaSpace, d->p.generation}, .gpu_va = b->va, .bytes = b->span },
        .bo_id = b->phys, .cpu_base = b->cpu, .mapped_bytes = b->cpu_span
    };
}

bool nm3r_job(struct nm3r_device *d, struct nm3_memory *m)
{
    if (!d || d->state != NM3R_READY)
        return false;
    d->state = NM3R_STOPPED;
    if (!m || m->abi != NM3_ABI || m->bytes != sizeof(*m) ||
        m->job.device.id.generation != d->p.generation ||
        m->job.device.id.space != d->p.hVaSpace ||
        m->queue_sem_id != d->records[NM3R_SEM].bo.phys ||
        m->queue_sem_va != d->records[NM3R_SEM].bo.va)
        return false;
    for (unsigned i = 0; i < NM2A_COUNT; ++i)
        m->job.bo[i] = view(d, i);
    m->stage = view(d, NM3R_STAGE);
    m->upload = view(d, NM3R_UPLOAD);
    d->state = NM3R_EXPORTED;
    return true;
}

static bool free_record(struct nm3r_device *d, struct nm3r_record *r)
{
    const struct nm3r_profile *p = &d->p;
    if (r->mapping.address && !nm3_transport_unmap_cpu(p->t, &r->mapping))
        return false;
    r->bo.cpu = NULL;
    r->bo.cpu_span = 0;
    if (!nm3_transport_unmap_dma(p->t, p->hDevice, r->bo.virt, r->bo.phys, 0, r->dma))
        return false;
    r->dma = r->bo.va = 0;
    if (!nm3_transport_free(p->t, p->hDevice, r->bo.virt))
        return false;
    r->bo.virt = 0;
    if (!nm3_transport_free(p->t, p->hDevice, r->bo.phys))
        return false;
    r->bo.phys = 0;
    return true;
}

static bool drop_handle(struct nm3_transport *t, uint32_t parent, uint32_t *object)
{
    if (!nm3_transport_free(t, parent, *object))
        return false;
    *object = 0;
    return true;
}

bool nm3r_release(struct nm3r_device **owner)
{
    if (!owner || !*owner || (*owner)->state != NM3R_EXPORTED)
        return false;
    struct nm3r_device *d = *owner;
    struct nm3r_profile *p = &d->p;
    d->state = NM3R_STOPPED;
    for (unsigned i = NM3R_COUNT; i > 0; --i)
        if (!free_record(d, &d->records[i - 1]))
            return false;
    if (!drop_handle(p->t, p->hDevice, &p->hVaSpace) ||
        !nm3_transport_unmap_cpu(p->t, &d->registers) ||
        !drop_handle(p->t, p->hSubdevice, &d->hUsermode) ||
        !drop_handle(p->t, p->hDevice, &p->hSubdevice) ||
        !drop_handle(p->t, p->hClient, &p->hDevice) ||
        !drop_handle(p->t, 0, &p->hClient))
        return false;
    free(d);
    *owner = NULL;
    return true;
}
