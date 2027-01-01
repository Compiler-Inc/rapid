/* attr_words.h: the attributes that the language defines, and whether anybody here does what each one says. The table is
 * attr_words.def. Those of libraries and of the program (wrappers, builders, global actors, macros) are declarations and
 * are looked up: dcl_attr. */
#ifndef RAPIDC_ONE_ATTR_WORDS_H
#define RAPIDC_ONE_ATTR_WORDS_H

#include "ast.h"

typedef enum AttrWord {
    ATTR_NO_WORD = 0,               /* no word of the language */
    ATTR_READ,
    ATTR_STORED,                    /* READ on a stored variable only */
    ATTR_NOTHING,
    ATTR_NOBODY
} AttrWord;

/* `name` as AstAttr has it: with the @, and with what stands behind the name in a header, as in `@_nonSendable(_assumed)`. */
AttrWord attr_word(StrView name);

/* The words in the order of the table, for its test; NULL behind the last. */
const char *attr_word_at(uint32_t index);

#endif
