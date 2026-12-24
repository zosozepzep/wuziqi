/* 跨平台单调毫秒时钟实现，供搜索时间预算与对局计时使用。 */
#if defined(_WIN32)
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <windows.h>
#else
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <time.h>
#endif
#include "gomoku/platform_clock.h"

/* 返回当前单调时间戳（毫秒）；Windows 端静态缓存计数器频率以避免重复系统查询 */
uint64_t platform_now_ms(void *context)
{
    (void)context;
#if defined(_WIN32)
    static LARGE_INTEGER cached_freq;
    LARGE_INTEGER counter;
    uint64_t freq;
    if (!cached_freq.QuadPart) QueryPerformanceFrequency(&cached_freq);
    QueryPerformanceCounter(&counter);
    freq = (uint64_t)cached_freq.QuadPart;
    return (uint64_t)(counter.QuadPart / cached_freq.QuadPart) * 1000 +
           ((uint64_t)counter.QuadPart % freq) * 1000 / freq;
#else
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0;
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
#endif
}
