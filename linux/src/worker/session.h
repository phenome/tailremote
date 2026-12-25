#pragma once

#include <stdbool.h>
#include <stdatomic.h>
#include <sys/un.h>
#include <systemd/sd-bus.h>
#include <wayland-client.h>

struct session {
    atomic_bool *revoked;
    sd_bus *bus;
    char *path;
    pid_t compositor;
    char socket[sizeof(((struct sockaddr_un *)0)->sun_path)];
    dev_t device;
    ino_t inode;
};

const char *session_open(struct session *s, struct wl_display *display);
bool session_matches(struct session *s, struct wl_display *display);
const char *session_check(struct session *s);
