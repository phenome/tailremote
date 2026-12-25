#include "private_bytes.h"
#include <assert.h>
#include <string.h>

int main(void) {
    struct private_bytes rx = {.size = 2}, tx = {.size = 2};
    uint8_t buf[PRIVATE_CHUNK];
    json_t *body = json_pack("{s:i,s:s}", "offset", 0, "data", "YWJ=");
    assert(!private_bytes_take(&rx, body, buf));
    json_decref(body);
    body = private_bytes_chunk(&tx, (const uint8_t *)"ab", 2);
    assert(!private_bytes_chunk(&tx, (const uint8_t *)"ab", 2));
    assert(private_bytes_take(&rx, body, buf) == 2 && !memcmp(buf, "ab", 2));
    assert(!private_bytes_take(&rx, body, buf));
    json_decref(body);
    body = private_bytes_accept(&rx);
    assert(private_bytes_complete(&rx) && !private_bytes_complete(&tx));
    assert(private_bytes_ack(&tx, body) && !private_bytes_ack(&tx, body));
    assert(private_bytes_complete(&tx));
    json_decref(body);
}
