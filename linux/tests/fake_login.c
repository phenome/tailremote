/* Lab-only libsystemd boundary. The worker still connects to real Unix peers. */
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-login.h>
#include <unistd.h>
#include <sys/syscall.h>

static int shortened;

static int scenario(const char *name) {
    const char *value = getenv("LAB_LOGIN");
    return value && !strcmp(value, name);
}

int sd_pid_get_session(pid_t pid, char **id) {
    if (scenario("ambiguous") || scenario("unrelated") || scenario("scope") ||
        (!pid && scenario("app"))) return -ENODATA;
    *id = strdup(pid && scenario("conflict") ? "43" : "42");
    return 0;
}

int sd_pid_get_owner_uid(pid_t pid, uid_t *uid) {
    if (scenario("unrelated")) return -ENODATA;
    *uid = getuid();
    return 0;
}

int sd_uid_get_sessions(uid_t uid, int active, char ***ids) {
    *ids = calloc(3, sizeof(char *));
    (*ids)[0] = strdup("42");
    if (scenario("ambiguous")) {
        (*ids)[1] = strdup("43");
        return 2;
    }
    return 1;
}

int sd_session_get_uid(const char *id, uid_t *uid) {
    *uid = getuid() + scenario("foreign");
    return 0;
}

int sd_session_is_remote(const char *id) { return scenario("remote"); }

int sd_session_get_type(const char *id, char **type) {
    *type = strdup(scenario("tty") ? "tty" : "wayland");
    return 0;
}

int sd_session_get_class(const char *id, char **class) {
    *class = strdup("user");
    return 0;
}

int sd_bus_open_system(sd_bus **bus) { return sd_bus_new(bus); }

int sd_bus_get_property_trivial(sd_bus *bus, const char *dest, const char *path,
                                const char *iface, const char *member,
                                sd_bus_error *error, char type, void *out) {
    if ((shortened && scenario("partial")) || scenario("failed") || strcmp(path, "/org/freedesktop/login1/session/_342"))
        return -EIO;
    if (!strcmp(member, "Active")) *(int *)out = !scenario("inactive");
    else if (!strcmp(member, "LockedHint")) *(int *)out = scenario("locked");
    else return -EINVAL;
    return 0;
}

/* Force a short media write even on a tiny, highly compressible desktop. */
ssize_t write(int fd, const void *data, size_t size) {
    if (fd == STDOUT_FILENO && (scenario("partial") || scenario("pause")) && !shortened && size > 8 &&
        ((const unsigned char *)data)[4] == 2) {
        shortened = 1;
        ssize_t n = syscall(SYS_write, fd, data, 8);
        if (scenario("pause")) raise(SIGSTOP);
        return n;
    }
    return syscall(SYS_write, fd, data, size);
}
