#pragma once
#include <stdbool.h>

// Takes ownership of the read-only descriptor on success, before private_init.
bool private_offer(int fd, const char *ctime, const char *name);
