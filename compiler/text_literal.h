#ifndef RAPIDC_TEXT_LITERAL_H
#define RAPIDC_TEXT_LITERAL_H

/*
 * text_literal.h: what a string literal says, and where a regex literal between hashes ends. The one owner of quotes, hashes, indentation and escapes: the lexer asks
 * where a long string begins, the parser whether the text is allowed, everybody else what bytes it stands for.
 *
 * A literal comes as it is written, with its quotes. An interpolated string comes in pieces: the first ends in `\(`, the
 * others begin with the `)` in front of them. Errors have the words and the place of the stock compiler (measured).
 */

#include "arena.h"

typedef struct TextFault {
    const char *message;
    uint32_t at;                    /* in the text that was looked at */
} TextFault;

typedef struct TextQuotes {
    uint32_t hashes;
    bool is_long;                   /* three quotes, over several lines */
    StrView indent;                 /* in front of the closing quotes; every line begins with it */
} TextQuotes;

typedef struct TextValue {
    StrView bytes;                  /* UTF-8 */
    uint32_t scalars;
    bool one_character;             /* the language takes it for a Character */
} TextValue;

/* `quote` is the first quote behind `hashes` hashes. Three of them are a long string, unless a raw string ends on the
 * same line: #"""# is a quote. */
bool text_opens_long(const char *quote, const char *end, uint32_t hashes);

/* Escapes and characters of a literal or piece. */
bool text_check_piece(StrView piece, uint32_t hashes, bool is_long, TextFault *fault);

/* Lines and indentation of a whole long string, with everything that is between its quotes. */
bool text_check_layout(Arena *arena, StrView whole, uint32_t hashes, TextFault *fault);

/* From the first and the last piece, which can be the same. */
bool text_quotes(StrView head, StrView tail, TextQuotes *out);

/* The bytes of one piece. False only for text that the checks above refuse. */
bool text_piece_bytes(Arena *arena, StrView piece, const TextQuotes *q, bool first, bool last, StrView *out);

/* A literal without interpolation. */
bool text_value(Arena *arena, StrView literal, TextValue *out);

/* Only how much a literal is, which mostly shows after two letters. The scratch memory is of `arena`. */
void text_measure(Arena *arena, StrView literal, bool *one_scalar, bool *one_character);

/* A literal that says these bytes, in ordinary quotes. */
StrView text_quoted(Arena *arena, StrView bytes);

/* The length of the literal #/.../# that `text` begins with, and whether it has several lines. If something is wrong with
 * it, the length is that of what was looked at. */
uint32_t text_regex_length(StrView text, bool *many_lines, const char **wrong);

/* Adds a scalar as UTF-8 to `to` (room for 4) and returns the number of bytes; 0: it is none. */
uint32_t text_put_scalar(char *to, uint32_t scalar);

#endif
