/*
 * test_literals.c: what a literal says and what is wrong with it. The errors, their places and what is one Character are
 * the answers of the stock compiler 6.4.4.
 */
#include "../P01/check.h"
#include "number_literal.h"
#include "parser.h"
#include "text_cluster.h"

static StrView sv(const char *s) { return sv_from_cstr(s); }

/* The first error of a source file as `line:column: words`; NULL: the parser takes it. */
static const struct { const char *source, *error; } sources[] = {
#include "literal_errors.inc"
};

static void check_sources(Arena *arena) {
    for (size_t i = 0; i < sizeof sources / sizeof *sources; i++) {
        ParseResult r;
        parse_source_file(arena, sources[i].source, (uint32_t)strlen(sources[i].source), &r);
        char got[256];
        snprintf(got, sizeof got, "%u:%u: %s", r.first_error.loc.line, r.first_error.loc.col, r.first_error.msg ? r.first_error.msg : "");
        if (!CHECK_STR(r.error_count ? got : NULL, sources[i].error)) fprintf(stderr, "    in   %s\n", sources[i].source);
    }
}

/* ---- One Character ---- */

static const struct { bool one; const char *literal; } characters[] = {
    {false, "\"\\u{915}\\u{94D}\\u{937}\\u{93F}\""},
    {false, "\"\\u{915}\\u{94D}\\u{937}\""},
    {true, "\"\\u{915}\\u{93F}\""},
    {true, "\"\\u{1F1E9}\\u{1F1EA}\""},
    {true, "\"\\u{1F1E9}\\u{1F1EA}\\u{1F1EB}\\u{1F1F7}\""},
    {true, "\"\\u{1F1E9}\\u{1F1EA}\\u{1F1EB}\""},
    {true, "\"\\r\\n\""},
    {false, "\"\\n\\r\""},
    {true, "\"\\u{1112}\\u{1161}\\u{11AB}\""},
    {false, "\"\\u{1161}\\u{1112}\""},
    {true, "\"\\u{AC00}\\u{11A8}\""},
    {true, "\"\\u{1F468}\\u{200D}\\u{1F469}\""},
    {true, "\"\\u{1F468}\\u{200D}\\u{1F469}\\u{200D}\\u{1F466}\""},
    {true, "\"a\\u{200D}b\""},
    {true, "\"\\u{1F44D}\\u{1F3FD}\""},
    {true, "\"a\\u{1F3FD}\""},
    {true, "\"e\\u{301}\\u{302}\\u{303}\""},
    {false, "\"\\u{600}a\""},
    {false, "\"\\u{E33}a\""},
    {true, "\"a\\u{E33}\""},
    {true, "\"\\u{2764}\\u{FE0F}\""},
    {true, "\"\\u{2764}\\u{FE0F}\\u{200D}\\u{1F525}\""},
    {true, "\"1\\u{FE0F}\\u{20E3}\""},
    {true, "\"\\u{200D}a\""},
    {true, "\"\\u{301}\""},
    {true, "\"\\u{1F3F4}\\u{E0067}\\u{E0062}\\u{E007F}\""},
    {false, "\"\\0a\""},
    {true, "\"\\u{E9}\\u{301}\""},
    {false, "\"\\u{110BD}a\""},
    {false, "\"\\u{2764}\\u{1F525}\""},
    {false, "\"\""}, {true, "\"a\""}, {false, "\"ab\""}, {false, "#\"ab\"#"}, {true, "#\"a\"#"}, {true, "\"\\n\""}, {false, "#\"\\n\"#"},
};

static void check_characters(Arena *arena) {
    for (size_t i = 0; i < sizeof characters / sizeof *characters; i++) {
        TextValue v;
        bool scalar, character;
        CHECK(text_value(arena, sv(characters[i].literal), &v));
        if (!CHECK(v.one_character == characters[i].one)) fprintf(stderr, "    %s\n", characters[i].literal);
        text_measure(arena, sv(characters[i].literal), &scalar, &character);
        CHECK(character == characters[i].one && scalar == (v.scalars == 1));
    }
}

/* ---- What a text says ---- */

static const struct { const char *literal, *bytes; uint32_t scalars; } texts[] = {
    {"\"a\\tb\\n\\r\\\"\\'\\\\\"", "a\tb\n\r\"'\\", 8},
    {"\"\\u{e9}\\u{1F600}\"", "\xC3\xA9\xF0\x9F\x98\x80", 2},
    {"#\"a\\tb\\#t\"#", "a\\tb\t", 5},
    {"##\"a\"#b\\##n\"##", "a\"#b\n", 5},
    {"#\"\"\"#", "\"", 1},
    {"\"\"\"\n\"\"\"", "", 0},
    {"\"\"\"\n\n\"\"\"", "", 0},
    {"\"\"\"\n  a\n\n    b\n  \"\"\"", "a\n\n  b", 6},
    {"\"\"\"\n  a \\\n  b\\  \n  c\n  \"\"\"", "a bc", 4},
    {"\"\"\"\r\n  a\r\n  b\r\n  \"\"\"", "a\nb", 3},
    {"\"\"\"\n  a \"quoted\" \\\"\"\" b\n  \"\"\"", "a \"quoted\" \"\"\" b", 16},
    {"#\"\"\"\n  a\\n \"\"\"\n  \"\"\"#", "a\\n \"\"\"", 7},
};

static void check_texts(Arena *arena) {
    for (size_t i = 0; i < sizeof texts / sizeof *texts; i++) {
        TextValue v;
        CHECK(text_value(arena, sv(texts[i].literal), &v) && v.scalars == texts[i].scalars);
        CHECK_STR(arena_copy_bytes(arena, v.bytes.ptr, v.bytes.len), texts[i].bytes);
        TextValue again;                                    /* and back */
        CHECK(text_value(arena, text_quoted(arena, v.bytes), &again) && sv_eq(again.bytes, v.bytes));
    }
}

/* ---- Numbers ---- */

static const struct { const char *text, *decimal; } wholes[] = {
    {"0", "0"}, {"00", "0"}, {"007", "7"}, {"1_000", "1000"}, {"0b1010", "10"}, {"0o17", "15"}, {"0xFF_ff", "65535"},
    {"0x1000000000", "68719476736"}, {"18446744073709551616", "18446744073709551616"},
    {"0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF", "340282366920938463463374607431768211455"},
    {"0x100000000000000000000000000000000", "340282366920938463463374607431768211456"},
    {"0b1111111111111111111111111111111111111111111111111111111111111111111", "147573952589676412927"},
};

static const struct { const char *text; double wide; float narrow; } fractions[] = {
    {"0", 0.0, 0.0f}, {"1.5", 0x1.8p0, 0x1.8p0f}, {"0x1.8p3", 12.0, 12.0f}, {"0x1P-2", 0.25, 0.25f}, {"1_0.2_5e0_1", 102.5, 102.5f},
    {"0b101", 5.0, 5.0f}, {"0o1_0", 8.0, 8.0f},
    {"9007199254740993", 0x1p53, 0x1p53f},                                          /* a tie, to even */
    {"16777217", 16777217.0, 0x1p24f},
    {"0x20000000000001000000000000000001", 0x1.0000000000001p125, 0x1p125f},        /* just above a tie */
    {"0.1", 0x1.999999999999ap-4, 0x1.99999ap-4f},
};

static void check_numbers(Arena *arena) {
    for (size_t i = 0; i < sizeof wholes / sizeof *wholes; i++) {
        const StrView d = number_decimal(arena, sv(wholes[i].text));
        CHECK_STR(arena_copy_bytes(arena, d.ptr, d.len), wholes[i].decimal);
        NumberWide a, b;
        const bool fits = number_whole(sv(wholes[i].text), &a);
        CHECK(fits == (strlen(wholes[i].decimal) < 39 || strcmp(wholes[i].decimal, "340282366920938463463374607431768211455") <= 0));
        CHECK(!fits || (number_whole(d, &b) && a == b));
    }
    for (size_t i = 0; i < sizeof fractions / sizeof *fractions; i++) {
        double wide;
        float narrow;
        CHECK(number_double(arena, sv(fractions[i].text), &wide) && !memcmp(&wide, &fractions[i].wide, sizeof wide));
        CHECK(number_float(arena, sv(fractions[i].text), &narrow) && !memcmp(&narrow, &fractions[i].narrow, sizeof narrow));
    }
}

int main(void) {
    Arena arena;
    arena_init(&arena, 0);
    check_sources(&arena);
    check_characters(&arena);
    check_texts(&arena);
    check_numbers(&arena);
    arena_free(&arena);
    return check_done("literals");
}
