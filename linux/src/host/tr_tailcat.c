#include "tr_host_internal.h"
#include "tr_proc.h"
#include "tr_settings.h"
#include "util/tr_proc_internal.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/random.h>
#include <sys/wait.h>
#include <unistd.h>

#define TR_TAILCAT_HELPER     "tailremote-tailcat"
#define TR_TAILCAT_RESTART_MS 5000

/* Neither a URL nor an error means that Tailcat is starting. */
static void set_state(tr_host_t *host, const char *url, const char *error) {
    pthread_mutex_lock(&host->mu);
    snprintf(host->tailcat_url, sizeof(host->tailcat_url), "%s", url);
    snprintf(host->tailcat_error, sizeof(host->tailcat_error), "%s", error);
    pthread_mutex_unlock(&host->mu);
}

static bool key_path(char *out, size_t cap) {
    char dir[PATH_MAX];
    if (!tr_settings_config_dir(dir, sizeof(dir))) return false;
    int n = snprintf(out, cap, "%s/tailcat.key", dir);
    return n > 0 && (size_t)n < cap;
}

/* The key only touches the disk with --stable-link. */
static bool save_key(tr_host_t *host, const char *key) {
    char path[PATH_MAX];
    if (!host->cfg.stable_link ||
        (key_path(path, sizeof(path)) && tr_settings_write_atomic_0600(path, key, strlen(key)))) {
        return true;
    }
    set_state(host, "", "Could not write tailcat.key");
    return false;
}

static bool new_key(tr_host_t *host) {
    uint8_t seed[32];
    char key[65];
    if (getrandom(seed, sizeof(seed), 0) != (ssize_t)sizeof(seed)) {
        set_state(host, "", "Could not start Tailcat");
        return false;
    }
    for (size_t i = 0; i < sizeof(seed); ++i) snprintf(key + 2 * i, 3, "%02x", seed[i]);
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
    char path[PATH_MAX], key[sizeof(host->tailcat_key)] = {0}, err[128];
    FILE *f = key_path(path, sizeof(path)) ? fopen(path, "re") : NULL;
    if (!f && errno == ENOENT) return new_key(host);
    if (!f || (fread(key, 1, sizeof(key) - 1, f) == 0 && ferror(f))) {
        snprintf(err, sizeof(err), "Could not read tailcat.key: %s", strerror(errno));
    } else if (!key_valid(key)) {
        snprintf(err, sizeof(err), "Could not read tailcat.key: it is damaged");
    } else {
        memcpy(host->tailcat_key, key, sizeof(key));
        err[0] = '\0';
    }
    if (f) fclose(f);
    set_state(host, "", err);
    return !err[0];
}

/* Follow the helper until it exits (true) or tr_tailcat_stop is called (false). */
static bool run_helper(tr_host_t *host) {
    int in[2], out[2];
    if (tr_proc_open_cloexec_pipe(in) != 0) return true;
    if (tr_proc_open_cloexec_pipe(out) != 0) {
        close(in[0]);
        close(in[1]);
        return true;
    }
    pid_t pid = fork();
    if (pid == 0) {
        dup2(in[0], STDIN_FILENO);
        dup2(out[1], STDOUT_FILENO);
        tr_proc_close_fds_from(3);
        execlp(TR_TAILCAT_HELPER, TR_TAILCAT_HELPER, (char *)NULL);
        _exit(127);
    }
    close(in[0]);
    close(out[1]);

    bool stopped = false;
    if (pid > 0) {
        /* The helper exits when this pipe closes, even if the host is killed. */
        dprintf(in[1], "%u %s %s\n", (unsigned)tailhttp_port(host->tailcat_http),
                host->direct_token, host->tailcat_key);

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
                    if (strcmp(key, host->tailcat_key) == 0 || save_key(host, key)) {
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
    }
    close(in[1]);
    close(out[0]);
    return !stopped;
}

static void *tailcat_thread_main(void *arg) {
    tr_host_t *host = (tr_host_t *)arg;
    struct pollfd stop = { .fd = host->tailcat_stop[0], .events = POLLIN };
    while (run_helper(host)) {
        set_state(host, "", "Tailcat stopped unexpectedly, retrying");
        if (poll(&stop, 1, TR_TAILCAT_RESTART_MS) > 0) break;
    }
    return NULL;
}

void tr_tailcat_start(tr_host_t *host) {
    if (!host->tailcat_http) {
        set_state(host, "", "Could not open a local port for Tailcat");
    } else if (!tr_proc_find_in_path(TR_TAILCAT_HELPER)) {
        set_state(host, "", "Tailcat is not installed");
    } else if (!host->tailcat_key[0] && !load_key(host)) {
        return;
    } else if (tr_proc_open_cloexec_pipe(host->tailcat_stop) != 0) {
        set_state(host, "", "Could not start Tailcat");
    } else if (pthread_create(&host->tailcat_thread, NULL, tailcat_thread_main, host) != 0) {
        close(host->tailcat_stop[0]);
        close(host->tailcat_stop[1]);
        set_state(host, "", "Could not start Tailcat");
    } else {
        host->tailcat_started = true;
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
    set_state(host, "", "");
}

/* Until tr_tailcat_start, the link can still be put back. */
bool tr_tailcat_rotate(tr_host_t *host, char old_key[TR_TAILCAT_KEY_CAP]) {
    tr_tailcat_stop(host);
    memcpy(old_key, host->tailcat_key, TR_TAILCAT_KEY_CAP);
    if (new_key(host)) return true;
    tr_tailcat_start(host);
    return false;
}

void tr_tailcat_undo_rotate(tr_host_t *host, const char old_key[TR_TAILCAT_KEY_CAP]) {
    memcpy(host->tailcat_key, old_key, TR_TAILCAT_KEY_CAP);
    if (!old_key[0] || save_key(host, old_key)) tr_tailcat_start(host);
}

void tr_host_tailcat_status(tr_host_t *host, char *out, size_t cap) {
    pthread_mutex_lock(&host->mu);
    snprintf(out, cap, "%s", host->tailcat_url[0]     ? host->tailcat_url
                             : host->tailcat_error[0] ? host->tailcat_error
                                                      : "Starting…");
    pthread_mutex_unlock(&host->mu);
}
