/* Headless Sway fixture only. Advertise a real Wayland protocol after the
 * missing-notifier admission check. No test switch in the packaged host. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <unistd.h>
#include <wayland-server.h>
#include "notifier.h"

static void destroy(struct wl_client *client, struct wl_resource *resource) {
    wl_resource_destroy(resource);
}

static void subscribe(struct wl_client *client, struct wl_resource *manager, uint32_t id) {
    static const struct hyprland_lock_notification_v1_interface ops = {destroy};
    struct wl_resource *r = wl_resource_create(client, &hyprland_lock_notification_v1_interface, 1, id);
    wl_resource_set_implementation(r, &ops, NULL, NULL);
    if (unlink("/work/lock-next") == 0) {
        hyprland_lock_notification_v1_send_locked(r);
        hyprland_lock_notification_v1_send_unlocked(r);
    }
}

static void bind_manager(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    static const struct hyprland_lock_notifier_v1_interface ops = {destroy, subscribe};
    struct wl_resource *r = wl_resource_create(client, &hyprland_lock_notifier_v1_interface, 1, id);
    wl_resource_set_implementation(r, &ops, NULL, NULL);
}

static struct wl_event_source *timer;
static int advertise(void *data) {
    if (access("/work/enable-notifier", F_OK)) return wl_event_source_timer_update(timer, 20);
    if (wl_global_create(data, &hyprland_lock_notifier_v1_interface, 1, NULL, bind_manager))
        unlink("/work/enable-notifier");
    return 0;
}

struct wl_display *wl_display_create(void) {
    struct wl_display *(*create)(void) = dlsym(RTLD_NEXT, "wl_display_create");
    struct wl_display *display = create();
    timer = wl_event_loop_add_timer(wl_display_get_event_loop(display), advertise, display);
    wl_event_source_timer_update(timer, 20);
    return display;
}
