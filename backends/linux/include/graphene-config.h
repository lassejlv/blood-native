// Graphene keeps this header in the library folder, where each distribution has its own path.
// blood can't ask pkg-config, so look in the known ones, then on CPATH.
#if __has_include("/usr/lib/x86_64-linux-gnu/graphene-1.0/include/graphene-config.h") && defined(__x86_64__)
#include "/usr/lib/x86_64-linux-gnu/graphene-1.0/include/graphene-config.h"
#elif __has_include("/usr/lib/aarch64-linux-gnu/graphene-1.0/include/graphene-config.h") && defined(__aarch64__)
#include "/usr/lib/aarch64-linux-gnu/graphene-1.0/include/graphene-config.h"
#elif __has_include("/usr/lib64/graphene-1.0/include/graphene-config.h")
#include "/usr/lib64/graphene-1.0/include/graphene-config.h"
#elif __has_include("/usr/lib/graphene-1.0/include/graphene-config.h")
#include "/usr/lib/graphene-1.0/include/graphene-config.h"
#else
#include_next <graphene-config.h>
#endif
