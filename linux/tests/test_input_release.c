/* Guest only. Run against a focused fullscreen link/tests/lab/window.c
 * fixture (or equivalent GTK event log). Arguments: output and log path. */
#include "tr_input.h"
#include "tr_input_wayland_internal.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void expect_pair(FILE *log, const char *button, const char *key) {
    bool saw_button = false, saw_key = false;
    for (int i = 0; i < 200; ++i) {
        char line[256];
        clearerr(log);
        while (fgets(line, sizeof(line), log)) {
            if (!strncmp(line, button, strlen(button))) saw_button = true;
            if (!strncmp(line, key, strlen(key))) saw_key = true;
            if (saw_button && saw_key) return;
        }
        usleep(10000);
    }
    fprintf(stderr, "Missing GTK events:%s%s\n", saw_button ? "" : button, saw_key ? "" : key);
    assert(false);
}

int main(int argc, char **argv) {
    const char *guest = getenv("TR_DISPOSABLE_INPUT_GUEST");
    if (!guest || strcmp(guest, "1")) return 77;
    assert(argc == 3 || argc == 4);
    FILE *log = fopen(argv[2], "r");
    assert(log);
    if (argc == 4) {
        // Sway lab only. Remove the bound output between input calls while
        // the GTK window keeps keyboard focus on the first output.
        assert(!strcmp(argv[3], "--remove"));
        tr_input_t *in = tr_input_create_for_display(argv[1]);
        assert(in && in->bound_to_output);
        in->require_bound_output = true;
        assert(!fseek(log, 0, SEEK_END));
        usleep(150000);
        tr_input_text(in, "a");
        expect_pair(log, "KEY down a ", "KEY up a ");
        assert(!system("swaymsg output HEADLESS-2 disable"));
        tr_input_text(in, "b");
        tr_input_key(in, "F8", true, 0);
        tr_input_destroy(in);
        usleep(200000);
        clearerr(log);
        char line[256];
        while (fgets(line, sizeof(line), log)) {
            assert(!strstr(line, "KEY down b ") && !strstr(line, "KEY down F8 "));
        }
        fclose(log);
        return 0;
    }
    for (int i = 0; i < 24; ++i) {
        tr_input_t *in = tr_input_create_for_display(argv[1]);
        assert(in);
        assert(!fseek(log, 0, SEEK_END));
        tr_input_mouse_move(in, .45, .5);
        tr_input_mouse_button(in, 0, true);
        tr_input_key(in, "F8", true, 0);
        expect_pair(log, "BUTTON down 1 ", "KEY down F8 ");
        // Exercise both stream teardown and direct device destruction.
        if (i % 3 == 0) assert(tr_input_release_all(in));
        if (i % 3 == 1) {
            tr_input_mouse_button(in, 0, false);
            tr_input_key(in, "F8", false, 0);
        }
        tr_input_destroy(in);
        expect_pair(log, "BUTTON up 1 ", "KEY up F8 ");
    }
    fclose(log);
    return 0;
}
