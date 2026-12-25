/* tr_tray.c against a pretended bus and tray */
#include "tr_proc.h"
#include "tr_tray.h"
#include "util/tr_hypr.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

static volatile sig_atomic_t g_quit;
static int g_registered, g_opened, g_updates;
static bool g_window;
static char g_argv[1024], g_text[4096];
static sd_bus *g_bus;
static tr_tray_t *g_tray;

bool tr_hypr_detect(void) {
    return g_window;
}

int tr_hypr_ctl_run(const char *const argv[], int timeout_ms, size_t max_bytes, char **out, size_t *len) {
    (void)timeout_ms, (void)max_bytes, (void)len;
    *out = strdup(strcmp(argv[2], "focuswindow") == 0 ? "ok" : "error");
    return 0;
}

int tr_proc_spawn_detached(const char *const *argv, const char *const *env) {
    (void)env;
    g_opened++;
    g_argv[0] = '\0';
    for (; *argv; ++argv) strcat(strcat(g_argv, *argv), " ");
    return 0;
}

static int hello(sd_bus_message *m, void *u, sd_bus_error *e) {
    (void)u, (void)e;
    return sd_bus_reply_method_return(m, "s", ":1.7");
}

static int add_match(sd_bus_message *m, void *u, sd_bus_error *e) {
    (void)u, (void)e;
    const char *rule;
    assert(sd_bus_message_read(m, "s", &rule) > 0 && strstr(rule, "arg0='org.kde.StatusNotifierWatcher'"));
    return sd_bus_reply_method_return(m, "");
}

static int registered(sd_bus_message *m, void *u, sd_bus_error *e) {
    (void)u, (void)e;
    const char *path;
    assert(sd_bus_message_read(m, "s", &path) > 0 && strcmp(path, "/StatusNotifierItem") == 0);
    g_registered++;
    return sd_bus_reply_method_return(m, "");
}

static int updated(sd_bus_message *m, void *u, sd_bus_error *e) {
    (void)u, (void)e;
    if (sd_bus_message_is_signal(m, NULL, "LayoutUpdated") || sd_bus_message_is_signal(m, NULL, "NewIcon") ||
        sd_bus_message_is_signal(m, NULL, "NewToolTip")) g_updates++;
    return 0;
}

static const sd_bus_vtable bus_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Hello", "", "s", hello, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AddMatch", "s", "", add_match, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("NameOwnerChanged", "sss", 0),
    SD_BUS_VTABLE_END
};
static const sd_bus_vtable watcher_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("RegisterStatusNotifierItem", "s", "", registered, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END
};

static void step(int viewers) {
    for (int i = 0; i < 20; ++i) {
        tr_tray_wait(g_tray, viewers, 1);
        while (sd_bus_process(g_bus, NULL) > 0) {}
    }
}

/* All strings of the answer, one after another. */
static void collect(sd_bus_message *m) {
    char type;
    const char *contents, *s;
    while (sd_bus_message_peek_type(m, &type, &contents) > 0) {
        if (strchr("avre", type)) {
            assert(sd_bus_message_enter_container(m, type, contents) >= 0);
            collect(m);
            assert(sd_bus_message_exit_container(m) >= 0);
        } else if (type == 's' || type == 'o') {
            assert(sd_bus_message_read_basic(m, type, &s) > 0);
            strcat(strcat(g_text, s), "|");
        } else {
            assert(sd_bus_message_skip(m, (char[]){ type, 0 }) >= 0);
        }
    }
}

static int answered(sd_bus_message *m, void *u, sd_bus_error *e) {
    (void)u, (void)e;
    snprintf(g_text, sizeof(g_text), "%s", sd_bus_message_is_method_error(m, NULL) ? "error" : "");
    if (!g_text[0]) collect(m);
    return 0;
}

#define CALL(viewers, path, iface, member, ...) \
    (assert(sd_bus_call_method_async(g_bus, NULL, ":1.7", path, iface, member, answered, NULL, __VA_ARGS__) >= 0), \
     strcpy(g_text, "none"), step(viewers))
#define MENU(viewers, member, ...) \
    CALL(viewers, "/StatusNotifierItem/Menu", "com.canonical.dbusmenu", member, __VA_ARGS__)
#define PROPERTIES(viewers) \
    CALL(viewers, "/StatusNotifierItem", "org.freedesktop.DBus.Properties", "GetAll", "s", "org.kde.StatusNotifierItem")

static void watcher_changed(const char *owner) {
    sd_bus_message *m = NULL;
    assert(sd_bus_message_new_signal(g_bus, &m, "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameOwnerChanged") >= 0);
    assert(sd_bus_message_set_sender(m, "org.freedesktop.DBus") >= 0);
    assert(sd_bus_message_append(m, "sss", "org.kde.StatusNotifierWatcher", "", owner) >= 0);
    assert(sd_bus_send(g_bus, m, NULL) >= 0);
    sd_bus_message_unref(m);
    step(0);
}

int main(void) {
    char dir[] = "/tmp/tr-tray-XXXXXX", address[128];
    struct sockaddr_un sun = { .sun_family = AF_UNIX };
    assert(mkdtemp(dir));
    snprintf(sun.sun_path, sizeof(sun.sun_path), "%s/bus", dir);
    snprintf(address, sizeof(address), "unix:path=%s", sun.sun_path);
    setenv("DBUS_SESSION_BUS_ADDRESS", address, 1);
    unsetenv("SYSTEMD_EXEC_PID");
    assert(!tr_tray_open(7442, &g_quit)); /* no bus */
    tr_tray_wait(NULL, 1, 1);
    tr_tray_close(NULL);

    int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    assert(bind(listener, (struct sockaddr *)&sun, sizeof(sun)) == 0 && listen(listener, 1) == 0);
    assert((g_tray = tr_tray_open(7442, &g_quit)));
    for (int i = 0; i < 5; ++i) tr_tray_wait(g_tray, i, 1); /* a bus which does not answer */
    tr_tray_close(g_tray);
    close(accept(listener, NULL, NULL));

    assert((g_tray = tr_tray_open(7442, &g_quit)));
    int fd = accept(listener, NULL, NULL);
    sd_id128_t id;
    assert(fd >= 0 && sd_id128_randomize(&id) >= 0);
    assert(sd_bus_new(&g_bus) >= 0 && sd_bus_set_fd(g_bus, fd, fd) >= 0 && sd_bus_set_server(g_bus, 1, id) >= 0);
    assert(sd_bus_add_object_vtable(g_bus, NULL, "/org/freedesktop/DBus", "org.freedesktop.DBus", bus_vtable, NULL) >= 0);
    assert(sd_bus_add_object_vtable(g_bus, NULL, "/StatusNotifierWatcher", "org.kde.StatusNotifierWatcher", watcher_vtable, NULL) >= 0);
    assert(sd_bus_add_filter(g_bus, NULL, updated, NULL) >= 0);
    assert(sd_bus_start(g_bus) >= 0);
    step(0);
    assert(g_registered == 1 && g_updates == 0);
    watcher_changed("");
    assert(g_registered == 1);
    watcher_changed(":1.9");
    assert(g_registered == 2);

    PROPERTIES(0);
    assert(strstr(g_text, "IconName|tailremote-symbolic|") && strstr(g_text, "TailRemote · 0 connected|"));
    PROPERTIES(2);
    assert(strstr(g_text, "IconName|tailremote|") && strstr(g_text, "TailRemote · 2 connected|"));
    assert(g_updates == 3);
    MENU(2, "GetLayout", "iias", 0, -1, 0);
    assert(strcmp(g_text, "children-display|submenu|enabled|label|TailRemote · 2 connected|type|separator|"
                          "enabled|label|Open TailRemote|type|separator|enabled|label|Quit TailRemote|") == 0);
    MENU(2, "GetLayout", "iias", 0, 0, 0);
    assert(strcmp(g_text, "children-display|submenu|") == 0);
    MENU(2, "GetLayout", "iias", 99, -1, 0);
    assert(strcmp(g_text, "error") == 0);
    MENU(2, "GetGroupProperties", "aias", 2, 3, 99, 0);
    assert(strstr(g_text, "Open TailRemote|") && !strstr(g_text, "Quit"));
    assert(g_updates == 3);

    MENU(2, "Event", "isvu", 3, "hovered", "s", "", 0);
    MENU(2, "Event", "isvu", 1, "clicked", "s", "", 0);
    assert(g_opened == 0 && !g_quit);
    MENU(2, "Event", "isvu", 3, "clicked", "s", "", 0);
    assert(g_opened == 1 && strstr(g_argv, "test_tray panel --port 7442 ") && g_argv[0] == '/');
    CALL(2, "/StatusNotifierItem", "org.kde.StatusNotifierItem", "Activate", "ii", 0, 0);
    assert(g_opened == 1); /* a double click */
    sleep(2);
    char pid[16];
    snprintf(pid, sizeof(pid), "%d", (int)getpid());
    setenv("SYSTEMD_EXEC_PID", pid, 1);
    CALL(2, "/StatusNotifierItem", "org.kde.StatusNotifierItem", "Activate", "ii", 0, 0);
    assert(g_opened == 2 && strncmp(g_argv, "systemd-run ", 12) == 0);
    sleep(2);
    g_window = true;
    CALL(2, "/StatusNotifierItem", "org.kde.StatusNotifierItem", "Activate", "ii", 0, 0);
    assert(g_opened == 2 && !g_quit);
    struct sockaddr_un sd = { .sun_family = AF_UNIX };
    char told[64] = {0};
    int notify = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    snprintf(sd.sun_path, sizeof(sd.sun_path), "%s/notify", dir);
    assert(bind(notify, (struct sockaddr *)&sd, sizeof(sd)) == 0);
    setenv("NOTIFY_SOCKET", sd.sun_path, 1);
    MENU(2, "Event", "isvu", 5, "clicked", "s", "", 0);
    assert(g_quit && strcmp(g_text, "") == 0);
    assert(recv(notify, told, sizeof(told) - 1, 0) > 0 && strcmp(told, "STOPPING=1\nEXTEND_TIMEOUT_USEC=20000000") == 0);
    unlink(sd.sun_path);

    g_quit = 0;
    sd_bus_close_unref(g_bus); /* the bus goes away */
    for (int i = 0; i < 5; ++i) tr_tray_wait(g_tray, i, 1);
    tr_tray_close(g_tray);
    unlink(sun.sun_path);
    rmdir(dir);
    puts("test_tray passed");
    return 0;
}
