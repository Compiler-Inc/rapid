/*
 * regex_text.c: reads a pattern once, from left to right.
 *
 * The stock compiler looks at a pattern in two steps, and so does this. Reading it finds what cannot be read: the first
 * such fault is the answer. Only a pattern that can be read is then checked: options for the whole pattern, names that
 * are there twice, and at last everything else in the order of the text. References wait until all groups are known.
 *
 * It works on characters, not on bytes: a letter with an accent of its own is no letter that means something here.
 */
#include "regex_text.h"

#include "regex_names.h"
#include "text_cluster.h"
#include "text_literal.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum {
    MOST_GROUPS = 63,               /* groups in groups that the stock compiler reads */
    MOST_TIMES = 65535              /* in a quantifier */
};

typedef enum CheckKind { CHECK_SAYS, CHECK_NUMBER, CHECK_NAME } CheckKind;

/* What to say once the pattern is read. */
typedef struct Check {
    CheckKind kind;
    uint32_t at;
    const char *message;            /* CHECK_SAYS */
    uint64_t number;                /* CHECK_NUMBER: a group has to have it */
    StrView name;                   /* CHECK_NAME: the same */
} Check;

typedef struct Letter {
    uint32_t scalar;                /* the first one */
    uint32_t len;                   /* 0: the pattern ends here */
    bool several;                   /* scalars */
} Letter;

typedef struct Reader {
    Arena *arena;
    RegexText *out;
    StrView s;
    uint32_t at;
    uint32_t depth;
    bool over;                      /* there is an answer */
    bool many_lines;
    bool spaced;                    /* spaces mean nothing and # begins a comment */
    bool no_interpolation;          /* no <{ from here on has an end */
    bool named_only;                /* a group without a name captures nothing */
    Check whole;                    /* the first option for the whole pattern */
    Check *checks;
    uint32_t check_count, check_room;
    bool settled;                   /* the last check fails whatever comes, so no other one matters */
    RegexCapture *captures;
    uint32_t capture_count, capture_room;
} Reader;

/* What stands in front of a quantifier. */
typedef enum Before { BEFORE_NOTHING, BEFORE_PLACE, BEFORE_ATOM } Before;

/* ---- answers ---- */

static const char *say(Reader *r, const char *format, ...) {
    va_list args, again;
    va_start(args, format);
    va_copy(again, args);
    const int n = vsnprintf(NULL, 0, format, args);
    char *text = (char *)arena_alloc(r->arena, (size_t)n + 1, 1);
    vsnprintf(text, (size_t)n + 1, format, again);
    va_end(again);
    va_end(args);
    return text;
}

static void answer(Reader *r, RegexAnswer what, uint32_t at, const char *message) {
    if (r->over) return;
    r->over = true;
    r->out->answer = what;
    r->out->at = at;
    r->out->message = message;
}

/* The pattern cannot be read. Always false. */
static bool wrong(Reader *r, uint32_t at, const char *message) {
    answer(r, REGEX_WRONG, at, message);
    return false;
}

static bool expected(Reader *r, const char *what) {
    return wrong(r, r->at, say(r, "expected '%s'", what));
}

static void add_check(Reader *r, Check c) {
    if (r->settled) return;
    if (r->check_count == r->check_room) {
        const uint32_t room = r->check_room ? r->check_room * 2 : 16;
        Check *more = ARENA_ALLOC_N(r->arena, Check, room);
        if (r->check_count) memcpy(more, r->checks, r->check_count * sizeof *more);
        r->checks = more;
        r->check_room = room;
    }
    r->checks[r->check_count++] = c;
    r->settled = c.kind == CHECK_SAYS;
}

static void check_says(Reader *r, uint32_t at, const char *message) {
    add_check(r, (Check){.kind = CHECK_SAYS, .at = at, .message = message});
}

static void unsupported(Reader *r, uint32_t at, const char *what) {
    if (!r->settled) check_says(r, at, say(r, "%s is not currently supported", what));
}

/* ---- characters ---- */

static uint32_t scalar_at(StrView s, uint32_t at, uint32_t *len) {
    const unsigned char *p = (const unsigned char *)s.ptr + at;
    const uint32_t n = p[0] < 0x80 ? 1 : p[0] < 0xE0 ? 2 : p[0] < 0xF0 ? 3 : 4;
    uint32_t c = n == 1 ? p[0] : p[0] & (0xFFu >> (n + 1));
    if (s.len - at < n) {
        *len = s.len - at;
        return 0xFFFD;
    }
    for (uint32_t k = 1; k < n; k++) c = c << 6 | (p[k] & 0x3Fu);
    *len = n;
    return c;
}

static Letter letter_at(const Reader *r, uint32_t at) {
    Letter l = {0};
    if (at >= r->s.len) return l;
    l.scalar = scalar_at(r->s, at, &l.len);
    /* Nothing joins two characters of ASCII other than the ends of a line, which mean the same alone. */
    if (at + l.len < r->s.len && (unsigned char)r->s.ptr[at + l.len] >= 0x80) {
        const uint32_t end = text_character_end(r->s, at);
        l.several = end != at + l.len;
        l.len = end - at;
    } else if (l.scalar == '\r' && at + 1 < r->s.len && r->s.ptr[at + 1] == '\n') {
        l.several = true;
        l.len = 2;
    }
    return l;
}

static Letter peek(const Reader *r) { return letter_at(r, r->at); }

static StrView text_of(const Reader *r, uint32_t from, uint32_t to) { return sv_make(r->s.ptr + from, to - from); }

/* Whether this character of ASCII, alone, is next. */
static bool next_is(const Reader *r, char c) {
    if (r->at >= r->s.len || r->s.ptr[r->at] != c) return false;
    return !peek(r).several;
}

static bool eat(Reader *r, char c) {
    if (!next_is(r, c)) return false;
    r->at++;
    return true;
}

static bool eat_text(Reader *r, const char *text) {
    const uint32_t start = r->at;
    for (; *text; ++text) {
        if (eat(r, *text)) continue;
        r->at = start;
        return false;
    }
    return true;
}

static bool at_end(const Reader *r) { return r->at >= r->s.len; }

/* A sign of ASCII with an accent looks like the sign, and is not. */
static bool is_confusable(Reader *r) {
    const Letter l = peek(r);
    if (!l.several || l.scalar >= 0x80 || (l.scalar != ' ' && !ispunct((int)l.scalar))) return false;
    wrong(r, r->at, say(r, "'%.*s' is confusable for a metacharacter; use '\\u{...}' instead", (int)l.len,
                        r->s.ptr + r->at));
    return true;
}

static bool is_digit(Letter l) { return l.len && (regex_letter_kind(l.scalar) & REGEX_IS_NUMBER) != 0; }
static bool is_name_start(Letter l) {
    return l.len && ((l.scalar == '_' && !l.several) || (regex_letter_kind(l.scalar) & REGEX_IS_LETTER) != 0);
}
static bool is_space(Letter l) { return l.len && (regex_letter_kind(l.scalar) & REGEX_IS_SPACE) != 0; }

/* 0 to 15, 16: another base or script, which counts as a digit and is none; 17: no digit. */
static uint32_t hex_digit(Letter l) {
    const uint32_t c = l.scalar;
    if (!l.len || l.several) return 17;
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return (c >= 0xFF10 && c <= 0xFF19) || (c >= 0xFF21 && c <= 0xFF26) || (c >= 0xFF41 && c <= 0xFF46) ? 16 : 17;
}

static void skip_spaces(Reader *r) {
    while (is_space(peek(r))) r->at += peek(r).len;
}

/* ---- numbers ---- */

static bool overflow(Reader *r, uint32_t from, uint32_t to) {
    return wrong(r, from, say(r, "number overflow: %.*s", (int)(to - from), r->s.ptr + from));
}

/* Digits, of which there is at least one. */
static bool read_number(Reader *r, uint64_t most, uint64_t *value) {
    const uint32_t start = r->at;
    uint64_t n = 0;
    bool fits = true;
    for (Letter l = peek(r); is_digit(l); r->at += l.len, l = peek(r)) {
        if (l.scalar > '9' || l.several) fits = false;
        else if (n > (most - (l.scalar - '0')) / 10) fits = false;
        else n = n * 10 + (l.scalar - '0');
    }
    *value = n;
    return fits || overflow(r, start, r->at);
}

/* ---- names and references ---- */

/* The name of a group or the like. `what` is what it is a name of. */
static bool read_name(Reader *r, const char *what, char close, StrView *name) {
    const uint32_t start = r->at;
    const Letter first = peek(r);
    if (!first.len || (close && next_is(r, close))) return wrong(r, start, say(r, "expected %s", what));
    if (is_digit(first)) return wrong(r, start, say(r, "%s must not start with number", what));
    if (!is_name_start(first)) return wrong(r, start, say(r, "%s must only contain alphanumeric characters", what));
    for (Letter l = first; is_name_start(l) || is_digit(l); l = peek(r)) r->at += l.len;
    *name = text_of(r, start, r->at);
    return true;
}

static bool close_with(Reader *r, char close) {
    const char text[2] = {close, '\0'};
    return eat(r, close) || expected(r, text);
}

typedef struct Reference {
    bool by_name;
    int sign;
    uint64_t number;
    StrView name;
    uint32_t at;
    bool has_level;
    uint32_t level_at;
} Reference;

static bool next_is_sign(const Reader *r) { return next_is(r, '+') || next_is(r, '-'); }

/* A number with or without a sign. False without an answer: there is none. */
static bool try_number(Reader *r, Reference *ref) {
    const uint32_t start = r->at;
    ref->at = start;
    ref->sign = next_is(r, '-') ? -1 : next_is(r, '+') ? 1 : 0;
    if (ref->sign) r->at++;
    if (is_digit(peek(r))) return read_number(r, INT64_MAX, &ref->number);
    r->at = start;
    return false;
}

/* The +1 of \k<name+1>, if it is there. */
static bool try_level(Reader *r, Reference *ref) {
    uint64_t level;
    if (!next_is_sign(r)) return true;
    ref->has_level = true;
    ref->level_at = r->at++;
    if (!is_digit(peek(r))) return wrong(r, r->at, "expected number");
    return read_number(r, INT64_MAX, &level);
}

/* The inside of \k<...> and the like, with what closes it. */
static bool read_reference(Reader *r, char close, bool with_level, Reference *ref) {
    *ref = (Reference){.at = r->at};
    if (!try_number(r, ref)) {
        if (r->over || !read_name(r, "group name", close, &ref->name)) return false;
        ref->by_name = true;
    }
    return (!with_level || try_level(r, ref)) && close_with(r, close);
}

/* It has to name a group that is there. */
static bool use_reference(Reader *r, const Reference *ref) {
    if (!ref->by_name && !ref->sign && !ref->number) return wrong(r, ref->at, "cannot refer to whole pattern here");
    if (ref->has_level) unsupported(r, ref->level_at, "recursion level");
    if (ref->by_name) add_check(r, (Check){.kind = CHECK_NAME, .at = ref->at, .name = ref->name});
    else if (ref->sign) unsupported(r, ref->at, "relative capture reference");
    else add_check(r, (Check){.kind = CHECK_NUMBER, .at = ref->at, .number = ref->number});
    return true;
}

/* ---- escapes ---- */

typedef enum MemberKind {
    MEMBER_SCALAR,                  /* can be the bound of a range */
    MEMBER_NO_BOUND,
    MEMBER_NAMED,                   /* \N{...}: the compiler does not know which scalar it is */
    MEMBER_QUOTE,
    MEMBER_CLASS
} MemberKind;

/* What was read last, inside or outside of [...]. */
typedef struct Member {
    MemberKind kind;
    uint32_t at, scalar;
    StrView text;                   /* a character as it is written; empty: the scalar says it */
    Before before;                  /* of a quantifier */
} Member;

static bool check_scalar(Reader *r, uint32_t at, uint64_t value) {
    if (value < 0x110000 && (value < 0xD800 || value > 0xDFFF)) return true;
    return wrong(r, at, say(r, "Invalid scalar value U+%llX", (unsigned long long)value));
}

/* All of from..to in this base. */
static bool scalar_in(Reader *r, uint32_t from, uint32_t to, uint32_t base, uint32_t *out) {
    const char *what = base == 8 ? "octal" : "hexadecimal";
    if (from == to) return wrong(r, from, say(r, "expected %s number", what));
    uint64_t value = 0;
    bool fits = true;
    for (uint32_t i = from; i < to;) {
        const Letter l = letter_at(r, i);
        const uint32_t digit = hex_digit(l);
        if (digit > 16 || (digit < 16 && digit >= base))
            return wrong(r, from, say(r, "expected %s number in '%.*s'", what, (int)(to - from), r->s.ptr + from));
        if (digit == 16) fits = false;
        else if (fits) value = value * base + digit;
        if (value > UINT32_MAX) fits = false;
        i += l.len;
    }
    if (!fits) return overflow(r, from, to);
    *out = (uint32_t)value;
    return check_scalar(r, from, value);
}

/* Up to the closing brace, which is behind r->at. */
static bool find_brace(Reader *r, uint32_t *end) {
    uint32_t i = r->at;
    for (Letter l = letter_at(r, i); l.len; i += l.len, l = letter_at(r, i)) {
        if (l.scalar != '}' || l.several) continue;
        *end = i;
        return true;
    }
    r->at = r->s.len;
    return expected(r, "}");
}

static bool scalar_in_braces(Reader *r, uint32_t base, uint32_t *out) {
    uint32_t end;
    const uint32_t start = r->at;
    if (!find_brace(r, &end) || !scalar_in(r, start, end, base, out)) return false;
    r->at = end + 1;
    return true;
}

/* \u{61 301}: one or several. */
static bool scalars_in_braces(Reader *r, bool in_class, uint32_t backslash, Member *m) {
    uint32_t end, count = 0;
    if (!find_brace(r, &end)) return false;
    while (true) {
        while (r->at < end && is_space(peek(r))) r->at += peek(r).len;
        const uint32_t start = r->at;
        if (start == end && count) break;
        if (start == end) return wrong(r, end + 1, "expected hexadecimal number");
        while (r->at < end && !is_space(peek(r))) r->at += peek(r).len;
        if (!scalar_in(r, start, r->at, 16, &m->scalar)) return false;
        count++;
    }
    r->at = end + 1;
    if (count == 1) return true;
    m->kind = MEMBER_NO_BOUND;
    if (in_class) unsupported(r, backslash, "scalar sequence in custom character class");
    return true;
}

/* \u0041 and \U00000041. */
static bool scalar_of_digits(Reader *r, uint32_t digits, uint32_t *out) {
    const uint32_t start = r->at;
    for (uint32_t i = 0; i < digits; i++) {
        const Letter l = peek(r);
        if (!l.len)
            return wrong(r, start, say(r, "expected %u digits in '%.*s'", digits, (int)(r->at - start), r->s.ptr + start));
        r->at += l.len;
    }
    return scalar_in(r, start, r->at, 16, out);
}

/* At most this many digits, as many as there are. */
static bool scalar_of_some_digits(Reader *r, uint32_t most, uint32_t base, uint32_t *out) {
    const uint32_t start = r->at;
    for (uint32_t i = 0; i < most; i++) {
        const uint32_t digit = hex_digit(peek(r));
        if (digit > 16 || (digit < 16 && digit >= base)) break;
        r->at += peek(r).len;
    }
    *out = 0;
    return r->at == start || scalar_in(r, start, r->at, base, out);
}

/* The name of a property up to where it ends. */
static StrView read_property_part(Reader *r) {
    const uint32_t start = r->at;
    for (Letter l = peek(r); l.len; r->at += l.len, l = peek(r))
        if (!l.several && l.scalar < 0x80 && strchr("=:}]\\[", (int)l.scalar)) break;
    return text_of(r, start, r->at);
}

typedef struct Property {
    uint32_t at, value_at;
    StrView key, value;             /* no value: the whole is in `key` */
    bool has_value;
} Property;

static Property read_property(Reader *r) {
    Property p = {.at = r->at};
    p.key = read_property_part(r);
    if (eat(r, '=')) {
        p.has_value = true;
        p.value_at = r->at;
        p.value = read_property_part(r);
    }
    return p;
}

/* `atom` is where the whole atom begins. */
static bool use_property(Reader *r, const Property *p, uint32_t atom) {
    if (!p->key.len) return wrong(r, p->at, "expected property name");
    if (p->has_value && !p->value.len) return wrong(r, p->value_at, "expected property name");
    const RegexProperty found = regex_find_property(p->key, p->has_value ? &p->value : NULL);
    const StrView whole = p->has_value ? sv_make(p->key.ptr, (uint32_t)(p->value.ptr + p->value.len - p->key.ptr)) : p->key;
    const int n = (int)p->value.len;
    const char *v = p->value.ptr;
    switch (found.kind) {
        case REGEX_PROPERTY_FINE: return true;
        case REGEX_PROPERTY_UNSUPPORTED: unsupported(r, atom, found.name); return true;
        case REGEX_PROPERTY_DEPRECATED:
            check_says(r, atom, say(r, "'%s' is a deprecated Unicode property, and is not supported", found.name));
            return true;
        case REGEX_PROPERTY_BAD_VALUE: return wrong(r, p->value_at, say(r, "%s '%.*s'", found.name, n, v));
        case REGEX_PROPERTY_BAD_AGE:
            return wrong(r, p->value_at,
                         say(r, "invalid age format for '%.*s' - use '3.0' or 'V3_0' formats", n, v));
        case REGEX_PROPERTY_NONE: break;
    }
    return wrong(r, p->at, say(r, "unknown character property '%.*s'", (int)whole.len, whole.ptr));
}

/* \cA, \C-a and \M-a, behind the letters that say so. The key can be another of them. */
static bool read_control(Reader *r, uint32_t atom) {
    if (next_is(r, '\\')) {
        const uint32_t start = r->at++;
        const bool more = eat(r, 'c') || eat_text(r, "C-") || eat_text(r, "M-");
        if (more) return read_control(r, atom);
        r->at = start;
    }
    const Letter l = peek(r);
    if (!l.len) return wrong(r, r->at, "unexpected end of input");
    r->at += l.len;
    if (l.scalar >= 0x80 || l.several)
        return wrong(r, r->at, say(r, "expected ASCII for '%.*s'", (int)l.len, r->s.ptr + r->at - l.len));
    unsupported(r, atom, "control sequence");
    return true;
}

static uint32_t escaped_scalar(uint32_t c) {
    switch (c) {
        case 'a': return 0x07;
        case 'b': return 0x08;      /* in a class; outside it is a place */
        case 'e': return 0x1B;
        case 'f': return 0x0C;
        case 'n': return '\n';
        case 'r': return '\r';
        case 't': return '\t';
        default: return c;
    }
}

static bool invalid_escape(Reader *r, uint32_t backslash) {
    const Letter l = letter_at(r, backslash + 1);
    return wrong(r, backslash + 1, say(r, "invalid escape sequence '\\%.*s'", (int)l.len, r->s.ptr + backslash + 1));
}

/* \g{1}, \g1, \g<name>. */
static bool read_g(Reader *r, uint32_t backslash) {
    Reference ref = {0};
    if (eat(r, '{')) return read_reference(r, '}', false, &ref) && use_reference(r, &ref);
    const char close = eat(r, '<') ? '>' : eat(r, '\'') ? '\'' : '\0';
    if (close) {
        if (!read_reference(r, close, false, &ref)) return false;
        unsupported(r, backslash, "subpattern");
        return true;
    }
    if (try_number(r, &ref)) return use_reference(r, &ref);
    return !r->over && invalid_escape(r, backslash);
}

/* An escape. r->at is on the backslash, and \Q is not among them. */
static bool read_escape(Reader *r, bool in_class, Member *m) {
    const uint32_t backslash = r->at++;
    const Letter l = peek(r);
    *m = (Member){.kind = MEMBER_NO_BOUND, .at = backslash, .before = BEFORE_ATOM};
    if (!l.len) return wrong(r, r->at, "expected escape sequence");
    if (l.several || l.scalar >= 0x80) {
        r->at += l.len;
        if (is_digit(l) && !in_class) return overflow(r, backslash + 1, r->at);
        if (!is_space(l)) return invalid_escape(r, backslash);
        m->kind = l.several ? MEMBER_NO_BOUND : MEMBER_SCALAR;
        m->scalar = l.scalar;
        return true;
    }
    const char c = (char)l.scalar;
    r->at++;
    if (!isalnum((unsigned char)c)) {
        m->kind = MEMBER_SCALAR;
        m->scalar = l.scalar;
        return true;
    }
    if (isdigit((unsigned char)c)) {
        if (c == '0') {
            m->kind = MEMBER_SCALAR;
            return scalar_of_some_digits(r, 3, 8, &m->scalar);
        }
        if (in_class) return invalid_escape(r, backslash);
        Reference ref = {.at = --r->at};
        return read_number(r, INT64_MAX, &ref.number) && use_reference(r, &ref);
    }
    switch (c) {
        case 'a': case 'e': case 'f': case 'n': case 'r': case 't':
            m->kind = MEMBER_SCALAR;
            m->scalar = escaped_scalar(l.scalar);
            return true;
        case 'd': case 'D': case 'h': case 'H': case 's': case 'S': case 'v': case 'V': case 'w': case 'W': return true;
        case 'b':
            m->before = BEFORE_PLACE;
            m->kind = MEMBER_SCALAR;
            m->scalar = escaped_scalar(l.scalar);
            return true;
        case 'x':
            m->kind = MEMBER_SCALAR;
            if (eat(r, '{')) return scalar_in_braces(r, 16, &m->scalar);
            return scalar_of_some_digits(r, 2, 16, &m->scalar);
        case 'u':
            m->kind = MEMBER_SCALAR;
            if (eat(r, '{')) return scalars_in_braces(r, in_class, backslash, m);
            return scalar_of_digits(r, 4, &m->scalar);
        case 'U': m->kind = MEMBER_SCALAR; return scalar_of_digits(r, 8, &m->scalar);
        case 'o':
            m->kind = MEMBER_SCALAR;
            if (eat(r, '{')) return scalar_in_braces(r, 8, &m->scalar);
            return invalid_escape(r, backslash);
        case 'N':
            if (eat(r, '{')) {
                m->kind = eat_text(r, "U+") ? MEMBER_SCALAR : MEMBER_NAMED;
                if (m->kind == MEMBER_SCALAR) return scalar_in_braces(r, 16, &m->scalar);
                uint32_t end;
                if (!find_brace(r, &end)) return false;
                r->at = end + 1;
                return true;
            }
            break;
        case 'p': case 'P': {
            if (!eat(r, '{')) return invalid_escape(r, backslash);
            const Property p = read_property(r);
            return use_property(r, &p, backslash) && close_with(r, '}');
        }
        case 'c': return read_control(r, backslash);
        case 'C': case 'M':
            if (eat(r, '-')) return read_control(r, backslash);
            break;
        default: break;
    }
    if (in_class) return invalid_escape(r, backslash);
    switch (c) {
        case 'A': case 'B': case 'G': case 'y': case 'Y': case 'z': case 'Z': m->before = BEFORE_PLACE; return true;
        case 'R': case 'X': return true;
        case 'C': case 'K': case 'N': case 'O': unsupported(r, backslash, say(r, "'\\%c'", c)); return true;
        case 'g': return read_g(r, backslash);
        case 'k': {
            Reference ref = {.by_name = true, .at = r->at + 1};
            const char close = eat(r, '<') ? '>' : eat(r, '\'') ? '\'' : '\0';
            if (close) return read_reference(r, close, true, &ref) && use_reference(r, &ref);
            if (!eat(r, '{')) return invalid_escape(r, backslash);
            return read_name(r, "group name", '}', &ref.name) && close_with(r, '}') && use_reference(r, &ref);
        }
        default: return invalid_escape(r, backslash);
    }
}

/* \Q...\E, whose end can be that of the pattern. */
static bool read_quote(Reader *r, bool in_class) {
    const uint32_t start = r->at += 2;
    bool lines = false, closed = false;
    while (!at_end(r) && !(closed = eat_text(r, "\\E"))) {
        lines |= next_is(r, '\n');
        r->at += peek(r).len;
    }
    if (r->many_lines && lines)
        return wrong(r, start, "quoted sequence may not span multiple lines in multi-line literal");
    if (in_class && r->at == start + (closed ? 2u : 0u)) return wrong(r, start, "expected non-empty contents");
    return true;
}

/* ---- classes ---- */

/* A class that is open. */
typedef struct Class {
    uint32_t at;
    bool has_member;                /* since [ or the last && */
    bool subtracted;                /* [a-[...]], which is an error once it is read */
} Class;

static StrView written(Reader *r, const Member *m) {
    if (m->text.len) return m->text;
    char *to = (char *)arena_alloc(r->arena, 4, 1);
    return sv_make(to, text_put_scalar(to, m->scalar));
}

static void no_bound(Reader *r, const Member *m) { check_says(r, m->at, "invalid bound for character class range"); }

static bool can_be_bound(const Member *m) {
    /* A character is compared as it is after composition, and has to be one scalar then. */
    return m->kind == MEMBER_NAMED || (m->kind == MEMBER_SCALAR && !(regex_letter_kind(m->scalar) & REGEX_COMPOSES));
}

static void use_range(Reader *r, const Member *low, uint32_t dash, const Member *high) {
    if (!can_be_bound(low)) no_bound(r, low);
    else if (!can_be_bound(high)) no_bound(r, high);
    else if (low->kind == MEMBER_NAMED) unsupported(r, low->at, "character class range operand");
    else if (high->kind == MEMBER_NAMED) unsupported(r, high->at, "character class range operand");
    else if (low->scalar > high->scalar && !r->settled) {
        const StrView a = written(r, low), b = written(r, high);
        check_says(r, dash, say(r, "character '%.*s' must compare less than or equal to '%.*s'", (int)a.len, a.ptr,
                                (int)b.len, b.ptr));
    }
}

/* [:name:], r->at is on the bracket. False without an answer: it is something else. */
static bool try_posix(Reader *r) {
    const uint32_t start = r->at;
    if (!eat_text(r, "[:")) return false;
    (void)eat(r, '^');
    const Property p = read_property(r);
    if (!eat_text(r, ":]")) {
        r->at = start;
        return false;
    }
    return use_property(r, &p, start);
}

static bool next_is_operator(const Reader *r) {
    Reader look = *r;
    return eat_text(&look, "&&") || eat_text(&look, "--") || eat_text(&look, "~~");
}

static void skip_in_class(Reader *r) {
    while (r->spaced && !at_end(r)) {
        if (is_space(peek(r))) r->at += peek(r).len;
        else if (next_is(r, '#')) while (!at_end(r) && r->s.ptr[r->at] != '\n') r->at += peek(r).len;
        else break;
    }
}

/* One member that is no class in brackets. */
static bool read_member(Reader *r, Member *m) {
    const Letter l = peek(r);
    *m = (Member){.kind = MEMBER_SCALAR, .at = r->at, .scalar = l.scalar, .text = text_of(r, r->at, r->at + l.len)};
    if (next_is(r, '[')) {
        m->kind = MEMBER_NO_BOUND;
        return try_posix(r);
    }
    if (next_is(r, '\\')) {
        if (r->at + 1 < r->s.len && r->s.ptr[r->at + 1] == 'Q' && !letter_at(r, r->at + 1).several) {
            m->kind = MEMBER_QUOTE;
            return read_quote(r, true);
        }
        return read_escape(r, true, m);
    }
    if (is_confusable(r)) return false;
    r->at += l.len;
    if (l.several) m->kind = MEMBER_NO_BOUND;
    return true;
}

typedef struct Classes {
    Class *open;
    uint32_t count, room;
} Classes;

/* r->at is on the bracket. */
static void open_class(Reader *r, Classes *all, bool subtracted) {
    if (all->count == all->room) {
        const uint32_t room = all->room ? all->room * 2 : 8;
        Class *more = ARENA_ALLOC_N(r->arena, Class, room);
        if (all->count) memcpy(more, all->open, all->count * sizeof *more);
        all->open = more;
        all->room = room;
    }
    all->open[all->count++] = (Class){.at = r->at++, .subtracted = subtracted};
    (void)eat(r, '^');
}

static bool no_members(Reader *r, const Class *c) { return wrong(r, c->at, "expected custom character class members"); }

static bool subtraction(Reader *r, uint32_t at) {
    return wrong(r, at, "subtraction with '-' is unsupported; use '--' instead");
}

/* Behind a member: a range, if it is one. */
static bool try_range(Reader *r, Classes *all, const Member *low) {
    static const char quoted[] = "range with quoted sequence is not currently supported";
    skip_in_class(r);
    if (!next_is(r, '-') || next_is_operator(r)) return true;
    const uint32_t dash = r->at++;
    skip_in_class(r);
    /* [a-] and [a-&&b]: the dash is a member. */
    if (at_end(r) || next_is(r, ']') || next_is_operator(r)) {
        r->at = dash;
        return true;
    }
    if (low->kind == MEMBER_QUOTE) return wrong(r, low->at, quoted);
    if (low->kind == MEMBER_CLASS) return wrong(r, low->at, "invalid bound for character class range");
    Member high;
    const bool read = read_member(r, &high);
    if (r->over) return false;
    if (!read) {
        open_class(r, all, true);
        return true;
    }
    if (high.kind == MEMBER_QUOTE) return wrong(r, high.at, quoted);
    use_range(r, low, dash, &high);
    /* [a-c-[b]] */
    skip_in_class(r);
    const uint32_t second = r->at;
    if (!next_is(r, '-') || next_is_operator(r)) return true;
    r->at++;
    skip_in_class(r);
    if (next_is(r, '[') && !try_posix(r)) return !r->over && subtraction(r, second);
    r->at = second;
    return true;
}

/* [...] with the classes in it, r->at is on the first bracket. */
static bool read_class(Reader *r) {
    Classes all = {0};
    open_class(r, &all, false);
    while (all.count) {
        Class *c = &all.open[all.count - 1];
        skip_in_class(r);
        Member m = {.kind = MEMBER_CLASS, .at = c->at};
        if (at_end(r) || next_is(r, ']')) {
            if (!c->has_member) return no_members(r, c);
            if (!close_with(r, ']')) return false;
            if (c->subtracted) return subtraction(r, c->at);
            if (!--all.count) return true;
        } else if (next_is_operator(r)) {
            if (!c->has_member) return no_members(r, c);
            c->has_member = false;
            r->at += 2;
            continue;
        } else if (!read_member(r, &m)) {
            if (r->over) return false;
            open_class(r, &all, false);
            continue;
        }
        all.open[all.count - 1].has_member = true;
        if (!try_range(r, &all, &m)) return false;
    }
    return true;
}

/* ---- quantifiers ---- */

typedef struct Quantifier {
    uint32_t at, end;               /* with ? or + behind it */
    uint64_t low, high;
    bool has_high;
} Quantifier;

/* {1}, {1,}, {,2} and {1,2}. False without an answer: a brace that is a character. */
static bool try_braces(Reader *r, Quantifier *q) {
    const uint32_t start = r->at++;
    uint32_t low_at = 0, low_end = 0, high_at = 0, high_end = 0;
    bool comma = false;
    skip_spaces(r);
    for (low_at = r->at; is_digit(peek(r)); r->at += peek(r).len) {}
    low_end = r->at;
    skip_spaces(r);
    if (eat(r, ',')) {
        comma = true;
        skip_spaces(r);
        for (high_at = r->at; is_digit(peek(r)); r->at += peek(r).len) {}
        high_end = r->at;
        skip_spaces(r);
    }
    if (!eat(r, '}') || (low_at == low_end && high_at == high_end)) {
        r->at = start;
        return false;
    }
    const uint32_t end = r->at;
    q->low = 0;
    if (low_at != low_end) {
        r->at = low_at;
        if (!read_number(r, MOST_TIMES, &q->low)) return false;
    }
    q->has_high = !comma || high_at != high_end;
    q->high = q->low;
    if (high_at != high_end) {
        r->at = high_at;
        if (!read_number(r, MOST_TIMES, &q->high)) return false;
    }
    r->at = end;
    return true;
}

/* False without an answer: nothing is said about how often. */
static bool try_quantifier(Reader *r, Quantifier *q) {
    const uint32_t start = r->at;
    if (r->spaced) skip_spaces(r);
    *q = (Quantifier){.at = r->at};
    if (eat(r, '*')) q->low = 0;
    else if (eat(r, '+')) q->low = 1;
    else if (eat(r, '?')) q->has_high = q->high = 1;
    else if (!next_is(r, '{') || !try_braces(r, q)) {
        if (!r->over) r->at = start;
        return false;
    }
    if (r->spaced) skip_spaces(r);
    if (!eat(r, '?')) (void)eat(r, '+');
    q->end = r->at;
    return true;
}

/* What is said about how often the group or character from `at` on comes, with the captures since `first`. */
static bool read_quantifier(Reader *r, uint32_t at, Before before, uint32_t first) {
    Quantifier q;
    if (!try_quantifier(r, &q)) return !r->over;
    if (before == BEFORE_PLACE) check_says(r, at, "expression is not quantifiable");
    else if (q.has_high && q.low > q.high && !r->settled)
        check_says(r, at, say(r, "range lower bound '%u' must be less than or equal to upper bound '%u'",
                               (unsigned)q.low, (unsigned)q.high));
    if (!q.low)
        for (uint32_t i = first; i < r->capture_count; i++) r->captures[i].optional = true;
    return true;
}

/* ---- groups ---- */

static bool read_choice(Reader *r, uint32_t *branches);

static void add_capture(Reader *r, StrView name, uint32_t at) {
    if (r->capture_count == r->capture_room) {
        const uint32_t room = r->capture_room ? r->capture_room * 2 : 8;
        RegexCapture *more = ARENA_ALLOC_N(r->arena, RegexCapture, room);
        if (r->capture_count) memcpy(more, r->captures, r->capture_count * sizeof *more);
        r->captures = more;
        r->capture_room = room;
    }
    r->captures[r->capture_count++] = (RegexCapture){.name = name, .at = at};
}

typedef struct Options { bool spaced, named_only; } Options;

static Options options(const Reader *r) { return (Options){r->spaced, r->named_only}; }

static void set_options(Reader *r, Options o) {
    r->spaced = o.spaced;
    r->named_only = o.named_only;
}

/* The rest of a group up to its parenthesis. Options that are set in it end with it. */
static bool read_rest(Reader *r, uint32_t *branches) {
    const Options outer = options(r);
    if (!read_choice(r, branches)) return false;
    set_options(r, outer);
    return true;
}

static bool finish_group(Reader *r, uint32_t *branches) { return read_rest(r, branches) && close_with(r, ')'); }

/* `what` cannot be matched: its inside is read all the same. */
static bool finish_unsupported(Reader *r, uint32_t open, const char *what) {
    uint32_t branches;
    unsupported(r, open, what);
    return finish_group(r, &branches);
}

typedef struct OptionList {
    Options set;
    bool any, reset;                /* (?^...) */
    uint32_t start;
    uint32_t unspaced;              /* the place of the x that is taken away, plus 1 */
} OptionList;

static bool read_segment_mode(Reader *r, uint32_t at, bool removing) {
    r->at++;
    if (!eat(r, '{')) return expected(r, "{");
    const Letter mode = peek(r);
    if (eat(r, '}') || !mode.len) return expected(r, "text segment mode");
    if (mode.several || (mode.scalar != 'g' && mode.scalar != 'w'))
        return wrong(r, r->at, say(r, "unknown text segment mode '%.*s'; expected 'w' or 'g'", (int)mode.len,
                                   r->s.ptr + r->at));
    r->at++;
    if (!close_with(r, '}')) return false;
    if (removing) return wrong(r, at, "text segment mode cannot be unset, only changed");
    unsupported(r, at, "text segment mode");
    return true;
}

/* A letter for an option. False without an answer: there is none. */
static bool try_option(Reader *r, bool removing, OptionList *list) {
    const Letter l = peek(r);
    const uint32_t at = r->at;
    if (!l.len || l.several || l.scalar >= 0x80) return false;
    const char c = (char)l.scalar;
    if (c == 'y') return read_segment_mode(r, at, removing);
    if (!c || !strchr("ismUDPSWnxJwXub", c)) return false;
    const char *what = c == 'J' ? "duplicate group naming" : c == 'w' ? "unicode word boundary mode"
                     : c == 'X' ? "grapheme semantic mode" : c == 'u' ? "unicode scalar semantic mode"
                     : c == 'b' ? "byte semantic mode" : NULL;
    if (removing && strchr("Xub", c)) return wrong(r, at, "semantic level cannot be unset, only changed");
    r->at++;
    if (c == 'n') list->set.named_only = !removing;
    if (c == 'x') {
        list->set.spaced = !removing;
        if (removing && !list->unspaced) list->unspaced = at + 1;
    }
    if (what) unsupported(r, at, what);
    return true;
}

/* The options behind (?, if some are there. */
static bool read_options(Reader *r, OptionList *list) {
    bool removing = false;
    *list = (OptionList){.set = options(r), .start = r->at};
    list->reset = eat(r, '^');
    if (list->reset) list->set = (Options){0};
    while (!r->over) {
        if (!removing && next_is(r, '-')) {
            if (list->reset) return wrong(r, list->start, "cannot remove matching options with '^' specifier");
            removing = true;
            r->at++;
        } else if (!try_option(r, removing, list)) {
            break;
        }
    }
    list->any = r->at != list->start || next_is(r, ')');
    return !r->over;
}

/* (?i-x:...). Its options hold for it alone. */
static bool read_group_with_options(Reader *r, uint32_t open, const OptionList *list) {
    const Options outer = options(r);
    const uint32_t inside = r->at;
    uint32_t branches;
    set_options(r, list->set);
    const bool fine = finish_group(r, &branches);
    set_options(r, outer);
    if (fine && r->many_lines && outer.spaced && !list->set.spaced && memchr(r->s.ptr + inside, '\n', r->at - inside))
        return wrong(r, open, "group that unsets extended syntax may not span multiple lines in multi-line literal");
    return fine;
}

/* (?i), which holds up to the end of the group around it. */
static bool use_options(Reader *r, const OptionList *list) {
    /* (?^x) too, which its own text recommends (measured). */
    if (r->many_lines && list->reset)
        return wrong(r, list->start, "extended syntax may not be disabled in multi-line mode; use '(?^x)' instead");
    if (r->many_lines && list->unspaced)
        return wrong(r, list->unspaced - 1, "extended syntax may not be disabled in multi-line mode");
    set_options(r, list->set);
    return true;
}

static bool unknown_group(Reader *r, uint32_t open) {
    const Letter l = letter_at(r, open + 2);
    return wrong(r, open + 2, say(r, "unknown group kind '(?%.*s'", (int)l.len, r->s.ptr + open + 2));
}

/* (?<name>...) and (?<name-other>...), behind the first < or '. */
static bool read_named_group(Reader *r, uint32_t open, char close) {
    StrView name = {0}, other;
    bool balanced = eat(r, '-');
    uint32_t branches;
    if (!balanced) {
        if (!read_name(r, "group name", close, &name)) return false;
        balanced = eat(r, '-');
    }
    if (balanced && !read_name(r, "group name", close, &other)) return false;
    if (!close_with(r, close)) return false;
    add_capture(r, name, open);
    if (balanced) return finish_unsupported(r, open, "balanced capture");
    return finish_group(r, &branches);
}

/* ---- groups of other languages, which are read and not supported ---- */

/* The tag of a callout, if there is one. */
static bool read_tag(Reader *r) {
    StrView name;
    return !eat(r, '[') || (read_name(r, "callout tag", ']', &name) && close_with(r, ']'));
}

/* (?C...), behind the C. */
static bool read_numbered_callout(Reader *r, uint32_t open) {
    static const char quotes[] = "`'\"^%#${";
    const uint32_t start = r->at;
    const Letter l = peek(r);
    uint64_t number;
    if (is_digit(l)) {
        if (!read_number(r, INT64_MAX, &number)) return false;
    } else if (l.len && !l.several && l.scalar && l.scalar < 0x80 && strchr(quotes, (int)l.scalar)) {
        const char close = l.scalar == '{' ? '}' : (char)l.scalar;
        const uint32_t inside = ++r->at;
        while (!at_end(r) && !next_is(r, close)) r->at += peek(r).len;
        if (r->at == inside && !at_end(r)) return wrong(r, inside, "expected non-empty contents");
        if (!close_with(r, close)) return false;
    } else if (l.len && !next_is(r, ')')) {
        while (!at_end(r) && !next_is(r, ')')) r->at += peek(r).len;
        const uint32_t end = at_end(r) ? r->at : r->at + 1;
        return wrong(r, start, say(r, "unknown callout kind '(?C%.*s'", (int)(end - start), r->s.ptr + start));
    }
    if (!close_with(r, ')')) return false;
    unsupported(r, open, "callout");
    return true;
}

/* (?{...}) with as many braces as there are, r->at is on the first one. */
static bool read_code_callout(Reader *r, uint32_t open) {
    uint32_t braces = 0;
    while (eat(r, '{')) braces++;
    if (next_is(r, '}')) return wrong(r, r->at, "expected non-empty contents");
    for (uint32_t closed = 0; closed < braces;) {
        if (at_end(r)) return expected(r, "}");
        closed = next_is(r, '}') ? closed + 1 : 0;
        r->at += peek(r).len;
    }
    if (!read_tag(r)) return false;
    if (!eat(r, 'X') && !eat(r, '<')) (void)eat(r, '>');
    if (!close_with(r, ')')) return false;
    unsupported(r, open, "callout");
    return true;
}

static bool read_group(Reader *r, Before *before);

/* Whether what stands at `at` is a group that can be a condition: some things only look like one. */
static bool is_condition_group(const Reader *r, uint32_t at) {
    Reader look = *r;
    look.at = at + 1;
    if (eat(&look, '*')) {
        const uint32_t name = look.at;
        while (is_name_start(peek(&look))) look.at += peek(&look).len;
        return look.at != name && next_is(&look, ':');
    }
    if (!eat(&look, '?')) return true;
    if (next_is(&look, 'R') || next_is(&look, '&') || next_is(&look, 'C') || next_is(&look, '{')) return false;
    if (eat_text(&look, "P=") || eat_text(&look, "P>")) return false;
    if (next_is_sign(&look)) look.at++;
    return !is_digit(peek(&look));
}

/* VERSION>=1.0, behind the word. */
static bool read_version(Reader *r) {
    uint64_t number;
    (void)eat(r, '>');
    if (!close_with(r, '=')) return false;
    for (uint32_t part = 0; part < 2; part++) {
        if (part && !close_with(r, '.')) return false;
        if (!is_digit(peek(r))) return wrong(r, r->at, "expected number");
        if (!read_number(r, INT64_MAX, &number)) return false;
    }
    return true;
}

/* What (?(...) asks, r->at is on the inner parenthesis. */
static bool read_condition(Reader *r, uint32_t open) {
    const uint32_t start = r->at++;
    Reference ref = {0};
    uint64_t number;
    StrView name;
    if (try_number(r, &ref)) {
        if (!ref.sign && !ref.number) return wrong(r, ref.at, "cannot refer to whole pattern here");
        if (!try_level(r, &ref)) return false;
    } else if (r->over) {
        return false;
    } else if (next_is(r, '<') || next_is(r, '\'')) {
        if (!read_reference(r, r->s.ptr[r->at++] == '<' ? '>' : '\'', false, &ref)) return false;
    } else if (eat(r, 'R')) {
        if (eat(r, '&')) {
            if (!read_name(r, "group name", ')', &name)) return false;
        } else if (is_digit(peek(r)) && !read_number(r, INT64_MAX, &number)) {
            return false;
        }
    } else if (eat_text(r, "VERSION")) {
        if (!read_version(r)) return false;
    } else if (!eat_text(r, "DEFINE")) {
        Before before = BEFORE_ATOM;
        r->at = start;
        if (!is_condition_group(r, start)) return unknown_group(r, open);
        if (r->at + 2 < r->s.len && r->s.ptr[start + 1] == '?' && strchr("(~#", r->s.ptr[start + 2]))
            return unknown_group(r, start);
        if (!read_group(r, &before)) return false;
        /* (?i) is no group. */
        return before != BEFORE_NOTHING || unknown_group(r, open);
    }
    return close_with(r, ')');
}

/* (?(...)yes|no), r->at is on the inner parenthesis. */
static bool read_conditional(Reader *r, uint32_t open) {
    uint32_t branches;
    unsupported(r, open, "conditional");
    if (!read_condition(r, open)) return false;
    const uint32_t start = r->at;
    if (!read_rest(r, &branches)) return false;
    if (branches > 2) return wrong(r, start, say(r, "expected 2 branches in conditional, have %u", branches));
    return close_with(r, ')');
}

/* (?~...), behind the ~. */
static bool read_absent(Reader *r, uint32_t open) {
    uint32_t branches;
    unsupported(r, open, "absent function");
    const bool parts = eat(r, '|');
    const uint32_t start = r->at, outside = r->capture_count;
    if (!read_rest(r, &branches)) return false;
    r->capture_count = outside;     /* nobody asks for the names in it */
    if (parts && branches > 2)
        return wrong(r, start, say(r, "expected 2 expressions in absent expression, have %u", branches));
    return close_with(r, ')');
}

/* (*UTF) and the like, at the parenthesis. They hold for the whole pattern. False without an answer: something else. */
static bool try_whole_option(Reader *r, Check *found) {
    static const char global[] = "global matching option is not currently supported",
                      lines[] = "newline matching mode is not currently supported",
                      sequences[] = "newline sequence matching mode is not currently supported";
    static const struct { const char *name, *says; bool has_number; } all[] = {
        {"LIMIT_DEPTH", global, true}, {"LIMIT_HEAP", global, true}, {"LIMIT_MATCH", global, true},
        {"NOTEMPTY_ATSTART", global, false}, {"NOTEMPTY", global, false}, {"NO_AUTO_POSSESS", global, false},
        {"NO_DOTSTAR_ANCHOR", global, false}, {"NO_JIT", global, false}, {"NO_START_OPT", global, false},
        {"UTF", global, false}, {"UCP", global, false}, {"CRLF", lines, false}, {"CR", lines, false},
        {"ANYCRLF", lines, false}, {"ANY", lines, false}, {"LF", lines, false}, {"NUL", lines, false},
        {"BSR_ANYCRLF", sequences, false}, {"BSR_UNICODE", sequences, false}};
    const uint32_t open = r->at;
    if (!eat_text(r, "(*")) return false;
    for (size_t i = 0; i < sizeof all / sizeof *all; i++) {
        uint64_t number;
        if (!eat_text(r, all[i].name)) continue;
        if (all[i].has_number) {
            if (!close_with(r, '=')) return false;
            if (!is_digit(peek(r))) return wrong(r, r->at, "expected number");
            if (!read_number(r, INT64_MAX, &number)) return false;
        }
        if (!close_with(r, ')')) return false;
        *found = (Check){.kind = CHECK_SAYS, .at = open, .message = all[i].says};
        return true;
    }
    r->at = open;
    return false;
}

/* (*FAIL), (*MARK:name) and (*:name), behind the star. False without an answer: something else. */
static bool try_directive(Reader *r, uint32_t open) {
    static const char *const all[] = {"ACCEPT", "FAIL", "F", "MARK", "COMMIT", "PRUNE", "SKIP", "THEN"};
    const uint32_t start = r->at;
    const char *name = next_is(r, ':') ? "MARK" : NULL;
    for (size_t i = 0; !name && i < sizeof all / sizeof *all; i++) if (eat_text(r, all[i])) name = all[i];
    if (!name) return false;
    const bool named = eat(r, ':');
    if (named) {
        const uint32_t inside = r->at;
        while (!at_end(r) && !next_is(r, ')')) r->at += peek(r).len;
        if (r->at == inside) return wrong(r, inside, "expected non-empty contents");
    }
    if (!close_with(r, ')')) return false;
    if (!named && !strcmp(name, "MARK")) return wrong(r, start, "backtracking directive 'MARK' must include name");
    unsupported(r, open, "backtracking directive");
    return true;
}

/* (*name[tag]{one,two}), behind the star. */
static bool read_named_callout(Reader *r, uint32_t open) {
    StrView name;
    if (!read_name(r, "callout name", ')', &name) || !read_tag(r)) return false;
    if (eat(r, '{')) {
        do {
            const uint32_t start = r->at;
            while (!at_end(r) && !next_is(r, ',') && !next_is(r, '}')) r->at += peek(r).len;
            if (r->at == start) return wrong(r, start, "expected argument to callout");
        } while (eat(r, ','));
        if (!close_with(r, '}')) return false;
    }
    if (!close_with(r, ')')) return false;
    unsupported(r, open, "callout");
    return true;
}

/* (*pla:...) and everything else that begins like it, behind the star. */
static bool read_star_group(Reader *r, uint32_t open, Before *before) {
    static const struct { const char *name, *unsupported; bool is_place; } all[] = {
        {"pla:", NULL, true}, {"positive_lookahead:", NULL, true}, {"nla:", NULL, true}, {"negative_lookahead:", NULL, true},
        {"plb:", "lookbehind", true}, {"positive_lookbehind:", "lookbehind", true}, {"nlb:", "lookbehind", true},
        {"negative_lookbehind:", "lookbehind", true}, {"napla:", "non-atomic lookahead", true},
        {"non_atomic_positive_lookahead:", "non-atomic lookahead", true}, {"naplb:", "lookbehind", true},
        {"non_atomic_positive_lookbehind:", "lookbehind", true}, {"sr:", "script run", false},
        {"script_run:", "script run", false}, {"asr:", "script run", false}, {"atomic_script_run:", "script run", false},
        {"atomic:", NULL, false}};
    uint32_t branches;
    for (size_t i = 0; i < sizeof all / sizeof *all; i++) {
        if (!eat_text(r, all[i].name)) continue;
        *before = all[i].is_place ? BEFORE_PLACE : BEFORE_ATOM;
        return all[i].unsupported ? finish_unsupported(r, open, all[i].unsupported) : finish_group(r, &branches);
    }
    Check whole;
    r->at = open;
    if (try_whole_option(r, &whole))
        return wrong(r, open, say(r, "matching option '%.*s' may only appear at the start of the regex",
                                  (int)(r->at - open), r->s.ptr + open));
    r->at = open + 2;
    return !r->over && (try_directive(r, open) || (!r->over && read_named_callout(r, open)));
}

/* (?R), (?1), (?+1), (?&name) and (?P>name), behind the question mark. False without an answer: something else. */
static bool try_subpattern(Reader *r, uint32_t open) {
    const uint32_t start = r->at;
    Reference ref;
    StrView name;
    if (eat(r, '&') || eat_text(r, "P>")) {
        if (!read_name(r, "group name", ')', &name)) return false;
    } else if (!eat(r, 'R') && !try_number(r, &ref)) {
        r->at = start;
        return false;
    }
    if (!close_with(r, ')')) return false;
    unsupported(r, open, "subpattern");
    return true;
}

/* A group, r->at is on its parenthesis. `before` says what a quantifier behind it applies to. */
static bool read_group_here(Reader *r, Before *before) {
    const uint32_t open = r->at++;
    uint32_t branches;
    *before = BEFORE_ATOM;
    if (eat(r, '*')) return read_star_group(r, open, before);
    if (!eat(r, '?')) {
        if (!r->named_only) add_capture(r, (StrView){0}, open);
        return finish_group(r, &branches);
    }
    if (at_end(r)) return wrong(r, r->at, "expected group specifier");
    if (eat(r, ':') || eat(r, '>')) return finish_group(r, &branches);
    if (eat(r, '|')) return finish_unsupported(r, open, "branch reset group");
    if (eat(r, '~')) return read_absent(r, open);
    if (next_is(r, '(')) return read_conditional(r, open);
    if (next_is(r, '{')) return read_code_callout(r, open);
    if (eat(r, 'C')) return read_numbered_callout(r, open);
    if (try_subpattern(r, open)) return true;
    if (r->over) return false;
    if (eat_text(r, "P=")) {
        Reference ref = {.by_name = true, .at = r->at};
        return read_name(r, "group name", ')', &ref.name) && close_with(r, ')') && use_reference(r, &ref);
    }
    *before = BEFORE_PLACE;
    if (eat(r, '=') || eat(r, '!')) return finish_group(r, &branches);
    if (eat(r, '*')) return finish_unsupported(r, open, "non-atomic lookahead");
    if (eat_text(r, "<=") || eat_text(r, "<!") || eat_text(r, "<*")) return finish_unsupported(r, open, "lookbehind");
    *before = BEFORE_ATOM;
    if (eat(r, '<') || eat_text(r, "P<")) return read_named_group(r, open, '>');
    if (eat(r, '\'')) return read_named_group(r, open, '\'');
    OptionList list;
    if (!read_options(r, &list)) return false;
    if (!list.any) return unknown_group(r, open);
    if (eat(r, ':')) return read_group_with_options(r, open, &list);
    if (at_end(r)) return expected(r, ")");
    if (!eat(r, ')')) {
        const Letter l = peek(r);
        return wrong(r, r->at, say(r, "invalid matching option '%.*s'", (int)l.len, r->s.ptr + r->at));
    }
    *before = BEFORE_NOTHING;
    return use_options(r, &list);
}

static bool read_group(Reader *r, Before *before) {
    if (r->depth == MOST_GROUPS) return wrong(r, r->at, "group is too deeply nested");
    r->depth++;
    const bool fine = read_group_here(r, before);
    r->depth--;
    return fine;
}

/* ---- sequences ---- */

/* <{...}>, which is kept for later versions of the language. False: there is none. */
static bool try_interpolation(Reader *r) {
    const uint32_t start = r->at;
    if (r->no_interpolation || !eat_text(r, "<{")) return false;
    while (!eat_text(r, "}>")) {
        if (at_end(r)) {
            r->no_interpolation = true;     /* nor behind here */
            r->at = start;
            return false;
        }
        r->at += peek(r).len;
    }
    unsupported(r, start, "interpolation");
    return true;
}

/* What means nothing: comments, and in extended syntax white space. */
static bool skip_nothing(Reader *r) {
    while (!at_end(r)) {
        if (eat_text(r, "(?#")) {
            while (!at_end(r) && !next_is(r, ')')) r->at += peek(r).len;
            if (!close_with(r, ')')) return false;
        } else if (r->spaced && is_space(peek(r))) {
            r->at += peek(r).len;
        } else if (r->spaced && next_is(r, '#')) {
            while (!at_end(r) && !next_is(r, '\n')) r->at += peek(r).len;
        } else {
            break;
        }
    }
    return true;
}

static bool misplaced_quantifier(Reader *r) {
    Quantifier q;
    if (!try_quantifier(r, &q)) return false;
    return !wrong(r, q.at, say(r, "quantifier '%.*s' must appear after expression", (int)(q.end - q.at), r->s.ptr + q.at));
}

static bool read_atom(Reader *r, Before *before) {
    *before = BEFORE_ATOM;
    if (next_is(r, '(')) return read_group(r, before);
    if (next_is(r, '[')) return try_posix(r) || (!r->over && read_class(r));
    if (next_is(r, '^') || next_is(r, '$')) *before = BEFORE_PLACE;
    if (next_is(r, '\\')) {
        Member m;
        if (r->at + 1 < r->s.len && r->s.ptr[r->at + 1] == 'Q' && !letter_at(r, r->at + 1).several) {
            *before = BEFORE_NOTHING;
            return read_quote(r, false);
        }
        const bool fine = read_escape(r, false, &m);
        *before = m.before;
        return fine;
    }
    if (try_interpolation(r)) {
        *before = BEFORE_NOTHING;
        return true;
    }
    if (is_confusable(r)) return false;
    r->at += peek(r).len;
    return true;
}

/* One branch, up to | or ) or the end. */
static bool read_branch(Reader *r) {
    while (skip_nothing(r)) {
        if (at_end(r) || next_is(r, '|') || next_is(r, ')')) return true;
        if (misplaced_quantifier(r) || r->over) return false;
        const uint32_t start = r->at, first = r->capture_count;
        const bool is_group = next_is(r, '(');
        Before before;
        if (!read_atom(r, &before)) return false;
        /* (?i) and \Q...\E end what is before them, but only the first is something of its own. */
        if (before == BEFORE_NOTHING && is_group) before = BEFORE_PLACE;
        if (before != BEFORE_NOTHING && !read_quantifier(r, start, before, first)) return false;
    }
    return false;
}

static bool read_choice(Reader *r, uint32_t *branches) {
    const uint32_t first = r->capture_count;
    *branches = 0;
    do {
        if (!read_branch(r)) return false;
        ++*branches;
    } while (eat(r, '|'));
    if (*branches > 1)
        for (uint32_t i = first; i < r->capture_count; i++) r->captures[i].optional = true;
    return true;
}

/* ---- the checks at the end ---- */

typedef struct Names {
    uint32_t *slots;                /* captures, plus 1 */
    uint32_t mask;
    bool any_odd;                   /* one that can be written in several ways */
} Names;

/* The slot of the first capture with this name, or an empty one. */
static uint32_t *find_name(const Reader *r, const Names *names, StrView name) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < name.len; i++) h = (h ^ (unsigned char)name.ptr[i]) * 16777619u;
    for (h &= names->mask; names->slots[h]; h = (h + 1) & names->mask)
        if (sv_eq(r->captures[names->slots[h] - 1].name, name)) break;
    return &names->slots[h];
}

/* Two names can be the same and be written differently, with one scalar or with several. */
static bool can_be_written_differently(StrView name) {
    for (uint32_t i = 0, len; i < name.len; i += len) {
        const uint32_t scalar = scalar_at(name, i, &len);
        if (scalar >= 0x80) return true;
    }
    return false;
}

static void check_names(Reader *r, Names *names) {
    uint32_t room = 16;
    while (room < r->capture_count * 2) room *= 2;
    *names = (Names){.slots = ARENA_ALLOC_N(r->arena, uint32_t, room), .mask = room - 1};
    memset(names->slots, 0, room * sizeof *names->slots);
    for (uint32_t i = 0; i < r->capture_count; i++) {
        const RegexCapture *c = &r->captures[i];
        if (!c->name.len) continue;
        uint32_t *slot = find_name(r, names, c->name);
        if (*slot) {
            wrong(r, c->at, say(r, "group named '%.*s' already exists", (int)c->name.len, c->name.ptr));
            return;
        }
        *slot = i + 1;
        if (!can_be_written_differently(c->name)) continue;
        if (names->any_odd) {
            answer(r, REGEX_NOT_KNOWN, c->at, "whether two names of groups that are not in ASCII are the same");
            return;
        }
        names->any_odd = true;
    }
}

static void finish(Reader *r) {
    Names names;
    if (r->whole.message) wrong(r, r->whole.at, r->whole.message);
    if (r->over) return;
    check_names(r, &names);
    for (uint32_t i = 0; !r->over && i < r->check_count; i++) {
        const Check *c = &r->checks[i];
        if (c->kind == CHECK_SAYS) wrong(r, c->at, c->message);
        else if (c->kind == CHECK_NUMBER && c->number > r->capture_count)
            wrong(r, c->at, say(r, "no capture numbered %llu", (unsigned long long)c->number));
        else if (c->kind == CHECK_NAME && !*find_name(r, &names, c->name) && names.any_odd &&
                 can_be_written_differently(c->name))
            answer(r, REGEX_NOT_KNOWN, c->at, "whether two names of groups that are not in ASCII are the same");
        else if (c->kind == CHECK_NAME && !*find_name(r, &names, c->name))
            wrong(r, c->at, say(r, "no capture named '%.*s'", (int)c->name.len, c->name.ptr));
    }
}

/* ---- literals ---- */

static uint32_t hashes(StrView literal) {
    uint32_t n = 0;
    while (n < literal.len && literal.ptr[n] == '#') n++;
    return n;
}

StrView regex_pattern(StrView literal) {
    const uint32_t around = hashes(literal) + 1;
    return literal.len < around * 2 ? sv_make(literal.ptr, 0) : sv_make(literal.ptr + around, literal.len - around * 2);
}

void regex_text(Arena *arena, StrView literal, RegexText *out) {
    Reader r = {.arena = arena, .out = out, .s = regex_pattern(literal)};
    const uint32_t first = (uint32_t)(r.s.ptr - literal.ptr);
    uint32_t branches;
    *out = (RegexText){.answer = REGEX_FINE};
    /* Between hashes a literal can have several lines, and has extended syntax then. */
    if (first > 1) {
        const char *wrong;
        text_regex_length(literal, &r.many_lines, &wrong);
        r.spaced = r.many_lines;
    }
    for (Check found; try_whole_option(&r, &found);) if (!r.whole.message) r.whole = found;
    if (!r.over && read_choice(&r, &branches) && !at_end(&r))
        wrong(&r, r.at, "closing ')' does not balance any groups openings");
    if (!r.over) finish(&r);
    out->at += first;
    out->captures = r.captures;
    out->capture_count = r.capture_count;
}
