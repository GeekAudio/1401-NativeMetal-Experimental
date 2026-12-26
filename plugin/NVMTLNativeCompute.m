enum { NVMTLM2Guard = 256, NVMTLM2Span = 768 };

@interface NVMTLM2Buffer : NSObject <MTLBuffer>
@property(nonatomic, readonly) id<MTLDevice> device;
@property(atomic, copy) NSString *label;
@end

@implementation NVMTLM2Buffer {
    NSMutableData *_storage;
}
- (instancetype)initWithDevice:(id<MTLDevice>)device bytes:(const void *)bytes
{
    if ((self = [super init])) {
        _device = device;
        _storage = [NSMutableData dataWithLength:NVMTLM2Span];
        if (!_storage) return nil;
        if (bytes) memcpy(_storage.mutableBytes, bytes, NVMTLM2Span);
    }
    return self;
}
- (void *)contents { return _storage.mutableBytes; }
- (NSUInteger)length { return _storage.length; }
- (MTLStorageMode)storageMode { return MTLStorageModeShared; }
- (MTLResourceOptions)resourceOptions { return MTLResourceStorageModeShared; }
- (MTLCPUCacheMode)cpuCacheMode { return MTLCPUCacheModeDefaultCache; }
@end

static BOOL nvmtl_m2_buffer(id<MTLDevice> device, id<MTLBuffer> buffer)
{
    return [(id)buffer isMemberOfClass:NVMTLM2Buffer.class] && buffer.device == device &&
           buffer.length == NVMTLM2Span && buffer.contents;
}

static BOOL nvmtl_m2_staged(id<MTLBuffer> buffer, BOOL input)
{
    const uint8_t *p = buffer.contents;
    for (NSUInteger i = 0; i < NVMTLM2Span; i++) {
        BOOL edge = i < NVMTLM2Guard || i >= NVMTLM2Span - NVMTLM2Guard;
        if ((edge && p[i] != 0xa5) || (!edge && !input && p[i] != 0xcd)) return NO;
    }
    return YES;
}

@interface NVMTLM2Queue : NSObject <MTLCommandQueue>
@property(nonatomic, readonly) id<MTLDevice> device;
@property(nonatomic, readonly) id<NVMTLM2Session> session;
@property(atomic, copy) NSString *label;
- (instancetype)initWithDevice:(id<MTLDevice>)device session:(id<NVMTLM2Session>)session;
@end

typedef NS_ENUM(NSUInteger, NVMTLM2Phase) {
    M2Initial, M2EncodingCompute, M2Dispatch, M2Computed, M2EncodingCopy, M2Copied, M2Sealed, M2Submitted
};

@interface NVMTLM2Commands : NSObject <MTLCommandBuffer> {
@public
    NVMTLM2Phase phase;
    NVMTLM2ComputeState *pipeline;
    id<MTLBuffer> x, y, readback;
}
@property(nonatomic, readonly) NVMTLM2Queue *queue;
- (instancetype)initWithQueue:(NVMTLM2Queue *)queue;
- (void)invalidate;
@end

@interface NVMTLM2Dispatch : NSObject <MTLComputeCommandEncoder>
@property(nonatomic, strong) NVMTLM2Commands *commands;
@end

@implementation NVMTLM2Dispatch
- (id<MTLDevice>)device { return _commands.queue.device; }
- (void)setComputePipelineState:(id<MTLComputePipelineState>)state
{
    if (_commands->phase != M2EncodingCompute || _commands->pipeline ||
        ![(id)state isMemberOfClass:NVMTLM2ComputeState.class] || state.device != self.device ||
        ![(NVMTLM2ComputeState *)state reviewedCompute])
        return [_commands invalidate];
    _commands->pipeline = (NVMTLM2ComputeState *)state;
}
- (void)setBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index
{
    if (_commands->phase != M2EncodingCompute || offset != NVMTLM2Guard ||
        !nvmtl_m2_buffer(self.device, buffer) || index > 1 ||
        (index ? _commands->y : _commands->x)) return [_commands invalidate];
    if (index) _commands->y = buffer;
    else _commands->x = buffer;
}
- (void)dispatchThreadgroups:(MTLSize)grid threadsPerThreadgroup:(MTLSize)threads
{
    if (_commands->phase != M2EncodingCompute || !_commands->pipeline ||
        !_commands->x || !_commands->y || _commands->x == _commands->y ||
        grid.width != 2 || grid.height != 1 || grid.depth != 1 ||
        threads.width != 32 || threads.height != 1 || threads.depth != 1) return [_commands invalidate];
    _commands->phase = M2Dispatch;
}
- (void)endEncoding
{
    if (_commands->phase != M2Dispatch) return [_commands invalidate];
    _commands->phase = M2Computed;
}
@end

@interface NVMTLM2Copy : NSObject <MTLBlitCommandEncoder>
@property(nonatomic, strong) NVMTLM2Commands *commands;
@end

@implementation NVMTLM2Copy
- (id<MTLDevice>)device { return _commands.queue.device; }
- (void)copyFromBuffer:(id<MTLBuffer>)source sourceOffset:(NSUInteger)src
              toBuffer:(id<MTLBuffer>)destination destinationOffset:(NSUInteger)dst size:(NSUInteger)bytes
{
    if (_commands->phase != M2EncodingCopy || source != _commands->y || src || dst ||
        !nvmtl_m2_buffer(self.device, destination) || destination == source ||
        destination == _commands->x || bytes != NVMTLM2Span) return [_commands invalidate];
    _commands->readback = destination;
    _commands->phase = M2Copied;
}
- (void)endEncoding
{
    if (_commands->phase != M2Copied) return [_commands invalidate];
    _commands->phase = M2Sealed;
}
@end

@implementation NVMTLM2Commands {
    MTLCommandBufferStatus _status;
    NSError *_error;
    NSMutableArray *_handlers;
    NSCondition *_condition;
}
- (instancetype)initWithQueue:(NVMTLM2Queue *)queue
{
    if ((self = [super init])) {
        _queue = queue;
        _handlers = [NSMutableArray array];
        _condition = [NSCondition new];
    }
    return self;
}
- (id<MTLCommandQueue>)commandQueue { return _queue; }
- (id<MTLDevice>)device { return _queue.device; }
- (MTLCommandBufferStatus)status
{
    [_condition lock];
    MTLCommandBufferStatus result = _status;
    [_condition unlock];
    return result;
}
- (NSError *)error
{
    [_condition lock];
    NSError *result = _error;
    [_condition unlock];
    return result;
}
- (void)invalidate
{
    [_condition lock];
    if (!_error && phase != M2Submitted) _error = nvmtl_m2_error(9, @"Invalid compute or copy encoding");
    [_condition unlock];
}
- (id<MTLComputeCommandEncoder>)computeCommandEncoder
{
    if (phase != M2Initial) { [self invalidate]; return nil; }
    phase = M2EncodingCompute;
    NVMTLM2Dispatch *encoder = [NVMTLM2Dispatch new];
    encoder.commands = self;
    return encoder;
}
- (id<MTLBlitCommandEncoder>)blitCommandEncoder
{
    if (phase != M2Computed) { [self invalidate]; return nil; }
    phase = M2EncodingCopy;
    NVMTLM2Copy *encoder = [NVMTLM2Copy new];
    encoder.commands = self;
    return encoder;
}
- (void)addCompletedHandler:(MTLCommandBufferHandler)block
{
    [_condition lock];
    if (phase == M2Submitted || !block) {
        [_condition unlock];
        [NSException raise:NSInvalidArgumentException format:@"Completion handlers must precede commit"];
        return;
    }
    [_handlers addObject:[block copy]];
    [_condition unlock];
}
- (void)commit
{
    [_condition lock];
    if (phase == M2Submitted) {
        [_condition unlock];
        [NSException raise:NSInternalInconsistencyException format:@"Command buffer already committed"];
        return;
    }
    BOOL sealed = phase == M2Sealed;
    phase = M2Submitted;
    _status = MTLCommandBufferStatusCommitted;
    NSError *failure = _error;
    [_condition unlock];
    if (!failure && (!sealed || !nvmtl_m2_staged(x, YES) || !nvmtl_m2_staged(y, NO) ||
                     !nvmtl_m2_staged(readback, NO)))
        failure = nvmtl_m2_error(10, @"Missing compute-copy dependency, guard or sentinel");
    NSData *result = nil;
    if (!failure) {
        id<NVMTLM2Session> session = _queue.session;
        if (!session || !session.registryID || session.registryID != self.device.registryID)
            failure = nvmtl_m2_error(11, @"Native compute-copy transport unavailable");
        else {
            NSData *input = [NSData dataWithBytes:x.contents length:x.length];
            result = [session executeComputeCopy:pipeline input:input error:&failure];
            if (!failure && result.length != NVMTLM2Span)
                failure = nvmtl_m2_error(12, @"Incomplete native compute readback");
        }
    }
    if (!failure) {
        memcpy(y.contents, result.bytes, NVMTLM2Span);
        memcpy(readback.contents, result.bytes, NVMTLM2Span);
    }
    [_condition lock];
    _error = failure;
    _status = failure ? MTLCommandBufferStatusError : MTLCommandBufferStatusCompleted;
    NSArray *handlers = [_handlers copy];
    [_handlers removeAllObjects];
    [_condition broadcast];
    [_condition unlock];
    for (MTLCommandBufferHandler handler in handlers) handler(self);
}
- (void)waitUntilCompleted
{
    [_condition lock];
    while (_status == MTLCommandBufferStatusCommitted) [_condition wait];
    [_condition unlock];
}
@end

@implementation NVMTLM2Queue
- (instancetype)initWithDevice:(id<MTLDevice>)device session:(id<NVMTLM2Session>)session
{
    if ((self = [super init])) {
        _device = device;
        _session = session;
    }
    return self;
}
- (id<MTLCommandBuffer>)commandBuffer
{
    return [[NVMTLM2Commands alloc] initWithQueue:self];
}
@end
