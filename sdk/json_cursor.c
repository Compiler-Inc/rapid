/* json_cursor.c: see json_cursor.h. */
#include "json_cursor.h"

JsonCursor json_cursor(Arena *arena, const char *text, size_t size) {
    return (JsonCursor){ text, text + size, arena, false };
}

static bool fail(JsonCursor *j) { j->bad = true; return false; }

char json_peek(JsonCursor *j) {
    while (j->p < j->end && (*j->p == ' ' || *j->p == '\n' || *j->p == '\t' || *j->p == '\r')) j->p++;
    return j->p < j->end && !j->bad ? *j->p : 0;
}

bool json_enter(JsonCursor *j, char open) {
    if (json_peek(j) != open) return fail(j);
    j->p++;
    return true;
}

static bool next(JsonCursor *j, char close) {
    char c = json_peek(j);
    if (c == close) { j->p++; return false; }
    if (c == ',') { j->p++; c = json_peek(j); }
    if (c == close || !c) return fail(j);
    return true;
}

bool json_next_key(JsonCursor *j, StrView *key) {
    if (!next(j, '}')) return false;
    if (!json_string(j, key)) return false;
    if (json_peek(j) != ':') return fail(j);
    j->p++;
    return true;
}

bool json_next_item(JsonCursor *j) { return next(j, ']'); }

static int hex4(const char *p) {
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
              : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return -1;
        v = v * 16 + d;
    }
    return v;
}

static char *put_utf8(char *o, uint32_t c) {
    if (c < 0x80) { *o++ = (char)c; return o; }
    if (c < 0x800) {
        *o++ = (char)(0xC0 | c >> 6);
    } else if (c < 0x10000) {
        *o++ = (char)(0xE0 | c >> 12);
        *o++ = (char)(0x80 | (c >> 6 & 63));
    } else {
        *o++ = (char)(0xF0 | c >> 18);
        *o++ = (char)(0x80 | (c >> 12 & 63));
        *o++ = (char)(0x80 | (c >> 6 & 63));
    }
    *o++ = (char)(0x80 | (c & 63));
    return o;
}

/* After "\u". Returns the place after it, or NULL. */
static const char *unicode(const char *p, const char *stop, uint32_t *out) {
    int v = stop - p >= 4 ? hex4(p) : -1;
    if (v < 0) return NULL;
    p += 4;
    *out = (uint32_t)v;
    if (v < 0xD800 || v > 0xDBFF) return p;
    int w = stop - p >= 6 && p[0] == '\\' && p[1] == 'u' ? hex4(p + 2) : -1;
    if (w < 0xDC00 || w > 0xDFFF) return NULL;
    *out = 0x10000 + (((uint32_t)v - 0xD800) << 10) + ((uint32_t)w - 0xDC00);
    return p + 6;
}

static bool unescape(JsonCursor *j, const char *p, const char *stop, StrView *out) {
    char *buf = arena_alloc(j->arena, (size_t)(stop - p) + 1, 1), *o = buf;
    while (p < stop) {
        if (*p != '\\') { *o++ = *p++; continue; }
        char c = p[1];
        p += 2;
        switch (c) {
        case 'n': *o++ = '\n'; break;
        case 't': *o++ = '\t'; break;
        case 'r': *o++ = '\r'; break;
        case 'b': *o++ = '\b'; break;
        case 'f': *o++ = '\f'; break;
        case 'u': {
            uint32_t u;
            p = unicode(p, stop, &u);
            if (!p) return fail(j);
            o = put_utf8(o, u);
            break;
        }
        default: *o++ = c;
        }
    }
    *out = sv_make(buf, (uint32_t)(o - buf));
    return true;
}

bool json_string(JsonCursor *j, StrView *out) {
    if (json_peek(j) != '"') return fail(j);
    const char *start = ++j->p, *p = start;
    bool escaped = false;
    while (p < j->end && *p != '"') {
        if (*p == '\\') { escaped = true; p++; }
        p++;
    }
    if (p >= j->end) return fail(j);
    j->p = p + 1;
    if (escaped) return unescape(j, start, p, out);
    *out = sv_make(start, (uint32_t)(p - start));
    return true;
}

bool json_scalar(JsonCursor *j, StrView *out) {
    if (!json_peek(j)) return fail(j);
    const char *p = j->p;
    while (p < j->end && !memchr(",]} \n\t\r", *p, 7)) p++;
    if (p == j->p) return fail(j);
    *out = sv_make(j->p, (uint32_t)(p - j->p));
    j->p = p;
    return true;
}

bool json_skip(JsonCursor *j) {
    size_t depth = 0;
    do {
        char c = json_peek(j);
        StrView s;
        if (!c) return fail(j);
        if (c == '{' || c == '[') { depth++; j->p++; continue; }
        if (c == '}' || c == ']' || c == ',' || c == ':') {
            if (!depth) return fail(j);
            if (c == '}' || c == ']') depth--;
            j->p++;
            continue;
        }
        if (c == '"' ? !json_string(j, &s) : !json_scalar(j, &s)) return false;
    } while (depth);
    return true;
}
