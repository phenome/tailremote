/* Included by tr_audio_pipewire.c only. Keep the registry and stream on one
 * connection so a daemon restart cannot recycle the selected object serial. */
#include <pipewire/extensions/metadata.h>
#include <spa/utils/json.h>

struct sink {
    char name[256], serial[32];
};

struct discovery {
    struct pw_thread_loop *loop;
    struct pw_registry *registry;
    struct pw_metadata *metadata;
    struct spa_hook metadata_hook;
    struct sink sinks[64];
    size_t count;
    char target[256];
    int done;
    bool failed;
};

static int default_sink(void *data, uint32_t subject, const char *key,
                        const char *type, const char *value) {
    (void)type;
    struct discovery *d = data;
    if (subject == PW_ID_CORE && (!key || !strcmp(key, "default.audio.sink"))) {
        d->target[0] = 0;
        if (value && spa_json_str_object_find(value, strlen(value), "name",
                                               d->target, sizeof(d->target)) < 0)
            d->failed = true;
    }
    return 0;
}

static void discover(void *data, uint32_t id, uint32_t permissions, const char *type,
                     uint32_t version, const struct spa_dict *props) {
    (void)permissions;
    (void)version;
    struct discovery *d = data;
    if (!props) return;
    if (!strcmp(type, PW_TYPE_INTERFACE_Metadata) && !d->metadata) {
        const char *name = spa_dict_lookup(props, PW_KEY_METADATA_NAME);
        if (!name || strcmp(name, "default")) return;
        static const struct pw_metadata_events events = {
            PW_VERSION_METADATA_EVENTS, .property = default_sink,
        };
        d->metadata = pw_registry_bind(d->registry, id, type, PW_VERSION_METADATA, 0);
        if (!d->metadata || pw_metadata_add_listener(d->metadata, &d->metadata_hook, &events, d) < 0)
            d->failed = true;
    } else if (!strcmp(type, PW_TYPE_INTERFACE_Node) && d->count < 64) {
        const char *kind = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
        const char *name = spa_dict_lookup(props, PW_KEY_NODE_NAME);
        const char *serial = spa_dict_lookup(props, PW_KEY_OBJECT_SERIAL);
        if (!kind || strcmp(kind, "Audio/Sink") || !name || !serial ||
            strlen(name) >= sizeof(d->sinks[0].name) ||
            strlen(serial) >= sizeof(d->sinks[0].serial)) return;
        struct sink *sink = &d->sinks[d->count++];
        strcpy(sink->name, name);
        strcpy(sink->serial, serial);
    }
}

static void discovery_error(void *data, uint32_t id, int seq, int res, const char *message) {
    (void)id;
    (void)seq;
    (void)res;
    (void)message;
    struct discovery *d = data;
    d->failed = true;
    pw_thread_loop_signal(d->loop, false);
}

static void discovered(void *data, uint32_t id, int seq) {
    struct discovery *d = data;
    if (id == PW_ID_CORE) {
        d->done = seq;
        pw_thread_loop_signal(d->loop, false);
    }
}

/* Called under the loop lock. The second round trip includes metadata
 * subscribed during registry enumeration. Never fall back to a source. */
static enum tr_monitor_result pin_monitor(struct tr_audio *audio, struct pw_properties *props) {
    static const struct pw_core_events core_events = {
        PW_VERSION_CORE_EVENTS, .done = discovered, .error = discovery_error,
    };
    static const struct pw_registry_events registry_events = {
        PW_VERSION_REGISTRY_EVENTS, .global = discover,
    };
    struct discovery d = { .loop = audio->loop, .done = -1 };
    struct spa_hook core_hook = {0}, registry_hook = {0};
    d.registry = pw_core_get_registry(audio->core, PW_VERSION_REGISTRY, 0);
    if (!d.registry) return TR_MONITOR_FAILED;
    enum tr_monitor_result result = TR_MONITOR_FAILED;
    struct timespec deadline;
    if (pw_core_add_listener(audio->core, &core_hook, &core_events, &d) < 0) {
        pw_proxy_destroy((struct pw_proxy *)d.registry);
        return TR_MONITOR_FAILED;
    }
    if (pw_registry_add_listener(d.registry, &registry_hook, &registry_events, &d) < 0 ||
        pw_thread_loop_get_time(d.loop, &deadline, 1000000000) < 0) goto out;
    for (int i = 0; i < 2; i++) {
        int seq = pw_core_sync(audio->core, PW_ID_CORE, 0);
        if (seq < 0) goto out;
        while (!d.failed && d.done != seq)
            if (pw_thread_loop_timed_wait_full(d.loop, &deadline) < 0) goto out;
        if (d.failed) goto out;
    }
    result = TR_MONITOR_UNAVAILABLE;
    for (size_t i = 0; d.target[0] && i < d.count; i++) {
        if (strcmp(d.target, d.sinks[i].name)) continue;
        bool pinned = pw_properties_set(props, PW_KEY_TARGET_OBJECT, d.sinks[i].serial) >= 0 &&
                      pw_properties_set(props, "node.dont-fallback", "true") >= 0 &&
                      pw_properties_set(props, "node.dont-move", "true") >= 0;
        result = pinned ? TR_MONITOR_STARTED : TR_MONITOR_FAILED;
        break;
    }
out:
    if (d.metadata) pw_proxy_destroy((struct pw_proxy *)d.metadata);
    pw_proxy_destroy((struct pw_proxy *)d.registry);
    spa_hook_remove(&core_hook);
    return result;
}
