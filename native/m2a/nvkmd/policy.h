#ifndef NM3_POLICY_H
#define NM3_POLICY_H
#include "managed.h"
/* Non-interposable link policy, with no runtime override. */
struct nm3_policy {
    uint32_t abi;
    bool allow_device;
    struct nm2a_rm_endpoint endpoint;
};
extern const struct nm3_policy nm3_policy;
#endif
