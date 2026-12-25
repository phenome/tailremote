#include "private_bytes.h"
#include <openssl/evp.h>
#include <string.h>

enum { BASE64_MAX = 4 * ((PRIVATE_CHUNK + 2) / 3) };

static bool fits(const struct private_bytes *b, size_t length) {
    return !b->pending && length && length <= PRIVATE_CHUNK &&
        b->next < b->size && length <= b->size - b->next;
}

json_t *private_bytes_chunk(struct private_bytes *b, const uint8_t *data, size_t len) {
    unsigned char encoded[BASE64_MAX + 1];
    if (!fits(b, len) || EVP_EncodeBlock(encoded, data, (int)len) <= 0) return NULL;
    json_t *body = json_pack("{s:I,s:s}", "offset", (json_int_t)b->next, "data", (char *)encoded);
    if (body) b->pending = len;
    return body;
}

bool private_bytes_ack(struct private_bytes *b, json_t *body) {
    json_int_t next;
    if (!b->pending || json_unpack(body, "{s:I!}", "next", &next) ||
        next < 0 || (uint64_t)next != b->next + b->pending) return false;
    b->next += b->pending;
    b->pending = 0;
    return true;
}

size_t private_bytes_take(struct private_bytes *b, json_t *body, uint8_t buf[PRIVATE_CHUNK]) {
    json_int_t offset;
    json_t *data;
    if (json_unpack(body, "{s:I,s:o!}", "offset", &offset, "data", &data) ||
        offset < 0 || (uint64_t)offset != b->next) return 0;
    size_t n = json_string_length(data);
    if (!n || n > BASE64_MAX || n % 4) return 0;
    const unsigned char *s = (const unsigned char *)json_string_value(data);
    unsigned char decoded[BASE64_MAX / 4 * 3], canonical[BASE64_MAX + 1];
    int count = EVP_DecodeBlock(decoded, s, (int)n);
    if (count <= 0) return 0;
    count -= (s[n - 1] == '=') + (s[n - 2] == '=');
    if (!fits(b, count) || EVP_EncodeBlock(canonical, decoded, count) != (int)n ||
        memcmp(canonical, s, n)) return 0;
    memcpy(buf, decoded, count);
    b->pending = count;
    return b->pending;
}

json_t *private_bytes_accept(struct private_bytes *b) {
    if (!b->pending) return NULL;
    json_t *body = json_pack("{s:I}", "next", (json_int_t)(b->next + b->pending));
    if (body) {
        b->next += b->pending;
        b->pending = 0;
    }
    return body;
}

bool private_bytes_complete(const struct private_bytes *b) {
    return !b->pending && b->next == b->size;
}
