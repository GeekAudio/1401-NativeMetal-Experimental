#include "policy.h"
__attribute__((section("__TEXT,__const"), visibility("hidden")))
const struct nm3_policy nm3_policy = {
    NM3_ABI, false, {UINT64_C(0), UINT64_C(0), 0x10de, 0x2206}
};
