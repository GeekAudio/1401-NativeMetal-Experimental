# Offline AIR compiler for GA102

This prototype accepts the trimmed LLVM bitcode wrapper selected from a metallib by function name. The r13 AIR reader decodes it to LLVM assembly. The frontend reads the AIR stage and argument metadata and lowers each supported instruction to scalar SSA. The backend constructs Mesa NIR from those operations, validates it, and compiles it for SM86 with NAK.

The supported inputs use AIR 2.8, Metal 3.0, little-endian 64-bit device pointers and straight-line control flow. The compute entry uses the grid X coordinate and global loads and stores. The vertex entry reads global memory by vertex ID and writes position. The fragment entry reads pixel position and global memory and writes one color at location zero. Required scalar `uint` function constants are supported for the AIR initializer form described below. Unsupported instructions, specializations, layouts and stages produce compilation errors.

## Build and run

Use the assertion-enabled x86_64 Mesa build prepared with the r13 patch chain. Its ordered source-inputs manifest and generated headers accompany the build. Supply the r13 nvmtl-air-dis executable with its matching adjacent air-runtime directory. Run from the repository root with a fresh private batch directory.

```sh
python3 -B tests/native-metal-v1/fixture.py --metal
python3 -B native/air/build_backend.py \
  --mesa-build "$MESA_BUILD" --inputs "$SOURCE_INPUTS" \
  --source native/air/backend.c --output "$BATCH/bin/native-air-backend"
for stage in compute vertex fragment; do
  python3 -B tests/native-air/compile_fixture.py --stage "$stage" \
    --backend "$BATCH/bin/native-air-backend" --decoder "$AIR_DECODER" \
    --source-inputs "$SOURCE_INPUTS" --output "$BATCH/handoff" || exit 1
done
```

The build verifies that the linked validator accepts a valid module and rejects an invalid subgroup size. It records the linked archive identities, link map and host compiler. The fixture harness verifies the backend receipt, source revision, AIR and reflected bindings before exporting the stage directory. SHA256SUMS is written after the stage artifacts.

For other supported AIR, run the frontend with an explicit stage and entry name. Pass its program.ir to the backend with an existing empty output directory. Compute takes an additional `--local-size X Y Z` for workgroup specialization. Graphics stages take their input builtins and outputs from the lowered program. Shader output uses the directory interface in [the stage handoff writer](../../tests/native-air/compile_fixture.py).

## Compiling an entry supplied by a Metal caller

`NVAirCompilerClient` accepts the selected AIR wrapper as `NSData`. Construct the client once using the absolute paths from the caller's trusted tool configuration and an existing private scratch directory. Link its Objective-C implementation into the calling process with ARC and Foundation. The worker uses Python 3.9 or later, the adjacent `frontend.py` and `build_backend.py`, the certified SM86 backend and its matching `backend-build.json`, and the decoder with its adjacent r13 `air-runtime`. The call is synchronous. A pipeline builder can invoke it on its compiler queue.

```objc
NVAirCompilerClient *compiler = [[NVAirCompilerClient alloc]
    initWithPython:pythonPath script:workerPath decoder:decoderPath
    backend:backendPath scratch:privateScratchPath];
uint32_t littleFactor = CFSwapInt32HostToLittle(4099);
NSData *value = [NSData dataWithBytes:&littleFactor length:sizeof littleFactor];
NSArray *constants = @[@{@"index": @13, @"type": @"uint", @"data": value}];
NSDictionary *result = [compiler compileAIR:selectedEntryAIR
    entrypoint:selectedEntryName stage:@"compute" functionConstants:constants
    threadsPerGroup:@[@32, @1, @1] cachePolicy:@"cold" error:&error];
if (!result) return nil;
NSData *instructions = result[@"code"];
NSDictionary *layout = result[@"layout"];
```

Use an empty constant array for an entry without function constants, and supply all declared required indices for a specialized entry. A graphics call supplies `nil` for the threadgroup shape. Each constant contains a Metal index, AIR type and four little-endian value bytes. The frontend matches the AIR declaration and verifies the initializer's one-to-one copy before lowering the resulting loads. Missing, extra and duplicate indices, optional constants, unsupported types and initializer forms return a compiler error.

The worker entry point reads one binary property list from stdin and writes one binary property list to stdout. The tool configuration belongs to the caller. Requests contain data only.

| Request | Value |
|---|---|
| `version`, `air`, `entrypoint`, `stage` | Integer 1, raw trimmed AIR bytes, exact symbol, and `compute`, `vertex` or `fragment` |
| `function_constants` | Array of dictionaries containing `index`, `type` and `data` |
| `threads_per_group` | Three positive integers for compute, omitted for graphics |
| `cache_policy` | `cold` (default) or `reuse` |

On success the reply has `ok=true`, `contract=1401.native.compiler.v1`, `gpu=GA102`, `sm=86`, the selected entry and stage, and three byte payloads with their SHA-256 digests. `nir` contains the validated Mesa NIR text dump, `code` the SM86 instructions, and `header` the graphics program header. Compute returns an empty header. The `layout` dictionary includes NAK usage, entry offset and alignment, stage I/O and CB binding locations. `reflection` preserves the source argument ordinals, Metal indices, declared access and actual access. Resource lengths, Metal buffer offsets and GPU addresses are supplied later by the encoder. The fixture-specific directory exporter remains available for the M2 handoff. A rejected request returns `ok=false`, an error message and nonzero process status. The client returns nil and sets NSError.

The cache key starts with `1401.native.air-nir-nak.v1.`. Its SHA-256 suffix covers the AIR digest, symbol, stage, sorted typed constant bytes, workgroup shape, target, worker/frontend identities, Python, decoder and its two libraries, and NAK binary and build receipt including Mesa and patch provenance. Cold calls compile without reading or publishing a cache entry. Reuse calls use only the dedicated native directory under the supplied scratch root, verify the stored payload and request identity and publish atomically on a miss. A corrupt entry fails the request. The compatibility cache and its SPIR-V artifacts are outside this lookup. A repeat cold compile can be compared directly with the returned warm artifacts.

## Bindings and validation

Each active Metal buffer slot uses a little-endian 64-bit GPU address at eight times its index in constant buffer 1. Supply the address of the first byte visible to the shader, including the Metal buffer offset. Workgroup dimensions at dispatch must match the compiled variant. On GA102 the separate 128-byte graphics program header immediately precedes the aligned machine instructions in the upload. Compute uses a QMD.

To replay the caller interface, use a fresh output path and an accepted three-stage handoff directory.

```sh
python3 -B tests/native-air/test_caller.py --backend "$BATCH/bin/native-air-backend" \
  --decoder "$AIR_DECODER" --prior "$BATCH/handoff" --scratch "$BATCH/caller-test"
```

This test builds an additional Metal kernel, compares caller specialization with an independently compiled literal kernel and exercises cache isolation and refusal behavior. Pixel values, GPU memory visibility and completion require an independently verified native GPU submission.
