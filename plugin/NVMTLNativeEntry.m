#if !defined(NVMTL_M2_MANAGED)
#error Only the disabled managed build is available
#endif
#if defined(NVMTL_M2_MANAGED)
#if NVMTL_M2_MANAGED != 1 || !defined(NVMTL_M2_WITH_SESSION) || NVMTL_M2_WITH_SESSION != 1 || \
    defined(NVMTL_M2A_STATIC) || defined(NVMTL_M2_ZERO_LOAD)
#error "Private managed Metal requires an exclusive session"
#endif
#include "../native/m2a/nvkmd/policy.h"
#endif
#import "NVMTLNativeLibrary.m"
#import "NVMTLNativePipeline.m"
#import <IOKit/IOKitLib.h>
#include <sys/sysctl.h>
#include <stdarg.h>
#include "nvmtl_card_select.h"
#include "nvmtl_os_major.h"

@interface MTLIOAccelDevice : NSObject
- (instancetype)initWithAcceleratorPort:(mach_port_t)port;
@end
@protocol MTLDeviceSPI <NSObject> @end
@interface NVMTLDevice : MTLIOAccelDevice <MTLDevice, MTLDeviceSPI>
@end

@protocol NVMTLM2Session <NSObject>
@property(nonatomic, readonly) uint64_t registryID;
- (NSData *)executeComputeCopy:(NVMTLM2ComputeState *)state input:(NSData *)input error:(NSError **)error;
@property(nonatomic, readonly) NVMTLM2Compiler *compiler;
@end

#import "NVMTLNativeCompute.m"

#if defined(NVMTL_M2_WITH_SESSION)
extern id<NVMTLM2Session> nvmtl_m2_open_session(id<MTLDevice> owner, uint64_t registry, uint16_t pci);
#endif

__attribute__((format(printf, 1, 2)))
static BOOL nvmtl_m2_reject(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    fprintf(stderr, "native-only: admission denied ");
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
    return NO;
}

static uint64_t nvmtl_m2_requested_registry(const char *mode, const char *value, const char *process)
{
    if (!mode || strcmp(mode, "native-only")) return nvmtl_m2_reject("request.mode");
    if (!value || !*value) return nvmtl_m2_reject("request.registry.missing");
    if (!process || strcmp(process, "nvmtltest")) return nvmtl_m2_reject("request.process");
    uint64_t n = 0;
    for (; *value; value++) {
        unsigned digit = (unsigned)(*value - '0');
        if (digit > 9) return nvmtl_m2_reject("request.registry.nondecimal");
        if (n > (UINT64_MAX - digit) / 10) return nvmtl_m2_reject("request.registry.overflow");
        n = n * 10 + digit;
    }
    if (!n) return nvmtl_m2_reject("request.registry.zero");
    return n;
}

static uint64_t nvmtl_m2_registry;
#if defined(NVMTL_M2A_STATIC) || defined(NVMTL_M2_MANAGED)
static uint64_t nvmtl_m2_parent;
#endif
__attribute__((constructor)) static void nvmtl_m2_select(void)
{
    nvmtl_m2_registry = nvmtl_m2_requested_registry(getenv("NVMTL_M2_MODE"),
                                                   getenv("NVMTL_M2_REGISTRY_ID"), getprogname());
}

static BOOL nvmtl_m2_pci_matches(io_registry_entry_t pci, CFStringRef key, const char *field, uint16_t expected)
{
    CFTypeRef data = IORegistryEntryCreateCFProperty(pci, key, kCFAllocatorDefault, 0);
    if (!data) return nvmtl_m2_reject("pci.%s.missing", field);
    BOOL ok = NO;
    if (CFGetTypeID(data) != CFDataGetTypeID()) {
        nvmtl_m2_reject("pci.%s.type actual=%lu expected=CFData", field, (unsigned long)CFGetTypeID(data));
    } else if (CFDataGetLength((CFDataRef)data) < 2) {
        nvmtl_m2_reject("pci.%s.short bytes=%ld", field, (long)CFDataGetLength((CFDataRef)data));
    } else {
        uint16_t actual = nvmtl_m2_le(CFDataGetBytePtr((CFDataRef)data), 2);
        ok = actual == expected;
        if (!ok) nvmtl_m2_reject("pci.%s.mismatch actual=0x%04x expected=0x%04x", field, actual, expected);
    }
    CFRelease(data);
    return ok;
}

static BOOL nvmtl_m2_count(const char *name, unsigned expected)
{
    CFMutableDictionaryRef match = IOServiceMatching(name);
    if (!match) return nvmtl_m2_reject("services.%s.dictionary", name);
    io_iterator_t it = MACH_PORT_DEAD;
    kern_return_t rc = IOServiceGetMatchingServices(kIOMainPortDefault, match, &it);
    if (rc != KERN_SUCCESS) return nvmtl_m2_reject("services.%s.query kr=0x%x", name, rc);
    unsigned count = 0;
    if (it != IO_OBJECT_NULL) {
        if (!MACH_PORT_VALID(it)) return nvmtl_m2_reject("services.%s.dead", name);
        for (io_service_t s; (s = IOIteratorNext(it)); IOObjectRelease(s)) count++;
        BOOL valid = IOIteratorIsValid(it);
        IOObjectRelease(it);
        if (!valid) return nvmtl_m2_reject("services.%s.invalid count=%u", name, count);
    }
    if (count != expected) return nvmtl_m2_reject("services.%s.count actual=%u expected=%u", name, count, expected);
    fprintf(stderr, "native-only: services.%s count=%u iterator=%s\n", name, count,
            it == IO_OBJECT_NULL ? "null" : "valid");
    return YES;
}

static BOOL nvmtl_m2_admit(mach_port_t port, uint64_t registry)
{
#if defined(NVMTL_M2_MANAGED)
    if (!nm3_policy.allow_device || nm3_policy.abi != NM3_ABI)
        return nvmtl_m2_reject("managed.device.disabled");
    if (registry != nm3_policy.endpoint.accelerator)
        return nvmtl_m2_reject("managed.accelerator.mismatch");
#endif
    if (!registry) return nvmtl_m2_reject("request.registry.unavailable");
    if (!MACH_PORT_VALID(port)) return nvmtl_m2_reject("accelerator.port");
    if (!IOObjectConformsTo(port, "NVAccel")) return nvmtl_m2_reject("accelerator.class expected=NVAccel");
    uint64_t actual = 0;
    kern_return_t rc = IORegistryEntryGetRegistryEntryID(port, &actual);
    if (rc != KERN_SUCCESS) return nvmtl_m2_reject("accelerator.registry.read kr=0x%x", rc);
    if (actual != registry) return nvmtl_m2_reject("accelerator.registry.mismatch actual=%llu expected=%llu", actual, registry);
    io_registry_entry_t pci = 0;
    rc = IORegistryEntryGetParentEntry(port, kIOServicePlane, &pci);
    if (rc != KERN_SUCCESS) return nvmtl_m2_reject("pci.parent.read kr=0x%x", rc);
    if (!MACH_PORT_VALID(pci)) return nvmtl_m2_reject("pci.parent.port");
    BOOL matches = IOObjectConformsTo(pci, "IOPCIDevice");
    if (!matches) nvmtl_m2_reject("pci.parent.class expected=IOPCIDevice");
    else matches = nvmtl_m2_pci_matches(pci, CFSTR("vendor-id"), "vendor", 0x10de) &&
                   nvmtl_m2_pci_matches(pci, CFSTR("device-id"), "device", 0x2206);
#if defined(NVMTL_M2A_STATIC) || defined(NVMTL_M2_MANAGED)
    if (matches) {
        uint64_t parent = 0, previous = 0;
        matches = IORegistryEntryGetRegistryEntryID(pci, &parent) == KERN_SUCCESS &&
                  parent && parent != registry &&
                  (__atomic_compare_exchange_n(&nvmtl_m2_parent, &previous, parent, false,
                                               __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) || previous == parent);
#if defined(NVMTL_M2_MANAGED)
        matches = matches && parent == nm3_policy.endpoint.parent;
#endif
        if (!matches) nvmtl_m2_reject("pci.parent.registry");
    }
#endif
    IOObjectRelease(pci);
    if (!matches) return NO;
    char product[32] = {0}, kernel[32] = {0};
    size_t p = sizeof(product) - 1, k = sizeof(kernel) - 1;
    if (sysctlbyname("kern.osproductversion", product, &p, NULL, 0)) product[0] = 0;
    if (sysctlbyname("kern.osrelease", kernel, &k, NULL, 0)) kernel[0] = 0;
    int major = nvmtl_os_major_from(product, kernel);
    if (major < 15 || major > 26) return nvmtl_m2_reject("os.major actual=%d expected=15..26", major);
    if (!nvmtl_m2_count("NVAccel", 1) || !nvmtl_m2_count("NMXAccel", 0)) return NO;
    int wanted = nvmtl_card_for(getenv("NVMTL_CARD"), getprogname());
    if (!nvmtl_card_accept(1, wanted, -1, 0)) return nvmtl_m2_reject("request.card ordinal=%d expected=0", wanted);
    return YES;
}

static BOOL nvmtl_m2_owns(id<MTLDevice> device, id<MTLFunction> fn, MTLFunctionType type)
{
    return [(id)fn isMemberOfClass:NVMTLM2Function.class] && fn.device == device && fn.functionType == type;
}

@implementation NVMTLDevice {
    id<NVMTLM2Session> _session;
}
@dynamic registryID;
- (instancetype)initWithAcceleratorPort:(mach_port_t)port
{
    if (!nvmtl_m2_admit(port, nvmtl_m2_registry)) {
        (void)CFBridgingRetain(self);
        return nil;
    }
#if defined(NVMTL_M2_WITH_SESSION)
    self = [super initWithAcceleratorPort:port];
    if (!self) {
        nvmtl_m2_reject("metal.init");
        return nil;
    }
    if (![self respondsToSelector:@selector(registryID)]) {
        nvmtl_m2_reject("metal.registry.missing");
        return nil;
    }
    if (self.registryID != nvmtl_m2_registry) {
        nvmtl_m2_reject("metal.registry.mismatch actual=%llu expected=%llu", self.registryID, nvmtl_m2_registry);
        return nil;
    }
    _session = nvmtl_m2_open_session(self, self.registryID, 0x2206);
    if (!_session.compiler || _session.registryID != self.registryID) {
        fprintf(stderr, "native-only: failed to open matching session\n");
        return nil;
    }
    return self;
#else
    (void)CFBridgingRetain(self);
    fprintf(stderr, "native-only: compiler and RM session unavailable\n");
    return nil;
#endif
}
- (NSString *)name { return @"NVIDIA GeForce RTX 3080 (NVMTL native-only)"; }
- (id<MTLCommandQueue>)newCommandQueue { return [self newCommandQueueWithMaxCommandBufferCount:64]; }
- (id<MTLCommandQueue>)newCommandQueueWithMaxCommandBufferCount:(NSUInteger)count
{
    if (!_session || !count) return nil;
    return [[NVMTLM2Queue alloc] initWithDevice:self session:_session];
}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options
{
    if (length != NVMTLM2Span || options != MTLResourceStorageModeShared) return nil;
    return [[NVMTLM2Buffer alloc] initWithDevice:self bytes:NULL];
}
- (id<MTLBuffer>)newBufferWithBytes:(const void *)bytes length:(NSUInteger)length options:(MTLResourceOptions)options
{
    if (!bytes || length != NVMTLM2Span || options != MTLResourceStorageModeShared) return nil;
    return [[NVMTLM2Buffer alloc] initWithDevice:self bytes:bytes];
}
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError **)error
{
    return [[NVMTLM2Library alloc] initWithDevice:self data:data error:error];
}
- (id<MTLLibrary>)newLibraryWithURL:(NSURL *)url error:(NSError **)error
{
    if (!url.isFileURL) {
        if (error) *error = nvmtl_m2_error(3, @"Native Metal requires a local metallib");
        return nil;
    }
    NSData *data = [NSData dataWithContentsOfURL:url options:NSDataReadingMappedIfSafe error:error];
    if (!data) return nil;
    return [self newLibraryWithData:dispatch_data_create(data.bytes, data.length, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT)
                             error:error];
}
- (id<MTLLibrary>)newLibraryWithSource:(NSString *)source options:(MTLCompileOptions *)options error:(NSError **)error
{
    if (error) *error = nvmtl_m2_error(4, @"This native-only build requires precompiled AIR");
    return nil;
}
- (NVMTLM2Compiler *)nvmtlM2Compiler { return _session.compiler; }
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)fn error:(NSError **)error
{
    NVMTLM2Compiler *compiler = [self nvmtlM2Compiler];
    if (!compiler || !nvmtl_m2_owns(self, fn, MTLFunctionTypeKernel)) {
        if (error) *error = nvmtl_m2_error(5, @"Native compute session or kernel unavailable");
        return nil;
    }
    return [compiler newComputeState:(NVMTLM2Function *)fn error:error];
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor
                                                           error:(NSError **)error
{
    NVMTLM2Compiler *compiler = [self nvmtlM2Compiler];
    MTLRenderPipelineDescriptor *desc = [descriptor copy];
    if (!compiler || !nvmtl_m2_owns(self, desc.vertexFunction, MTLFunctionTypeVertex) ||
        !nvmtl_m2_owns(self, desc.fragmentFunction, MTLFunctionTypeFragment)) {
        if (error) *error = nvmtl_m2_error(6, @"Missing native graphics stages or mismatched device");
        return nil;
    }
    return [compiler newGraphicsState:desc error:error];
}
@end

#if defined(NVMTL_M2_MANAGED)
#import "NVMTLNativeManaged.m"
#endif
