#include "../../policy.h"
#include "transport.h"
#include "../../managed.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "nvmisc.h"
#include "nvos.h"
#include "nvstatus.h"
#include "nv_escape.h"
#include "nv-ioctl-numbers.h"
#include "nv-ioctl.h"
#include "nv-unix-nvos-params-wrappers.h"
#include "class/cl0002.h"
#include "class/cl003e.h"
#include "class/cl0040.h"
#include "class/cl0080.h"
#include "class/cl2080.h"
#include "class/cl2080_notification.h"
#include "class/cl50a0.h"
#include "class/cl90f1.h"
#include "class/cl9067.h"
#include "class/cla06c.h"
#include "class/clc461.h"
#include "class/clc56f.h"
#include "class/clc6b5.h"
#include "class/clc7b5.h"
#include "class/cl902d.h"
#include "class/clc797.h"
#include "class/cla140.h"
#include "class/clc7c0.h"
#include "alloc/alloc_channel.h"
#include "ctrl/ctrl0000/ctrl0000gpu.h"
#include "ctrl/ctrl0080/ctrl0080fifo.h"
#include "ctrl/ctrl0080/ctrl0080gr.h"
#include "ctrl/ctrl0080/ctrl0080gpu.h"
#include "ctrl/ctrl2080/ctrl2080fifo.h"
#include "ctrl/ctrl2080/ctrl2080fb.h"
#include "ctrl/ctrl2080/ctrl2080mc.h"
#include "ctrl/ctrla06f/ctrla06fgpfifo.h"
#include "ctrl/ctrlc36f.h"

enum { object_count = 96, map_count = 32, esc = 1, bind_fd = 3, map_caps = 7, forget_token = 8 };
enum transport_phase { opening, active, draining, retired, stopped };

struct connection {
    io_connect_t port;
    int fd;
    bool bound;
};

struct object {
    uint32_t id, parent, cls, phys, backing;
    uint64_t span, va, dma, bound_bytes;
};

struct mapping {
    struct connection conn;
    struct nm3_host_map view;
    uint32_t token, memory, device;
    void *stub;
    bool rm_mapped, vm_mapped, token_live;
};

struct nm3_transport {
    enum transport_phase phase;
    uint64_t generation;
    io_service_t service;
    struct connection ctl, dev;
    struct object objects[object_count];
    struct mapping maps[map_count];
    size_t used, mapped;
    uint32_t root, gpu_id;
    bool card_read;
};

static bool stop(struct nm3_transport *t)
{
    if (t)
        t->phase = stopped;
    return false;
}

static bool match_service(const char *name, io_service_t *unique)
{
    CFMutableDictionaryRef match = IOServiceMatching(name);
    io_iterator_t it = MACH_PORT_DEAD;
    if (!match || IOServiceGetMatchingServices(kIOMainPortDefault, match, &it) != KERN_SUCCESS)
        return false;
    if (it == IO_OBJECT_NULL)
        return unique == NULL;
    if (!MACH_PORT_VALID(it))
        return false;
    io_service_t first = IOIteratorNext(it);
    io_service_t second = first ? IOIteratorNext(it) : IO_OBJECT_NULL;
    bool ok = IOIteratorIsValid(it) && !second && (unique ? first != IO_OBJECT_NULL : first == IO_OBJECT_NULL);
    if (second)
        IOObjectRelease(second);
    IOObjectRelease(it);
    if (ok && unique)
        *unique = first;
    else if (first)
        IOObjectRelease(first);
    return ok;
}

static bool pci_property(io_registry_entry_t pci, CFStringRef key, uint32_t value)
{
    CFTypeRef data = IORegistryEntryCreateCFProperty(pci, key, kCFAllocatorDefault, 0);
    if (!data)
        return false;
    bool ok = CFGetTypeID(data) == CFDataGetTypeID() &&
              CFDataGetLength(data) == sizeof(value) &&
              memcmp(CFDataGetBytePtr(data), &value, sizeof(value)) == 0;
    CFRelease(data);
    return ok;
}

static bool verify_service(const struct nm3_transport *t, const struct nm2a_rm_endpoint *ep)
{
    uint64_t accel = 0, parent_id = 0;
    io_registry_entry_t parent = IO_OBJECT_NULL;
    bool ok = IOObjectConformsTo(t->service, "NVAccel") &&
              IORegistryEntryGetRegistryEntryID(t->service, &accel) == KERN_SUCCESS &&
              accel == ep->accelerator &&
              IORegistryEntryGetParentEntry(t->service, kIOServicePlane, &parent) == KERN_SUCCESS &&
              parent && IOObjectConformsTo(parent, "IOPCIDevice") &&
              IORegistryEntryGetRegistryEntryID(parent, &parent_id) == KERN_SUCCESS &&
              parent_id == ep->parent && pci_property(parent, CFSTR("vendor-id"), ep->vendor) &&
              pci_property(parent, CFSTR("device-id"), ep->device);
    if (parent)
        IOObjectRelease(parent);
    return ok;
}

static bool scalar(struct connection *conn, uint32_t selector, uint64_t value)
{
    return IOConnectCallScalarMethod(conn->port, selector, &value, 1, NULL, NULL) == KERN_SUCCESS;
}

static bool fresh(struct nm3_transport *t, struct connection *conn, uint32_t type)
{
    conn->fd = -1;
    if (IOServiceOpen(t->service, mach_task_self(), UINT32_C(0x4e560000) | type,
                      &conn->port) != KERN_SUCCESS || !conn->port)
        return stop(t);
    conn->fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (conn->fd < 0 || !scalar(conn, bind_fd, (uint64_t)conn->fd))
        return stop(t);
    conn->bound = true;
    return true;
}

static bool drop(struct nm3_transport *t, struct connection *conn)
{
    if (!conn->bound || conn->fd < 0 || !conn->port ||
        !scalar(conn, bind_fd, (uint64_t)(int64_t)-2))
        return stop(t);
    conn->bound = false;
    if (IOServiceClose(conn->port) != KERN_SUCCESS)
        return stop(t);
    conn->port = IO_OBJECT_NULL;
    if (close(conn->fd) != 0)
        return stop(t);
    conn->fd = -1;
    return true;
}

static bool call(struct nm3_transport *t, const struct connection *conn, uint64_t cmd,
                 const void *request, void *reply, size_t bytes)
{
    size_t received = bytes;
    const unsigned char *source = request;
    unsigned char *dest = reply;
    for (size_t i = 0; i < bytes; i++)
        dest[i] = (unsigned char)~source[i];
    switch (cmd) {
    case NV_ESC_RM_ALLOC: ((NVOS21_PARAMETERS *)reply)->status = UINT32_MAX; break;
    case NV_ESC_RM_FREE: ((NVOS00_PARAMETERS *)reply)->status = UINT32_MAX; break;
    case NV_ESC_RM_CONTROL: ((NVOS54_PARAMETERS *)reply)->status = UINT32_MAX; break;
    case NV_ESC_RM_MAP_MEMORY: ((nv_ioctl_nvos33_parameters_with_fd *)reply)->params.status = UINT32_MAX; break;
    case NV_ESC_RM_UNMAP_MEMORY: ((NVOS34_PARAMETERS *)reply)->status = UINT32_MAX; break;
    case NV_ESC_RM_MAP_MEMORY_DMA: ((NVOS46_PARAMETERS *)reply)->status = UINT32_MAX; break;
    case NV_ESC_RM_UNMAP_MEMORY_DMA: ((NVOS47_PARAMETERS *)reply)->status = UINT32_MAX; break;
    case NV_ESC_REGISTER_FD: break;
    case NV_ESC_CARD_INFO: ((nv_ioctl_card_info_t *)reply)->gpu_id = NV0000_CTRL_GPU_INVALID_ID; break;
    default: return stop(t);
    }
    if (!conn->port || !conn->bound || conn->fd < 0 ||
        IOConnectCallMethod(conn->port, esc, &cmd, 1, request, bytes, NULL, NULL,
                            reply, &received) != KERN_SUCCESS || received != bytes)
        return stop(t);
    return true;
}

bool nm3_transport_open(struct nm3_transport **out, const struct nm2a_rm_endpoint *ep, uint64_t generation)
{
    if (!nm3_policy.allow_device || !out || *out || !generation || !ep ||
        !ep->accelerator || !ep->parent || ep->accelerator != nm3_policy.endpoint.accelerator ||
        ep->parent != nm3_policy.endpoint.parent || ep->vendor != 0x10de || ep->device != 0x2206)
        return false;
    struct nm3_transport *t = calloc(1, sizeof(*t));
    if (!t)
        return false;
    *out = t;
    t->generation = generation;
    if (!match_service("NMXAccel", NULL) || !match_service("NVAccel", &t->service) ||
        !verify_service(t, ep) || !fresh(t, &t->ctl, 0) || !fresh(t, &t->dev, 1))
        return stop(t);
    nv_ioctl_register_fd_t request = { .ctl_fd = t->ctl.fd }, reply;
    if (!call(t, &t->dev, NV_ESC_REGISTER_FD, &request, &reply, sizeof(request)) ||
        reply.ctl_fd != request.ctl_fd)
        return stop(t);
    t->phase = active;
    return true;
}

bool nm3_transport_card(struct nm3_transport *t, uint32_t *gpu_id)
{
    if (!t || t->phase != active || !gpu_id || t->card_read)
        return stop(t);
    nv_ioctl_card_info_t request = { .gpu_id = NV0000_CTRL_GPU_INVALID_ID }, reply;
    if (!call(t, &t->ctl, NV_ESC_CARD_INFO, &request, &reply, sizeof(request)) ||
        reply.valid != NV_TRUE || reply.pci_info.vendor_id != 0x10de || reply.pci_info.device_id != 0x2206 ||
        reply.minor_number != 0 || reply.gpu_id == NV0000_CTRL_GPU_INVALID_ID)
        return stop(t);
    t->card_read = true;
    t->gpu_id = reply.gpu_id;
    *gpu_id = reply.gpu_id;
    return true;
}

static struct object *lookup(struct nm3_transport *t, uint32_t id)
{
    if (id)
        for (size_t i = 0; i < t->used; i++)
            if (t->objects[i].id == id)
                return &t->objects[i];
    return NULL;
}

static bool is_class(struct nm3_transport *t, uint32_t id, uint32_t cls)
{
    struct object *o = lookup(t, id);
    return o && o->cls == cls;
}

#include "objects.inc"
#include "mappings.inc"

bool nm3_transport_close(struct nm3_transport **owner)
{
    struct nm3_transport *t = owner ? *owner : NULL;
    if (!t || t->phase != retired || t->root)
        return stop(t);
    for (size_t i = 0; i < t->used; i++)
        if (t->objects[i].id)
            return stop(t);
    for (size_t i = 0; i < t->mapped; i++)
        if (t->maps[i].memory)
            return stop(t);
    if (!drop(t, &t->dev) || !drop(t, &t->ctl) || IOObjectRelease(t->service) != KERN_SUCCESS)
        return stop(t);
    free(t);
    *owner = NULL;
    return true;
}
