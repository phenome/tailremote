#include "private_aux_internal.h"
#include "private_file.h"
#include <assert.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static struct private_aux aux = {.file = &private_file};
static atomic_bool revoked;
static unsigned epoch = 1;

static bool send_cmd(unsigned id, const char *op, json_t *body) {
    json_t *msg = json_pack("{s:s,s:i,s:s,s:i,s:s,s:o}", "t", "aux", "epoch", epoch,
                            "lane", "file", "id", id, "op", op, "body", body);
    bool ok = private_receive(&aux, msg, json_dumpb(msg, NULL, 0, JSON_COMPACT));
    json_decref(msg);
    return ok;
}

static json_t *expect(unsigned id, const char *op) {
    struct pollfd p = {.fd = aux.wake, .events = POLLIN};
    assert(poll(&p, 1, 3000) == 1);
    size_t n;
    char *raw = private_pop(&aux, &n);
    assert(raw);
    json_t *msg = json_loadb(raw + 5, n - 5, 0, NULL);
    free(raw);
    assert(json_integer_value(json_object_get(msg, "id")) == id);
    assert(!strcmp(json_string_value(json_object_get(msg, "op")), op));
    json_t *body = json_incref(json_object_get(msg, "body"));
    json_decref(msg);
    return body;
}

static void outcome(unsigned id, const char *error) {
    json_t *b = expect(id, "done");
    if (error) {
        const char *actual = json_string_value(json_object_get(b, "error"));
        if (!actual || strcmp(actual, error)) {
            fprintf(stderr, "request %u: expected %s, got %s\n", id, error, actual ? actual : "success");
            abort();
        }
    } else assert(json_is_true(json_object_get(b, "ok")));
    json_decref(b);
}

static void upload(unsigned id, const char *name, int size) {
    assert(send_cmd(id, "put", json_pack("{s:s,s:i}", "name", name, "size", size)));
}

static void select_file(int fd, char *name, bool change) {
    struct stat st;
    char stamp[128];
    assert(!fstat(fd, &st));
    snprintf(stamp, sizeof(stamp), "%ju:%ju:%jd:%jd.%ld", (uintmax_t)st.st_dev,
             (uintmax_t)st.st_ino, (intmax_t)st.st_size, (intmax_t)st.st_ctim.tv_sec,
             st.st_ctim.tv_nsec);
    if (change) assert(!truncate(name, 1));
    char *args[] = {"--offer-fd", stamp, name};
    assert(private_offers(fd, 3, args));
}

static void cancel_transfer(unsigned id) {
    assert(send_cmd(id, "cancel", json_object()));
    outcome(id, "Canceled");
}

static void start_download(unsigned id, size_t index) {
    assert(send_cmd(id - 1, "offers", json_object()));
    json_t *list = expect(id - 1, "done");
    json_t *item = json_array_get(json_object_get(json_object_get(list, "value"), "offers"), index);
    const char *token = json_string_value(json_object_get(item, "token"));
    assert(token && send_cmd(id, "get", json_pack("{s:s}", "token", token)));
    json_decref(list);
    json_decref(expect(id, "ready"));
}

static void budget(void) {
    const int large = 64 << 20;
    int fd = open("large", O_RDONLY | O_CREAT, 0600);
    assert(fd >= 0 && !truncate("large", large));
    select_file(fd, "large", false);
    for (unsigned id = 1; id <= 8; id++) {
        upload(id, "cancel", large);
        json_decref(expect(id, "ready"));
        cancel_transfer(id);
    }
    assert(!rename("Downloads/TailRemote", "saved"));
    assert(!symlink("../saved", "Downloads/TailRemote"));
    for (unsigned id = 9; id <= 16; id++) {
        upload(id, "failed", large);
        outcome(id, "Could not save file");
    }
    assert(!unlink("Downloads/TailRemote") && !rename("saved", "Downloads/TailRemote"));

    upload(17, "interrupted", large);
    json_decref(expect(17, "ready"));
    assert(send_cmd(17, "chunk", json_pack("{s:i,s:s}", "offset", 0, "data", "YWJj")));
    json_decref(expect(17, "ack"));
    private_reset(&aux, false);
    private_present(&aux, ++epoch);
    start_download(19, 2);
    json_decref(expect(19, "chunk"));
    cancel_transfer(19); // The 8192 bytes already sent count even without an ack.

    upload(20, "boundary", large);
    json_decref(expect(20, "ready"));
    cancel_transfer(20);
    upload(21, "small", 1);
    json_decref(expect(21, "ready"));
    assert(send_cmd(21, "chunk", json_pack("{s:i,s:s}", "offset", 0, "data", "YQ==")));
    json_decref(expect(21, "ack"));
    assert(send_cmd(21, "end", json_object()));
    outcome(21, NULL);
#ifdef PRIVATE_TOTAL_BYTES
    // Fixture budget is 64 MiB + 8195. One more byte now puts 64 MiB out of reach.
    upload(22, "over", large);
    outcome(22, "File too large");
#endif
    start_download(24, 0);
    json_decref(expect(24, "chunk"));
    assert(send_cmd(24, "ack", json_pack("{s:i}", "next", 8)));
    json_decref(expect(24, "end"));
    assert(send_cmd(24, "finish", json_object()));
    outcome(24, NULL);

    // 21 accepted starts so far, including failed opens and canceled work.
    for (unsigned id = 25; id <= 259; id++) {
        upload(id, "empty", 0);
        json_decref(expect(id, "ready"));
        cancel_transfer(id);
    }
    upload(260, "exhausted", 0);
    outcome(260, "File sharing unavailable");
    private_reset(&aux, true);
    assert(!unlink("large") && !unlink("chosen") && !unlink("Downloads/TailRemote/small"));
}

#ifdef TEST_LIST_FAILURE
static unsigned fail_row;
int __real_json_array_append_new(json_t *, json_t *);
int __wrap_json_array_append_new(json_t *items, json_t *item) {
    if (json_array_size(items) + 1 == fail_row) {
        json_decref(item);
        return -1;
    }
    return __real_json_array_append_new(items, item);
}
#endif

int main(int argc, char **argv) {
    char home[] = "/tmp/tr-files-XXXXXX";
    assert(mkdtemp(home) && !setenv("HOME", home, 1) && !chdir(home));
    int source = open("chosen", O_CREAT | O_WRONLY, 0600);
    assert(source >= 0 && write(source, "selected", 8) == 8);
    close(source);
    source = open("chosen", O_RDONLY);
    struct stat st;
    select_file(source, "chosen", false);
#ifdef TEST_LIST_FAILURE
    if (argc == 2 && (!strcmp(argv[1], "single") || !strcmp(argv[1], "partial"))) {
        fail_row = !strcmp(argv[1], "single") ? 1 : 2;
        if (fail_row == 2) {
            char *args[] = {"--offer-error", "read_failed", "private"};
            assert(private_offers(-1, 3, args));
        }
        assert(private_init(&aux, &revoked, PRIVATE_FILE));
        private_present(&aux, epoch);
        assert(send_cmd(1, "offers", json_object()));
        outcome(1, "Could not read file");
        private_reset(&aux, true);
        assert(!unlink("chosen") && !chdir("/") && !rmdir(home));
        return 0;
    }
#endif
    int changed = open("changed", O_CREAT | O_RDONLY, 0600);
    assert(changed >= 0);
    select_file(changed, "changed", true);
    assert(!unlink("changed"));
    assert(private_init(&aux, &revoked, 0));
    private_present(&aux, epoch);
    assert(!send_cmd(1, "offers", json_object()));
    assert(!send_cmd(2, "put", json_pack("{s:s,s:i}", "name", "blocked", "size", 0)));
    assert(access("Downloads", F_OK));
    private_reset(&aux, true);
    assert(private_init(&aux, &revoked, PRIVATE_FILE));
    private_present(&aux, epoch);
    if (argc == 2 && !strcmp(argv[1], "budget")) {
        budget();
        assert(!rmdir("Downloads/TailRemote") && !rmdir("Downloads") && !chdir("/") && !rmdir(home));
        return 0;
    }
    assert(!send_cmd(1, "commit", json_object()));
    upload(1, "猫", 3);
    json_decref(expect(1, "ready"));
    assert(send_cmd(1, "chunk", json_pack("{s:i,s:s}", "offset", 0, "data", "YWJj")));
    json_decref(expect(1, "ack"));
    assert(access("Downloads/TailRemote/猫", F_OK));
    assert(send_cmd(1, "end", json_object()));
    outcome(1, NULL);
    char data[4] = {0};
    int fd = open("Downloads/TailRemote/猫", O_RDONLY);
    assert(fd >= 0 && read(fd, data, 4) == 3 && !strcmp(data, "abc"));
    close(fd);
    upload(2, "猫", 0);
    json_decref(expect(2, "ready"));
    assert(send_cmd(2, "end", json_object()));
    outcome(2, NULL);
    assert(send_cmd(2, "check", json_object()));
    outcome(2, NULL);
    assert(!stat("Downloads/TailRemote/猫 (1)", &st) && !st.st_size);
    assert(!stat("Downloads/TailRemote/猫", &st) && st.st_size == 3);
    assert(!unlink("Downloads/TailRemote/猫 (1)"));
    upload(3, "../chosen", 1);
    outcome(3, "Invalid file request");
    upload(4, "huge", 67108865);
    outcome(4, "File too large");
    upload(5, "partial", 100);
    json_decref(expect(5, "ready"));
    assert(send_cmd(5, "cancel", json_object()));
    outcome(5, "Canceled");
    assert(send_cmd(6, "get", json_pack("{s:s}", "path", "chosen")));
    outcome(6, "Invalid file request");
    assert(send_cmd(7, "offers", json_object()));
    json_t *list = expect(7, "done");
    json_t *item = json_array_get(json_object_get(json_object_get(list, "value"), "offers"), 0);
    json_t *bad = json_array_get(json_object_get(json_object_get(list, "value"), "offers"), 1);
    assert(!json_object_get(bad, "token"));
    assert(!strcmp(json_string_value(json_object_get(bad, "error")), "Offer withdrawn"));
    const char *token = json_string_value(json_object_get(item, "token"));
    assert(token && !strcmp(json_string_value(json_object_get(item, "name")), "chosen"));
    private_reset(&aux, false);
    private_present(&aux, ++epoch);
    assert(send_cmd(8, "get", json_pack("{s:s}", "token", token)));
    outcome(8, "Offer withdrawn");
    json_decref(list);
    assert(send_cmd(9, "offers", json_object()));
    list = expect(9, "done");
    item = json_array_get(json_object_get(json_object_get(list, "value"), "offers"), 0);
    token = json_string_value(json_object_get(item, "token"));
#ifdef PRIVATE_OFFER_MS
    usleep((PRIVATE_OFFER_MS + 25) * 1000);
    assert(send_cmd(10, "get", json_pack("{s:s}", "token", token)));
    outcome(10, "Offer expired");
#else
    assert(send_cmd(10, "get", json_pack("{s:s}", "token", token)));
    json_decref(expect(10, "ready"));
    json_t *chunk = expect(10, "chunk");
    assert(!strcmp(json_string_value(json_object_get(chunk, "data")), "c2VsZWN0ZWQ="));
    json_decref(chunk);
    assert(send_cmd(10, "ack", json_pack("{s:i}", "next", 8)));
    json_decref(expect(10, "end"));
    assert(send_cmd(10, "finish", json_object()));
    outcome(10, NULL);
    assert(send_cmd(11, "get", json_pack("{s:s}", "token", token)));
    outcome(11, "Offer withdrawn");
#endif
    json_decref(list);
    assert(!unlink("chosen"));
    upload(12, "abandoned", 0);
    json_decref(expect(12, "ready"));
    private_reset(&aux, false);
    assert(!send_cmd(12, "end", json_object()));
    private_present(&aux, ++epoch);
    upload(12, "replay", 0);
    outcome(12, "Transfer interrupted");
    assert(send_cmd(2, "check", json_object()));
    outcome(2, NULL);
    assert(!rename("Downloads/TailRemote", "saved"));
    assert(!symlink("../saved", "Downloads/TailRemote"));
    upload(13, "escaped", 0);
    outcome(13, "Could not save file");
    assert(!unlink("Downloads/TailRemote") && !rename("saved", "Downloads/TailRemote"));
    upload(14, "truncated", 3);
    json_decref(expect(14, "ready"));
    assert(send_cmd(14, "end", json_object()));
    outcome(14, "Invalid file request");
    upload(15, "revoked", 0);
    json_decref(expect(15, "ready"));
    atomic_store(&revoked, true);
    assert(!send_cmd(15, "end", json_object()));
    private_reset(&aux, true);
    assert(!unlink("Downloads/TailRemote/猫") && !rmdir("Downloads/TailRemote") &&
           !rmdir("Downloads") && !chdir("/") && !rmdir(home));
}
