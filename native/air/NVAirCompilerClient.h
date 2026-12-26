#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

FOUNDATION_EXPORT NSErrorDomain const NVAirCompilerErrorDomain;

typedef NS_ERROR_ENUM(NVAirCompilerErrorDomain, NVAirCompilerError) {
    NVAirCompilerInvalidRequest = 1,
    NVAirCompilerTransportFailure,
    NVAirCompilerTimedOut,
    NVAirCompilerInvalidReply,
    NVAirCompilerRejectedRequest,
};

@interface NVAirCompilerClient : NSObject

- (instancetype)initWithPython:(NSString *)python
                        script:(NSString *)script
                       decoder:(NSString *)decoder
                       backend:(NSString *)backend
                       scratch:(NSString *)scratch NS_DESIGNATED_INITIALIZER;
- (instancetype)init NS_UNAVAILABLE;

- (nullable NSDictionary<NSString *, id> *)compileAIR:(NSData *)air
                                          entrypoint:(NSString *)entrypoint
                                               stage:(NSString *)stage
                                   functionConstants:(nullable NSArray<NSDictionary<NSString *, id> *> *)constants
                                     threadsPerGroup:(nullable NSArray<NSNumber *> *)threads
                                         cachePolicy:(nullable NSString *)cachePolicy
                                               error:(NSError * _Nullable * _Nullable)error;

@end

NS_ASSUME_NONNULL_END
