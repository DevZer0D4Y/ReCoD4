// POSIX pieces newlib on the Switch lacks, and small libnx wrappers
// (switch_platform.h) for code that must not include <switch.h>.

#include "switch_platform.h"

#include <switch.h>

#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>

namespace {
std::mutex g_mapLock;
std::map<uintptr_t, size_t> g_mappings; // base -> length

constexpr size_t kPage = 0x1000;

size_t RoundUp(size_t length) { return (length + kPage - 1) & ~(kPage - 1); }

// Mapping containing [address, address + length), or end().
std::map<uintptr_t, size_t>::iterator Find(uintptr_t address, size_t length)
{
    auto next = g_mappings.upper_bound(address);
    if (next == g_mappings.begin())
        return g_mappings.end();
    auto entry = std::prev(next);
    if (address - entry->first <= entry->second && length <= entry->second - (address - entry->first))
        return entry;
    return g_mappings.end();
}
} // namespace

extern "C" void *mmap(void *address, size_t length, int protection, int flags, int fd, off_t offset)
{
    (void)protection;
    (void)offset;
    if (!length || fd != -1 || !(flags & MAP_ANONYMOUS))
    {
        errno = EINVAL;
        return MAP_FAILED;
    }
    std::lock_guard<std::mutex> guard(g_mapLock);
    if (flags & MAP_FIXED)
    {
        // Only used to decommit part of an existing mapping: the next commit
        // must see zero-filled pages, as with a fresh anonymous mapping.
        const auto begin = reinterpret_cast<uintptr_t>(address);
        if (Find(begin, length) == g_mappings.end())
        {
            errno = EINVAL;
            return MAP_FAILED;
        }
        memset(address, 0, length);
        return address;
    }
    const size_t bytes = RoundUp(length);
    void *memory = aligned_alloc(kPage, bytes);
    if (!memory)
    {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    memset(memory, 0, bytes);
    g_mappings.emplace(reinterpret_cast<uintptr_t>(memory), bytes);
    return memory;
}

extern "C" int munmap(void *address, size_t length)
{
    std::lock_guard<std::mutex> guard(g_mapLock);
    const auto base = reinterpret_cast<uintptr_t>(address);
    auto entry = g_mappings.find(base);
    if (entry != g_mappings.end())
    {
        free(address);
        g_mappings.erase(entry);
        return 0;
    }
    if (Find(base, length) != g_mappings.end())
        return 0; // partial unmap: memory stays until the whole mapping goes
    errno = EINVAL;
    return -1;
}

extern "C" int mprotect(void *, size_t, int)
{
    return 0;
}

extern "C" int madvise(void *address, size_t length, int advice)
{
    if (advice == MADV_DONTNEED)
    {
        std::lock_guard<std::mutex> guard(g_mapLock);
        if (Find(reinterpret_cast<uintptr_t>(address), length) != g_mappings.end())
            memset(address, 0, length);
    }
    return 0;
}

// newlib declares these but the Switch has no implementation.
extern "C" long sysconf(int name)
{
    switch (name)
    {
    case _SC_PAGESIZE:
        return static_cast<long>(kPage);
    case _SC_NPROCESSORS_CONF:
    case _SC_NPROCESSORS_ONLN:
        return 3; // application cores
    case _SC_PHYS_PAGES:
        return static_cast<long>(KisakSwitch_TotalMemory() / kPage);
    default:
        errno = EINVAL;
        return -1;
    }
}

// Positioned read: seek, read and restore under one lock, so concurrent
// pread callers sharing a descriptor cannot interleave. Reading at or past the
// end returns 0 as POSIX requires; the Switch file system reports an error for
// an offset beyond the end, which the fastfile loader's read-ahead reaches.
extern "C" ssize_t pread(int fd, void *buffer, size_t count, off_t offset)
{
    static std::mutex lock;
    std::lock_guard<std::mutex> guard(lock);
    struct stat info;
    if (fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && offset >= info.st_size)
        return 0;
    const off_t saved = lseek(fd, 0, SEEK_CUR);
    if (saved < 0 || lseek(fd, offset, SEEK_SET) < 0)
        return -1;
    const ssize_t got = read(fd, buffer, count);
    const int error = errno;
    lseek(fd, saved, SEEK_SET);
    errno = error;
    return got;
}

// newlib's getentropy() (used by std::random_device) expects this hook,
// which libnx does not provide; the kernel-seeded generator serves it.
extern "C" int _getentropy_r(struct _reent *, void *buffer, size_t length)
{
    randomGet(buffer, length);
    return 0;
}

// rename() with POSIX semantics: replace an existing file. The Switch's file
// system refuses to rename onto an existing name (EEXIST), which made every
// checkpoint and "save and quit" fail ("could not be committed (File exists)")
// and would do the same to configs, downloads and the log rotation. Every call
// to rename() is routed here (--wrap=rename, ports/switch/CMakeLists.txt).
extern "C" int __real_rename(const char *from, const char *to);
extern "C" int __wrap_rename(const char *from, const char *to)
{
    if (__real_rename(from, to) == 0)
        return 0;
    const int error = errno;
    struct stat source, target;
    if (stat(from, &source) != 0 || stat(to, &target) != 0 || !S_ISREG(target.st_mode) || S_ISDIR(source.st_mode))
    {
        errno = error;
        return -1;
    }
    if (unlink(to) != 0)
    {
        errno = error;
        return -1;
    }
    return __real_rename(from, to);
}

extern "C" uint64_t KisakSwitch_TotalMemory(void)
{
    u64 value = 0;
    if (R_FAILED(svcGetInfo(&value, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0)))
        return 0;
    return value;
}

extern "C" uint64_t KisakSwitch_UsedMemory(void)
{
    u64 value = 0;
    if (R_FAILED(svcGetInfo(&value, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0)))
        return 0;
    return value;
}

extern "C" void KisakSwitch_SpreadThread(int preferredCore)
{
    // Cores 0-2 belong to the application; core 3 is the system's.
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, preferredCore >= 0 && preferredCore <= 2 ? preferredCore : -3, 0x7);
}

extern "C" void KisakSwitch_SetLoadingBoost(int enabled)
{
    static int current = -1;
    const int wanted = enabled ? 1 : 0;
    if (current == wanted)
        return;
    current = wanted;
    appletSetCpuBoostMode(wanted ? ApmCpuBoostMode_FastLoad : ApmCpuBoostMode_Normal);
}

extern "C" uint32_t KisakSwitch_CurrentThreadId(void)
{
    u64 id = 0;
    svcGetThreadId(&id, CUR_THREAD_HANDLE);
    return static_cast<uint32_t>(id);
}

extern "C" const char *KisakSwitch_DataRoot(void)
{
    // sdmc:/switch/cod4, spelled as a plain absolute path (libnx resolves it on
    // the SD card): engine code that tests for a leading '/' then sees an absolute path.
    return "/switch/cod4";
}

// ---------------------------------------------------------------------------
// execinfo (compat/include/execinfo.h)

#include <unwind.h>
#include <unistd.h>
#include <cstdio>

// Start of the memory region holding this program's code: the NRO's load
// address, so printed offsets match `addr2line -e cod4sp.elf`.
extern "C" uintptr_t KisakSwitch_ModuleBase(void)
{
    static uintptr_t base = [] {
        MemoryInfo info{};
        u32 page = 0;
        if (R_FAILED(svcQueryMemory(&info, &page, reinterpret_cast<u64>(&KisakSwitch_ModuleBase))))
            return uintptr_t(0);
        return static_cast<uintptr_t>(info.addr);
    }();
    return base;
}

namespace {
struct UnwindState
{
    void **frames;
    int capacity;
    int count;
};

_Unwind_Reason_Code CollectFrame(struct _Unwind_Context *context, void *argument)
{
    auto *state = static_cast<UnwindState *>(argument);
    const uintptr_t pc = _Unwind_GetIP(context);
    if (pc)
    {
        if (state->count >= state->capacity)
            return _URC_END_OF_STACK;
        state->frames[state->count++] = reinterpret_cast<void *>(pc);
    }
    return _URC_NO_REASON;
}
} // namespace

extern "C" int backtrace(void **frames, int capacity)
{
    if (!frames || capacity <= 0)
        return 0;
    UnwindState state{frames, capacity, 0};
    _Unwind_Backtrace(CollectFrame, &state);
    return state.count;
}

extern "C" void backtrace_symbols_fd(void *const *frames, int count, int fd)
{
    const uintptr_t base = KisakSwitch_ModuleBase();
    for (int i = 0; i < count; ++i)
    {
        const uintptr_t pc = reinterpret_cast<uintptr_t>(frames[i]);
        char line[96];
        const int length = pc >= base
            ? snprintf(line, sizeof(line), "#%02d nro+0x%zx\n", i, static_cast<size_t>(pc - base))
            : snprintf(line, sizeof(line), "#%02d 0x%zx\n", i, static_cast<size_t>(pc));
        if (length > 0)
            write(fd, line, static_cast<size_t>(length));
    }
}
