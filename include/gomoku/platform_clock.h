#ifndef GOMOKU_PLATFORM_CLOCK_H
#define GOMOKU_PLATFORM_CLOCK_H

#include <stdint.h>

/* 返回跨平台单调递增毫秒时间戳，不受系统墙钟回拨影响 */
uint64_t platform_now_ms(void *context);

#endif
