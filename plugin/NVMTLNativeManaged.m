/* Included only by the private native Metal target. No fixture loader. */
#include <nvmtl_m2a_reference.h>
#include <nvmtl_managed_profile.h>
#include "../native/m2a/nvkmd/profile.h"

@interface NVMTLManagedSession : NSObject <NVMTLM2Session>
@property(nonatomic, readonly) uint64_t registryID;
@property(nonatomic, readonly) NVMTLM2Compiler *compiler;
@end

@implementation NVMTLManagedSession {
    BOOL _consumed, _submit;
    NSData *_metadata;
}

- (instancetype)initWithRegistry:(uint64_t)registry
{
    if (!(self = [super init]) || nm3_policy.abi != NM3_ABI ||
        registry != nm3_policy.endpoint.accelerator) return nil;
    NSData *bytes = [NSData dataWithBytes:nm3_profile length:sizeof(nm3_profile)];
    NSDictionary *p = [NSPropertyListSerialization propertyListWithData:bytes
                          options:NSPropertyListImmutable format:NULL error:NULL];
    if (!nm3_closed_profile(p) || [p[@"base"] unsignedLongLongValue] != NM3_BASE ||
        ![p[@"private_files"] isKindOfClass:NSDictionary.class]) return nil;
    _submit = [p[@"submit"] boolValue];
    NSDictionary *tools = p[@"toolchain"], *files = p[@"private_files"];
    if (![tools isKindOfClass:NSDictionary.class] || files.count != 11) return nil;
    for (NSString *path in files) {
        if (!path.isAbsolutePath ||
            ![nvmtl_m2_digest([NSData dataWithContentsOfFile:path]) isEqual:files[path]]) return nil;
    }
    for (NSString *key in @[@"python", @"worker", @"decoder", @"backend"]) {
        NSString *path = p[key];
        NSString *digest = [key isEqual:@"python"] ? @"python_executable_sha256" :
                           [key stringByAppendingString:@"_sha256"];
        if (![path isKindOfClass:NSString.class] || !path.isAbsolutePath ||
            ![nvmtl_m2_digest([NSData dataWithContentsOfFile:path]) isEqual:tools[digest]]) return nil;
    }
    _metadata = [p[@"compute_abi"] copy];
    _registryID = registry;
    NVAirCompilerClient *client = [[NVAirCompilerClient alloc] initWithPython:p[@"python"] script:p[@"worker"]
                                decoder:p[@"decoder"] backend:p[@"backend"] scratch:p[@"scratch"]];
    _compiler = [[NVMTLM2Compiler alloc] initWithClient:client pinnedToolchain:tools reviewedComputeLayout:p[@"layout"]];
    return _compiler ? self : nil;
}

- (NSData *)executeComputeCopy:(NVMTLM2ComputeState *)state input:(NSData *)input error:(NSError **)error
{
    @synchronized(self) {
        if (_consumed || !nm3_may_submit(_submit)) {
            if (error) *error = nvmtl_m2_error(NM3_BLOCKED, @"Managed device disabled or already consumed");
            return nil;
        }
        _consumed = YES;
    }
    NSData *receipt = [NSData dataWithBytes:nvmtl_m2a_reference length:sizeof(nvmtl_m2a_reference)];
    NSDictionary *expected = [NSPropertyListSerialization propertyListWithData:receipt
                                options:NSPropertyListImmutable format:NULL error:NULL];
    NSDictionary *artifact = state.artifact;
    NSData *code = artifact[@"code"], *nir = artifact[@"nir"];
    if (!state.reviewedCompute || state.device.registryID != _registryID ||
        ![state.label isEqual:@"c_main"] || input.length != NVMTLM2Span ||
        ![expected isKindOfClass:NSDictionary.class] || ![artifact isEqualToDictionary:expected] ||
        ![code isKindOfClass:NSData.class] || ![nir isKindOfClass:NSData.class]) {
        if (error) *error = nvmtl_m2_error(16, @"Managed compute receipt or input mismatch");
        return nil;
    }
    const struct nm2a_rm_endpoint ep = {_registryID,
        __atomic_load_n(&nvmtl_m2_parent, __ATOMIC_ACQUIRE), 0x10de, 0x2206};
    const struct nm2a_rm_evidence evidence = {
        NM2A_RM_ABI, sizeof(evidence), receipt.bytes, _metadata.bytes, code.bytes, nir.bytes,
        receipt.length, _metadata.length, code.length, nir.length
    };
    uint8_t out[NVMTL_COMPUTE_BUFFER_BYTES];
    int status = nm3_compute(&ep, &evidence, input.bytes, out);
    if (status) {
        if (error) *error = nvmtl_m2_error(status, @"Managed compute did not complete and close cleanly");
        return nil;
    }
    return [NSData dataWithBytes:out length:sizeof(out)];
}
@end

id<NVMTLM2Session> nvmtl_m2_open_session(id<MTLDevice> device, uint64_t registry, uint16_t pci)
{
    if (!nm3_policy.allow_device || pci != 0x2206 || !device || device.registryID != registry) return nil;
    return [[NVMTLManagedSession alloc] initWithRegistry:registry];
}
