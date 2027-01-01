/*
 * driver_options.h: every option of the stock compiler 6.4.4, as its driver (`swiftc`) or its frontend (`-Xfrontend`,
 * `swift-frontend`) takes it, and our own. compiler/driver_options.def has one line for each: how it is written, who knows
 * it, and what happens to it here:
 *
 *   TAKE     a field or a call honours it
 *   IDLE     it changes nothing in what is asked of us; the line says why, and tests/driver_diff.c shows it at the stock compiler
 *   REFUSE   nobody honours it yet: the compiler stops and names it
 *
 * There is no fourth way, and an option that has no line is an error in the words of the stock compiler.
 */
#ifndef RAPIDC_DRIVER_OPTIONS_H
#define RAPIDC_DRIVER_OPTIONS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum OptionForm {
    OPTION_FLAG = 0,
    OPTION_SEPARATE,        /* -o x */
    OPTION_JOINED,          /* -lto=x: the value may be empty */
    OPTION_EITHER,          /* -Dx, -D x */
    OPTION_PAIR,            /* -scanner-prefix-map-paths x y */
} OptionForm;

/* Who knows it. The driver passes a flag that only the frontend knows on to it, with a warning. */
enum { OPTION_DRIVER = 1u << 0, OPTION_FRONTEND = 1u << 1, OPTION_OWN = 1u << 2, OPTION_BOTH = OPTION_DRIVER | OPTION_FRONTEND };

typedef enum OptionAction { OPTION_TAKE = 0, OPTION_IDLE, OPTION_REFUSE } OptionAction;

typedef enum OptionId {
    OPTION_NONE = 0,
#define OPTION_ID(id) OPTION_##id,
#include "driver_options.def"
#undef OPTION_ID
    OPTION_ID_COUNT
} OptionId;

typedef struct OptionRow {
    const char *name;
    uint8_t form, where, action;
    uint16_t id;            /* of TAKE; several spellings may share one */
    const char *why;        /* of IDLE: why nothing changes; of REFUSE: what is missing */
} OptionRow;

typedef struct OptionWord {
    const OptionRow *row;   /* NULL: an input */
    const char *text;       /* the word as it was written */
    const char *value, *second;
} OptionWord;

typedef enum OptionAnswer { OPTION_READ = 0, OPTION_INPUT, OPTION_UNKNOWN, OPTION_NO_VALUE } OptionAnswer;

/* Reads the word at `*at` with its values and goes on behind them. `where`: whose options count. */
OptionAnswer option_next(char *const *words, size_t count, size_t *at, unsigned where, OptionWord *out);

/* The line for a word: the longest spelling that fits it, as the stock compiler chooses. `*joined` is the value in the
 * same word, or NULL. */
const OptionRow *option_find(const char *word, unsigned where, const char **joined);

/* All lines, in the order of their bytes. */
const OptionRow *option_rows(size_t *count);

#endif /* RAPIDC_DRIVER_OPTIONS_H */
