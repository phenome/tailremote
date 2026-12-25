#include "tr_tray.h"

#include <poll.h>
#include <stddef.h>

#ifdef TAILREMOTE_HAS_SDBUS
#include "tr_proc.h"
#include "util/tr_hypr.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-daemon.h>
#include <time.h>
#include <unistd.h>

#define WATCHER "org.kde.StatusNotifierWatcher"
#define ITEM "org.kde.StatusNotifierItem"
#define ITEM_PATH "/StatusNotifierItem"
#define MENU "com.canonical.dbusmenu"
#define MENU_PATH ITEM_PATH "/Menu"

enum { ROOT, STATE, LINE_1, OPEN, LINE_2, QUIT, MENU_END };

struct tr_tray {
    sd_bus *bus;
    volatile sig_atomic_t *quit;
    int viewers;
    uint32_t revision;
    uint16_t port;
    time_t opened;
};

/* The Hub's window, also if it was opened elsewhere. Only Hyprland lets us do this. */
static bool focus_hub(void) {
    static const char *const cmds[][5] = {
        { "hyprctl", "dispatch", "hl.dsp.focus({ window = \"class:^(tailremote)$\" })" },
        { "hyprctl", "dispatch", "focuswindow", "class:^(tailremote)$" }, /* before Lua */
    };
    bool ok = false;
    for (int i = 0; i < 2 && !ok && tr_hypr_detect(); ++i) {
        char *out = NULL;
        ok = tr_hypr_ctl_run(cmds[i], 500, 4096, &out, NULL) == 0 && out && strncmp(out, "ok", 2) == 0;
        free(out);
    }
    return ok;
}

static void open_hub(tr_tray_t *t) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec - t->opened < 2 || focus_hub()) return; /* a double click, or a Hub which is still starting */
    t->opened = now.tv_sec;
    char self[PATH_MAX], port[8];
    ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    self[n > 0 ? n : 0] = '\0';
    if (access(self, X_OK) != 0) snprintf(self, sizeof(self), "tailremote"); /* replaced by an upgrade */
    snprintf(port, sizeof(port), "%u", (unsigned)t->port);
    /* Stopping our service kills what it started, so there the Hub gets its own, whose browser may outlive it. */
    const char *argv[] = { "systemd-run", "--user", "--quiet", "--collect", "--property=KillMode=process",
                           self, "panel", "--port", port, NULL };
    const char *service_pid = getenv("SYSTEMD_EXEC_PID");
    bool service = service_pid && atoi(service_pid) == getpid();
    (void)tr_proc_spawn_detached(service ? argv : argv + 5, NULL);
}

static void state_label(const tr_tray_t *t, char *out, size_t cap) {
    snprintf(out, cap, "TailRemote · %d connected", t->viewers);
}

static int item_property(sd_bus *bus, const char *path, const char *iface, const char *name,
                         sd_bus_message *reply, void *userdata, sd_bus_error *err) {
    (void)bus, (void)path, (void)iface, (void)err;
    const tr_tray_t *t = userdata;
    if (strcmp(name, "ToolTip") == 0) {
        char label[64];
        state_label(t, label, sizeof(label));
        return sd_bus_message_append(reply, "(sa(iiay)ss)", "", 0, label, "");
    }
    if (strcmp(name, "IconPixmap") == 0) return sd_bus_message_append(reply, "a(iiay)", 0); /* Quickshell asks */
    if (strcmp(name, "Menu") == 0) return sd_bus_message_append(reply, "o", MENU_PATH);
    if (strcmp(name, "ItemIsMenu") == 0) return sd_bus_message_append(reply, "b", 0);
    return sd_bus_message_append(reply, "s",
                                 strcmp(name, "Category") == 0   ? "ApplicationStatus"
                                 : strcmp(name, "Status") == 0   ? "Active"
                                 : strcmp(name, "Title") == 0    ? "TailRemote"
                                 : strcmp(name, "IconName") == 0 ? (t->viewers ? "tailremote" : "tailremote-symbolic")
                                                                 : "tailremote" /* Id */);
}

static int item_activate(sd_bus_message *m, void *userdata, sd_bus_error *err) {
    (void)err;
    open_hub(userdata);
    return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable item_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Category", "s", item_property, 0, 0),
    SD_BUS_PROPERTY("Id", "s", item_property, 0, 0),
    SD_BUS_PROPERTY("Title", "s", item_property, 0, 0),
    SD_BUS_PROPERTY("Status", "s", item_property, 0, 0),
    SD_BUS_PROPERTY("IconName", "s", item_property, 0, 0),
    SD_BUS_PROPERTY("IconPixmap", "a(iiay)", item_property, 0, 0),
    SD_BUS_PROPERTY("ToolTip", "(sa(iiay)ss)", item_property, 0, 0),
    SD_BUS_PROPERTY("ItemIsMenu", "b", item_property, 0, 0),
    SD_BUS_PROPERTY("Menu", "o", item_property, 0, 0),
    SD_BUS_METHOD("Activate", "ii", "", item_activate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("NewIcon", "", 0),
    SD_BUS_SIGNAL("NewToolTip", "", 0),
    SD_BUS_VTABLE_END
};

/* A failed append makes the later ones and the send fail too. */
static void append_entry(sd_bus_message *m, const tr_tray_t *t, int id) {
    char state[64];
    state_label(t, state, sizeof(state));
    sd_bus_message_append(m, "i", id);
    if (id == ROOT) sd_bus_message_append(m, "a{sv}", 1, "children-display", "s", "submenu");
    else if (id == LINE_1 || id == LINE_2) sd_bus_message_append(m, "a{sv}", 1, "type", "s", "separator");
    else sd_bus_message_append(m, "a{sv}", 2, "enabled", "b", id != STATE, "label", "s",
                               id == STATE ? state : id == OPEN ? "Open TailRemote" : "Quit TailRemote");
}

static int menu_layout(sd_bus_message *m, void *userdata, sd_bus_error *err) {
    (void)err;
    const tr_tray_t *t = userdata;
    sd_bus_message *reply = NULL;
    int32_t parent, depth;
    int r = sd_bus_message_read(m, "ii", &parent, &depth);
    if (r < 0) return r;
    if (parent < ROOT || parent >= MENU_END) return -EINVAL;
    if ((r = sd_bus_message_new_method_return(m, &reply)) < 0) return r;
    sd_bus_message_append(reply, "u", t->revision);
    sd_bus_message_open_container(reply, 'r', "ia{sv}av");
    append_entry(reply, t, parent);
    sd_bus_message_open_container(reply, 'a', "v");
    for (int id = STATE; id < MENU_END && parent == ROOT && depth != 0; ++id) {
        sd_bus_message_open_container(reply, 'v', "(ia{sv}av)");
        sd_bus_message_open_container(reply, 'r', "ia{sv}av");
        append_entry(reply, t, id);
        sd_bus_message_append(reply, "av", 0);
        sd_bus_message_close_container(reply);
        sd_bus_message_close_container(reply);
    }
    sd_bus_message_close_container(reply);
    sd_bus_message_close_container(reply);
    r = sd_bus_send(NULL, reply, NULL);
    sd_bus_message_unref(reply);
    return r;
}

static int menu_properties(sd_bus_message *m, void *userdata, sd_bus_error *err) {
    (void)err;
    sd_bus_message *reply = NULL;
    const void *ids = NULL;
    size_t size = 0;
    int r = sd_bus_message_read_array(m, 'i', &ids, &size);
    if (r < 0 || (r = sd_bus_message_new_method_return(m, &reply)) < 0) return r;
    sd_bus_message_open_container(reply, 'a', "(ia{sv})");
    for (int id = ROOT; id < MENU_END; ++id) {
        bool wanted = size == 0; /* all */
        for (size_t i = 0; i < size / sizeof(int32_t); ++i) wanted |= ((const int32_t *)ids)[i] == id;
        if (!wanted) continue;
        sd_bus_message_open_container(reply, 'r', "ia{sv}");
        append_entry(reply, userdata, id);
        sd_bus_message_close_container(reply);
    }
    sd_bus_message_close_container(reply);
    r = sd_bus_send(NULL, reply, NULL);
    sd_bus_message_unref(reply);
    return r;
}

static int menu_event(sd_bus_message *m, void *userdata, sd_bus_error *err) {
    (void)err;
    tr_tray_t *t = userdata;
    int32_t id;
    const char *event;
    int r = sd_bus_message_read(m, "is", &id, &event);
    if (r < 0) return r;
    if (strcmp(event, "clicked") == 0) {
        if (id == OPEN) open_hub(t);
        if (id == QUIT) {
            /* So a start meanwhile waits, as after a stop. A Quit which systemd cuts off counts as a crash and restarts. */
            (void)sd_notify(0, "STOPPING=1\nEXTEND_TIMEOUT_USEC=20000000");
            *t->quit = 1;
        }
    }
    return sd_bus_reply_method_return(m, "");
}

static int menu_about_to_show(sd_bus_message *m, void *userdata, sd_bus_error *err) {
    (void)userdata, (void)err;
    return sd_bus_reply_method_return(m, "b", 0); /* it is up to date */
}

static int menu_version(sd_bus *bus, const char *path, const char *iface, const char *name,
                        sd_bus_message *reply, void *userdata, sd_bus_error *err) {
    (void)bus, (void)path, (void)iface, (void)name, (void)userdata, (void)err;
    return sd_bus_message_append(reply, "u", 2); /* 3 adds the group calls */
}

static const sd_bus_vtable menu_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Version", "u", menu_version, 0, 0),
    SD_BUS_METHOD("GetLayout", "iias", "u(ia{sv}av)", menu_layout, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetGroupProperties", "aias", "a(ia{sv})", menu_properties, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Event", "isvu", "", menu_event, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AboutToShow", "i", "b", menu_about_to_show, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("LayoutUpdated", "ui", 0),
    SD_BUS_VTABLE_END
};

/* If there is no tray yet, its start calls this again. */
static int register_item(sd_bus *bus) {
    return sd_bus_call_method_async(bus, NULL, WATCHER, "/StatusNotifierWatcher", WATCHER,
                                    "RegisterStatusNotifierItem", NULL, NULL, "s", ITEM_PATH);
}

static int on_watcher_changed(sd_bus_message *m, void *userdata, sd_bus_error *err) {
    (void)err;
    const char *name, *old, *owner;
    if (sd_bus_message_read(m, "sss", &name, &old, &owner) >= 0 && owner[0]) {
        (void)register_item(((tr_tray_t *)userdata)->bus);
    }
    return 0;
}

tr_tray_t *tr_tray_open(uint16_t port, volatile sig_atomic_t *quit) {
    tr_tray_t *t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->quit = quit;
    t->port = port;
    /* Nothing here or in tr_tray_wait waits for an answer: a bar or bus which hangs must not hold up the host. */
    if (sd_bus_open_user(&t->bus) < 0 ||
        sd_bus_add_object_vtable(t->bus, NULL, ITEM_PATH, ITEM, item_vtable, t) < 0 ||
        sd_bus_add_object_vtable(t->bus, NULL, MENU_PATH, MENU, menu_vtable, t) < 0 ||
        sd_bus_add_match_async(t->bus, NULL,
                               "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/DBus',"
                               "interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='" WATCHER "'",
                               on_watcher_changed, NULL, t) < 0 ||
        register_item(t->bus) < 0) {
        tr_tray_close(t);
        return NULL;
    }
    return t;
}

void tr_tray_wait(tr_tray_t *t, int viewers, int timeout_ms) {
    struct pollfd p = { .fd = -1 };
    if (t && t->bus) {
        if (viewers != t->viewers) {
            t->viewers = viewers;
            (void)sd_bus_emit_signal(t->bus, ITEM_PATH, ITEM, "NewIcon", "");
            (void)sd_bus_emit_signal(t->bus, ITEM_PATH, ITEM, "NewToolTip", "");
            (void)sd_bus_emit_signal(t->bus, MENU_PATH, MENU, "LayoutUpdated", "ui", ++t->revision, ROOT);
        }
        int r = 1;
        while (r > 0 && !*t->quit) r = sd_bus_process(t->bus, NULL);
        if (*t->quit) return;
        if (r < 0) { /* the bus is gone */
            t->bus = sd_bus_close_unref(t->bus);
        } else {
            p.fd = sd_bus_get_fd(t->bus);
            p.events = (short)sd_bus_get_events(t->bus);
        }
    }
    (void)poll(&p, 1, timeout_ms);
}

void tr_tray_close(tr_tray_t *t) {
    if (t) sd_bus_close_unref(t->bus);
    free(t);
}
#else
tr_tray_t *tr_tray_open(uint16_t port, volatile sig_atomic_t *quit) {
    (void)port, (void)quit;
    return NULL;
}

void tr_tray_wait(tr_tray_t *t, int viewers, int timeout_ms) {
    (void)t, (void)viewers;
    (void)poll(NULL, 0, timeout_ms);
}

void tr_tray_close(tr_tray_t *t) {
    (void)t;
}
#endif
