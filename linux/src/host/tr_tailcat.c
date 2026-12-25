#include "tr_host_internal.h"
#include "tr_settings.h"
#include "util/tr_proc_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#define TR_TAILCAT_RESTART_MS 5000

/* tr_tailcat_helper.S */
extern const unsigned char tr_tailcat_helper[];
extern const uint64_t tr_tailcat_helper_size;

/* Neither a URL nor an error means that Tailcat is starting. */
static void set_state(tr_host_t *host, const char *url, const char *error) {
    pthread_mutex_lock(&host->mu);
    snprintf(host->tailcat_url, sizeof(host->tailcat_url), "%s", url);
    snprintf(host->tailcat_error, sizeof(host->tailcat_error), "%s", error);
    pthread_mutex_unlock(&host->mu);
}

static void set_secret(tr_host_t *host, const char *secret) {
    pthread_mutex_lock(&host->mu);
    snprintf(host->tailcat_secret, sizeof(host->tailcat_secret), "%s", secret);
    pthread_mutex_unlock(&host->mu);
}

static void set_failure(tr_host_t *host, const char *what, const char *reason) {
    char err[256];
    snprintf(err, sizeof(err), "%s: %s", what, reason);
    set_state(host, "", err);
}

static bool key_path(tr_host_t *host, char *out, size_t cap) {
    if (tr_settings_key_path("tailcat.key", out, cap)) return true;
    set_state(host, "", "Could not find the folder for tailcat.key");
    return false;
}

/* The key only touches the disk with --stable-link. */
static bool save_key(tr_host_t *host, const char *key) {
    char path[PATH_MAX];
    if (!host->cfg.stable_link) return true;
    if (!key_path(host, path, sizeof(path))) return false;
    if (tr_settings_write_atomic_0600(path, key, strlen(key))) return true;
    set_failure(host, "Could not write tailcat.key", strerror(errno));
    return false;
}

static bool new_key(tr_host_t *host) {
    char key[65];
    if (!tr_host_generate_random_hex(key, 32)) {
        set_failure(host, "Could not start Tailcat", "no random data");
        return false;
    }
    if (!save_key(host, key)) return false;
    memcpy(host->tailcat_key, key, sizeof(key));
    return true;
}

/* 64 hex digits, then ":" and the relay region once known. */
static bool key_valid(const char *key) {
    if (strspn(key, "0123456789abcdef") != 64) return false;
    size_t digits = key[64] == ':' ? strspn(key + 65, "0123456789") : 0;
    return key[64] == '\0' || (digits > 0 && key[65 + digits] == '\0');
}

/* Only a missing file is created: a new key would silently change the link. */
static bool load_key(tr_host_t *host) {
    if (!host->cfg.stable_link) return new_key(host);
    char path[PATH_MAX], key[sizeof(host->tailcat_key)];
    if (!key_path(host, path, sizeof(path))) return false;
    if (!tr_settings_read_key_file(path, key, sizeof(key))) {
        if (errno == ENOENT) return new_key(host);
        set_failure(host, "Could not read tailcat.key",
                    errno == EPERM ? "it must be a file only you can read" : strerror(errno));
        return false;
    }
    if (!key_valid(key)) {
        set_failure(host, "Could not read tailcat.key", "it is damaged");
        return false;
    }
    snprintf(host->tailcat_key, sizeof(host->tailcat_key), "%s", key);
    return true;
}

/* The helper as a file without a name, which is gone when nothing uses it. On
   disk, unlike in a memfd, the kernel can drop the parts that are not in use. */
static int open_helper(void) {
    int out = open("/var/tmp", O_TMPFILE | O_WRONLY | O_CLOEXEC, 0700);
    if (out < 0) return -1;
    /* Retries must not fill an almost full disk again and again. */
    struct statvfs disk;
    ssize_t n = fstatvfs(out, &disk);
    if (n == 0 && (uint64_t)disk.f_bavail * disk.f_frsize < tr_tailcat_helper_size) {
        errno = ENOSPC;
        n = -1;
    }
    uint64_t at = 0;
    while (n >= 0 && at < tr_tailcat_helper_size) {
        n = write(out, tr_tailcat_helper + at, tr_tailcat_helper_size - at);
        if (n > 0) at += (uint64_t)n;
    }
    int fd = -1;
    if (n >= 0) {
        char path[32];
        snprintf(path, sizeof(path), "/proc/self/fd/%d", out);
        fd = open(path, O_RDONLY | O_CLOEXEC);
    }
    int err = errno;
    close(out); /* a file open for writing cannot run */
    errno = err;
    return fd;
}

/* Follow the helper until it exits (true) or tr_tailcat_stop is called (false). */
static bool run_helper(tr_host_t *host, int *program) {
    if (*program < 0 && (*program = open_helper()) < 0) {
        set_failure(host, "Could not write Tailcat to /var/tmp", strerror(errno));
        return true;
    }
    int in[2], out[2];
    bool have_in = tr_proc_open_cloexec_pipe(in) == 0;
    if (!have_in || tr_proc_open_cloexec_pipe(out) != 0) {
        set_failure(host, "Could not start Tailcat", strerror(errno));
        if (have_in) {
            close(in[0]);
            close(in[1]);
        }
        return true;
    }
    pid_t pid = 0;
    char *argv[] = { "tailremote-tailcat", NULL };
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_adddup2(&files, in[0], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&files, out[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&files, *program, 3);
    posix_spawn_file_actions_addclosefrom_np(&files, 4);
    int err;
    /* Another thread's child can hold the file open for writing until it calls exec. */
    for (int i = 0; (err = posix_spawn(&pid, "/proc/self/fd/3", &files, NULL, argv, environ)) == ETXTBSY && i < 100; ++i) {
        usleep(10000);
    }
    posix_spawn_file_actions_destroy(&files);
    close(in[0]);
    close(out[1]);

    bool stopped = false;
    if (err != 0) {
        set_failure(host, "Could not run Tailcat from /var/tmp", strerror(err));
    } else {
        /* The helper exits when this pipe closes, even if the host is killed. */
        dprintf(in[1], "%u %s %s\n", (unsigned)tailhttp_port(host->tailcat_http),
                host->tailcat_secret, host->tailcat_key);

        char line[sizeof(host->tailcat_url) + sizeof(host->tailcat_key)];
        size_t len = 0;
        struct pollfd fds[2] = {
            { .fd = out[0], .events = POLLIN },
            { .fd = host->tailcat_stop[0], .events = POLLIN },
        };
        for (;;) {
            if (poll(fds, 2, -1) < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (fds[1].revents) {
                stopped = true;
                break;
            }
            ssize_t n = read(out[0], line + len, sizeof(line) - 1 - len);
            if (n <= 0) break;
            len += (size_t)n;
            line[len] = '\0';
            char *nl;
            while ((nl = strchr(line, '\n')) != NULL) {
                *nl = '\0';
                char *key = strchr(line, ' ');
                if (line[0] == '!') {
                    set_state(host, "", line + 1);
                } else if (key) {
                    *key++ = '\0';
                    if ((strcmp(key, host->tailcat_key) == 0 && !host->tailcat_unsaved) || save_key(host, key)) {
                        host->tailcat_unsaved = false;
                        snprintf(host->tailcat_key, sizeof(host->tailcat_key), "%s", key);
                        set_state(host, line, "");
                    }
                }
                len -= (size_t)(nl + 1 - line);
                memmove(line, nl + 1, len + 1);
            }
        }
        (void)kill(pid, SIGKILL);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
        if (!stopped) set_state(host, "", "Tailcat stopped unexpectedly, retrying");
    }
    close(in[1]);
    close(out[0]);
    return !stopped;
}

static void *tailcat_thread_main(void *arg) {
    tr_host_t *host = (tr_host_t *)arg;
    struct pollfd stop = { .fd = host->tailcat_stop[0], .events = POLLIN };
    int program = -1;
    while (run_helper(host, &program)) {
        if (poll(&stop, 1, TR_TAILCAT_RESTART_MS) > 0) break;
    }
    if (program >= 0) close(program);
    return NULL;
}

void tr_tailcat_start(tr_host_t *host) {
    char secret[65];
    if (!host->tailcat_http) {
        set_state(host, "", "Could not open a local port for Tailcat");
    } else if (tr_tailcat_helper_size == 0) {
        set_state(host, "", "This build does not include Tailcat");
    } else if (!host->tailcat_key[0] && !load_key(host)) {
        return;
    } else if (!tr_host_generate_random_hex(secret, 32)) {
        set_failure(host, "Could not start Tailcat", "no random data");
    } else if (tr_proc_open_cloexec_pipe(host->tailcat_stop) != 0) {
        set_failure(host, "Could not start Tailcat", strerror(errno));
    } else {
        set_secret(host, secret);
        int err = pthread_create(&host->tailcat_thread, NULL, tailcat_thread_main, host);
        host->tailcat_started = err == 0;
        if (err == 0) return;
        close(host->tailcat_stop[0]);
        close(host->tailcat_stop[1]);
        set_failure(host, "Could not start Tailcat", strerror(err));
    }
}

/* Returns once the helper is gone. */
void tr_tailcat_stop(tr_host_t *host) {
    if (host->tailcat_started) {
        close(host->tailcat_stop[1]);
        pthread_join(host->tailcat_thread, NULL);
        close(host->tailcat_stop[0]);
        host->tailcat_started = false;
    }
    set_secret(host, "");
    set_state(host, "", "");
}

/* Until tr_tailcat_start, the link can still be put back. */
bool tr_tailcat_rotate(tr_host_t *host, char old_key[TR_TAILCAT_KEY_CAP], char *err, size_t cap) {
    tr_tailcat_stop(host);
    memcpy(old_key, host->tailcat_key, TR_TAILCAT_KEY_CAP);
    if (new_key(host)) return true;
    snprintf(err, cap, "%s", host->tailcat_error);
    tr_tailcat_start(host);
    return false;
}

void tr_tailcat_undo_rotate(tr_host_t *host, const char old_key[TR_TAILCAT_KEY_CAP]) {
    memcpy(host->tailcat_key, old_key, TR_TAILCAT_KEY_CAP);
    /* If this fails too, the link works but the error is shown until it is stored. */
    host->tailcat_unsaved = old_key[0] && !save_key(host, old_key);
    tr_tailcat_start(host);
}

void tr_host_tailcat_status(tr_host_t *host, char *out, size_t cap) {
    pthread_mutex_lock(&host->mu);
    snprintf(out, cap, "%s", host->tailcat_url[0]     ? host->tailcat_url
                             : host->tailcat_error[0] ? host->tailcat_error
                                                      : "Starting…");
    pthread_mutex_unlock(&host->mu);
}
