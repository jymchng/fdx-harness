/* fdx - protocol.c: shared envelope helpers (PRD 8.2, 8.3).
 * All protocol messages use the common envelope:
 *   request  { version, type:"request", request_id, method, payload }
 *   response { version, type:"response", request_id, success, payload }
 *   event    { version, type:"event", event, sequence, payload } */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "ipc.h"
#include "../util.h"

#include <string.h>
#include <stdlib.h>

/* build a request envelope; payload consumed (NULL -> empty object) */
char *proto_request(const char *request_id, const char *method, JVal *payload, size_t *len_out) {
    JVal *env = j_obj();
    j_obj_set(env, "version", j_num(FDX_PROTO_VERSION));
    j_obj_set(env, "type", j_str("request"));
    j_obj_set(env, "request_id", j_str(request_id));
    j_obj_set(env, "method", j_str(method));
    j_obj_set(env, "payload", payload ? payload : j_obj());
    char *body = j_dump(env);
    j_free(env);
    if (len_out) *len_out = strlen(body);
    return body;
}

/* build a response envelope; payload consumed (NULL -> empty object) */
char *proto_response(const char *request_id, int success, JVal *payload, size_t *len_out) {
    JVal *env = j_obj();
    j_obj_set(env, "version", j_num(FDX_PROTO_VERSION));
    j_obj_set(env, "type", j_str("response"));
    j_obj_set(env, "request_id", j_str(request_id));
    j_obj_set(env, "success", j_bool(success));
    if (!success) j_obj_set(env, "error", j_str("error"));
    j_obj_set(env, "payload", payload ? payload : j_obj());
    char *body = j_dump(env);
    j_free(env);
    if (len_out) *len_out = strlen(body);
    return body;
}

/* build an error response with an explicit error code; payload consumed */
char *proto_error(const char *request_id, const char *code, const char *message, size_t *len_out) {
    JVal *pl = j_obj();
    j_obj_set(pl, "error", j_str(code));
    if (message) j_obj_set(pl, "message", j_str(message));
    return proto_response(request_id, 0, pl, len_out);
}

/* parse + validate an inbound envelope; returns 0 ok.
 * fills type ("request"/"response"/"event"), request_id, method, event,
 * and *payload (owned; consumed from the envelope, never NULL). */
int proto_parse(const char *data, size_t len,
                char **type, char **request_id, char **method, char **event,
                JVal **payload) {
    *type = *request_id = *method = *event = NULL;
    *payload = NULL;
    JVal *v = j_parse(data, len);
    if (!v || v->t != J_OBJ) { j_free(v); return -1; }
    int version = (int)j_as_long(j_obj_get(v, "version"), 0);
    const char *t = j_as_str(j_obj_get(v, "type"), "");
    if (version != FDX_PROTO_VERSION || (!strcmp(t, "") )) { j_free(v); return -2; }
    JVal *pl = j_obj_take(v, "payload");
    if (!pl) pl = j_null();

    *type = xstrdup(t);
    const char *rid = j_as_str(j_obj_get(v, "request_id"), "");
    *request_id = xstrdup(rid);
    const char *m = j_as_str(j_obj_get(v, "method"), "");
    *method = xstrdup(m);
    const char *ev = j_as_str(j_obj_get(v, "event"), "");
    *event = xstrdup(ev);
    j_free(v);
    *payload = pl;
    return 0;
}

void proto_free_fields(char *type, char *request_id, char *method, char *event, JVal *payload) {
    free(type); free(request_id); free(method); free(event); j_free(payload);
}
