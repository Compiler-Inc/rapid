/* sdk_json.c: a pull reader over a stream of JSON that is too large to hold. */
#include "sdk_build.h"

#include <stdlib.h>

enum { WANT_VALUE, WANT_VALUE_OR_END, WANT_KEY, WANT_KEY_OR_END, WANT_COMMA };

struct SdkJson {
    FILE *f;
    char *buf;                   /* one block of the stream */
    size_t len, pos;
    char *text;                  /* of the last key, string or number */
    size_t text_len, text_cap;
    char *stack;                 /* '{' or '[' for each open value */
    size_t depth, stack_cap;
    int want;
    bool lost_brace;             /* the stream has a mistake of the stock compiler: see open_in_list */
    bool failed, skipping;       /* skipping: strings are read but not kept */
    bool started;
};

enum { BLOCK = 1 << 18 };

static void *more(void *p, size_t *cap, size_t need) {
    if (need <= *cap) return p;
    size_t n = *cap ? *cap : 256;
    while (n < need) n *= 2;
    p = realloc(p, n);
    if (!p) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    *cap = n;
    return p;
}

SdkJson *sdk_json_open(FILE *f) {
    SdkJson *j = calloc(1, sizeof(*j));
    if (j) j->buf = malloc(BLOCK);
    if (!j || !j->buf) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    j->f = f;
    j->want = WANT_VALUE;
    return j;
}

void sdk_json_close(SdkJson *j) {
    if (!j) return;
    free(j->buf);
    free(j->text);
    free(j->stack);
    free(j);
}

StrView sdk_json_text(const SdkJson *j) { return sv_make(j->text ? j->text : "", (uint32_t)j->text_len); }

static bool fill(SdkJson *j) {
    j->pos = 0;
    j->len = fread(j->buf, 1, BLOCK, j->f);
    if (j->len == 0 && ferror(j->f)) j->failed = true;
    return j->len > 0;
}

static int peek(SdkJson *j) {
    if (j->pos == j->len && !fill(j)) return -1;
    return (unsigned char)j->buf[j->pos];
}

static int take(SdkJson *j) {
    int c = peek(j);
    if (c >= 0) j->pos++;
    return c;
}

static int peek_solid(SdkJson *j) {
    int c;
    while ((c = peek(j)) == ' ' || c == '\n' || c == '\t' || c == '\r') j->pos++;
    return c;
}

static SdkJsonToken fail(SdkJson *j) {
    j->failed = true;
    return SDK_JSON_ERROR;
}

static void keep(SdkJson *j, const char *s, size_t n) {
    if (j->skipping || n == 0) return;
    j->text = more(j->text, &j->text_cap, j->text_len + n);
    memcpy(j->text + j->text_len, s, n);
    j->text_len += n;
}

static void keep_char(SdkJson *j, int c) {
    char ch = (char)c;
    keep(j, &ch, 1);
}

static void keep_utf8(SdkJson *j, uint32_t c) {
    char u[4];
    size_t n;
    if (c < 0x80) { u[0] = (char)c; n = 1; }
    else if (c < 0x800) { u[0] = (char)(0xC0 | c >> 6); n = 2; }
    else if (c < 0x10000) { u[0] = (char)(0xE0 | c >> 12); n = 3; }
    else { u[0] = (char)(0xF0 | c >> 18); n = 4; }
    for (size_t i = 1; i < n; i++) u[i] = (char)(0x80 | ((c >> (6 * (n - 1 - i))) & 0x3F));
    keep(j, u, n);
}

static bool take_hex4(SdkJson *j, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int c = take(j);
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
              : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        v = v << 4 | (uint32_t)d;
    }
    *out = v;
    return true;
}

static bool take_escape(SdkJson *j) {
    static const char from[] = "\"\\/bfnrt", to[] = "\"\\/\b\f\n\r\t";
    int c = take(j);
    if (c == 'u') {
        uint32_t hi, lo;
        if (!take_hex4(j, &hi)) return false;
        if (hi >= 0xD800 && hi < 0xDC00) {
            if (take(j) != '\\' || take(j) != 'u' || !take_hex4(j, &lo) || lo < 0xDC00 || lo > 0xDFFF) return false;
            hi = 0x10000 + ((hi - 0xD800) << 10) + (lo - 0xDC00);
        } else if (hi >= 0xDC00 && hi < 0xE000) {
            return false;
        }
        keep_utf8(j, hi);
        return true;
    }
    const char *at = c > 0 ? strchr(from, c) : NULL;
    if (!at) return false;
    keep(j, &to[at - from], 1);
    return true;
}

/* After the opening quote. */
static bool take_string(SdkJson *j) {
    j->text_len = 0;
    for (;;) {
        if (peek(j) < 0) return false;
        const char *s = j->buf + j->pos, *end = j->buf + j->len, *p = s;
        while (p < end && *p != '"' && *p != '\\' && (unsigned char)*p >= 0x20) p++;
        keep(j, s, (size_t)(p - s));
        j->pos += (size_t)(p - s);
        if (p == end) continue;
        j->pos++;
        if (*p == '"') return j->text_len < UINT32_MAX;
        if (*p != '\\' || !take_escape(j)) return false;
    }
}

static bool take_digits(SdkJson *j) {
    int n = 0;
    for (int c; (c = peek(j)) >= '0' && c <= '9'; n = 1) { keep_char(j, c); j->pos++; }
    return n > 0;
}

static bool take_number(SdkJson *j) {
    j->text_len = 0;
    if (peek(j) == '-') { keep_char(j, '-'); j->pos++; }
    if (!take_digits(j)) return false;
    if (peek(j) == '.') {
        keep_char(j, '.');
        j->pos++;
        if (!take_digits(j)) return false;
    }
    int c = peek(j);
    if (c != 'e' && c != 'E') return true;
    keep_char(j, c);
    j->pos++;
    c = peek(j);
    if (c == '+' || c == '-') { keep_char(j, c); j->pos++; }
    return take_digits(j);
}

static bool take_word(SdkJson *j, const char *word) {
    for (; *word; word++) if (take(j) != (unsigned char)*word) return false;
    return true;
}

static SdkJsonToken open_value(SdkJson *j, char kind) {
    j->pos++;
    j->stack = more(j->stack, &j->stack_cap, j->depth + 1);
    j->stack[j->depth++] = kind;
    j->want = kind == '{' ? WANT_KEY_OR_END : WANT_VALUE_OR_END;
    return kind == '{' ? SDK_JSON_OBJ : SDK_JSON_ARR;
}

/* The stock compiler leaves out the last brace of some objects in attributes. Its own idea of what
 * is open is then wrong for everything around that place: the objects that follow in a list get
 * the key "", and the values that follow in an object get none. So the first list that ends inside
 * an object of a skipped value ends that object too, and from there on a key in a list is
 * dropped, an object or list without a key gets the key "", and other values without one are
 * dropped. */
static bool open_in_list(const SdkJson *j) {
    return j->skipping && j->depth > 1 && j->stack[j->depth - 1] == '{' && j->stack[j->depth - 2] == '[';
}

static SdkJsonToken close_value(SdkJson *j, int c) {
    if (c == ']' && open_in_list(j)) { j->depth--; j->lost_brace = true; }
    if (j->depth == 0 || j->stack[j->depth - 1] != (c == '}' ? '{' : '[')) return fail(j);
    j->pos++;
    j->depth--;
    j->want = j->depth ? WANT_COMMA : WANT_VALUE;
    return c == '}' ? SDK_JSON_OBJ_END : SDK_JSON_ARR_END;
}

static SdkJsonToken take_key(SdkJson *j) {
    if (take(j) != '"' || !take_string(j)) return fail(j);
    if (peek_solid(j) != ':') {
        if (!j->lost_brace) return fail(j);
        j->want = WANT_COMMA;
        return sdk_json_next(j);
    }
    j->pos++;
    j->want = WANT_VALUE;
    return SDK_JSON_KEY;
}

static SdkJsonToken take_value(SdkJson *j, int c);

static SdkJsonToken take_without_key(SdkJson *j, int c) {
    if (c == '{' || c == '[') {
        j->text_len = 0;
        j->want = WANT_VALUE;
        return SDK_JSON_KEY;
    }
    return take_value(j, c) == SDK_JSON_ERROR ? SDK_JSON_ERROR : sdk_json_next(j);
}

static SdkJsonToken take_value(SdkJson *j, int c) {
    SdkJsonToken t;
    bool ok;
    if (c == '{' || c == '[') return open_value(j, (char)c);
    if (c == '"') { j->pos++; t = SDK_JSON_STR; ok = take_string(j); }
    else if (c == 't') { t = SDK_JSON_TRUE; ok = take_word(j, "true"); }
    else if (c == 'f') { t = SDK_JSON_FALSE; ok = take_word(j, "false"); }
    else if (c == 'n') { t = SDK_JSON_NULL; ok = take_word(j, "null"); }
    else { t = SDK_JSON_NUM; ok = take_number(j); }
    if (!ok) return fail(j);
    if (t == SDK_JSON_STR && j->lost_brace && j->depth && j->stack[j->depth - 1] == '[' && peek_solid(j) == ':') {
        j->pos++;
        j->want = WANT_VALUE;
        return sdk_json_next(j);
    }
    j->want = j->depth ? WANT_COMMA : WANT_VALUE;
    return t;
}

SdkJsonToken sdk_json_next(SdkJson *j) {
    if (j->failed) return SDK_JSON_ERROR;
    int c = peek_solid(j);
    if (c < 0) return j->failed || j->depth || !j->started ? fail(j) : SDK_JSON_END;
    if (!j->depth && j->started) return fail(j);         /* a second value */
    j->started = true;
    if (j->want == WANT_COMMA) {
        if (c == '}' || c == ']') return close_value(j, c);
        if (c != ',') return fail(j);
        j->pos++;
        j->want = j->stack[j->depth - 1] == '{' ? WANT_KEY : WANT_VALUE;
        c = peek_solid(j);
        if (c < 0) return fail(j);
    }
    if ((j->want == WANT_KEY_OR_END && c == '}') || (j->want == WANT_VALUE_OR_END && c == ']')) return close_value(j, c);
    if (j->want == WANT_KEY && c != '"' && j->lost_brace) return take_without_key(j, c);
    if (j->want == WANT_KEY || j->want == WANT_KEY_OR_END) return take_key(j);
    return take_value(j, c);
}

bool sdk_json_skip(SdkJson *j) {
    size_t depth = j->depth;
    j->skipping = true;
    SdkJsonToken t = sdk_json_next(j);
    bool ok = t != SDK_JSON_END && t != SDK_JSON_KEY && t != SDK_JSON_OBJ_END && t != SDK_JSON_ARR_END;
    while (ok && t != SDK_JSON_ERROR && j->depth > depth) t = sdk_json_next(j);
    j->skipping = false;
    j->text_len = 0;
    return ok && t != SDK_JSON_ERROR;
}
