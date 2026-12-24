/* fdx - fuzz_ipc.c: IPC frames and envelopes, as a client or a session gets
 * them. The first byte sets how the stream is cut into reads. */
#include "fuzz.h"
#include "../../src/ipc/ipc.h"
#include "../../src/log.h"

const char *const fuzz_tokens[] = {
    "{\"version\":1,\"type\":\"request\",", "\"request_id\":", "\"method\":", "\"payload\":",
    "\"event\":", "\"type\":\"event\"", "\"type\":\"response\"", "\"success\":true", "{}", "[]", "null", "}", NULL
};

static void envelope(const char *s, size_t n) {
    char *type, *id, *method, *event;
    JVal *payload;
    if (proto_parse(s, n, &type, &id, &method, &event, &payload) != 0) return;
    REQUIRE(type && id && method && event && payload);
    size_t len = 0;
    char *back = proto_request(id, method, payload, &len);
    REQUIRE(back && strlen(back) == len);
    free(back);
    proto_free_fields(type, id, method, event, NULL);
}

static void fuzz_one(const char *data, size_t n) {
    static int quiet;
    if (!quiet) { log_set_level(LOG_ERROR); quiet = 1; }
    if (!n) return;
    size_t step = (size_t)(unsigned char)data[0] + 1;
    const size_t max = 32 * 1024;
    FdxFrameReader fr;
    fr_init(&fr);
    for (size_t at = 1; at < n; at += step) {
        size_t part = n - at < step ? n - at : step;
        char *out = NULL;
        size_t len = 0;
        int rc = fr_feed(&fr, data + at, part, &out, &len, max);
        while (rc == 1) {
            REQUIRE(out && len <= max && out[len] == 0);
            envelope(out, len);
            free(out);
            rc = fr_feed(&fr, NULL, 0, &out, &len, max);
        }
        REQUIRE(out == NULL);
        if (rc < 0) break;
    }
    fr_free(&fr);
    envelope(data + 1, n - 1);        /* and without a frame */
}
