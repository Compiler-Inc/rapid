/* json.h: reads the JSON that `swiftc -dump-ast -dump-ast-format json` writes. Values live in an arena; a missing key
 * reads as NULL, and every function takes NULL. */
#ifndef RAPIDC_ONE_P03_JSON_H
#define RAPIDC_ONE_P03_JSON_H

#include "one.h"

#include <stdlib.h>
#include <string.h>

typedef enum JsonKind { JSON_NULL = 0, JSON_FALSE, JSON_TRUE, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT } JsonKind;
typedef struct Json Json;
struct Json {
    JsonKind kind;
    StrView key, text;                   /* its key, if it stands in an object; the text of a string or number */
    const Json *first, *next;            /* children */
};

typedef struct JsonReader { Arena *arena; const char *at, *end; } JsonReader;

static inline void json_blank(JsonReader *r) {
    while (r->at < r->end && strchr(" \n\t\r", *r->at)) r->at++;
}

static inline uint32_t json_escape(JsonReader *r, char *out) {
    static const char from[] = "\"\\/bfnrt", to[] = "\"\\/\b\f\n\r\t";
    const char *which = *r->at ? strchr(from, *r->at) : NULL;
    if (which) {
        r->at++;
        out[0] = to[which - from];
        return 1;
    }
    unsigned value = 0;                  /* \uXXXX, below 0x80 in practice: others stand as they are */
    r->at++;
    for (int i = 0; i < 4 && r->at < r->end; i++, r->at++) {
        const char c = *r->at;
        value = value * 16 + (unsigned)(c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
    }
    out[0] = value < 0x80 ? (char)value : '?';
    return 1;
}

static inline bool json_string(JsonReader *r, StrView *out) {
    if (r->at >= r->end || *r->at != '"') return false;
    const char *start = ++r->at;
    while (r->at < r->end && *r->at != '"' && *r->at != '\\') r->at++;
    if (r->at < r->end && *r->at == '"') {
        *out = sv_make(start, (uint32_t)(r->at++ - start));
        return true;
    }
    const char *stop = r->at;
    while (stop < r->end && *stop != '"') stop += *stop == '\\' ? 2 : 1;
    if (stop >= r->end) return false;
    char *copy = one_alloc(r->arena, (size_t)(stop - start) + 1);
    uint32_t n = (uint32_t)(r->at - start);
    memcpy(copy, start, n);
    while (r->at < stop) {
        if (*r->at == '\\') {
            r->at++;
            n += json_escape(r, copy + n);
        } else {
            copy[n++] = *r->at++;
        }
    }
    r->at++;
    *out = sv_make(copy, n);
    return true;
}

static inline Json *json_value(JsonReader *r);

static inline bool json_children(JsonReader *r, Json *j, char close) {
    const Json **tail = &j->first;
    r->at++;
    for (json_blank(r); r->at < r->end && *r->at != close; json_blank(r)) {
        StrView key = {0};
        if (close == '}') {
            if (!json_string(r, &key)) return false;
            json_blank(r);
            if (r->at >= r->end || *r->at++ != ':') return false;
        }
        Json *child = json_value(r);
        if (!child) return false;
        child->key = key;
        *tail = child;
        tail = &child->next;
        json_blank(r);
        if (r->at < r->end && *r->at == ',') r->at++;
    }
    if (r->at >= r->end) return false;
    r->at++;
    return true;
}

static inline Json *json_value(JsonReader *r) {
    json_blank(r);
    if (r->at >= r->end) return NULL;
    Json *j = ONE_NEW(r->arena, Json);
    switch (*r->at) {
        case '{': j->kind = JSON_OBJECT; return json_children(r, j, '}') ? j : NULL;
        case '[': j->kind = JSON_ARRAY; return json_children(r, j, ']') ? j : NULL;
        case '"': j->kind = JSON_STRING; return json_string(r, &j->text) ? j : NULL;
        default: break;
    }
    const char *start = r->at;
    while (r->at < r->end && !strchr(",]} \n", *r->at)) r->at++;
    if (r->at == start) return NULL;
    j->text = sv_make(start, (uint32_t)(r->at - start));
    j->kind = *start == 't' ? JSON_TRUE : *start == 'f' ? JSON_FALSE : *start == 'n' ? JSON_NULL : JSON_NUMBER;
    return j;
}

/* `text` has to outlive the values. */
static inline const Json *json_read(Arena *arena, const char *text, size_t size) {
    JsonReader r = {arena, text, text + size};
    return json_value(&r);
}

static inline const Json *json_get(const Json *j, const char *key) {
    for (const Json *c = j && j->kind == JSON_OBJECT ? j->first : NULL; c; c = c->next) {
        if (sv_eq_cstr(c->key, key)) return c;
    }
    return NULL;
}
static inline StrView json_text(const Json *j, const char *key) {
    const Json *v = json_get(j, key);
    return v && (v->kind == JSON_STRING || v->kind == JSON_NUMBER) ? v->text : sv_empty();
}
static inline bool json_true(const Json *j, const char *key) {
    const Json *v = json_get(j, key);
    return v && v->kind == JSON_TRUE;
}
static inline const Json *json_items(const Json *j, const char *key) {
    const Json *v = json_get(j, key);
    return v && v->kind == JSON_ARRAY ? v->first : NULL;
}

#endif /* RAPIDC_ONE_P03_JSON_H */
