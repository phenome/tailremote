#include "private_selection.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>

static bool live(void) { return true; }

int main(void) {
    // This fixture replaces the selection. Only run on a disposable compositor.
    if (!getenv("TR_DISPOSABLE_CLIPBOARD") || strcmp(getenv("TR_DISPOSABLE_CLIPBOARD"), "1")) return 77;
    struct selection *s = NULL;
    assert(selection_open(&s, live) == CLIP_OK);
    uint8_t *bytes = NULL;
    size_t len = 0;
    assert(selection_read(s, &bytes, &len, live) == CLIP_EMPTY);
    assert(!system("printf 'First\\n東京' | wl-copy --type text/plain"));
    assert(selection_watch(s, live) == CLIP_OK);
    assert(selection_read(s, &bytes, &len, live) == CLIP_OK);
    assert(len == strlen("First\n東京") && !memcmp(bytes, "First\n東京", len));
    free(bytes);
    assert(!system("printf x | wl-copy --type x-kde-passwordManagerHint"));
    assert(selection_check(s, live) == CLIP_CHANGED);
    assert(selection_watch(s, live) == CLIP_OK);
    assert(selection_read(s, &bytes, &len, live) == CLIP_PROTECTED);
    assert(!system("printf x | wl-copy --type text/uri-list"));
    assert(selection_watch(s, live) == CLIP_OK);
    assert(selection_read(s, &bytes, &len, live) == CLIP_FORMAT);
    bytes = (uint8_t *)strdup("<b>html</b>fallback");
    assert(selection_publish(s, &bytes, 19, 11, live) == CLIP_PENDING && !bytes);
    while (selection_status(s) == CLIP_PENDING) assert(selection_poll(s, 10));
    assert(selection_status(s) == CLIP_OK);
    assert(selection_watch(s, live) == CLIP_OK);
    assert(selection_read(s, &bytes, &len, live) == CLIP_OK);
    assert(len == 8 && !memcmp(bytes, "fallback", len));
    free(bytes);
    assert(!system("printf newer | wl-copy"));
    bytes = (uint8_t *)strdup("stale");
    assert(selection_publish(s, &bytes, 5, 0, live) == CLIP_CHANGED && bytes);
    free(bytes);
    assert(!system("test \"$(wl-paste -n)\" = newer"));
    selection_close(s);
}
