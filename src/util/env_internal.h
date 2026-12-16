#ifndef LSMKV_UTIL_ENV_INTERNAL_H_
#define LSMKV_UTIL_ENV_INTERNAL_H_

#include "lsmkv/env.h"

namespace lsmkv {

// Native recovery refuses a symlink at the final directory component.
// Custom environments own their path and filesystem semantics.
Status ListRecoveryDirectory(Env& env, const std::string& path,
                             std::vector<std::string>& names);

}  // namespace lsmkv

#endif
