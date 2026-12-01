#pragma once
// newlib on the Switch has no virtual memory API. The engine only uses
// anonymous private mappings (reservations, commits and decommits), which
// ports/switch/platform/switch_posix.cpp implements over zeroed heap memory:
// Horizon backs the whole application heap with physical memory up front, so
// a reservation costs the same as a commit and protection changes are no-ops.

#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PROT_NONE 0x0
#define PROT_READ 0x1
#define PROT_WRITE 0x2
#define PROT_EXEC 0x4

#define MAP_SHARED 0x01
#define MAP_PRIVATE 0x02
#define MAP_FIXED 0x10
#define MAP_ANONYMOUS 0x20
#define MAP_ANON MAP_ANONYMOUS
#define MAP_FAILED ((void *)-1)

#define MADV_NORMAL 0
#define MADV_DONTNEED 4

void *mmap(void *address, size_t length, int protection, int flags, int fd, off_t offset);
int munmap(void *address, size_t length);
int mprotect(void *address, size_t length, int protection);
int madvise(void *address, size_t length, int advice);

#ifdef __cplusplus
}
#endif
