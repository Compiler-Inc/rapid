/*
 * mx_json.c: the JSON of the messages between compiler and plugin. One pass over the text, without recursion, so that no
 * answer can exhaust the stack. What is no JSON gives no value.
 */
#include "mx.h"

#include <string.h>

typedef struct Open {
    MxValue *value;
    MxValue *last;                       /* in it, or NULL */
} Open;

typedef struct Reader {
    Arena *arena;
    const char *at, *end;
    ONE_VEC(Open) open;
} Reader;

static void skip_blanks(Reader *r) {
    while (r->at < r->end && (*r->at == ' ' || *r->at == '\t' || *r->at == '\n' || *r->at == '\r')) r->at++;
}

static bool take(Reader *r, char c) {
    skip_blanks(r);
    if (r->at == r->end || *r->at != c) return false;
    r->at++;
    return true;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* The four digits behind `\u`. */
static bool read_unit(Reader *r, uint32_t *out) {
    if (r->end - r->at < 4) return false;
    *out = 0;
    for (int i = 0; i < 4; i++) {
        const int digit = hex_digit(*r->at++);
        if (digit < 0) return false;
        *out = *out << 4 | (uint32_t)digit;
    }
    return true;
}

static char *put_scalar(char *out, uint32_t c) {
    if (c < 0x80) {
        *out++ = (char)c;
        return out;
    }
    if (c < 0x800) {
        *out++ = (char)(0xc0 | c >> 6);
    } else {
        if (c < 0x10000) {
            *out++ = (char)(0xe0 | c >> 12);
        } else {
            *out++ = (char)(0xf0 | c >> 18);
            *out++ = (char)(0x80 | (c >> 12 & 0x3f));
        }
        *out++ = (char)(0x80 | (c >> 6 & 0x3f));
    }
    *out++ = (char)(0x80 | (c & 0x3f));
    return out;
}

/* Two units make one scalar above 0xffff; one alone is no text. */
static bool read_escaped_scalar(Reader *r, uint32_t *out) {
    uint32_t low;
    if (!read_unit(r, out)) return false;
    if (*out < 0xd800 || *out > 0xdfff) return true;
    if (*out > 0xdbff || r->end - r->at < 6 || r->at[0] != '\\' || r->at[1] != 'u') return false;
    r->at += 2;
    if (!read_unit(r, &low) || low < 0xdc00 || low > 0xdfff) return false;
    *out = 0x10000 + ((*out - 0xd800) << 10) + (low - 0xdc00);
    return true;
}

static bool read_escape(Reader *r, char **out) {
    static const char k_from[] = "\"\\/bfnrt", k_to[] = "\"\\/\b\f\n\r\t";
    if (r->at == r->end) return false;
    const char c = *r->at++;
    if (c == 'u') {
        uint32_t scalar;
        if (!read_escaped_scalar(r, &scalar)) return false;
        *out = put_scalar(*out, scalar);
        return true;
    }
    const char *found = c ? strchr(k_from, c) : NULL;
    if (!found) return false;
    *(*out)++ = k_to[found - k_from];
    return true;
}

/* Behind the opening quote. No escape is shorter than what it stands for. */
static bool read_string(Reader *r, StrView *out) {
    const char *close = r->at;
    while (close < r->end && *close != '"') close += *close == '\\' && close + 1 < r->end ? 2 : 1;
    if (close >= r->end) return false;
    char *text = ONE_NEW_N(r->arena, char, close - r->at + 1), *to = text;
    while (r->at < close) {
        const char c = *r->at++;
        if ((unsigned char)c < 0x20) return false;
        if (c != '\\') *to++ = c;
        else if (!read_escape(r, &to)) return false;
    }
    r->at = close + 1;
    *out = sv_make(text, (uint32_t)(to - text));
    return true;
}

static bool read_word(Reader *r, const char *word) {
    const size_t len = strlen(word);
    if ((size_t)(r->end - r->at) < len || memcmp(r->at, word, len) != 0) return false;
    r->at += len;
    return true;
}

static bool read_digits(Reader *r) {
    const char *from = r->at;
    while (r->at < r->end && *r->at >= '0' && *r->at <= '9') r->at++;
    return r->at > from;
}

static bool read_sign(Reader *r, char a, char b) {
    const bool there = r->at < r->end && (*r->at == a || *r->at == b);
    if (there) r->at++;
    return there;
}

static bool read_number(Reader *r, StrView *out) {
    const char *from = r->at;
    (void)read_sign(r, '-', '-');
    const char *digits = r->at;
    if (!read_digits(r) || (*digits == '0' && r->at > digits + 1)) return false;
    if (read_sign(r, '.', '.') && !read_digits(r)) return false;
    if (read_sign(r, 'e', 'E')) {
        (void)read_sign(r, '+', '-');
        if (!read_digits(r)) return false;
    }
    const uint32_t len = (uint32_t)(r->at - from);
    char *text = ONE_NEW_N(r->arena, char, len + 1);
    memcpy(text, from, len);
    *out = sv_make(text, len);
    return true;
}

/* One value, for an array or object only that it begins. */
static bool begin_value(Reader *r, MxValue *v) {
    skip_blanks(r);
    if (r->at == r->end) return false;
    switch (*r->at) {
        case '{': v->kind = MX_OBJECT; r->at++; return true;
        case '[': v->kind = MX_ARRAY; r->at++; return true;
        case '"': v->kind = MX_STRING; r->at++; return read_string(r, &v->text);
        case 'n': v->kind = MX_NULL; return read_word(r, "null");
        case 't': v->kind = MX_TRUE; return read_word(r, "true");
        case 'f': v->kind = MX_FALSE; return read_word(r, "false");
        default: v->kind = MX_NUMBER; return read_number(r, &v->text);
    }
}

/* The next value in the innermost open one; NULL with *ok when that ends here. */
static MxValue *next_value(Reader *r, bool *ok) {
    Open *in = &r->open.items[r->open.count - 1];
    const bool object = in->value->kind == MX_OBJECT;
    *ok = true;
    if (take(r, object ? '}' : ']')) return NULL;
    *ok = !in->last || take(r, ',');
    MxValue *v = ONE_NEW(r->arena, MxValue);
    if (*ok && object) *ok = take(r, '"') && read_string(r, &v->name) && take(r, ':');
    if (!*ok) return NULL;
    if (in->last) in->last->next = v;
    else in->value->first = v;
    in->last = v;
    return v;
}

const MxValue *mx_parse(Arena *arena, StrView text) {
    Reader r = {.arena = arena, .at = text.ptr, .end = text.ptr + text.len};
    MxValue *top = ONE_NEW(arena, MxValue), *v = top;
    for (;;) {
        if (v && !begin_value(&r, v)) return NULL;
        if (v && v->kind >= MX_ARRAY) *ONE_PUSH(arena, &r.open) = (Open){.value = v};
        else if (!v) r.open.count--;
        if (!r.open.count) break;
        bool ok;
        v = next_value(&r, &ok);
        if (!ok) return NULL;
    }
    skip_blanks(&r);
    return r.at == r.end ? top : NULL;
}

const MxValue *mx_member(const MxValue *v, const char *name) {
    if (!v || v->kind != MX_OBJECT) return NULL;
    for (v = v->first; v; v = v->next) {
        if (sv_eq_cstr(v->name, name)) return v;
    }
    return NULL;
}

StrView mx_string(const MxValue *v) { return v && v->kind == MX_STRING ? v->text : sv_empty(); }

void mx_put_string(OneText *t, StrView s) {
    one_text(t, "\"");
    uint32_t from = 0;
    for (uint32_t i = 0; i < s.len; i++) {
        const unsigned char c = (unsigned char)s.ptr[i];
        if (c >= 0x20 && c != '"' && c != '\\') continue;
        one_text_sv(t, sv_make(s.ptr + from, i - from));
        if (c == '\n') one_text(t, "\\n");
        else if (c < 0x20) one_text(t, "\\u%04x", c);
        else one_text(t, "\\%c", c);
        from = i + 1;
    }
    one_text_sv(t, sv_make(s.ptr + from, s.len - from));
    one_text(t, "\"");
}
