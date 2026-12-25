#pragma once
#include <stdbool.h>

// Only --offer-fd consumes a descriptor. Failed selections retain their slot.
bool private_offers(int first_fd, int argc, char **argv);
