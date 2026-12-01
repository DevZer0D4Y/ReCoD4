#pragma once
// Backtraces for Sys_Error and crash logs on the Switch (newlib has no
// execinfo). Implemented in ports/switch/platform/switch_posix.cpp with the
// libgcc unwinder; addresses are printed as offsets into the NRO, which
// `aarch64-none-elf-addr2line -e cod4sp.elf` resolves.

#ifdef __cplusplus
extern "C" {
#endif

int backtrace(void **frames, int capacity);
void backtrace_symbols_fd(void *const *frames, int count, int fd);

#ifdef __cplusplus
}
#endif
