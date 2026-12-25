#pragma once

#include <signal.h>
#include <stdint.h>

typedef struct tr_tray tr_tray_t;

/*
 * The tray icon, on the session bus while the caller runs tr_tray_wait. NULL without a session bus.
 * Its menu opens the Hub for the host on port, or sets *quit.
 */
tr_tray_t *tr_tray_open(uint16_t port, volatile sig_atomic_t *quit);

/* Show the number of viewers and answer the bus, for up to timeout_ms. Also waits if tray is NULL. */
void tr_tray_wait(tr_tray_t *tray, int viewers, int timeout_ms);

void tr_tray_close(tr_tray_t *tray);
