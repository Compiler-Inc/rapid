/*
 * test_regex.c: what a pattern captures and what is wrong with it, against the answers of the stock compiler 6.4.4.
 *
 * regex_patterns.txt has one pattern in each line, then the place (bytes from the start of the pattern) and the answer:
 * R for Regex<Substring>, R(...) with S for Substring for a tuple, or the words of the error, in which UNSUP stands for
 * "is not currently supported". The sign ␤ stands for the end of a line; such patterns are in a literal of several lines.
 */
#include "../P01/check.h"
#include "regex_text.h"

#include <stdlib.h>
#include <string.h>

enum { LONGEST = 1 << 16 };
static const char line_end[] = "\xE2\x90\xA4", unsupported[] = " is not currently supported";

/* #/pattern/# with real ends of lines. */
static uint32_t write_literal(char *to, const char *pattern) {
    uint32_t n = 0;
    to[n++] = '#';
    to[n++] = '/';
    while (*pattern) {
        if (!strncmp(pattern, line_end, 3)) {
            to[n++] = '\n';
            pattern += 3;
        } else {
            to[n++] = *pattern++;
        }
    }
    to[n++] = '/';
    to[n++] = '#';
    return n;
}

static void write_answer(char *to, size_t room, const RegexText *t) {
    if (t->answer != REGEX_FINE) {
        /* The answers have only the first line of an error. */
        snprintf(to, room, "%s%.*s", t->answer == REGEX_WRONG ? "" : "?", (int)strcspn(t->message, "\n"), t->message);
        char *words = strstr(to, unsupported);
        if (words && !words[sizeof unsupported - 1]) strcpy(words, " UNSUP");
        return;
    }
    size_t n = (size_t)snprintf(to, room, t->capture_count ? "R(" : "R");
    for (uint32_t i = 0; i < t->capture_count && n < room; i++) {
        const RegexCapture *c = &t->captures[i];
        n += (size_t)snprintf(to + n, room - n, "%s%.*s%sS%s", i ? ", " : "", (int)c->name.len, c->name.ptr,
                              c->name.len ? ": " : "", c->optional ? "?" : "");
    }
    if (t->capture_count && n < room) snprintf(to + n, room - n, ")>");
}

static uint32_t failures, not_known;

static void check(char *line, uint32_t number) {
    static char literal[LONGEST], got[LONGEST], want[LONGEST];
    char *place = strchr(line, '\t'), *answer = place ? strchr(place + 1, '\t') : NULL;
    if (!CHECK(answer != NULL)) return;
    *place++ = *answer++ = '\0';
    Arena arena;
    arena_init(&arena, 0);
    RegexText text;
    regex_text(&arena, sv_make(literal, write_literal(literal, line)), &text);
    char words[LONGEST / 2];
    write_answer(words, sizeof words, &text);
    snprintf(got, sizeof got, "%u %s", text.answer == REGEX_FINE ? 0 : text.at - 2, words);
    snprintf(want, sizeof want, "%s %s", place, answer);
    not_known += text.answer == REGEX_NOT_KNOWN;
    const bool same = !strcmp(got, want) || text.answer == REGEX_NOT_KNOWN;
    if (!same && ++failures <= 60) fprintf(stderr, "%u: %s\n    is   %s\n    want %s\n", number, line, got, want);
    checks_run++, checks_failed += !same;
    arena_free(&arena);
}

int main(int argc, char **argv) {
    static char line[LONGEST];
    const char *path = argc > 1 ? argv[1] : "tests/one/strings/regex_patterns.txt";
    FILE *f = fopen(path, "r");
    uint32_t number = 0;
    if (!CHECK(f != NULL)) return check_done("regex patterns");
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = '\0';
        check(line, ++number);
    }
    fclose(f);
    /* Refused, with the reason: names with an accent that are written in two ways. */
    CHECK(argc > 1 || not_known == 3);
    printf("%u not known\n", not_known);
    return check_done("regex patterns");
}
