#include "../../native/commands/program_image.h"

#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct fixture {
    struct nvmtl_program_source source;
    struct nvmtl_buffer_allocation bo;
    struct nvmtl_program_location location;
    uint8_t header[128];
    uint8_t code[256];
    uint8_t image[512];
    size_t offset;
    size_t capacity;
};

static void init(struct fixture *f, enum nvmtl_native_stage stage)
{
    memset(f, 0, sizeof(*f));
    int graphics = stage != NVMTL_NATIVE_COMPUTE;
    for (size_t i = 0; i < sizeof(f->header); ++i)
        f->header[i] = (uint8_t)(i * 3);
    for (size_t i = 0; i < sizeof(f->code); ++i)
        f->code[i] = (uint8_t)(i * 7 + 11);
    memset(f->image, 0x5a, sizeof(f->image));
    memset(&f->location, 0x96, sizeof(f->location));
    f->source = (struct nvmtl_program_source){
        .stage = stage, .sm = 86, .registers = 24, .code_alignment = 128,
        .upload_code_offset = graphics ? sizeof(f->header) : 0,
        .header = graphics ? f->header : NULL, .header_bytes = graphics ? sizeof(f->header) : 0,
        .code = f->code, .code_bytes = sizeof(f->code)
    };
    f->bo = (struct nvmtl_buffer_allocation){{7, 8}, UINT64_C(0x1234560000), 4096};
    f->offset = 256;
    f->capacity = sizeof(f->image);
}

static void verify_image(const struct nvmtl_program_source *s, const struct nvmtl_program_location *loc,
                         const uint8_t *image, struct nvmtl_buffer_allocation bo, size_t offset)
{
    assert(loc->stage == s->stage && loc->registers == s->registers);
    assert(loc->space.id == bo.space.id && loc->space.generation == bo.space.generation);
    assert(loc->image_bytes == s->header_bytes + s->code_bytes);
    assert(loc->image_gpu_va == bo.gpu_va + offset);
    assert(loc->code_gpu_va == loc->image_gpu_va + s->header_bytes);
    assert(loc->entry_gpu_va == loc->code_gpu_va + s->entry_offset);
    if (s->stage == NVMTL_NATIVE_COMPUTE) {
        assert(loc->program_gpu_va == loc->entry_gpu_va && loc->header_gpu_va == 0);
    } else {
        assert(loc->program_gpu_va == loc->image_gpu_va && loc->header_gpu_va == loc->program_gpu_va);
        assert(memcmp(image, s->header, s->header_bytes) == 0);
    }
    assert(memcmp(image + s->header_bytes, s->code, s->code_bytes) == 0);
}

static unsigned checks;
static void check(struct fixture *f, enum nvmtl_program_result expected)
{
    uint8_t prior[sizeof(f->image)];
    uint8_t prior_loc[sizeof(f->location)];
    memcpy(prior, f->image, sizeof(prior));
    memcpy(prior_loc, &f->location, sizeof(prior_loc));
    assert(nvmtl_pack_program_image(&f->source, f->bo, f->offset, f->image, f->capacity, &f->location) == expected);
    if (expected == NVMTL_PROGRAM_OK) {
        verify_image(&f->source, &f->location, f->image, f->bo, f->offset);
        size_t used = f->location.image_bytes;
        assert(memcmp(f->image + used, prior + used, sizeof(prior) - used) == 0);
    } else {
        assert(memcmp(f->image, prior, sizeof(prior)) == 0);
        assert(memcmp(&f->location, prior_loc, sizeof(prior_loc)) == 0);
    }
    ++checks;
    init(f, NVMTL_NATIVE_VERTEX);
}

static void unit_tests(void)
{
    struct fixture f;
    init(&f, NVMTL_NATIVE_VERTEX);
    check(&f, NVMTL_PROGRAM_OK);
    init(&f, NVMTL_NATIVE_FRAGMENT);
    check(&f, NVMTL_PROGRAM_OK);
    init(&f, NVMTL_NATIVE_COMPUTE);
    f.source.entry_offset = 128;
    check(&f, NVMTL_PROGRAM_OK);
    f.source.sm = 89;
    check(&f, NVMTL_PROGRAM_BAD_TARGET);
    f.source.stage = (enum nvmtl_native_stage)73;
    check(&f, NVMTL_PROGRAM_BAD_TARGET);
    f.source.stage = NVMTL_NATIVE_COMPUTE;
    check(&f, NVMTL_PROGRAM_BAD_LAYOUT);
    f.source.header_bytes = 80;
    check(&f, NVMTL_PROGRAM_BAD_LAYOUT);
    f.source.header = NULL;
    check(&f, NVMTL_PROGRAM_BAD_LAYOUT);
    f.source.upload_header_offset = 48;
    check(&f, NVMTL_PROGRAM_BAD_LAYOUT);
    f.source.upload_code_offset = 96;
    check(&f, NVMTL_PROGRAM_BAD_LAYOUT);
    f.source.code_bytes = 17;
    check(&f, NVMTL_PROGRAM_BAD_LAYOUT);
    f.source.code_bytes = 0;
    check(&f, NVMTL_PROGRAM_BAD_LAYOUT);
    f.source.entry_offset = 16;
    check(&f, NVMTL_PROGRAM_BAD_LAYOUT);
    init(&f, NVMTL_NATIVE_COMPUTE);
    f.source.entry_offset = 16;
    check(&f, NVMTL_PROGRAM_BAD_ALIGNMENT);
    f.source.entry_offset = sizeof(f.code);
    check(&f, NVMTL_PROGRAM_BAD_LAYOUT);
    f.source.registers = 3;
    check(&f, NVMTL_PROGRAM_BAD_LAYOUT);
    f.source.registers = 256;
    check(&f, NVMTL_PROGRAM_BAD_LAYOUT);
    f.source.code_alignment = 96;
    check(&f, NVMTL_PROGRAM_BAD_ALIGNMENT);
    f.source.code_alignment = 192;
    check(&f, NVMTL_PROGRAM_BAD_ALIGNMENT);
    f.source.code_alignment = 256;
    check(&f, NVMTL_PROGRAM_BAD_ALIGNMENT);
    f.source.code_alignment = 256;
    f.offset = 128;
    check(&f, NVMTL_PROGRAM_OK);
    f.offset++;
    check(&f, NVMTL_PROGRAM_BAD_ALIGNMENT);
    f.capacity = 383;
    check(&f, NVMTL_PROGRAM_OUT_OF_RANGE);
    f.bo.bytes = f.offset + 383;
    check(&f, NVMTL_PROGRAM_OUT_OF_RANGE);
    f.bo.gpu_va = UINT64_MAX - 127;
    check(&f, NVMTL_PROGRAM_OUT_OF_RANGE);
    f.source.code_bytes = SIZE_MAX - 15;
    check(&f, NVMTL_PROGRAM_OUT_OF_RANGE);
    f.bo.gpu_va = (UINT64_C(1) << 40) - 128;
    f.offset = 0;
    check(&f, NVMTL_PROGRAM_OUT_OF_RANGE);
    f.bo.gpu_va = (UINT64_C(1) << 40) - 384;
    f.offset = 0;
    check(&f, NVMTL_PROGRAM_OK);
    init(&f, NVMTL_NATIVE_COMPUTE);
    f.bo.gpu_va = UINT64_C(1) << 40;
    check(&f, NVMTL_PROGRAM_OK);
    init(&f, NVMTL_NATIVE_COMPUTE);
    f.bo.gpu_va = UINT64_C(1) << 49;
    check(&f, NVMTL_PROGRAM_OUT_OF_RANGE);
    f.bo.space.generation = 0;
    check(&f, NVMTL_PROGRAM_BAD_ARGUMENT);
    f.source.code = f.image + 16;
    check(&f, NVMTL_PROGRAM_OVERLAP);
    f.source.header = f.image + 16;
    check(&f, NVMTL_PROGRAM_OVERLAP);
    assert(nvmtl_pack_program_image(&f.source, f.bo, 0, &f.location, sizeof(f.image), &f.location) == NVMTL_PROGRAM_OVERLAP);
    assert(nvmtl_pack_program_image(NULL, f.bo, 0, f.image, f.capacity, &f.location) == NVMTL_PROGRAM_BAD_ARGUMENT);
    printf("%u program image cases and argument/alias checks passed\n", checks);
}

static uint64_t parse_uint(const char *value)
{
    char *end = NULL;
    errno = 0;
    unsigned long long n = strtoull(value, &end, 10);
    assert(value[0] >= '0' && value[0] <= '9' && end && *end == '\0' && errno == 0);
    return n;
}

static uint8_t *read_file(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    assert(file && fseek(file, 0, SEEK_END) == 0);
    long length = ftell(file);
    assert(length > 0 && fseek(file, 0, SEEK_SET) == 0);
    *size = (size_t)length;
    uint8_t *bytes = malloc(*size);
    assert(bytes && fread(bytes, 1, *size, file) == *size && fclose(file) == 0);
    return bytes;
}

static void check_artifact(char **args)
{
    struct nvmtl_program_source s = {0};
    if (strcmp(args[0], "compute") == 0)
        s.stage = NVMTL_NATIVE_COMPUTE;
    else if (strcmp(args[0], "vertex") == 0)
        s.stage = NVMTL_NATIVE_VERTEX;
    else {
        assert(strcmp(args[0], "fragment") == 0);
        s.stage = NVMTL_NATIVE_FRAGMENT;
    }
    assert(parse_uint(args[1]) <= UINT32_MAX && parse_uint(args[2]) <= UINT32_MAX);
    s.sm = (uint32_t)parse_uint(args[1]);
    s.registers = (uint32_t)parse_uint(args[2]);
    s.code_alignment = parse_uint(args[3]);
    s.entry_offset = parse_uint(args[4]);
    s.upload_header_offset = parse_uint(args[5]);
    s.upload_code_offset = parse_uint(args[6]);
    uint8_t *code = read_file(args[7], &s.code_bytes);
    uint8_t *header = NULL;
    if (strcmp(args[8], "-") != 0)
        header = read_file(args[8], &s.header_bytes);
    s.code = code;
    s.header = header;
    assert(s.code_bytes <= SIZE_MAX - s.header_bytes);
    size_t total = s.code_bytes + s.header_bytes;
    uint8_t *image = malloc(total);
    assert(image);
    struct nvmtl_buffer_allocation bo = {{1, 1}, UINT64_C(0x0120000000), total};
    struct nvmtl_program_location loc;
    assert(nvmtl_pack_program_image(&s, bo, 0, image, total, &loc) == NVMTL_PROGRAM_OK);
    verify_image(&s, &loc, image, bo, 0);
    FILE *out = fopen(args[9], "wb");
    assert(out && fwrite(image, 1, total, out) == total && fclose(out) == 0);
    printf("%s registers=%u header=%zu code=%zu total=%zu test_program_va=%" PRIx64 " test_entry_va=%" PRIx64 "\n",
           args[0], loc.registers, s.header_bytes, s.code_bytes, loc.image_bytes, loc.program_gpu_va, loc.entry_gpu_va);
    free(image);
    free(header);
    free(code);
}

int main(int argc, char **argv)
{
    if (argc == 1)
        unit_tests();
    else {
        assert(argc == 12 && strcmp(argv[1], "--check-artifact") == 0);
        check_artifact(&argv[2]);
    }
    return 0;
}
