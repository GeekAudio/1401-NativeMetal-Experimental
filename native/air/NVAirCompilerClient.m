#import "NVAirCompilerClient.h"
#import <CommonCrypto/CommonDigest.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

NSErrorDomain const NVAirCompilerErrorDomain = @"1401.native.air.compiler";
static const NSUInteger MaxFrameBytes = 64u << 20;

static id Fail(NSError **error, NVAirCompilerError code, NSString *message) {
    if (error)
        *error = [NSError errorWithDomain:NVAirCompilerErrorDomain code:code
                                 userInfo:@{NSLocalizedDescriptionKey: message}];
    return nil;
}

static NSString *Digest(NSData *data) {
    unsigned char hash[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(data.bytes, (CC_LONG)data.length, hash);
    char hex[2 * CC_SHA256_DIGEST_LENGTH + 1];
    for (NSUInteger i = 0; i < sizeof hash; i++)
        snprintf(hex + 2*i, 3, "%02x", hash[i]);
    return @(hex);
}

static BOOL NativeKey(NSString *key) {
    NSString *prefix = @"1401.native.air-nir-nak.v1.";
    if (![key isKindOfClass:NSString.class] || ![key hasPrefix:prefix] || key.length != prefix.length + 64)
        return NO;
    NSCharacterSet *nonHex = [NSCharacterSet characterSetWithCharactersInString:@"0123456789abcdef"].invertedSet;
    return [key rangeOfCharacterFromSet:nonHex options:0 range:NSMakeRange(prefix.length, 64)].location == NSNotFound;
}

static BOOL MatchesInput(NSDictionary *reply, NSDictionary *request, NSString *airDigest) {
    NSArray *constants = request[@"function_constants"];
    for (id item in constants)
        if (![item isKindOfClass:NSDictionary.class] || ![item[@"index"] isKindOfClass:NSNumber.class])
            return NO;
    NSSortDescriptor *indexOrder = [NSSortDescriptor sortDescriptorWithKey:@"index" ascending:YES];
    NSMutableDictionary *expected = [@{@"version": @1, @"stage": request[@"stage"],
        @"entrypoint": request[@"entrypoint"], @"air_sha256": airDigest,
        @"function_constants": [constants sortedArrayUsingDescriptors:@[indexOrder]]} mutableCopy];
    if (request[@"threads_per_group"]) {
        expected[@"threads_per_group"] = request[@"threads_per_group"];
        NSDictionary *nak = reply[@"layout"][@"nak_info"];
        if (![nak isKindOfClass:NSDictionary.class] || ![nak[@"local_size"] isEqual:request[@"threads_per_group"]])
            return NO;
    }
    return [reply[@"input"] isEqual:expected];
}

static int RunWorker(NSArray<NSString *> *arguments, NSString *directory, int *status) {
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;
    int rc = posix_spawn_file_actions_init(&actions);
    if (rc) return rc;
    rc = posix_spawnattr_init(&attributes);
    if (rc) {
        posix_spawn_file_actions_destroy(&actions);
        return rc;
    }
    const char *request = [directory stringByAppendingPathComponent:@"request"].fileSystemRepresentation;
    const char *reply = [directory stringByAppendingPathComponent:@"reply"].fileSystemRepresentation;
    rc = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, request, O_RDONLY, 0);
    if (!rc) rc = posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, reply, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (!rc) rc = posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    if (!rc) {
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 260000
        if (@available(macOS 26, *))
            rc = posix_spawn_file_actions_addchdir(&actions, directory.fileSystemRepresentation);
        else
#endif
            rc = posix_spawn_file_actions_addchdir_np(&actions, directory.fileSystemRepresentation);
    }
    if (!rc) rc = posix_spawnattr_setpgroup(&attributes, 0);
    if (!rc) rc = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_CLOEXEC_DEFAULT);
    char *argv[arguments.count + 1];
    for (NSUInteger i = 0; i < arguments.count; i++)
        argv[i] = (char *)arguments[i].fileSystemRepresentation;
    argv[arguments.count] = NULL;
    NSString *temporary = [@"TMPDIR=" stringByAppendingString:directory];
    char *env[] = {"PATH=/usr/bin:/bin", "LC_ALL=C", (char *)temporary.fileSystemRepresentation, NULL};
    pid_t pid = -1;
    if (!rc) rc = posix_spawn(&pid, argv[0], &actions, &attributes, argv, env);
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    if (rc) return rc;
    uint64_t deadline = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) + 60ull * NSEC_PER_SEC;
    for (;;) {
        pid_t done = waitpid(pid, status, WNOHANG);
        if (done == pid) return 0;
        if (done < 0 && errno != EINTR) return errno;
        if (clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) >= deadline) {
            kill(-pid, SIGKILL);
            while (waitpid(pid, status, 0) < 0 && errno == EINTR) {}
            return ETIMEDOUT;
        }
        usleep(5000);
    }
}

static NSDictionary *ReadReply(NSString *path, BOOL succeeded, NSDictionary *request, NSError **error) {
    struct stat info;
    if (stat(path.fileSystemRepresentation, &info) || info.st_size <= 0 || (uint64_t)info.st_size > MaxFrameBytes)
        return Fail(error, NVAirCompilerInvalidReply, @"Missing or oversized compiler reply");
    NSData *bytes = [NSData dataWithContentsOfFile:path options:0 error:error];
    if (!bytes) return nil;
    NSPropertyListFormat format = 0;
    id parsed = [NSPropertyListSerialization propertyListWithData:bytes options:NSPropertyListImmutable
                                                            format:&format error:NULL];
    if (format != NSPropertyListBinaryFormat_v1_0 || ![parsed isKindOfClass:NSDictionary.class])
        return Fail(error, NVAirCompilerInvalidReply, @"Expected a binary property list dictionary");
    NSDictionary *reply = parsed;
    if (![reply[@"version"] isEqual:@1] ||
        CFGetTypeID((__bridge CFTypeRef)reply[@"version"]) == CFBooleanGetTypeID() ||
        ![reply[@"ok"] isKindOfClass:NSNumber.class] ||
        CFGetTypeID((__bridge CFTypeRef)reply[@"ok"]) != CFBooleanGetTypeID())
        return Fail(error, NVAirCompilerInvalidReply, @"Unexpected compiler reply version or status");
    if (![reply[@"ok"] boolValue]) {
        NSString *message = reply[@"error"];
        if (succeeded || ![message isKindOfClass:NSString.class] || !message.length)
            return Fail(error, NVAirCompilerInvalidReply, @"Inconsistent compiler error reply");
        return Fail(error, NVAirCompilerRejectedRequest, message);
    }
    NSDictionary *digests = reply[@"blob_sha256"], *layout = reply[@"layout"];
    NSString *airDigest = Digest(request[@"air"]);
    if (!succeeded || ![reply[@"contract"] isEqual:@"1401.native.compiler.v1"] ||
        ![reply[@"backend"] isEqual:@"air-nir-nak"] || ![reply[@"gpu"] isEqual:@"GA102"] ||
        ![reply[@"sm"] isEqual:@86] || ![reply[@"entrypoint"] isEqual:request[@"entrypoint"]] ||
        ![reply[@"stage"] isEqual:request[@"stage"]] || ![reply[@"air_sha256"] isEqual:airDigest] ||
        ![layout isKindOfClass:NSDictionary.class] || ![layout[@"stage"] isEqual:request[@"stage"]] ||
        ![layout[@"sm"] isEqual:@86] || ![digests isKindOfClass:NSDictionary.class] ||
        !NativeKey(reply[@"cache_key"]) || !MatchesInput(reply, request, airDigest))
        return Fail(error, NVAirCompilerInvalidReply, @"Unexpected native compiler result identity");
    NSArray *statuses = [request[@"cache_policy"] isEqual:@"cold"] ? @[@"cold"] : @[@"hit", @"miss"];
    if (![statuses containsObject:reply[@"cache_status"] ?: @""])
        return Fail(error, NVAirCompilerInvalidReply, @"Unexpected native compiler cache status");
    for (NSString *name in @[@"code", @"nir", @"header"]) {
        NSData *blob = reply[name];
        if (![blob isKindOfClass:NSData.class] || ![digests[name] isEqual:Digest(blob)])
            return Fail(error, NVAirCompilerInvalidReply, @"Compiler blob digest mismatch");
    }
    NSData *code = reply[@"code"], *nir = reply[@"nir"], *header = reply[@"header"];
    NSUInteger headerSize = [request[@"stage"] isEqual:@"compute"] ? 0 : 128;
    if (!code.length || !nir.length || header.length != headerSize)
        return Fail(error, NVAirCompilerInvalidReply, @"Invalid native shader payload length");
    return reply;
}

@implementation NVAirCompilerClient {
    NSArray<NSString *> *_tools;
    NSString *_scratch;
}

- (instancetype)initWithPython:(NSString *)python script:(NSString *)script decoder:(NSString *)decoder
                       backend:(NSString *)backend scratch:(NSString *)scratch {
    if ((self = [super init])) {
        _tools = [[NSArray alloc] initWithArray:@[python, script, decoder, backend] copyItems:YES];
        _scratch = [scratch copy];
    }
    return self;
}

- (NSDictionary *)compileAIR:(NSData *)air entrypoint:(NSString *)entrypoint stage:(NSString *)stage
           functionConstants:(NSArray<NSDictionary<NSString *, id> *> *)constants
             threadsPerGroup:(NSArray<NSNumber *> *)threads cachePolicy:(NSString *)cachePolicy
                       error:(NSError **)error {
    if (error) *error = nil;
    if (![air isKindOfClass:NSData.class] || !air.length || air.length > MaxFrameBytes ||
        ![entrypoint isKindOfClass:NSString.class] || !entrypoint.length ||
        ![@[@"compute", @"vertex", @"fragment"] containsObject:stage ?: @""] ||
        (constants && ![constants isKindOfClass:NSArray.class]) ||
        (threads && ![threads isKindOfClass:NSArray.class]) ||
        ![@[@"cold", @"reuse"] containsObject:cachePolicy ?: @"cold"])
        return Fail(error, NVAirCompilerInvalidRequest, @"Invalid AIR request or cache policy");
    NSMutableDictionary *request = [@{@"version": @1, @"air": air, @"stage": stage,
        @"entrypoint": entrypoint, @"function_constants": constants ?: @[],
        @"cache_policy": cachePolicy ?: @"cold"} mutableCopy];
    if (threads) request[@"threads_per_group"] = threads;
    if (![NSPropertyListSerialization propertyList:request isValidForFormat:NSPropertyListBinaryFormat_v1_0])
        return Fail(error, NVAirCompilerInvalidRequest, @"Request contains unsupported property list values");
    NSData *payload = [NSPropertyListSerialization dataWithPropertyList:request
        format:NSPropertyListBinaryFormat_v1_0 options:0 error:error];
    if (!payload) return nil;
    if (payload.length > MaxFrameBytes) return Fail(error, NVAirCompilerInvalidRequest, @"Request exceeds frame limit");
    for (NSString *path in [_tools arrayByAddingObject:_scratch])
        if (!path.isAbsolutePath) return Fail(error, NVAirCompilerInvalidRequest, @"Compiler paths must be absolute");
    NSString *pattern = [_scratch stringByAppendingPathComponent:@"air-caller.XXXXXX"];
    char *template = strdup(pattern.fileSystemRepresentation);
    if (!template) return Fail(error, NVAirCompilerTransportFailure, @"Cannot allocate compiler paths");
    char *created = mkdtemp(template);
    NSString *directory = created ? [NSFileManager.defaultManager stringWithFileSystemRepresentation:created
                                                                                             length:strlen(created)] : nil;
    free(template);
    if (!directory) return Fail(error, NVAirCompilerTransportFailure, @"Cannot create private compiler directory");
    @try {
        NSString *input = [directory stringByAppendingPathComponent:@"request"];
        if (![payload writeToFile:input options:NSDataWritingWithoutOverwriting error:error]) return nil;
        NSArray *command = @[_tools[0], @"-I", @"-B", _tools[1], @"--decoder", _tools[2],
                             @"--backend", _tools[3], @"--scratch", _scratch];
        int status = 0;
        int rc = RunWorker(command, directory, &status);
        if (rc == ETIMEDOUT) return Fail(error, NVAirCompilerTimedOut, @"Compiler worker timed out");
        if (rc) return Fail(error, NVAirCompilerTransportFailure, @(strerror(rc)));
        return ReadReply([directory stringByAppendingPathComponent:@"reply"],
                         WIFEXITED(status) && WEXITSTATUS(status) == 0, request, error);
    } @finally {
        [NSFileManager.defaultManager removeItemAtPath:directory error:NULL];
    }
}

@end
