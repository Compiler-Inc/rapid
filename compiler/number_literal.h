#ifndef RAPIDC_NUMBER_LITERAL_H
#define RAPIDC_NUMBER_LITERAL_H

/* number_literal.h: what a number in the source says. The text is as written, with its prefix and underscores, but
 * without a sign in front. Nothing is cut off or rounded twice, however long the number is. */

#include "text_literal.h"

typedef unsigned __int128 NumberWide;

/* False: it has more than 128 bits, or is no whole number. */
bool number_whole(StrView text, NumberWide *out);

/* The decimal digits of a whole number, without zeros in front. */
StrView number_decimal(Arena *arena, StrView text);

/* The nearest value, ties to even: infinite if there is none. For whole numbers and fractions, decimal and hexadecimal. */
bool number_double(Arena *arena, StrView text, double *out);
bool number_float(Arena *arena, StrView text, float *out);

/* What the stock compiler says about a number that the lexer refuses. The text goes on behind the number. */
TextFault number_fault(Arena *arena, StrView text);

#endif
