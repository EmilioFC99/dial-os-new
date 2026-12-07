#ifndef DIALOS_WORKER_CLOCK_H
#define DIALOS_WORKER_CLOCK_H

#include "constants.h"

#include <time.h>

static inline uint64_t worker_monotonic_ns(void) {
    struct timespec timestamp;
    if (clock_gettime(CLOCK_MONOTONIC, &timestamp) != 0) {
        return 0ull;
    }
    return (uint64_t)timestamp.tv_sec * NANOSECONDS_PER_SECOND + (uint64_t)timestamp.tv_nsec;
}

#endif
