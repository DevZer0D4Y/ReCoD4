#include <universal/q_shared.h>
#include <universal/timing.h>
#include <qcommon/threads.h>
#if defined(__APPLE__)
#include <mach/mach_time.h>
#else
#include <time.h>
#endif
#include <chrono>
#include <thread>

namespace {
#if !defined(__APPLE__)
// Android and Linux: raw ticks are CLOCK_MONOTONIC nanoseconds, so the timebase is 1/1.
struct mach_timebase_info_data_t
{
    std::uint32_t numer;
    std::uint32_t denom;
};
#endif

const mach_timebase_info_data_t &timebase()
{
#if !defined(__APPLE__)
    static const mach_timebase_info_data_t value{1, 1};
    return value;
#else
    static const auto value = [] {
        mach_timebase_info_data_t info{};
        const auto result = mach_timebase_info(&info);
        iassert(result == KERN_SUCCESS && info.numer && info.denom);
        return info;
    }();
    return value;
#endif
}

std::uint32_t milliseconds(std::uint64_t ticks)
{
    const auto &scale = timebase();
    // Use integer conversion and a wide intermediate to preserve the engine's
    // intentional uint32 millisecond wrap without an earlier tick overflow.
    const auto nanos = static_cast<__uint128_t>(ticks) * scale.numer / scale.denom;
    return static_cast<std::uint32_t>(nanos / 1000000);
}
}

double msecPerRawTimerTick;
double qpc2msec;

double SecondsPerTick()
{
    const auto &scale = timebase();
    return static_cast<double>(scale.numer) / scale.denom / 1000000000.0;
}

void InitTiming()
{
    const auto &scale = timebase();
    msecPerRawTimerTick = static_cast<double>(scale.numer) / scale.denom / 1000000.0L;
    qpc2msec = static_cast<double>(msecPerRawTimerTick);
}

std::uint64_t Sys_ReadRawTimer()
{
#if defined(__APPLE__)
    return mach_absolute_time();
#else
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<std::uint64_t>(now.tv_sec) * 1000000000ull + static_cast<std::uint64_t>(now.tv_nsec);
#endif
}

std::uint32_t Sys_Milliseconds()
{
    // C++ static initialization establishes one shared epoch, even if worker
    // threads make the first calls simultaneously.
    static const auto start = Sys_ReadRawTimer();
    return milliseconds(Sys_ReadRawTimer() - start);
}

std::uint32_t Sys_MillisecondsRaw()
{
    return milliseconds(Sys_ReadRawTimer());
}

void Sys_Sleep(std::uint32_t milliseconds)
{
    if (milliseconds == 0)
        std::this_thread::yield();
    else
        std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}
