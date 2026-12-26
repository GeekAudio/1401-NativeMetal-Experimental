#include "bindings.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint64_t load_le64(const uint8_t *bytes)
{
    uint64_t result = 0;
    for (size_t i = 0; i < 8; i++)
        result |= (uint64_t)bytes[i] << (8 * i);
    return result;
}

int main(void)
{
    const struct nvmtl_address_space space = {11, 2};
    struct nvmtl_buffer_allocation resources[] = {
        {space, 0x0100200000, 768}, {space, 0x0200400000, 768}, {space, 0x0300600000, 536}
    };
    uint8_t storage[128];
    struct nvmtl_cbuf_image cbufs[] = {{6, storage, 64}, {2, storage + 64, 64}};
    struct nvmtl_global64_binding compute[] = {
        {1, NVMTL_FIXTURE_Y, 2, 24}, {0, NVMTL_FIXTURE_X, 6, 8}
    };
    memset(storage, 0xe1, sizeof storage);
    assert(nvmtl_pack_fixture_bindings(NVMTL_NATIVE_COMPUTE, space, resources, compute, 2,
                                       cbufs, 2) == NVMTL_BINDINGS_OK);
    assert(load_le64(storage + 8) == resources[NVMTL_FIXTURE_X].gpu_va + 256);
    assert(load_le64(storage + 64 + 24) == resources[NVMTL_FIXTURE_Y].gpu_va + 256);
    for (size_t i = 0; i < sizeof storage; i++)
        if ((i < 8 || i >= 16) && (i < 88 || i >= 96))
            assert(storage[i] == 0xe1);

    struct nvmtl_global64_binding vertex = {0, NVMTL_FIXTURE_VERTICES, 2, 56};
    struct nvmtl_global64_binding fragment = {0, NVMTL_FIXTURE_Y, 6, 56};
    assert(nvmtl_pack_fixture_bindings(NVMTL_NATIVE_VERTEX, space, resources, &vertex, 1,
                                       cbufs, 2) == NVMTL_BINDINGS_OK);
    assert(load_le64(storage + 120) == resources[NVMTL_FIXTURE_VERTICES].gpu_va + 256);
    assert(nvmtl_pack_fixture_bindings(NVMTL_NATIVE_FRAGMENT, space, resources, &fragment, 1,
                                       cbufs, 2) == NVMTL_BINDINGS_OK);
    assert(load_le64(storage + 56) == resources[NVMTL_FIXTURE_Y].gpu_va + 256);

    memset(storage, 0xcd, sizeof storage);
    compute[1].offset_bytes = SIZE_MAX;
    assert(nvmtl_pack_fixture_bindings(NVMTL_NATIVE_COMPUTE, space, resources, compute, 2,
                                       cbufs, 2) == NVMTL_BINDINGS_OUT_OF_RANGE);
    compute[1].offset_bytes = 24;
    cbufs[1].bytes = storage + 4;
    assert(nvmtl_pack_fixture_bindings(NVMTL_NATIVE_COMPUTE, space, resources, compute, 2,
                                       cbufs, 2) == NVMTL_BINDINGS_OVERLAP);
    cbufs[1].bytes = storage + 64;
    compute[1].cbuf = 2;
    assert(nvmtl_pack_fixture_bindings(NVMTL_NATIVE_COMPUTE, space, resources, compute, 2,
                                       cbufs, 2) == NVMTL_BINDINGS_OVERLAP);
    compute[1].cbuf = 6;
    resources[NVMTL_FIXTURE_X].bytes--;
    assert(nvmtl_pack_fixture_bindings(NVMTL_NATIVE_COMPUTE, space, resources, compute, 2,
                                       cbufs, 2) == NVMTL_BINDINGS_BAD_RESOURCE);
    resources[NVMTL_FIXTURE_X].bytes++;
    resources[NVMTL_FIXTURE_X].space.generation++;
    assert(nvmtl_pack_fixture_bindings(NVMTL_NATIVE_COMPUTE, space, resources, compute, 2,
                                       cbufs, 2) == NVMTL_BINDINGS_BAD_ADDRESS_SPACE);
    resources[NVMTL_FIXTURE_X].space = space;
    resources[NVMTL_FIXTURE_X].gpu_va = UINT64_MAX - 3;
    assert(nvmtl_pack_fixture_bindings(NVMTL_NATIVE_COMPUTE, space, resources, compute, 2,
                                       cbufs, 2) == NVMTL_BINDINGS_BAD_RESOURCE);
    resources[NVMTL_FIXTURE_X].gpu_va = resources[NVMTL_FIXTURE_Y].gpu_va + 128;
    assert(nvmtl_pack_fixture_bindings(NVMTL_NATIVE_COMPUTE, space, resources, compute, 2,
                                       cbufs, 2) == NVMTL_BINDINGS_OVERLAP);
    compute[1] = compute[0];
    assert(nvmtl_pack_fixture_bindings(NVMTL_NATIVE_COMPUTE, space, resources, compute, 2,
                                       cbufs, 2) == NVMTL_BINDINGS_BAD_LAYOUT);
    assert(nvmtl_pack_fixture_bindings(NVMTL_NATIVE_VERTEX, space, resources, &fragment, 1,
                                       cbufs, 2) == NVMTL_BINDINGS_BAD_LAYOUT);
    assert(nvmtl_pack_fixture_bindings(NVMTL_NATIVE_COMPUTE, space, resources, compute, 1,
                                       cbufs, 2) == NVMTL_BINDINGS_BAD_LAYOUT);
    for (size_t i = 0; i < sizeof storage; i++)
        assert(storage[i] == 0xcd);
    puts("PASS fixture global64 packing and transactional rejection (synthetic layout and addresses)");
}
