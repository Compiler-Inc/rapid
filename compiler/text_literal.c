/*
 * text_literal.c: see text_literal.h. The rules and words are measured: tests/one/strings has the answers
 * of the stock compiler.
 */
#include "text_literal.h"

#include "text_cluster.h"

#include <stdio.h>
#include <string.h>

static bool is_newline(char c) { return c == '\n' || c == '\r'; }
static bool is_blank(char c) { return c == ' ' || c == '\t'; }

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static bool has_hashes(const char *at, const char *end, uint32_t hashes) {
    if ((size_t)(end - at) < hashes) return false;
    for (uint32_t i = 0; i < hashes; i++)
        if (at[i] != '#') return false;
    return true;
}

/* Behind the end of the line at `i`, which is a newline. */
static uint32_t next_line(StrView s, uint32_t i) {
    return s.ptr[i] == '\r' && i + 1 < s.len && s.ptr[i + 1] == '\n' ? i + 2 : i + 1;
}

uint32_t text_put_scalar(char *to, uint32_t v) {
    /* These 32 noncharacters are refused, all others are not. */
    if (v > 0x10FFFF || (v >= 0xD800 && v < 0xE000) || (v >= 0xFDD0 && v <= 0xFDEF)) return 0;
    static const unsigned char lead[] = {0, 0, 0xC0, 0xE0, 0xF0};
    const uint32_t n = v < 0x80 ? 1 : v < 0x800 ? 2 : v < 0x10000 ? 3 : 4;
    for (uint32_t i = n - 1; i > 0; i--, v >>= 6) to[i] = (char)(0x80 | (v & 0x3F));
    to[0] = (char)(lead[n] | v);
    return n;
}

bool text_opens_long(const char *quote, const char *end, uint32_t hashes) {
    if (end - quote < 3 || memcmp(quote, "\"\"\"", 3)) return false;
    if (!hashes) return true;
    for (const char *p = quote + 1; p < end && !is_newline(*p);)
        if (*p++ == '"' && has_hashes(p, end, hashes)) return false;
    return true;
}

/* ---- Checks ---- */

static bool fail(TextFault *fault, uint32_t at, const char *message) {
    *fault = (TextFault){message, at};
    return false;
}

/* `\u{1F600}`: `u` is its place, `escape` that of the backslash. *next is behind it. */
static bool check_scalar(StrView s, uint32_t escape, uint32_t u, uint32_t *next, TextFault *fault) {
    uint32_t i = u + 1, digits = 0, value = 0;
    if (i >= s.len || s.ptr[i] != '{') return fail(fault, u, "expected hexadecimal code in braces after unicode escape");
    for (i++; i < s.len && hex_digit(s.ptr[i]) >= 0; i++, digits++) value = value << 4 | (uint32_t)hex_digit(s.ptr[i]);
    if (i >= s.len || s.ptr[i] != '}') return fail(fault, i, "expected '}' in \\u{...} escape sequence");
    *next = i + 1;
    if (!digits || digits > 8) return fail(fault, i + 1, "\\u{...} escape sequence expects between 1 and 8 hex digits");
    char bytes[4];
    return text_put_scalar(bytes, value) || fail(fault, escape, "invalid unicode scalar");
}

bool text_check_piece(StrView s, uint32_t hashes, bool is_long, TextFault *fault) {
    for (uint32_t i = 0; i < s.len;) {
        const unsigned char c = (unsigned char)s.ptr[i];
        if (((c < ' ' && c && !is_newline((char)c)) || c == 0x7F) && !(c == '\t' && is_long))
            return fail(fault, i, "unprintable ASCII character found in source file");
        if (c != '\\' || !has_hashes(s.ptr + i + 1, s.ptr + s.len, hashes)) {
            i++;
            continue;
        }
        const uint32_t escape = i;
        i += 1 + hashes;
        if (i >= s.len) return true;
        if (hashes && s.ptr[i] == '#') return fail(fault, i, "too many '#' characters in delimited escape");
        if (s.ptr[i] == 'u') {
            if (!check_scalar(s, escape, i, &i, fault)) return false;
            continue;
        }
        if (s.ptr[i] && strchr("0\\tnr\"'(", s.ptr[i])) {
            i++;
            continue;
        }
        const uint32_t at = i;
        while (is_long && i < s.len && is_blank(s.ptr[i])) i++;
        if (!is_long || i >= s.len || !is_newline(s.ptr[i])) return fail(fault, at, "invalid escape sequence in literal");
        i = next_line(s, i);
    }
    return true;
}

/* A backslash at the end of the line before `end`, which is not itself escaped. */
static bool ends_in_escape(StrView s, uint32_t end, uint32_t hashes, uint32_t *at) {
    const uint32_t unit = 1 + hashes;
    uint32_t count = 0;
    while (end > 0 && is_blank(s.ptr[end - 1])) end--;
    *at = end - (end < unit ? 0 : unit);
    for (; end >= unit && s.ptr[end - unit] == '\\' && has_hashes(s.ptr + end - hashes, s.ptr + end, hashes); end -= unit) count++;
    return count % 2 != 0;
}

/* Lines that go wrong at the same column are one error. */
typedef struct Run { uint32_t first, column, count; } Run;

static bool report_run(Arena *arena, StrView s, const Run *run, TextFault *fault) {
    const uint32_t at = run->first + run->column;
    const char c = s.ptr[at];
    const char *what = c == '\t' ? "unexpected tab in indentation of" : c == ' ' ? "unexpected space in indentation of"
                                                                                 : "insufficient indentation of";
    if (run->count == 1) {
        char text[96];
        snprintf(text, sizeof text, "%s line in multi-line string literal", what);
        return fail(fault, at, arena_copy_cstr(arena, text));
    }
    char text[112];
    snprintf(text, sizeof text, "%s next %u lines in multi-line string literal", what, run->count);
    return fail(fault, at, arena_copy_cstr(arena, text));
}

bool text_check_layout(Arena *arena, StrView s, uint32_t hashes, TextFault *fault) {
    const uint32_t open = hashes + 3;
    if (s.len < 2 * open || !is_newline(s.ptr[open]))
        return fail(fault, open, "multi-line string literal content must begin on a new line");
    const uint32_t close = s.len - open;
    uint32_t indent = close;
    while (is_blank(s.ptr[indent - 1])) indent--;
    if (!is_newline(s.ptr[indent - 1]))
        return fail(fault, indent, "multi-line string literal closing delimiter must begin on a new line");
    const uint32_t width = close - indent;
    uint32_t last = indent - 1, escape;
    if (s.ptr[last] == '\n' && last > open && s.ptr[last - 1] == '\r') last--;
    if (last > open && ends_in_escape(s, last, hashes, &escape))
        return fail(fault, escape, "escaped newline at the last line is not allowed");
    Run run = {0, UINT32_MAX, 0};
    for (uint32_t i = open; i < indent && width; i++) {
        const uint32_t line = i + 1;
        if (s.ptr[i] != '\n' || line >= indent || is_newline(s.ptr[line])) continue;
        uint32_t column = 0;
        while (column < width && s.ptr[line + column] == s.ptr[indent + column]) column++;
        if (run.count && column == run.column) {
            run.count++;
            continue;
        }
        if (run.count) break;
        if (column < width) run = (Run){line, column, 1};
    }
    return !run.count || report_run(arena, s, &run, fault);
}

/* ---- Values ---- */

bool text_quotes(StrView head, StrView tail, TextQuotes *q) {
    *q = (TextQuotes){0};
    while (q->hashes < head.len && head.ptr[q->hashes] == '#') q->hashes++;
    const uint32_t at = q->hashes;
    q->is_long = head.len > at + 3 && !memcmp(head.ptr + at, "\"\"\"", 3) && is_newline(head.ptr[at + 3]);
    const uint32_t close = at + (q->is_long ? 3 : 1);
    if (head.len < close + 1 || tail.len < close + 1 || head.ptr[at] != '"' || tail.ptr[tail.len - at - 1] != '"') return false;
    if (!q->is_long) return true;
    const uint32_t end = tail.len - close;
    uint32_t start = end;
    while (start > 0 && is_blank(tail.ptr[start - 1])) start--;
    q->indent = sv_make(tail.ptr + start, end - start);
    return start > 0 && is_newline(tail.ptr[start - 1]);
}

/* What is between the quotes, without the first and the last line break of a long string. */
static StrView content(StrView s, const TextQuotes *q, bool first, bool last) {
    const uint32_t close = q->hashes + (q->is_long ? 3 : 1);
    uint32_t start = first ? close : 1, end = s.len;
    if (first && q->is_long) start = next_line(s, start);
    const uint32_t behind = last ? close + q->indent.len : q->hashes + 2;       /* `\#(` */
    end = end > behind ? end - behind : 0;
    if (last && q->is_long && end) end -= end >= 2 && s.ptr[end - 1] == '\n' && s.ptr[end - 2] == '\r' ? 2 : 1;
    return end > start ? sv_make(s.ptr + start, end - start) : sv_empty();
}

/* Only an empty line may go without the indentation. */
static bool skip_indent(StrView s, uint32_t *i, StrView indent) {
    if (s.len - *i >= indent.len && !memcmp(s.ptr + *i, indent.ptr, indent.len)) {
        *i += indent.len;
        return true;
    }
    return *i == s.len || is_newline(s.ptr[*i]);
}

/* The escape whose letter is at *i. */
static bool put_escape(StrView s, uint32_t *i, const TextQuotes *q, char *out, uint32_t *n) {
    static const char from[] = "0\\tnr\"'", to[] = "\0\\\t\n\r\"'";
    if (*i >= s.len) return false;
    const char c = s.ptr[*i];
    const char *known = c ? strchr(from, c) : NULL;
    if (known) {
        out[(*n)++] = to[known - from];
        ++*i;
        return true;
    }
    if (c == 'u') {
        uint32_t value = 0, k = *i + 2;
        if (k >= s.len || s.ptr[k - 1] != '{') return false;
        for (; k < s.len && hex_digit(s.ptr[k]) >= 0; k++) value = value << 4 | (uint32_t)hex_digit(s.ptr[k]);
        if (k >= s.len || s.ptr[k] != '}') return false;
        const uint32_t bytes = text_put_scalar(out + *n, value);
        *n += bytes;
        *i = k + 1;
        return bytes != 0;
    }
    while (*i < s.len && is_blank(s.ptr[*i])) ++*i;
    if (!q->is_long || *i >= s.len || !is_newline(s.ptr[*i])) return false;
    *i = next_line(s, *i);                  /* the line goes on in the next one */
    return skip_indent(s, i, q->indent);
}

bool text_piece_bytes(Arena *arena, StrView piece, const TextQuotes *q, bool first, bool last, StrView *out) {
    const StrView s = content(piece, q, first, last);
    char *to = arena_alloc(arena, (size_t)s.len + 1, 1);     /* no escape is shorter than what it gives */
    uint32_t n = 0, i = 0;
    if (first && q->is_long && !skip_indent(s, &i, q->indent)) return false;
    while (i < s.len) {
        const char c = s.ptr[i];
        if (c == '\\' && has_hashes(s.ptr + i + 1, s.ptr + s.len, q->hashes)) {
            i += 1 + q->hashes;
            if (!put_escape(s, &i, q, to, &n)) return false;
        } else if (q->is_long && is_newline(c)) {
            to[n++] = '\n';
            i = next_line(s, i);
            if (!skip_indent(s, &i, q->indent)) return false;
        } else {
            to[n++] = c;
            i++;
        }
    }
    *out = sv_make(to, n);
    return true;
}

bool text_value(Arena *arena, StrView literal, TextValue *out) {
    TextQuotes q;
    *out = (TextValue){0};
    if (!text_quotes(literal, literal, &q) || !text_piece_bytes(arena, literal, &q, true, true, &out->bytes)) return false;
    for (uint32_t i = 0; i < out->bytes.len; i++) out->scalars += ((unsigned char)out->bytes.ptr[i] & 0xC0) != 0x80;
    out->one_character = text_is_one_character(out->bytes);
    return true;
}

static bool is_plain(char c) { return c >= ' ' && c < 0x7F && c != '\\' && c != '"' && c != '#'; }

void text_measure(Arena *arena, StrView literal, bool *one_scalar, bool *one_character) {
    TextValue v = {0};
    const bool several = literal.len > 3 && literal.ptr[0] == '"' && is_plain(literal.ptr[1]) && is_plain(literal.ptr[2]);
    const bool known = !several && text_value(arena, literal, &v);
    *one_scalar = known && v.scalars == 1;
    *one_character = known && v.one_character;
}

StrView text_quoted(Arena *arena, StrView bytes) {
    char *to = arena_alloc(arena, (size_t)bytes.len * 6 + 3, 1);
    uint32_t n = 0;
    to[n++] = '"';
    for (uint32_t i = 0; i < bytes.len; i++) {
        static const char from[] = "\"\\\n\r\t", letters[] = "\"\\nrt", hex[] = "0123456789ABCDEF";
        const unsigned char c = (unsigned char)bytes.ptr[i];
        const char *known = c ? strchr(from, (char)c) : NULL;
        if (known) {
            to[n++] = '\\';
            to[n++] = letters[known - from];
        } else if (c < 0x20 || c == 0x7F) {
            const char code[] = {'\\', 'u', '{', hex[c >> 4], hex[c & 15], '}'};
            memcpy(to + n, code, sizeof code);
            n += (uint32_t)sizeof code;
        } else {
            to[n++] = (char)c;
        }
    }
    to[n++] = '"';
    return sv_make(to, n);
}

static bool closes_regex(StrView s, uint32_t at, uint32_t hashes) {
    if (s.ptr[at] != '/' || s.len - at <= hashes) return false;
    for (uint32_t i = 1; i <= hashes; i++) if (s.ptr[at + i] != '#') return false;
    return true;
}

uint32_t text_regex_length(StrView s, bool *many_lines, const char **wrong) {
    uint32_t hashes = 0, i;
    while (hashes < s.len && s.ptr[hashes] == '#') hashes++;
    i = hashes + 1;
    while (i < s.len && (s.ptr[i] == ' ' || s.ptr[i] == '\t')) i++;
    *many_lines = i < s.len && (s.ptr[i] == '\n' || s.ptr[i] == '\r');
    *wrong = NULL;
    bool blank = true;                  /* the line has only space so far */
    for (i = hashes + 1; i < s.len; i++) {
        unsigned char c = (unsigned char)s.ptr[i];
        if (closes_regex(s, i, hashes)) {
            if (*many_lines && !blank) *wrong = "closing delimiter must appear on new line";
            return i + 1 + hashes;
        }
        blank = blank && (c == ' ' || c == '\t');
        if (c == '\\' && i + 1 < s.len) c = (unsigned char)s.ptr[++i];
        if (c == '\n' || c == '\r') {
            if (!*many_lines) break;
            blank = true;
        } else if (((c && c < ' ') || c == 0x7F) && !(*many_lines && c == '\t')) {
            *wrong = "unprintable ASCII character found in source file";
            return i + 1;
        }
    }
    *wrong = "unterminated regex literal";
    return i < s.len ? i : s.len;
}
