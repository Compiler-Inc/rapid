#ifndef RAPIDC_REGEX_TEXT_H
#define RAPIDC_REGEX_TEXT_H

/*
 * regex_text.h: what a regex literal says. The one owner of the syntax of patterns: what a pattern captures, and what is
 * wrong with it, in the words and at the place of the stock compiler (measured with tests/one/strings/regex_patterns.txt).
 *
 * The pattern itself goes to the library as text, which reads it again when the program runs.
 */

#include "arena.h"

typedef struct RegexCapture {
    StrView name;                   /* empty: it has only a number */
    uint32_t at;                    /* where its group begins */
    bool optional;                  /* the pattern can match without it */
} RegexCapture;

typedef enum RegexAnswer {
    REGEX_FINE,
    REGEX_WRONG,                    /* `message` is the error that the stock compiler gives */
    REGEX_NOT_KNOWN                 /* it is not known what the stock compiler says; `message` says about what */
} RegexAnswer;

typedef struct RegexText {
    RegexAnswer answer;
    const char *message;
    uint32_t at;                    /* a place in the literal, in bytes */
    const RegexCapture *captures;   /* in the order of their numbers, from 1 on */
    uint32_t capture_count;
} RegexText;

/* A literal as it is written, with its slashes and hashes. */
void regex_text(Arena *arena, StrView literal, RegexText *out);

/* What is between the slashes, for the library. */
StrView regex_pattern(StrView literal);

#endif
