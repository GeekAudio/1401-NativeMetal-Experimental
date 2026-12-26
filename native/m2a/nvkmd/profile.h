#ifndef NM3_PROFILE_H
#define NM3_PROFILE_H
#import <Foundation/Foundation.h>
#include "policy.h"

/* Explicitly accept only a closed profile. Numeric zero is not a plist boolean. */
static inline BOOL nm3_closed_profile(NSDictionary *p)
{
    return [p isKindOfClass:NSDictionary.class] && p[@"submit"] == (__bridge id)kCFBooleanFalse;
}
static inline BOOL nm3_may_submit(BOOL submit)
{
    return submit && nm3_policy.abi == NM3_ABI && nm3_policy.allow_device;
}
#endif
