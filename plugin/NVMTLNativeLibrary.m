#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <CommonCrypto/CommonDigest.h>

static NSError *nvmtl_m2_error(NSInteger code, NSString *reason)
{
    return [NSError errorWithDomain:@"NVMTL.NativeMetal.M2" code:code
                          userInfo:@{NSLocalizedDescriptionKey:reason}];
}

static uint64_t nvmtl_m2_le(const uint8_t *p, unsigned bytes)
{
    uint64_t n = 0;
    for (unsigned i = 0; i < bytes; i++) n |= (uint64_t)p[i] << (8 * i);
    return n;
}

#import "NVMTLNativeConstants.m"

@interface NVMTLM2Function : NSObject <MTLFunction>
@property(nonatomic, readonly) id<MTLDevice> device;
@property(nonatomic, readonly) NSString *name;
@property(nonatomic, readonly) MTLFunctionType functionType;
@property(nonatomic, readonly) NSData *air;
@property(nonatomic, readonly) NSDictionary *declarations;
@property(nonatomic, readonly) NSArray *specialization;
@property(atomic, copy) NSString *label;
@end

@implementation NVMTLM2Function
- (MTLPatchType)patchType { return MTLPatchTypeNone; }
- (NSInteger)patchControlPointCount { return -1; }
- (NSArray *)vertexAttributes { return nil; }
- (NSArray *)stageInputAttributes { return nil; }
- (NSDictionary *)functionConstantsDictionary { return _declarations; }
- (MTLFunctionOptions)options { return MTLFunctionOptionNone; }
- (instancetype)initWithDevice:(id<MTLDevice>)device name:(NSString *)name
                          type:(MTLFunctionType)type air:(NSData *)air declarations:(NSDictionary *)decl values:(NSArray *)values
{
    if ((self = [super init])) {
        _device = device;
        _name = [name copy];
        _functionType = type;
        _air = [air copy];
        _declarations = [decl copy];
        _specialization = [values copy];
    }
    return self;
}
@end

static NVMTLM2Function *nvmtl_m2_function(id<MTLDevice> device, const uint8_t *p, size_t bytes,
                                         const uint8_t *pool, size_t poolSize, size_t *consumed,
                                         const uint8_t *metadata, size_t metadataSize)
{
    NSString *name = nil;
    int type = -1;
    const uint8_t *hash = NULL;
    uint64_t offset = UINT64_MAX, size = 0, publicOffset = 0;
    unsigned tags = 0;
    while (bytes >= 4) {
        if (!memcmp(p, "ENDT", 4)) break;
        if (bytes < 6) return nil;
        size_t length = nvmtl_m2_le(p + 4, 2);
        if (length > bytes - 6) return nil;
        const uint8_t *value = p + 6;
        unsigned tag = 0;
        if (!memcmp(p, "NAME", 4)) {
            if (length < 2 || value[length-1] || memchr(value, 0, length-1)) return nil;
            name = [[NSString alloc] initWithBytes:value length:length-1 encoding:NSUTF8StringEncoding];
            tag = 1;
        } else if (!memcmp(p, "TYPE", 4) && length == 1) {
            type = value[0];
            tag = 2;
        } else if (!memcmp(p, "HASH", 4) && length == CC_SHA256_DIGEST_LENGTH) {
            hash = value;
            tag = 4;
        } else if (!memcmp(p, "MDSZ", 4) && length == 8) {
            size = nvmtl_m2_le(value, 8);
            tag = 8;
        } else if (!memcmp(p, "OFFT", 4) && length == 24) {
            publicOffset = nvmtl_m2_le(value, 8);
            offset = nvmtl_m2_le(value + 16, 8);
            tag = 16;
        } else if (!memcmp(p, "VERS", 4) && length == 8) {
            if (nvmtl_m2_le(value, 8) != UINT64_C(0x0000000300080002)) return nil;
            tag = 32;
        } else return nil;
        if (tags & tag) return nil;
        tags |= tag;
        p += 6 + length;
        bytes -= 6 + length;
    }
    if (bytes != 4 || memcmp(p, "ENDT", 4) || tags != 63 || !name.length ||
        type < 0 || type > 2 || !hash || offset != *consumed || offset > poolSize ||
        size < 24 || size > poolSize - offset || (size & 15)) return nil;
    const uint8_t *wrapper = pool + offset;
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(wrapper, (CC_LONG)size, digest);
    if (memcmp(digest, hash, sizeof digest) || nvmtl_m2_le(wrapper, 8) != 0x0b17c0de) return nil;
    size_t start = nvmtl_m2_le(wrapper + 8, 4), body = nvmtl_m2_le(wrapper + 12, 4);
    if (start != 20 || body < 4 || body > size - start || size - start - body >= 16 ||
        nvmtl_m2_le(wrapper + start, 4) != 0xdec04342) return nil;
    for (size_t i = start + body; i < size; i++) if (wrapper[i]) return nil;
    if (publicOffset > metadataSize) return nil;
    NSDictionary *decl = nvmtl_m2_declarations(metadata+publicOffset, metadataSize-publicOffset);
    if (!decl) return nil;
    *consumed += size;
    MTLFunctionType types[] = {MTLFunctionTypeVertex, MTLFunctionTypeFragment, MTLFunctionTypeKernel};
    return [[NVMTLM2Function alloc] initWithDevice:device name:name type:types[type]
                                              air:[NSData dataWithBytes:wrapper length:start+body] declarations:decl values:@[]];
}

static NSArray<NVMTLM2Function *> *nvmtl_m2_index(id<MTLDevice> device, NSData *data)
{
    const uint8_t *b = data.bytes;
    size_t n = data.length;
    if (n < 96 || n > (64u << 20) || memcmp(b, "MTLB", 4) || b[10] != 0 ||
        nvmtl_m2_le(b + 16, 8) != n || nvmtl_m2_le(b + 24, 8) != 88) return nil;
    uint64_t bytes = nvmtl_m2_le(b + 32, 8);
    if (bytes > n - 96 || memcmp(b + 92 + bytes, "ENDT", 4)) return nil;
    size_t pos = 96 + bytes;
    for (size_t off = 40; off <= 72; off += 16) {
        uint64_t start = nvmtl_m2_le(b + off, 8), length = nvmtl_m2_le(b + off + 8, 8);
        if (start != pos || length > n - pos) return nil;
        pos += length;
    }
    if (pos != n) return nil;
    size_t pool = nvmtl_m2_le(b + 72, 8), count = nvmtl_m2_le(b + 88, 4), consumed = 0;
    if (!count || count > 4096) return nil;
    NSMutableArray *functions = [NSMutableArray array];
    NSMutableSet *names = [NSMutableSet set];
    pos = 92;
    for (size_t i = 0; i < count; i++) {
        if (bytes < 4) return nil;
        size_t len = nvmtl_m2_le(b + pos, 4);
        if (len < 8 || len > bytes) return nil;
        NVMTLM2Function *fn = nvmtl_m2_function(device, b + pos + 4, len - 4, b + pool, n - pool, &consumed,
                                                 b + nvmtl_m2_le(b+40, 8), nvmtl_m2_le(b+48, 8));
        if (!fn || [names containsObject:fn.name]) return nil;
        [names addObject:fn.name];
        [functions addObject:fn];
        pos += len;
        bytes -= len;
    }
    return !bytes && consumed == n - pool ? [functions copy] : nil;
}

@interface NVMTLM2Library : NSObject <MTLLibrary>
@property(nonatomic, readonly) id<MTLDevice> device;
@property(nonatomic, readonly) NSArray<NSString *> *functionNames;
@property(atomic, copy) NSString *label;
@end

@implementation NVMTLM2Library {
    NSDictionary<NSString *, NVMTLM2Function *> *_functions;
}
- (MTLLibraryType)type { return MTLLibraryTypeExecutable; }
- (NSString *)installName { return nil; }
- (instancetype)initWithDevice:(id<MTLDevice>)device data:(dispatch_data_t)data error:(NSError **)error
{
    if (!(self = [super init])) return nil;
    size_t length = data ? dispatch_data_get_size(data) : 0;
    if (length >= 96 && length <= (64u << 20)) {
        const void *bytes = NULL;
        size_t size = 0;
        __attribute__((objc_precise_lifetime)) dispatch_data_t mapped = dispatch_data_create_map(data, &bytes, &size);
        if (mapped && bytes && size == length) {
            NSArray *entries = nvmtl_m2_index(device, [NSData dataWithBytes:bytes length:size]);
            if (entries.count) {
                NSMutableDictionary *functions = [NSMutableDictionary dictionary];
                NSMutableArray *names = [NSMutableArray array];
                for (NVMTLM2Function *f in entries) {
                    functions[f.name] = f;
                    [names addObject:f.name];
                }
                _device = device;
                _functions = [functions copy];
                _functionNames = [names copy];
                return self;
            }
        }
    }
    if (error) *error = nvmtl_m2_error(1, @"Invalid or unsupported native AIR library");
    return nil;
}
- (id<MTLFunction>)newFunctionWithName:(NSString *)name
{
    NVMTLM2Function *f = name ? _functions[name] : nil;
    if (!f) return nil;
    return [[NVMTLM2Function alloc] initWithDevice:_device name:f.name type:f.functionType air:f.air declarations:f.declarations values:@[]];
}
- (id<MTLFunction>)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)values
                                error:(NSError **)error
{
    NVMTLM2Function *f = name ? _functions[name] : nil;
    NSArray *specialization = f ? nvmtl_m2_values(values, f.declarations) : nil;
    if (!specialization) {
        if (error) *error = nvmtl_m2_error(2, @"Missing, invalid or unsupported native function constant");
        return nil;
    }
    return [[NVMTLM2Function alloc] initWithDevice:_device name:f.name type:f.functionType air:f.air
                                     declarations:f.declarations values:specialization];
}
@end
