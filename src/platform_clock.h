#ifndef PLATFORM_CLOCK_H
#define PLATFORM_CLOCK_H

#include <time.h>

static inline time_t monotonic_sec(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec;
}

#endif /* PLATFORM_CLOCK_H */
