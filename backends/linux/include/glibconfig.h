// GLib keeps this header in the library folder, where each distribution has its own path.
// blood can't ask pkg-config, so look in the known ones, then on CPATH.
#if __has_include("/usr/lib/x86_64-linux-gnu/glib-2.0/include/glibconfig.h") && defined(__x86_64__)
#include "/usr/lib/x86_64-linux-gnu/glib-2.0/include/glibconfig.h"
#elif __has_include("/usr/lib/aarch64-linux-gnu/glib-2.0/include/glibconfig.h") && defined(__aarch64__)
#include "/usr/lib/aarch64-linux-gnu/glib-2.0/include/glibconfig.h"
#elif __has_include("/usr/lib64/glib-2.0/include/glibconfig.h")
#include "/usr/lib64/glib-2.0/include/glibconfig.h"
#elif __has_include("/usr/lib/glib-2.0/include/glibconfig.h")
#include "/usr/lib/glib-2.0/include/glibconfig.h"
#else
#include_next <glibconfig.h>
#endif
