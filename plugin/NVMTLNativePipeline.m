#import "../native/air/NVAirCompilerClient.h"

static NSString *nvmtl_m2_digest(NSData *data)
{
    if (![data isKindOfClass:NSData.class] || data.length > UINT32_MAX) return nil;
    unsigned char hash[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(data.bytes, (CC_LONG)data.length, hash);
    char hex[2 * CC_SHA256_DIGEST_LENGTH + 1];
    for (NSUInteger i = 0; i < sizeof hash; ++i) snprintf(hex + 2*i, 3, "%02x", hash[i]);
    return @(hex);
}

static BOOL nvmtl_m2_equal_json(id value, id reference)
{
    if (![NSJSONSerialization isValidJSONObject:value] || ![NSJSONSerialization isValidJSONObject:reference]) return NO;
    NSData *lhs = [NSJSONSerialization dataWithJSONObject:value options:NSJSONWritingSortedKeys error:NULL];
    NSData *rhs = [NSJSONSerialization dataWithJSONObject:reference options:NSJSONWritingSortedKeys error:NULL];
    return lhs && rhs && [lhs isEqualToData:rhs];
}

@interface NVMTLM2ComputeState : NSObject <MTLComputePipelineState>
@property(nonatomic, readonly) id<MTLDevice> device;
@property(nonatomic, readonly) NSDictionary *artifact;
@property(nonatomic, readonly) BOOL reviewedCompute;
@property(nonatomic, readonly) NSString *label;
@end

@implementation NVMTLM2ComputeState
- (instancetype)initWithDevice:(id<MTLDevice>)owner artifact:(NSDictionary *)artifact name:(NSString *)name reviewed:(BOOL)reviewed
{
    if ((self = [super init])) {
        _device = owner;
        _artifact = [artifact copy];
        _reviewedCompute = reviewed;
        _label = [name copy];
    }
    return self;
}
- (NSUInteger)threadExecutionWidth { return 32; }
- (NSUInteger)maxTotalThreadsPerThreadgroup { return 32; }
- (NSUInteger)staticThreadgroupMemoryLength { return 0; }
@end

@interface NVMTLM2RenderState : NSObject <MTLRenderPipelineState>
@property(nonatomic, readonly) id<MTLDevice> device;
@property(nonatomic, readonly) NSDictionary *vertex;
@property(nonatomic, readonly) NSDictionary *fragment;
@property(nonatomic, readonly) NSString *label;
@end

@implementation NVMTLM2RenderState
- (instancetype)initWithDescriptor:(MTLRenderPipelineDescriptor *)desc vertex:(NSDictionary *)vs fragment:(NSDictionary *)fs
{
    if ((self = [super init])) {
        _device = desc.vertexFunction.device;
        _label = [desc.label copy];
        _vertex = [vs copy];
        _fragment = [fs copy];
    }
    return self;
}
@end

@interface NVMTLM2Compiler : NSObject
- (NVMTLM2RenderState *)newGraphicsState:(MTLRenderPipelineDescriptor *)desc error:(NSError **)error;
- (instancetype)initWithClient:(NVAirCompilerClient *)client
               pinnedToolchain:(NSDictionary *)tools reviewedComputeLayout:(NSData *)layout;
- (NVMTLM2ComputeState *)newComputeState:(NVMTLM2Function *)fn error:(NSError **)error;
@end

@implementation NVMTLM2Compiler {
    NVAirCompilerClient *_client;
    NSDictionary *_tools;
    NSDictionary *_computeLayout;
}
- (instancetype)initWithClient:(NVAirCompilerClient *)client
               pinnedToolchain:(NSDictionary *)tools reviewedComputeLayout:(NSData *)layout
{
    if (!(self = [super init])) return nil;
    if (!client || ![tools isKindOfClass:NSDictionary.class] ||
        ![tools[@"mesa_commit"] isEqual:@"fec8830e9c94b1d67f3d8469467d5529fb2978cd"] ||
        ![tools[@"patchset_sha256"] isEqual:@"131292b9e1768857ed3ed2cd94f14175e1d422521effc8d9601883cf1f5a5d8b"] ||
        ![nvmtl_m2_digest(layout) isEqual:@"09af1aa3f317fb31117bd7db5509acece336c8df8a7948444bdf003a68448d81"])
        return nil;
    NSMutableDictionary *abi = [NSJSONSerialization JSONObjectWithData:layout options:NSJSONReadingMutableContainers error:NULL];
    if (!abi) return nil;
    for (NSUInteger i = 0; i < 2; i++) {
        NSMutableDictionary *binding = abi[@"bindings"][i];
        binding[@"access"] = i ? @"write" : @"read";
        binding[@"resource"] = i ? @"y" : @"x";
    }
    _client = client;
    _tools = [[NSDictionary alloc] initWithDictionary:tools copyItems:YES];
    _computeLayout = [abi copy];
    return self;
}
- (NSDictionary *)compileFunction:(NVMTLM2Function *)fn stage:(NSString *)stage error:(NSError **)error
{
    if (fn.declarations.count != fn.specialization.count) {
        if (error) *error = nvmtl_m2_error(7, @"Missing required constants");
        return nil;
    }
    BOOL compute = [stage isEqual:@"compute"];
    NSDictionary *r = [_client compileAIR:fn.air entrypoint:fn.name stage:stage
                            functionConstants:fn.specialization threadsPerGroup:compute ? @[@32, @1, @1] : nil
                            cachePolicy:@"cold" error:error];
    if (!r) return nil;
    NSDictionary *layout = r[@"layout"], *reflection = r[@"reflection"];
    NSArray *rows = [reflection isKindOfClass:NSDictionary.class] ? reflection[@"function_constants"] ?: @[] : nil;
    BOOL ok = nvmtl_m2_equal_json(r[@"toolchain"], _tools) && [r[@"cache_status"] isEqual:@"cold"] &&
        [layout[@"nir_validated"] isEqual:@YES] && [layout[@"relocations"] isEqual:@[]] &&
        [layout[@"code_alignment"] isEqual:@128] && [layout[@"entry_offset"] isEqual:@0] &&
        [rows isKindOfClass:NSArray.class] && rows.count == fn.declarations.count;
    NSMutableIndexSet *seen = [NSMutableIndexSet indexSet];
    for (NSUInteger i = 0; ok && i < rows.count; ++i) {
        NSDictionary *row = rows[i];
        if (![row isKindOfClass:NSDictionary.class] || ![row[@"name"] isKindOfClass:NSString.class]) { ok = NO; break; }
        NVMTLM2Constant *decl = fn.declarations[row[@"name"]];
        ok = decl && [row[@"index"] isEqual:@(decl.index)] && ![seen containsIndex:decl.index] &&
             [row[@"type"] isEqual:@"uint"] && [row[@"required"] isEqual:@YES];
        if (ok) [seen addIndex:decl.index];
    }
    if (ok) return r;
    if (error) *error = nvmtl_m2_error(8, @"Native compiler identity, metadata or reflection mismatch");
    return nil;
}
- (NVMTLM2ComputeState *)newComputeState:(NVMTLM2Function *)fn error:(NSError **)error
{
    NSDictionary *r = [self compileFunction:fn stage:@"compute" error:error];
    if (!r) return nil;
    BOOL reviewed = [fn.name isEqual:@"c_main"] && !fn.specialization.count &&
        [nvmtl_m2_digest(fn.air) isEqual:@"05c651421bf127ad5c7e67f1c39132982586bee3a3262a5f79f219e8505e263f"];
    if (reviewed && (!nvmtl_m2_equal_json(r[@"layout"], _computeLayout) ||
        ![nvmtl_m2_digest(r[@"code"]) isEqual:@"d0a8ce348f7bef4ae487e9a592a6d01b22d3f4a7d8ed1ef3aac21a000540efd0"] ||
        ![nvmtl_m2_digest(r[@"nir"]) isEqual:@"c48c57282813de59d0494b6f42cfbc511a8e4d597bd9fcba1fd5a22134f835ec"])) {
        if (error) *error = nvmtl_m2_error(8, @"Reviewed compute program mismatch");
        return nil;
    }
    return [[NVMTLM2ComputeState alloc] initWithDevice:fn.device artifact:r name:fn.name reviewed:reviewed];
}
- (NVMTLM2RenderState *)newGraphicsState:(MTLRenderPipelineDescriptor *)desc error:(NSError **)error
{
    BOOL ok = desc.rasterSampleCount == 1 && desc.rasterizationEnabled &&
              (!desc.vertexDescriptor || [desc.vertexDescriptor isEqual:[MTLVertexDescriptor vertexDescriptor]]) &&
              !desc.alphaToCoverageEnabled && !desc.alphaToOneEnabled &&
              desc.depthAttachmentPixelFormat == MTLPixelFormatInvalid &&
              desc.stencilAttachmentPixelFormat == MTLPixelFormatInvalid &&
              desc.colorAttachments[0].pixelFormat == MTLPixelFormatRGBA8Unorm &&
              !desc.colorAttachments[0].blendingEnabled && desc.colorAttachments[0].writeMask == MTLColorWriteMaskAll;
    for (NSUInteger i = 1; ok && i < 8; ++i) ok = desc.colorAttachments[i].pixelFormat == MTLPixelFormatInvalid;
    if (ok) {
        NSDictionary *vs = [self compileFunction:(NVMTLM2Function *)desc.vertexFunction stage:@"vertex" error:error];
        if (!vs) return nil;
        NSDictionary *fs = [self compileFunction:(NVMTLM2Function *)desc.fragmentFunction stage:@"fragment" error:error];
        if (!fs) return nil;
        NSDictionary *v = vs[@"layout"][@"io"], *f = fs[@"layout"][@"io"];
        if ([v[@"outputs"] isEqual:@[@"position"]] && [f[@"builtins"] isEqual:@[@"position"]] &&
            [f[@"origin_upper_left"] isEqual:@YES] && [f[@"outputs"] isEqual:@[@"color(0)"]] &&
            [vs[@"header"] length] == 128 && [fs[@"header"] length] == 128)
            return [[NVMTLM2RenderState alloc] initWithDescriptor:desc vertex:vs fragment:fs];
    }
    if (error) *error = nvmtl_m2_error(6, @"Unsupported native render layout or stage interface");
    return nil;
}
@end
