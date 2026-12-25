#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

#define TR_SERVICE_UNIT "tailremote-host.service"

typedef enum {
    TR_LINK_KEEP = -1, /* as chosen last */
    TR_LINK_NEW = 0,   /* a new Tailcat link on each start */
    TR_LINK_STABLE = 1,
} tr_link_t;

/*
 * Start the host as the systemd user service and wait until it answers, and
 * unless link is TR_LINK_KEEP, until its Tailcat link or error is known. A host
 * running with the other link choice is restarted, a busy one is left alone. Setting *cancel ends the wait.
 */
bool tr_service_start(tr_link_t link, const atomic_bool *cancel, char *err, size_t cap);

/* 1 if stopped, 0 if it was not running, -1 with err set. */
int tr_service_stop(char *err, size_t cap);
