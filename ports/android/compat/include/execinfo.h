#pragma once
// backtrace() for Android API levels below 33, where bionic has no
// <execinfo.h>. The engine uses it for diagnostics in Com_Error/Sys_Error and
// asserts. glibc builds use the system header (this directory is only on the
// include path of Android builds; see ports/android/CMakeLists.txt).
#if defined(__ANDROID__) && __ANDROID_API__ < 33
#ifdef __cplusplus
extern "C" {
#endif
int kisak_backtrace(void **frames, int capacity);
void kisak_backtrace_symbols_fd(void *const *frames, int count, int fd);
#ifdef __cplusplus
}
#endif
#define backtrace kisak_backtrace
#define backtrace_symbols_fd kisak_backtrace_symbols_fd
#else
#include_next <execinfo.h>
#endif
