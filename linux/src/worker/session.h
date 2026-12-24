#pragma once

#include <stdint.h>
#include <systemd/sd-bus.h>

struct session {
    sd_bus *bus;
    char *path;
    int64_t next_check;
};

const char *session_open(struct session *s);
const char *session_check(struct session *s, int64_t now);
