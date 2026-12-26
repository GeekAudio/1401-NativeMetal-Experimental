#import "NVAirCompilerClient.h"
#include <stdio.h>

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        if (argc < 11 || (argc - 11) % 2) {
            fprintf(stderr, "usage: caller-smoke PYTHON SCRIPT DECODER BACKEND SCRATCH STAGE ENTRY ENTRY-AIR EXPECTED-DIR LOCAL-X [CONSTANT-INDEX UINT-VALUE]...\n");
            return 2;
        }
        NVAirCompilerClient *compiler = [[NVAirCompilerClient alloc] initWithPython:@(argv[1])
                    script:@(argv[2]) decoder:@(argv[3]) backend:@(argv[4]) scratch:@(argv[5])];
        NSString *stage = @(argv[6]), *entry = @(argv[7]), *expected = @(argv[9]);
        NSData *air = [NSData dataWithContentsOfFile:@(argv[8])];
        NSArray *threads = [stage isEqual:@"compute"] ? @[@(atoi(argv[10])), @1, @1] : nil;
        NSMutableArray *constants = [NSMutableArray new];
        for (int i = 11; i < argc; i += 2) {
            uint32_t value = CFSwapInt32HostToLittle((uint32_t)strtoul(argv[i+1], NULL, 0));
            [constants addObject:@{@"index": @(atoi(argv[i])), @"type": @"uint",
                                   @"data": [NSData dataWithBytes:&value length:sizeof value]}];
        }
        NSError *error;
        NSString *key = nil;
        for (NSString *status in @[@"cold", @"miss", @"hit"]) {
            NSString *policy = [status isEqual:@"cold"] ? nil : @"reuse";
            NSDictionary *reply = [compiler compileAIR:air entrypoint:entry stage:stage functionConstants:constants
                                         threadsPerGroup:threads cachePolicy:policy error:&error];
            if (!reply || ![reply[@"cache_status"] isEqual:status] || (key && ![reply[@"cache_key"] isEqual:key])) {
                fprintf(stderr, "%s %s: %s\n", stage.UTF8String, status.UTF8String,
                        error.localizedDescription.UTF8String ?: "unexpected cache result");
                return 1;
            }
            key = reply[@"cache_key"];
            NSDictionary *files = @{@"code": @"code.bin", @"nir": @"nir.txt", @"header": @"header.bin"};
            for (NSString *blob in files) {
                NSData *bytes = [NSData dataWithContentsOfFile:[expected stringByAppendingPathComponent:files[blob]]];
                if ([blob isEqual:@"header"] && [stage isEqual:@"compute"]) bytes = [NSData data];
                if (!bytes || ![reply[blob] isEqualToData:bytes]) {
                    fprintf(stderr, "%s %s bytes differ\n", stage.UTF8String, blob.UTF8String);
                    return 1;
                }
            }
            printf("%s %s %s code=%s\n", stage.UTF8String, entry.UTF8String, status.UTF8String,
                   [reply[@"blob_sha256"][@"code"] UTF8String]);
        }
        if ([compiler compileAIR:air entrypoint:[entry stringByAppendingString:@"_missing"] stage:stage
               functionConstants:constants threadsPerGroup:threads cachePolicy:@"reuse" error:&error] ||
            ![error.domain isEqual:NVAirCompilerErrorDomain] || error.code != NVAirCompilerRejectedRequest) {
            fprintf(stderr, "missing entry did not return a compiler rejection\n");
            return 1;
        }
        printf("refused: %s\n", error.localizedDescription.UTF8String);
        return 0;
    }
}
