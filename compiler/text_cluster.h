#ifndef RAPIDC_TEXT_CLUSTER_H
#define RAPIDC_TEXT_CLUSTER_H

#include "arena.h"

/* Whether the language takes a literal with these bytes (UTF-8) for one Character. This is the rule of the compiler, not
 * that of the library, which can count otherwise when the program runs: any number of flags is one for the compiler. */
bool text_is_one_character(StrView utf8);

/* Where the character that begins at `at` ends for the library, whose rule is newer. */
uint32_t text_character_end(StrView utf8, uint32_t at);

#endif
