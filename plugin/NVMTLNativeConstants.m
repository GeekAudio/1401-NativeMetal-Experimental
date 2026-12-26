#import <objc/runtime.h>

@interface MTLFunctionConstantValues (NVMTLM2Values)
- (NSArray *)newIndexedConstantArray;
- (NSArray *)newNamedConstantArray;
@end

@interface NVMTLM2Constant : MTLFunctionConstant
- (instancetype)initWithName:(NSString *)name index:(NSUInteger)index;
@end

@implementation NVMTLM2Constant {
    NSString *_constantName;
    NSUInteger _constantIndex;
}
- (instancetype)initWithName:(NSString *)name index:(NSUInteger)index
{
    if ((self = [super init])) { _constantName = [name copy]; _constantIndex = index; }
    return self;
}
- (NSString *)name { return _constantName; }
- (NSUInteger)index { return _constantIndex; }
- (BOOL)required { return YES; }
- (MTLDataType)type { return MTLDataTypeUInt; }
@end

static NSDictionary *nvmtl_m2_declarations(const uint8_t *p, size_t bytes)
{
    if (bytes < 8) return nil;
    size_t size = nvmtl_m2_le(p, 4);
    if (size < 4 || size > bytes-4 || memcmp(p+size, "ENDT", 4)) return nil;
    if (size == 4) return @{};
    if (size < 12 || memcmp(p+4, "CNST", 4) || nvmtl_m2_le(p+8, 2) != size-10) return nil;
    size_t count = nvmtl_m2_le(p+10, 2);
    const uint8_t *end = p + size;
    p += 12;
    NSMutableDictionary *table = [NSMutableDictionary dictionary];
    NSMutableIndexSet *slots = [NSMutableIndexSet indexSet];
    for (size_t i = 0; i < count; i++) {
        const uint8_t *zero = memchr(p, 0, end-p);
        if (!zero || zero <= p || end-zero < 5 || zero[1] != MTLDataTypeUInt || zero[4] != 1) return nil;
        NSString *name = [[NSString alloc] initWithBytes:p length:zero-p encoding:NSUTF8StringEncoding];
        NSUInteger index = nvmtl_m2_le(zero+2, 2);
        if (!name || table[name] || [slots containsIndex:index]) return nil;
        [slots addIndex:index];
        table[name] = [[NVMTLM2Constant alloc] initWithName:name index:index];
        p = zero + 5;
    }
    return p == end ? [table copy] : nil;
}

static BOOL nvmtl_m2_field(id obj, const char *name, const char *encoding, void *value)
{
    Class cls = object_getClass(obj);
    Ivar field = class_getInstanceVariable(cls, name);
    if (!field || strcmp(ivar_getTypeEncoding(field), encoding)) return NO;
    size_t off = ivar_getOffset(field), bytes = class_getInstanceSize(cls);
    if (off > bytes || bytes-off < sizeof(uintptr_t)) return NO;
    memcpy(value, (const uint8_t *)(__bridge void *)obj + off, sizeof(uintptr_t));
    return YES;
}

static NSArray *nvmtl_m2_values(MTLFunctionConstantValues *source, NSDictionary *declarations)
{
    if (!source) return declarations.count ? nil : @[];
    MTLFunctionConstantValues *values = [source copy];
    if (![values respondsToSelector:@selector(newIndexedConstantArray)] ||
        ![values respondsToSelector:@selector(newNamedConstantArray)]) return nil;
    NSArray *indexed = [values newIndexedConstantArray] ?: @[];
    NSArray *named = [values newNamedConstantArray] ?: @[];
    if (indexed.count + named.count != declarations.count) return nil;
    NSMutableDictionary *used = [NSMutableDictionary dictionary];
    NSMutableArray *result = [NSMutableArray array];
    for (NSArray *array in @[indexed, named]) for (id v in array) {
        NSUInteger type = 0, index = 0;
        const void *data = NULL;
        if (!nvmtl_m2_field(v, "_dataType", @encode(NSUInteger), &type) || type != MTLDataTypeUInt ||
            !nvmtl_m2_field(v, "_data", "*", &data) || !data) return nil;
        if (array == indexed) {
            if (!nvmtl_m2_field(v, "_index", @encode(NSUInteger), &index) || index > UINT16_MAX) return nil;
        } else {
            Ivar field = class_getInstanceVariable(object_getClass(v), "_name");
            if (!field || ivar_getTypeEncoding(field)[0] != '@') return nil;
            NSString *name = object_getIvar(v, field);
            if (![name isKindOfClass:NSString.class] || !declarations[name]) return nil;
            index = [declarations[name] index];
        }
        if (used[@(index)]) return nil;
        used[@(index)] = [NSData dataWithBytes:data length:4];
    }
    for (NVMTLM2Constant *item in declarations.allValues) {
        NSData *data = used[@(item.index)];
        if (!data) return nil;
        [result addObject:@{@"index":@(item.index), @"type":@"uint", @"data":data}];
    }
    return [result sortedArrayUsingDescriptors:@[[NSSortDescriptor sortDescriptorWithKey:@"index" ascending:YES]]];
}
