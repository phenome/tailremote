#pragma once

#include <stdbool.h>

struct wl_display;

/* Caller must have exclusive access to the Wayland connection. */
bool tr_wayland_sync_releases(struct wl_display *display);
