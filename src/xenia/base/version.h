#ifndef XENIA_VERSION_H_
#define XENIA_VERSION_H_

#define XENIA_VERSION_MAJOR 2
#define XENIA_VERSION_MINOR 0
#define XENIA_VERSION_PATCH 0
#define XENIA_VERSION_BUILD 0

#define XENIA_VERSION_STRING "2.0.0.0"

#ifndef XE_BUILD_COMMIT
#define XE_BUILD_COMMIT "unknown"
#endif
#ifndef XE_BUILD_COMMIT_SHORT
#define XE_BUILD_COMMIT_SHORT "????????"
#endif
#ifndef XE_BUILD_BRANCH
#define XE_BUILD_BRANCH "unknown"
#endif
#ifndef XE_BUILD_DATE
#define XE_BUILD_DATE "unknown"
#endif
#ifndef XE_BUILD_IS_PR
#define XE_BUILD_IS_PR 0
#endif
#ifndef XE_BUILD_PR_NUMBER
#define XE_BUILD_PR_NUMBER "0"
#endif

#endif  // XENIA_VERSION_H_