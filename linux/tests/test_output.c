#include "worker/output.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

/* Force a collision with a fixture created before admission. */
static bool collide;
ssize_t __real_getrandom(void *, size_t, unsigned);
ssize_t __wrap_getrandom(void *buf, size_t len, unsigned flags) {
    if (!collide) return __real_getrandom(buf, len, flags);
    memset(buf, 0, len);
    return (ssize_t)len;
}

/* Faults on the IPC boundary only. Still use the verified guest compositor. */
static const char *reject;
static bool lose_create;
static int lose_fd = -1;
static char lost_name[48];
ssize_t __real_recv(int fd, void *buf, size_t len, int flags);
ssize_t __wrap_recv(int fd, void *buf, size_t len, int flags) {
    ssize_t n = __real_recv(fd, buf, len, flags);
    if (fd != lose_fd) return n;
    lose_fd = -1;
    return 0;
}
ssize_t __real_send(int fd, const void *buf, size_t len, int flags);
ssize_t __wrap_send(int fd, const void *buf, size_t len, int flags) {
    static const char create[] = "/output create headless ";
    if (lose_create && len > strlen(create) && !memcmp(buf, create, strlen(create))) {
        lose_fd = fd;
        lose_create = false;
        snprintf(lost_name, sizeof(lost_name), "%s", (const char *)buf + strlen(create));
    }
    if (reject && len >= strlen(reject) && !memcmp(buf, reject, strlen(reject))) {
        reject = NULL;
        const char bad[] = "/invalid-lab-command";
        return __real_send(fd, bad, sizeof(bad)-1, flags) > 0 ? (ssize_t)len : -1;
    }
    return __real_send(fd, buf, len, flags);
}

int main(void) {
    if (!getenv("TR_DISPOSABLE_OUTPUT_GUEST")) return 77;
    struct wl_display *d = wl_display_connect(NULL);
    struct session session = {0};
    assert(d && !session_open(&session, d));
    struct output_lease *lease = NULL;
    assert(output_create(&lease, &session, -1, 600, 1) == OUTPUT_INVALID && !lease);
    collide = true;
    assert(output_create(&lease, &session, 800, 600, 1) == OUTPUT_DENIED && !lease);
    collide = false;
    puts("COLLISION_OK");
    assert(output_create(&lease, &session, 960, 640, 1) == OUTPUT_OK);
    struct output_info info;
    assert(output_inspect(lease, &info) == OUTPUT_OK);
    assert(info.width == 960 && info.height == 640 && info.scale == 1);
    puts("CREATE_OK");
    struct output_info again;
    assert(output_create(&lease, &session, 800, 600, 1) == OUTPUT_OK);
    assert(output_inspect(lease, &again) == OUTPUT_OK && !strcmp(info.name, again.name));
    assert(again.width == 960 && again.height == 640);
    assert(output_resize(lease, "TAILREMOTE", 800, 600, 1) == OUTPUT_DENIED);
    assert(output_resize(lease, info.name, 800, 600, 3) == OUTPUT_INVALID);
    assert(output_resize(lease, info.name, 7680, 4320, 2) == OUTPUT_INVALID);
    assert(output_resize(lease, info.name, 640, 960, 2) == OUTPUT_OK);
    assert(output_inspect(lease, &again) == OUTPUT_OK);
    assert(again.width == 1280 && again.height == 1920 && again.scale == 2);
    puts("RESIZE_OK");
    assert(output_remove(&lease, "virtual") == OUTPUT_DENIED);
    assert(output_remove(&lease, "LAB-UNRELATED") == OUTPUT_DENIED);
    assert(output_remove(&lease, "Virtual-1") == OUTPUT_DENIED);
    assert(output_remove(&lease, info.name) == OUTPUT_OK);
    assert(output_inspect(lease, &again) == OUTPUT_ABSENT);
    assert(output_cleanup(&lease) == OUTPUT_ABSENT);
    puts("REMOVE_OK");
    assert(output_create(&lease, &session, 800, 600, 1) == OUTPUT_OK);
    assert(output_inspect(lease, &info) == OUTPUT_OK);
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "hyprctl output remove %s && hyprctl output create headless %s",
             info.name, info.name);
    assert(system(cmd) == 0);
    FILE *replacement = fopen("/tmp/replacement", "w");
    assert(replacement && fputs(info.name, replacement) >= 0 && !fclose(replacement));
    assert(output_inspect(lease, &again) == OUTPUT_EXPIRED);
    assert(output_resize(lease, info.name, 960, 640, 1) == OUTPUT_EXPIRED);
    assert(output_remove(&lease, info.name) == OUTPUT_EXPIRED);
    assert(output_cleanup(&lease) == OUTPUT_EXPIRED);
    output_free(lease);
    lease = NULL;
    puts("REPLACEMENT_OK");
    reject = "/eval ";
    assert(output_create(&lease, &session, 800, 600, 1) == OUTPUT_CREATE_FAILED);
    assert(!lease);
    puts("ROLLBACK_OK");
    assert(output_create(&lease, &session, 800, 600, 1) == OUTPUT_OK);
    assert(output_inspect(lease, &info) == OUTPUT_OK);
    reject = "j/monitors all";
    assert(output_cleanup(&lease) == OUTPUT_READ_FAILED && lease);
    reject = "/output remove";
    assert(output_cleanup(&lease) == OUTPUT_REMOVE_FAILED && lease);
    reject = "/eval ";
    assert(output_resize(lease, info.name, 900, 600, 1) == OUTPUT_RESIZE_FAILED);
    assert(output_inspect(lease, &again) == OUTPUT_OK && again.width == 800);
    session.inode++;
    assert(output_cleanup(&lease) == OUTPUT_SESSION_FAILED && lease);
    session.inode--;
    assert(output_cleanup(&lease) == OUTPUT_OK && !lease);
    puts("RETRY_OK");

    reject = "/output create ";
    assert(output_create(&lease, &session, 800, 600, 1) == OUTPUT_CREATE_FAILED);
    assert(!lease);
    lease = NULL;
    lose_create = true;
    assert(output_create(&lease, &session, 800, 600, 1) == OUTPUT_UNKNOWN);
    assert(output_create(&lease, &session, 800, 600, 1) == OUTPUT_UNKNOWN);
    assert(output_cleanup(&lease) == OUTPUT_UNKNOWN);
    output_free(lease);
    lease = NULL;
    /* The fixture alone knows this was an acknowledged create. */
    snprintf(cmd, sizeof(cmd), "hyprctl -j monitors all | grep -q %s && hyprctl output remove %s",
             lost_name, lost_name);
    assert(system(cmd) == 0);
    puts("LOST_ACK_OK");
    assert(output_create(&lease, &session, 800, 600, 1) == OUTPUT_OK);
    assert(output_inspect(lease, &info) == OUTPUT_OK);
    assert(system("/usr/bin/setsid /lab/guest-lock >/tmp/lock-result &") == 0);
    for (int i = 0; i < 100; i++) {
        const char *err = session_check(&session);
        if (err && !strcmp(err, "session_locked")) break;
        usleep(20000);
    }
    assert(output_create(&lease, &session, 800, 600, 1) == OUTPUT_LOCKED);
    assert(output_resize(lease, info.name, 960, 640, 1) == OUTPUT_LOCKED);
    assert(output_remove(&lease, info.name) == OUTPUT_LOCKED);
    assert(output_cleanup(&lease) == OUTPUT_OK && !lease);
    puts("LOCK_CLEANUP_OK");
    wl_display_disconnect(d);
    sd_bus_unref(session.bus);
    free(session.path);
}
