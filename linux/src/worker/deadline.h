#pragma once

#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

/* Include suspend time. Never continue an authorization across a long pause. */
static inline int64_t boot_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static inline bool ready_before(int fd, short events, int64_t deadline) {
    struct pollfd p = {fd, events, 0};
    int64_t left = deadline - boot_ms();
    return left > 0 && poll(&p, 1, left) == 1 && !(p.revents & (POLLERR | POLLNVAL)) &&
           (p.revents & (events | POLLHUP)) && boot_ms() < deadline;
}
