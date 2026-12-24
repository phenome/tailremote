#pragma once

#include "video.h"
#include "tr_input.h"

struct commands {
    uint8_t buf[4 + 1 + 65536];
    size_t used, target;
    int64_t window;
    unsigned count;
    tr_input_t *input;
};

const char *read_command(struct commands *c, struct video *v, int64_t now, bool started, bool *eof);
