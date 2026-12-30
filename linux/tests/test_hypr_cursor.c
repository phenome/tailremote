/* Cursor hiding for captures of Hyprland's headless outputs, against a fake Hyprland command socket. */
#include "capture/tr_capture_internal.h"
#include "tr_capture.h"
#include "util/tr_hypr.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

/* Not reached here: this session has no portal and no Sway. */
tr_capture_backend_t tr_capture_detect_backend(void) { return (tr_capture_backend_t)0; }
bool tr_portal_virtual_matches_output(const char *id) { (void)id; return false; }
bool tr_portal_virtual_get_display(int32_t *w, int32_t *h, int32_t *fps, float *scale) {
    (void)w; (void)h; (void)fps; (void)scale;
    return false;
}
int tr_portal_virtual_ensure(int w, int h, int fps, float scale, char *out, size_t cap, bool *created) {
    (void)w; (void)h; (void)fps; (void)scale; (void)out; (void)cap; (void)created;
    return -1;
}
int tr_portal_virtual_remove(const char *id) { (void)id; return -1; }
int tr_portal_physical_displays(tr_display_t *out, int capacity) { (void)out; (void)capacity; return 0; }

static char       g_mark[256], g_sock[108];
static atomic_int g_invisible, g_writes, g_x, g_lua, g_refuse, g_hang;

static void *fake_hyprland(void *arg) {
    int srv = *(int *)arg;
    for (;;) {
        int fd = accept(srv, NULL, NULL);
        if (fd < 0) return NULL;
        char req[512] = {0}, reply[512];
        while (g_hang) usleep(1000);
        if (read(fd, req, sizeof(req) - 1) <= 0) { /* gave up on us */
            close(fd);
            continue;
        }
        const char *key = g_lua ? "invisible = " : "keyword cursor:invisible ";
        const char *set = strstr(req, key);
        if (set && !g_refuse) {
            g_invisible = strncmp(set + strlen(key), "true", 4) == 0;
            g_writes++;
        }
        int n = snprintf(reply, sizeof(reply), "%d, 50\n\n\n%s\nset: true", g_x,
                         g_lua ? (g_invisible ? "bool: true" : "bool: false")
                               : (g_invisible ? "int: 1" : "int: 0"));
        (void)!send(fd, reply, (size_t)n, MSG_NOSIGNAL);
        close(fd);
    }
}

static tr_capture_t *virtual_capture(void) {
    static int output;
    tr_capture_t *cap = calloc(1, sizeof(*cap));
    CHECK(cap);
    cap->target_output = cap->outputs[1].output = (struct wl_output *)&output;
    cap->outputs[1].x = 1000;
    cap->outputs[1].w = 500;
    cap->outputs[1].h = 400;
    atomic_store(&cap->is_headless, true);
    return cap;
}

static void pointer(int x, tr_capture_t *cap) {
    g_x = x;
    tr_capture_sync_cursor_hide(cap);
}

static void run(bool lua) {
    g_lua = lua;
    g_invisible = g_writes = 0;
    tr_capture_t *a = virtual_capture(), *b = virtual_capture();

    /* Hidden only while the pointer is on the captured output. */
    pointer(999, a);
    CHECK(!g_invisible && g_writes == 0);
    pointer(1000, a);
    CHECK(g_invisible && access(g_mark, F_OK) == 0);
    pointer(1500, a);
    CHECK(!g_invisible && access(g_mark, F_OK) != 0);

    /* The last of two captures shows it again. A config reload while hidden is noticed. */
    pointer(1200, a);
    pointer(1200, b);
    tr_capture_release_cursor_hide(a);
    CHECK(g_invisible);
    g_invisible = 0;
    pointer(1200, b);
    CHECK(g_invisible);
    atomic_store(&b->show_cursor, true);
    tr_capture_sync_cursor_hide(b);
    CHECK(!g_invisible);
    atomic_store(&b->show_cursor, false);

    /* The user's own setting is never written. */
    g_invisible = 1;
    g_writes = 0;
    pointer(1200, a);
    pointer(10, a);
    pointer(1200, a);
    tr_capture_release_cursor_hide(a);
    tr_capture_restore_cursor();
    CHECK(g_invisible && g_writes == 0);
    g_invisible = 0;

    /* A refused restore is tried again. */
    pointer(1200, a);
    g_refuse = 1;
    tr_capture_release_cursor_hide(a);
    CHECK(g_invisible && access(g_mark, F_OK) == 0);
    tr_capture_restore_cursor();
    CHECK(g_invisible);
    g_refuse = 0;
    tr_capture_restore_cursor();
    CHECK(!g_invisible && access(g_mark, F_OK) != 0);

    /* A lost marker does not leave it hidden. */
    pointer(1200, a);
    CHECK(g_invisible && unlink(g_mark) == 0);
    tr_capture_release_cursor_hide(a);
    CHECK(!g_invisible);

    /* A Hyprland which hangs until its queue is full does not hold us up, and is repaired later. */
    pointer(1200, a);
    g_hang = 1;
    int queued[32], n = 0;
    while (n < 32 && (queued[n] = tr_hypr_connect_socket(g_sock, true)) >= 0) n++;
    CHECK(n > 0 && n < 32);
    alarm(5); /* ends the test if one of these waits */
    pointer(1200, a);
    tr_capture_release_cursor_hide(a);
    tr_capture_restore_cursor();
    alarm(0);
    CHECK(g_invisible && access(g_mark, F_OK) == 0);
    while (n > 0) close(queued[--n]);
    g_hang = 0;
    for (int i = 0; i < 100 && g_invisible; i++) {
        usleep(10000);
        tr_capture_restore_cursor();
    }
    CHECK(!g_invisible && access(g_mark, F_OK) != 0);

    free(a);
    free(b);
}

int main(void) {
    char dir[] = "/tmp/tr-hypr-cursor-XXXXXX", path[200];
    CHECK(mkdtemp(dir));
    snprintf(path, sizeof(path), "%s/hypr", dir);
    CHECK(mkdir(path, 0700) == 0);
    snprintf(path, sizeof(path), "%s/hypr/test", dir);
    CHECK(mkdir(path, 0700) == 0);
    snprintf(g_mark, sizeof(g_mark), "%s/tailremote-cursor-hidden", path);
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/hypr/test/.socket.sock", dir);
    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(srv >= 0 && bind(srv, (struct sockaddr *)&addr, sizeof(addr)) == 0 && listen(srv, 8) == 0);
    setenv("XDG_RUNTIME_DIR", dir, 1);
    snprintf(g_sock, sizeof(g_sock), "%s", addr.sun_path);
    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, fake_hyprland, &srv) == 0);

    /* A host which was killed left the cursor hidden: the next one shows it, once. */
    g_lua = 1;
    g_invisible = 1;
    fclose(fopen(g_mark, "w"));
    unsetenv("HYPRLAND_INSTANCE_SIGNATURE"); /* not our session: leave it alone */
    tr_capture_restore_cursor();
    CHECK(g_invisible && access(g_mark, F_OK) == 0);
    setenv("HYPRLAND_INSTANCE_SIGNATURE", "test", 1);
    tr_capture_restore_cursor();
    CHECK(!g_invisible && access(g_mark, F_OK) != 0);

    run(true);
    run(false);

    unlink(addr.sun_path);
    rmdir(path);
    snprintf(path, sizeof(path), "%s/hypr", dir);
    rmdir(path);
    rmdir(dir);
    puts("test_hypr_cursor OK");
    return 0;
}
