#include "c_interface.h"

#include "external.h"

// wmemcmp in the UCRT's <wchar.h> uses SSE2 intrinsics. It links only if clang-cl finds its own
// resource headers, which define them inline.
#include <wchar.h>

wchar_t const* g_first = L"iris";
wchar_t const* g_second = L"iris";
int g_comparison = 0;

extern "C" void foo()
{
    foo_external();

    g_comparison = wmemcmp(g_first, g_second, 4);
}
