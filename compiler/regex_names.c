/*
 * regex_names.c: names of Unicode properties, as the parser for patterns of Swift 6.4.4 knows them.
 *
 * Both tables are measured (tests/one/strings/regex_patterns.txt has the questions and answers), because that parser knows
 * more names than the library can match and fewer than Unicode has. Names are compared without case, spaces, _ and -.
 */
#include "regex_names.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

enum { CATEGORY = 1, SCRIPT = 2, BLOCK = 4, WORD = 8, YES_OR_NO = 16, UNSUPPORTED = 32, DEPRECATED = 64 };
enum { LONGEST = 96 };              /* no name is as long */

typedef struct Name {
    const char *name;
    int is;
    const char *full;               /* of what is not supported */
} Name;

static const Name names[] = {
#include "regex_names_table.inc"
};

typedef struct LetterRange { uint32_t first, last, kind; } LetterRange;

static const LetterRange letters[] = {
#include "regex_letters_table.inc"
};

uint32_t regex_letter_kind(uint32_t scalar) {
    size_t low = 0, high = sizeof letters / sizeof *letters;
    while (low < high) {
        const size_t mid = (low + high) / 2;
        if (scalar > letters[mid].last) low = mid + 1;
        else high = mid;
    }
    return low < sizeof letters / sizeof *letters && scalar >= letters[low].first ? letters[low].kind : 0;
}

static int compare_name(const void *key, const void *entry) {
    return strcmp((const char *)key, ((const Name *)entry)->name);
}

static const Name *find(const char *name) {
    static const Name none = {"", 0, NULL};
    const Name *found = (const Name *)bsearch(name, names, sizeof names / sizeof *names, sizeof *names, compare_name);
    return found ? found : &none;
}

/* The name as it is compared; empty if it cannot be one. */
static void plain(StrView from, char to[LONGEST]) {
    uint32_t n = 0;
    to[0] = '\0';
    for (uint32_t i = 0; i < from.len; i++) {
        const unsigned char c = (unsigned char)from.ptr[i];
        if (c == ' ' || (c >= '\t' && c <= '\r') || c == '_' || c == '-') continue;
        if (c >= 0x80 || !c || n + 1 == LONGEST) {
            to[0] = '\0';
            return;
        }
        to[n++] = (char)tolower(c);
    }
    to[n] = '\0';
}

static bool is_one_of(const char *name, const char *const *list) {
    for (; *list; ++list) if (!strcmp(name, *list)) return true;
    return false;
}

static RegexProperty say(RegexPropertyKind kind, const char *name) { return (RegexProperty){kind, name}; }

/* +7 and 07, not 256. */
static bool is_small_number(StrView s, uint32_t most) {
    uint32_t n = 0, i = s.len > 1 && s.ptr[0] == '+';
    if (!s.len) return false;
    for (; i < s.len; i++) {
        if (s.ptr[i] < '0' || s.ptr[i] > '9') return false;
        n = n * 10 + (uint32_t)(s.ptr[i] - '0');
        if (n > most) return false;
    }
    return true;
}

/* What Int takes: a sign and digits. */
static bool is_whole(StrView s) {
    uint64_t n = 0;
    uint32_t i = s.len && (s.ptr[0] == '+' || s.ptr[0] == '-');
    const uint64_t most = (uint64_t)INT64_MAX + (i && s.ptr[0] == '-');
    if (i == s.len) return false;
    for (; i < s.len; i++) {
        const uint32_t digit = (uint32_t)(unsigned char)s.ptr[i] - '0';
        if (digit > 9 || n > (most - digit) / 10) return false;
        n = n * 10 + digit;
    }
    return true;
}

/* 3.0 and V3_0. */
static bool is_age(StrView s) {
    const bool old = s.len && s.ptr[0] == 'V';
    if (old) s = sv_make(s.ptr + 1, s.len - 1);
    const char *dot = s.len ? (const char *)memchr(s.ptr, old ? '_' : '.', s.len) : NULL;
    if (!dot) return false;
    const uint32_t before = (uint32_t)(dot - s.ptr);
    return is_whole(sv_make(s.ptr, before)) && is_whole(sv_make(dot + 1, s.len - before - 1));
}

/* What Double takes. */
static bool is_number(StrView s) {
    char text[LONGEST], *end;
    if (!s.len || s.len >= sizeof text || isspace((unsigned char)s.ptr[0])) return false;
    memcpy(text, s.ptr, s.len);
    text[s.len] = '\0';
    (void)strtod(text, &end);
    return end == text + s.len;
}

static RegexProperty of_yes_or_no(const Name *n) {
    if (n->is & DEPRECATED) return say(REGEX_PROPERTY_DEPRECATED, n->full);
    if (n->is & UNSUPPORTED) return say(REGEX_PROPERTY_UNSUPPORTED, n->full);
    return say(n->is & YES_OR_NO ? REGEX_PROPERTY_FINE : REGEX_PROPERTY_NONE, NULL);
}

static RegexProperty with_value(const char *key, StrView value) {
    static const char *const categories[] = {"gc", "generalcategory", NULL}, *const blocks[] = {"blk", "block", NULL},
                      *const scripts[] = {"sc", "script", "scx", "scriptextensions", NULL}, *const ages[] = {"age", NULL},
                      *const classes[] = {"ccc", "canonicalcombiningclass", NULL},
                      *const numbers[] = {"nv", "numericvalue", NULL}, *const types[] = {"nt", "numerictype", NULL},
                      *const type_values[] = {"decimal", "digit", "numeric", NULL},
                      *const yes_or_no[] = {"true", "t", "yes", "y", "false", "f", "no", "n", NULL},
                      /* The name of a character or of what it is mapped to can be any text. */
                      *const texts[] = {"na", "name", "slc", "stc", "suc", NULL};
    char v[LONGEST];
    plain(value, v);
    const Name *n = find(v);
    const RegexProperty fine = say(REGEX_PROPERTY_FINE, NULL);
    if (is_one_of(key, categories))
        return n->is & CATEGORY ? fine : say(REGEX_PROPERTY_BAD_VALUE, "unrecognized category");
    if (is_one_of(key, scripts)) return n->is & SCRIPT ? fine : say(REGEX_PROPERTY_BAD_VALUE, "unrecognized script");
    if (is_one_of(key, blocks))
        return n->is & BLOCK ? say(REGEX_PROPERTY_UNSUPPORTED, "Unicode block property")
                             : say(REGEX_PROPERTY_BAD_VALUE, "unrecognized block");
    if (is_one_of(key, ages)) return is_age(value) ? fine : say(REGEX_PROPERTY_BAD_AGE, NULL);
    if (is_one_of(key, classes))
        return is_small_number(value, 254) ? fine : say(REGEX_PROPERTY_BAD_VALUE, "invalid canonical combining class");
    if (is_one_of(key, numbers)) return is_number(value) ? fine : say(REGEX_PROPERTY_BAD_VALUE, "invalid numeric value");
    if (is_one_of(key, types))
        return is_one_of(v, type_values) ? fine : say(REGEX_PROPERTY_BAD_VALUE, "unrecognized numeric type");
    if (is_one_of(key, texts)) return fine;
    return is_one_of(v, yes_or_no) ? of_yes_or_no(find(key)) : say(REGEX_PROPERTY_NONE, NULL);
}

static RegexProperty without_value(const char *name) {
    const Name *n = find(name);
    if (n->is & (WORD | CATEGORY | SCRIPT)) return say(REGEX_PROPERTY_FINE, NULL);
    const RegexProperty found = of_yes_or_no(n);
    if (found.kind != REGEX_PROPERTY_NONE) return found;
    if (!strncmp(name, "in", 2) && find(name + 2)->is & BLOCK)
        return say(REGEX_PROPERTY_UNSUPPORTED, "Unicode block property");
    return found;
}

RegexProperty regex_find_property(StrView key, const StrView *value) {
    /* These come from other languages, and are written in exactly this way. */
    static const char *const pcre[] = {"Xan", "Xps", "Xsp", "Xuc", "Xwd", NULL};
    static const char *const java[] = {
        "javaAlphabetic", "javaDefined", "javaDigit", "javaIdentifierIgnorable", "javaIdeographic", "javaISOControl",
        "javaJavaIdentifierPart", "javaJavaIdentifierStart", "javaLetter", "javaLetterOrDigit", "javaLowerCase",
        "javaMirrored", "javaSpaceChar", "javaTitleCase", "javaUnicodeIdentifierPart", "javaUnicodeIdentifierStart",
        "javaUpperCase", "javaWhitespace", NULL};
    for (size_t i = 0; !value && pcre[i]; i++)
        if (sv_eq_cstr(key, pcre[i])) return say(REGEX_PROPERTY_UNSUPPORTED, "PCRE property");
    for (size_t i = 0; !value && java[i]; i++)
        if (sv_eq_cstr(key, java[i])) return say(REGEX_PROPERTY_UNSUPPORTED, "Java property");
    char name[LONGEST];
    plain(key, name);
    const RegexProperty found = value ? with_value(name, *value) : without_value(name);
    if (found.kind != REGEX_PROPERTY_NONE || strncmp(name, "is", 2)) return found;
    return value ? with_value(name + 2, *value) : without_value(name + 2);
}
