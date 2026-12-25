// Offline fixture, one ordered file lane. The browser and disk worker use
// production envelopes and queues, with stdio in place of the two routes.
#include "private_aux_internal.h"
#include "private_file.h"
#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

ssize_t __real_pread(int, void *, size_t, off_t);
ssize_t __wrap_pread(int fd, void *bytes, size_t n, off_t offset) {
    if (fd == 5) { errno = EIO; return -1; }
    return __real_pread(fd, bytes, n, offset);
}

int main(int argc, char **argv) {
    // Simulate a replacement and a failed stat after descriptor inheritance.
    assert(dup2(3, 4) == 4 && !close(3));
    assert(private_offers(3, argc - 1, argv + 1));
    atomic_bool revoked = false;
    struct private_aux aux = {.file = &private_file};
    assert(private_init(&aux, &revoked, PRIVATE_FILE));
    private_present(&aux, 7);
    setbuf(stdin, NULL);
    setbuf(stdout, NULL);
    char line[13000];
    for (;;) {
        struct pollfd p[] = {{0, POLLIN, 0}, {aux.wake, POLLIN, 0}};
        assert(poll(p, 2, 30000) > 0);
        if (p[0].revents) {
            if (!fgets(line, sizeof(line), stdin)) break;
            json_t *request = json_loads(line, JSON_REJECT_DUPLICATES, NULL);
            assert(request && private_receive(&aux, request, strlen(line)-1));
            json_decref(request);
        }
        if (p[1].revents) {
            size_t n;
            char *record = private_pop(&aux, &n);
            assert(record && n > 5);
            puts(record + 5);
            free(record);
        }
    }
    private_reset(&aux, true);
}
