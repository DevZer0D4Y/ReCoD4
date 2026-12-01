// Stack capture for the engine's diagnostics on Android (see compat/include/execinfo.h).
#if defined(__ANDROID__)
#include <dlfcn.h>
#include <stdio.h>
#include <stdint.h>
#include <unistd.h>
#include <unwind.h>

namespace {
struct UnwindState
{
    void **frames;
    int capacity;
    int count;
};

_Unwind_Reason_Code Collect(struct _Unwind_Context *context, void *argument)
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

extern "C" int kisak_backtrace(void **frames, int capacity)
{
    if (!frames || capacity <= 0)
        return 0;
    UnwindState state{frames, capacity, 0};
    _Unwind_Backtrace(Collect, &state);
    return state.count;
}

extern "C" void kisak_backtrace_symbols_fd(void *const *frames, int count, int fd)
{
    for (int i = 0; i < count; ++i)
    {
        Dl_info info{};
        char line[512];
        int length;
        if (dladdr(frames[i], &info) && info.dli_fname)
        {
            const uintptr_t base = reinterpret_cast<uintptr_t>(info.dli_fbase);
            const uintptr_t pc = reinterpret_cast<uintptr_t>(frames[i]);
            length = snprintf(line, sizeof(line), "#%02d pc %08zx %s (%s)\n", i, static_cast<size_t>(pc - base), info.dli_fname,
                              info.dli_sname ? info.dli_sname : "?");
        }
        else
            length = snprintf(line, sizeof(line), "#%02d pc %p\n", i, frames[i]);
        if (length > 0)
            write(fd, line, static_cast<size_t>(length < static_cast<int>(sizeof(line)) ? length : sizeof(line) - 1));
    }
}
#endif
