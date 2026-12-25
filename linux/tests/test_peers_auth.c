#include "host/tr_host_internal.h"
#include "host/tr_tailscale_proxy_peer.h"
#include "tr_json.h"
#include "tr_settings.h"
#include "wol/tr_wol.h"

#undef NDEBUG
#include <arpa/inet.h>
#include <assert.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static bool g_trusted_proxy = true;

bool tr_tailscale_is_trusted_loopback_proxy(const char *peer_ip, uint16_t peer_port,
                                            uint16_t server_port) {
    (void)peer_ip;
    (void)peer_port;
    (void)server_port;
    return g_trusted_proxy;
}

/* Minimal stubs for non-/api/peers host symbols referenced by tr_host_http.c */
uint64_t tr_host_now_ms(void) { return 1000; }
int tr_host_generate_direct_token(char *out, size_t cap) {
    snprintf(out, cap, "A3K9M7");
    return 0;
}
bool tr_host_generate_random_hex(char *out, size_t nbytes) {
    static unsigned calls;
    snprintf(out, nbytes * 2 + 1, "%0*x", (int)(nbytes * 2), ++calls);
    return true;
}
bool tr_host_direct_token_matches(const char *candidate, const char *expected) {
    return candidate && expected && strcmp(candidate, expected) == 0;
}
void tr_host_refresh_idle_inhibit_locked(tr_host_t *host) { (void)host; }
void tr_host_sync_sleep_inhibit(tr_host_t *host) { (void)host; }
void tr_host_sync_direct_mdns(tr_host_t *host) { (void)host; }
bool tr_host_detach_session_locked(tr_host_t *host, tr_session_t *s) { (void)host; (void)s; return false; }
void tr_host_wake_reaper(tr_host_t *host) { (void)host; }
bool tr_host_update_idle_state_locked(tr_host_t *host) { (void)host; return false; }
void tr_host_teardown_session_resources(tr_session_t *s) { (void)s; }
/* The helper must still run, as it carries the message. */
static tr_host_t *g_announcing;
static tailrtc_t *g_told;
static int g_told_count;
int tailrtc_send_datachannel(tailrtc_t *rtc, const char *utf8, size_t len) {
    assert(len == 13 && memcmp(utf8, "link-replaced", len) == 0 && g_announcing->tailcat_started);
    g_told = rtc;
    g_told_count++;
    return 0;
}
void tr_host_handle_status(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r, bool d) {
    (void)h; (void)r; (void)d;
    tailhttp_send_json(c, 200, "{}", 2, NULL);
}
void tr_host_handle_update_install(tr_host_t *h, tailhttp_conn_t *c) {
    (void)h;
    tailhttp_send_error(c, 409, "No update.", NULL, false);
}
void tr_host_handle_index_html(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r,
                               bool d, bool i, const char *e) {
    (void)h; (void)r; (void)d; (void)i; (void)e;
    tailhttp_send_bytes(c, 200, "text/html", "", 0, NULL);
}
void tr_host_handle_device(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r, bool d) {
    (void)h; (void)r; (void)d;
    tailhttp_send_json(c, 200, "{}", 2, NULL);
}
void tr_host_handle_wake(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r, bool d, bool l) {
    (void)h; (void)r; (void)d; (void)l;
    tailhttp_send_json(c, 200, "{}", 2, NULL);
}
void tr_host_handle_offer(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r, bool d, uint64_t g) {
    (void)h; (void)r; (void)d; (void)g;
    tailhttp_send_error(c, 400, "stub", NULL, false);
}
void tr_host_handle_control_state(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r, bool d) {
    (void)h; (void)r; (void)d;
    tailhttp_send_json(c, 200, "{}", 2, NULL);
}
void tr_host_handle_session_routes(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r, bool d) {
    (void)h; (void)r; (void)d;
    tailhttp_send_error(c, 404, "stub", NULL, false);
}
void tr_host_handle_displays(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r) {
    (void)h; (void)r;
    tailhttp_send_error(c, 404, "stub", NULL, false);
}
void tr_host_handle_drop_target(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r) {
    (void)h; (void)r;
    tailhttp_send_error(c, 404, "stub", NULL, false);
}
void tr_host_handle_clipboard(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r) {
    (void)h; (void)r;
    tailhttp_send_error(c, 404, "stub", NULL, false);
}
void tr_host_handle_upload(tr_host_t *h, tailhttp_conn_t *c, const tailhttp_req_t *r) {
    (void)h; (void)r;
    tailhttp_send_error(c, 404, "stub", NULL, false);
}

typedef struct {
    int status;
    char body[4096];
} http_reply_t;

static http_reply_t send_http(uint16_t port, const char *raw_req) {
    http_reply_t rep;
    memset(&rep, 0, sizeof(rep));

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    assert(inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) == 1);
    assert(connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);

    size_t len = strlen(raw_req);
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, raw_req + off, len - off);
        assert(n > 0);
        off += (size_t)n;
    }

    char buf[8192];
    size_t total = 0;
    while (total + 1 < sizeof(buf)) {
        ssize_t n = read(fd, buf + total, sizeof(buf) - 1 - total);
        if (n <= 0) break;
        total += (size_t)n;
    }
    buf[total] = '\0';
    close(fd);

    char *sp = strchr(buf, ' ');
    if (sp) rep.status = atoi(sp + 1);
    char *sep = strstr(buf, "\r\n\r\n");
    if (sep) {
        snprintf(rep.body, sizeof(rep.body), "%s", sep + 4);
    }
    return rep;
}

static void assert_peer_row_json(const char *body) {
    tr_jv_t *arr = tr_json_parse(body, strlen(body));
    assert(tr_jv_is_arr(arr));
    assert(tr_jv_len(arr) == 1);
    const tr_jv_t *row = tr_jv_at(arr, 0);
    assert(tr_jv_is_obj(row));
    assert(strcmp(tr_jv_str(tr_jv_get(row, "id"), ""), "peer-1") == 0);
    assert(strcmp(tr_jv_str(tr_jv_get(row, "name"), ""), "Studio") == 0);
    assert(strcmp(tr_jv_str(tr_jv_get(row, "dns"), ""), "studio.ts.net") == 0);
    assert(strcmp(tr_jv_str(tr_jv_get(row, "os"), ""), "macOS") == 0);
    assert(strcmp(tr_jv_str(tr_jv_get(row, "url"), ""), "https://studio.ts.net:7443") == 0);
    assert(strcmp(tr_jv_str(tr_jv_get(row, "deviceType"), ""), "desktop") == 0);
    assert(tr_jv_bool(tr_jv_get(row, "available"), true) == false);
    assert(tr_jv_bool(tr_jv_get(row, "canWake"), false) == true);
    assert(tr_jv_bool(tr_jv_get(row, "viewing"), true) == false);
    tr_json_free(arr);
}

static void wait_tailcat(tr_host_t *host, const char *want, bool prefix_only, char *out, size_t cap) {
    for (int i = 0; i < 1000; ++i) {
        tr_host_tailcat_status(host, out, cap);
        if (prefix_only ? strncmp(out, want, strlen(want)) == 0 : strcmp(out, want) == 0) return;
        usleep(10000);
    }
    fprintf(stderr, "Tailcat status: %s, expected %s\n", out, want);
    assert(false);
}

static void write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    assert(f != NULL && fputs(text, f) >= 0 && fclose(f) == 0 && chmod(path, 0600) == 0);
}

static bool has_text(const char *path, const char *text) {
    char buf[256] = {0};
    FILE *f = fopen(path, "r");
    if (!f) return false;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    return n == strlen(text) && strcmp(buf, text) == 0;
}

static int get_with(uint16_t port, const char *path, const char *header, const char *value) {
    char req[512];
    snprintf(req, sizeof(req), "GET %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n%s: %s\r\nConnection: close\r\n\r\n",
             path, (unsigned)port, header, value);
    return send_http(port, req).status;
}

static int rotate_link(tr_host_t *host, uint16_t port) {
    char req[1024];
    snprintf(req, sizeof(req),
             "POST /api/direct HTTP/1.1\r\n"
             "Host: 127.0.0.1:%u\r\n"
             "Origin: http://127.0.0.1:%u\r\n"
             "X-TailRemote-Local: %s\r\n"
             "Content-Length: 15\r\n"
             "Connection: close\r\n\r\n"
             "{\"rotate\":true}",
             (unsigned)port, (unsigned)port, host->local_key);
    return send_http(port, req).status;
}

/* Stands in for tr_tailcat_helper.S */
unsigned char tr_tailcat_helper[256];
uint64_t tr_tailcat_helper_size;

static void set_helper(const char *text) {
    tr_tailcat_helper_size = strlen(text);
    assert(tr_tailcat_helper_size <= sizeof(tr_tailcat_helper));
    memcpy(tr_tailcat_helper, text, tr_tailcat_helper_size);
}

static int count_fds(void) {
    int n = 0;
    for (int fd = 0; fd < 1024; ++fd) n += fcntl(fd, F_GETFD) >= 0;
    return n;
}

/* What a new host process does */
static void restart_tailcat(tr_host_t *host) {
    tr_tailcat_stop(host);
    host->tailcat_key[0] = '\0';
    tr_tailcat_start(host);
}

static void test_tailcat(tr_host_t *host, const char *dir, uint16_t main_port) {
    char pid[512], link[512], next[512];
    snprintf(pid, sizeof(pid), "%s/pid", dir);
    assert(setenv("TEST_DIR", dir, 1) == 0);

    tr_tailcat_start(host);
    wait_tailcat(host, "Could not open a local port for Tailcat", false, link, sizeof(link));

    /* Only reachable from this computer */
    host->tailcat_http = tr_host_start_tailcat_listener(host);
    assert(host->tailcat_http != NULL);
    uint16_t port = tailhttp_port(host->tailcat_http);
    assert(get_with(port, "/api/status", "X-TailRemote-Tailcat", "") == 403);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in other = { .sin_family = AF_INET, .sin_port = htons(port) };
    assert(inet_pton(AF_INET, "127.0.0.2", &other.sin_addr) == 1);
    assert(connect(fd, (struct sockaddr *)&other, sizeof(other)) != 0);
    close(fd);

    tr_tailcat_start(host);
    wait_tailcat(host, "This build does not include Tailcat", false, link, sizeof(link));

    set_helper("#!/missing\n");
    int fds = count_fds();
    tr_tailcat_start(host);
    wait_tailcat(host, "Could not run Tailcat from /var/tmp: No such file or directory", false, link, sizeof(link));
    tr_tailcat_stop(host);
    struct rlimit old_limit, no_files;
    assert(getrlimit(RLIMIT_FSIZE, &old_limit) == 0);
    no_files = (struct rlimit){ 0, old_limit.rlim_max };
    signal(SIGXFSZ, SIG_IGN);
    assert(setrlimit(RLIMIT_FSIZE, &no_files) == 0);
    tr_tailcat_start(host);
    wait_tailcat(host, "Could not write Tailcat to /var/tmp: File too large", false, link, sizeof(link));
    tr_tailcat_stop(host);
    assert(setrlimit(RLIMIT_FSIZE, &old_limit) == 0);

    set_helper("#!/bin/sh\n"
               "echo $$ >\"$TEST_DIR/pid\"\n"
               "read port secret key\n"
               "echo '!not yet'\n"
               "echo link:$port:${key%:7} ${key%:7}:7\n"
               "read wait\n");
    tr_tailcat_start(host);
    wait_tailcat(host, "link:", true, link, sizeof(link));

    /* Only the helper gets in, with the rights of a LAN viewer. Guesses do not lock it out. */
    char secret[65];
    memcpy(secret, host->tailcat_secret, sizeof(secret));
    assert(get_with(port, "/api/status", "Cookie", "tr_auth=A3K9M7") == 403);
    assert(get_with(port, "/t/A3K9M7", "Cookie", "tr_auth=A3K9M7") == 403);
    for (int i = 0; i < 6; ++i) assert(get_with(port, "/?token=guess", "X-TailRemote-Tailcat", "guess") == 403);
    assert(host->auth_fails[0].fails == 0);
    uint16_t lan = tailhttp_port(host->direct_http);
    for (int i = 0; i < 6; ++i) (void)get_with(lan, "/api/status", "Cookie", "tr_auth=guess");
    assert(get_with(lan, "/api/status", "Cookie", "tr_auth=A3K9M7") == 429);
    assert(get_with(port, "/api/status", "X-TailRemote-Tailcat", secret) == 200);
    assert(get_with(port, "/api/peers", "X-TailRemote-Tailcat", secret) == 403);
    memset(host->auth_fails, 0, sizeof(host->auth_fails));

    /* The link outlives a helper which dies, but not a rotation or a new host */
    FILE *f = fopen(pid, "r");
    int helper_pid = 0;
    assert(f != NULL && fscanf(f, "%d", &helper_pid) == 1);
    fclose(f);
    assert(kill(helper_pid, SIGKILL) == 0);
    wait_tailcat(host, "Tailcat stopped unexpectedly, retrying", false, next, sizeof(next));
    wait_tailcat(host, link, false, next, sizeof(next));
    /* Only viewers which use the link hear that it was replaced */
    tr_session_t direct = { .direct = true, .rtc = (tailrtc_t *)&direct }, tailnet = { .rtc = (tailrtc_t *)&tailnet };
    host->sessions[0] = &tailnet;
    host->sessions[1] = &direct;
    g_announcing = host;
    assert(rotate_link(host, main_port) == 200);
    assert(g_told_count == 1 && g_told == direct.rtc);
    host->sessions[0] = host->sessions[1] = NULL;
    wait_tailcat(host, "link:", true, next, sizeof(next));
    assert(strcmp(link, next) != 0);
    assert(get_with(port, "/api/status", "X-TailRemote-Tailcat", secret) == 403);
    restart_tailcat(host);
    wait_tailcat(host, "link:", true, link, sizeof(link));
    assert(strcmp(link, next) != 0);
    tr_tailcat_stop(host);
    for (int i = 0; i < 100 && count_fds() != fds; ++i) usleep(10000); /* the server's last connection */
    assert(count_fds() == fds);
}

static void test_stable_link(tr_host_t *host, const char *dir, uint16_t main_port) {
    char path[600], settings[512], link[512], next[512], stored[TR_TAILCAT_KEY_CAP], old[TR_TAILCAT_KEY_CAP];
    snprintf(path, sizeof(path), "%s/tailcat.key", dir);
    snprintf(settings, sizeof(settings), "%s", getenv("TAILREMOTE_SETTINGS_PATH"));
    assert(access(path, F_OK) != 0);

    /* Without the option the file does not matter */
    write_text(path, "junk");
    restart_tailcat(host);
    wait_tailcat(host, "link:", true, link, sizeof(link));
    assert(rotate_link(host, main_port) == 200);
    assert(has_text(path, "junk"));

    /* A file which cannot be used is neither replaced nor ignored */
    host->cfg.stable_link = true;
    restart_tailcat(host);
    wait_tailcat(host, "Could not read tailcat.key: it is damaged", false, link, sizeof(link));
    assert(has_text(path, "junk"));
    assert(chmod(path, 0644) == 0);
    restart_tailcat(host);
    wait_tailcat(host, "Could not read tailcat.key: it must be a file only you can read", false, link, sizeof(link));
    assert(unlink(path) == 0 && symlink("elsewhere", path) == 0);
    restart_tailcat(host);
    wait_tailcat(host, "Could not read tailcat.key: Too many levels of symbolic links", false, link, sizeof(link));
    assert(unlink(path) == 0 && mkdir(path, 0700) == 0);
    restart_tailcat(host);
    wait_tailcat(host, "Could not read tailcat.key: it must be a file only you can read", false, link, sizeof(link));
    uint64_t gen = host->direct_auth_gen;
    assert(rotate_link(host, main_port) == 500 && host->direct_auth_gen == gen);
    assert(rmdir(path) == 0);

    unsetenv("TAILREMOTE_SETTINGS_PATH");
    unsetenv("XDG_CONFIG_HOME");
    unsetenv("HOME");
    restart_tailcat(host);
    wait_tailcat(host, "Could not find the folder for tailcat.key", false, link, sizeof(link));
    assert(setenv("TAILREMOTE_SETTINGS_PATH", settings, 1) == 0);

    struct rlimit old_limit, no_files;
    assert(getrlimit(RLIMIT_FSIZE, &old_limit) == 0);
    no_files = (struct rlimit){ 0, old_limit.rlim_max };
    signal(SIGXFSZ, SIG_IGN);
    assert(setrlimit(RLIMIT_FSIZE, &no_files) == 0);
    restart_tailcat(host);
    wait_tailcat(host, "Could not write tailcat.key: File too large", false, link, sizeof(link));
    assert(setrlimit(RLIMIT_FSIZE, &old_limit) == 0);

    /* A missing file is created. Restarting and rotating keep it current. */
    restart_tailcat(host);
    wait_tailcat(host, "link:", true, link, sizeof(link));
    struct stat st;
    assert(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
    restart_tailcat(host);
    wait_tailcat(host, link, false, next, sizeof(next));
    assert(rotate_link(host, main_port) == 200);
    wait_tailcat(host, "link:", true, next, sizeof(next));
    assert(strcmp(link, next) != 0);
    restart_tailcat(host);
    wait_tailcat(host, next, false, link, sizeof(link));

    /* A failed rotation keeps the link and the token, now and after a restart */
    snprintf(stored, sizeof(stored), "%s", host->tailcat_key);
    assert(strcmp(stored + 64, ":7") == 0 && has_text(path, stored));
    gen = host->direct_auth_gen;
    assert(unlink(path) == 0 && mkdir(path, 0700) == 0);
    assert(rotate_link(host, main_port) == 500);
    assert(rmdir(path) == 0);
    write_text(path, stored);
    wait_tailcat(host, link, false, next, sizeof(next));
    assert(has_text(path, stored) && host->direct_auth_gen == gen);
    snprintf(next, sizeof(next), "%s/folder", dir);
    assert(mkdir(next, 0700) == 0 && setenv("TAILREMOTE_SETTINGS_PATH", next, 1) == 0);
    assert(rotate_link(host, main_port) == 500);
    assert(setenv("TAILREMOTE_SETTINGS_PATH", settings, 1) == 0);
    wait_tailcat(host, link, false, next, sizeof(next));
    assert(has_text(path, stored) && host->direct_auth_gen == gen);

    /* If the old key cannot be stored again, its link works but the error stays until it can */
    assert(tr_tailcat_rotate(host, old, next, sizeof(next)));
    assert(unlink(path) == 0 && mkdir(path, 0700) == 0);
    tr_tailcat_undo_rotate(host, old);
    assert(host->tailcat_started);
    usleep(300000);
    wait_tailcat(host, "Could not write tailcat.key: Is a directory", false, next, sizeof(next));
    assert(rmdir(path) == 0);
    tr_tailcat_stop(host);
    tr_tailcat_start(host);
    wait_tailcat(host, link, false, next, sizeof(next));
    assert(has_text(path, stored));

    tr_tailcat_stop(host);
    tailhttp_stop(host->tailcat_http);
    tailhttp_destroy(host->tailcat_http);
    snprintf(next, sizeof(next), "cd '%s' && rm -rf folder folder.lock pid tailcat.key", dir);
    (void)!system(next);
}

int main(void) {
    char tmpl[] = "/tmp/tr-peers-auth-XXXXXX";
    char *dir = mkdtemp(tmpl);
    assert(dir != NULL);
    char settings_path[512];
    snprintf(settings_path, sizeof(settings_path), "%s/settings.json", dir);
    assert(setenv("TAILREMOTE_SETTINGS_PATH", settings_path, 1) == 0);

    tr_wol_cached_peer_t cached;
    memset(&cached, 0, sizeof(cached));
    snprintf(cached.id, sizeof(cached.id), "peer-1");
    snprintf(cached.dns, sizeof(cached.dns), "studio.ts.net");
    snprintf(cached.name, sizeof(cached.name), "Studio");
    snprintf(cached.host_name, sizeof(cached.host_name), "Studio");
    snprintf(cached.device_type, sizeof(cached.device_type), "desktop");
    cached.lan_count = 1;
    snprintf(cached.lans[0].mac, sizeof(cached.lans[0].mac), "aa:bb:cc:dd:ee:ff");
    snprintf(cached.lans[0].broadcast, sizeof(cached.lans[0].broadcast), "192.168.1.255");
    snprintf(cached.lans[0].subnet, sizeof(cached.lans[0].subnet), "192.168.1.0/24");
    assert(tr_wol_cache_merge_and_save(&cached, 1));

    tr_host_t *host = (tr_host_t *)calloc(1, sizeof(*host));
    assert(host != NULL);
    pthread_mutex_init(&host->mu, NULL);
    pthread_mutex_init(&host->direct_ctrl_mu, NULL);
    snprintf(host->local_key, sizeof(host->local_key),
             "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    snprintf(host->direct_token, sizeof(host->direct_token), "A3K9M7");
    host->ts.running = true;
    snprintf(host->ts.url, sizeof(host->ts.url), "https://linux.ts.net:7443");
    host->ts.peer_count = 1;
    snprintf(host->ts.peers[0].id, sizeof(host->ts.peers[0].id), "peer-1");
    snprintf(host->ts.peers[0].hostname, sizeof(host->ts.peers[0].hostname), "Studio");
    snprintf(host->ts.peers[0].dns, sizeof(host->ts.peers[0].dns), "studio.ts.net");
    snprintf(host->ts.peers[0].os, sizeof(host->ts.peers[0].os), "macOS");
    host->ts.peers[0].online = false;

    assert(tr_host_start_http(host) == 0);
    uint16_t main_port = tailhttp_port(host->http);
    assert(main_port > 0);

    host->direct_http = tr_host_start_direct_listener(host, 0);
    assert(host->direct_http != NULL);
    uint16_t direct_port = tailhttp_port(host->direct_http);
    assert(direct_port > 0);

    char req[1024];

    /* 1. Local panel request -> 200 */
    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: 127.0.0.1:%u\r\n"
             "X-TailRemote-Local: %s\r\n"
             "Connection: close\r\n\r\n",
             (unsigned)main_port, host->local_key);
    http_reply_t r = send_http(main_port, req);
    assert(r.status == 200);
    assert_peer_row_json(r.body);

    /* 2. Tailscale-authenticated remote request -> 200 */
    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: linux.ts.net:7443\r\n"
             "X-Forwarded-For: 100.64.0.99\r\n"
             "Connection: close\r\n\r\n");
    r = send_http(main_port, req);
    assert(r.status == 200);
    assert_peer_row_json(r.body);

    /* 3. Direct Network authenticated remote request -> 403 */
    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: 127.0.0.1:%u\r\n"
             "Cookie: tr_auth=%s\r\n"
             "Connection: close\r\n\r\n",
             (unsigned)direct_port, host->direct_token);
    r = send_http(direct_port, req);
    assert(r.status == 403);

    /* 4. Direct Network unauthenticated remote request -> 401 */
    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: 127.0.0.1:%u\r\n"
             "Connection: close\r\n\r\n",
             (unsigned)direct_port);
    r = send_http(direct_port, req);
    assert(r.status == 401);

    /* 5. Unauthenticated / untrusted remote requests on main listener -> 403 */
    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: linux.ts.net:7443\r\n"
             "Connection: close\r\n\r\n");
    assert(send_http(main_port, req).status == 403);

    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: other.ts.net:7443\r\n"
             "X-Forwarded-For: 100.64.0.99\r\n"
             "Connection: close\r\n\r\n");
    assert(send_http(main_port, req).status == 403);

    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: linux.ts.net:7443\r\n"
             "X-Forwarded-For: 192.168.1.50\r\n"
             "Connection: close\r\n\r\n");
    assert(send_http(main_port, req).status == 403);

    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: linux.ts.net:7443\r\n"
             "X-Forwarded-For: 100.64.0.99\r\n"
             "Tailscale-Funnel-Request: ?1\r\n"
             "Connection: close\r\n\r\n");
    assert(send_http(main_port, req).status == 403);

    g_trusted_proxy = false;
    snprintf(req, sizeof(req),
             "GET /api/peers HTTP/1.1\r\n"
             "Host: linux.ts.net:7443\r\n"
             "X-Forwarded-For: 100.64.0.99\r\n"
             "Connection: close\r\n\r\n");
    assert(send_http(main_port, req).status == 403);
    g_trusted_proxy = true;

    /* 6. Local-only admin route remains 403 for Tailscale remote viewer */
    snprintf(req, sizeof(req),
             "POST /api/direct HTTP/1.1\r\n"
             "Host: linux.ts.net:7443\r\n"
             "X-Forwarded-For: 100.64.0.99\r\n"
             "Origin: https://linux.ts.net:7443\r\n"
             "Content-Type: application/json\r\n"
             "Content-Length: 17\r\n"
             "Connection: close\r\n\r\n"
             "{\"enabled\":false}");
    assert(send_http(main_port, req).status == 403);

    test_tailcat(host, dir, main_port);
    test_stable_link(host, dir, main_port);

    tailhttp_stop(host->direct_http);
    tailhttp_destroy(host->direct_http);
    tailhttp_stop(host->http);
    tailhttp_destroy(host->http);
    pthread_mutex_destroy(&host->direct_ctrl_mu);
    pthread_mutex_destroy(&host->mu);
    free(host);

    char wol_path[512];
    snprintf(wol_path, sizeof(wol_path), "%s/wol-cache.json", dir);
    (void)unlink(wol_path);
    (void)unlink(settings_path);
    (void)rmdir(dir);
    unsetenv("TAILREMOTE_SETTINGS_PATH");

    printf("test_peers_auth: PASS\n");
    return 0;
}
