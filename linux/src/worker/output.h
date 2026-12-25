#pragma once

#include "session.h"

struct output_lease;
struct output_info {
    char name[48];
    int width, height;  /* pixels */
    double scale;
};

enum output_result {
    OUTPUT_OK, OUTPUT_ABSENT, OUTPUT_DENIED, OUTPUT_INVALID,
    OUTPUT_READ_FAILED, OUTPUT_CREATE_FAILED, OUTPUT_RESIZE_FAILED,
    OUTPUT_REMOVE_FAILED, OUTPUT_UNKNOWN, OUTPUT_EXPIRED, OUTPUT_LOCKED,
    OUTPUT_SESSION_FAILED, OUTPUT_LIMIT
};

/* Serialize on the session owner thread. Only grant create to unpinned
 * sessions. Keep the session alive until output_free, even after failure.
 * Width/height are logical, scale is 1 or 2. */
enum output_result output_create(struct output_lease **slot, struct session *session,
                                 int64_t width, int64_t height, int scale);
enum output_result output_inspect(struct output_lease *lease, struct output_info *info);
enum output_result output_resize(struct output_lease *lease, const char *id,
                                 int64_t width, int64_t height, int scale);
enum output_result output_remove(struct output_lease **slot, const char *id);
/* Local teardown only, including after lock. A failed cleanup retains the
 * lease for a bounded retry. Free only after reporting any remaining error. */
enum output_result output_cleanup(struct output_lease **slot);
void output_free(struct output_lease *lease);
