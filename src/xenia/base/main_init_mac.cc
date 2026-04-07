/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2023 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/base/platform.h"

#if XE_ARCH_ARM64
#include <sys/sysctl.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

class StartupCpuFeatureCheck {
 public:
  StartupCpuFeatureCheck() {
    int has_neon = 0;
    size_t len = sizeof(has_neon);
    sysctlbyname("hw.optional.neon", &has_neon, &len, NULL, 0);
    if (!has_neon) {
      fprintf(stderr,
              "Your CPU does not support NEON, which is required by Xenia.\n");
      exit(1);
    }
  }
};

__attribute__((init_priority(101))) static StartupCpuFeatureCheck
    gStartupCpuFeatureCheck;
#endif  // XE_ARCH_ARM64
