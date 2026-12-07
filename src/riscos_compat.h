//-----------------------------------------------------------------------------
// RISC OS (UnixLib) compatibility declarations, included in every source file
// of the RISC OS build (see the top-level CMakeLists.txt).
//-----------------------------------------------------------------------------
#ifndef SOLVESPACE_RISCOS_COMPAT_H
#define SOLVESPACE_RISCOS_COMPAT_H

#if defined(__riscos__) && defined(__cplusplus) && !defined(RISCOS_HOST_TEST)
// UnixLib's <math.h> has no long double functions. On ARM a long double is a
// double, so the compiler's built-ins do the job. Eigen uses fabsl.
// (UnixLib 5.0.3.13 declares them itself; NO_LONG_DOUBLE is its switch for
// a port that has its own, so this builds with both.)
#ifndef NO_LONG_DOUBLE
#define NO_LONG_DOUBLE
#endif
#include <math.h>
static inline long double fabsl(long double x) { return __builtin_fabs((double)x); }
#endif

#if defined(RISCOS_HOST_TEST) && defined(__cplusplus)
// The Linux test build (tests/host): main() is renamed, and called from C.
extern "C" int app_main(int argc, char **argv);
#endif

#endif
