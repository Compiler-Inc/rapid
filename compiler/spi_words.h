/*
 * spi_words.h: which @_spi groups the attributes of a declaration or of an import name. The checker and the declarations of
 * the later stages both ask here, so that they cannot see different overloads.
 */
#ifndef RAPIDC_SPI_WORDS_H
#define RAPIDC_SPI_WORDS_H

#include "ast.h"

bool spi_has_group(const AstAttrList *attrs);
/* Whether both name one group. */
bool spi_share_group(const AstAttrList *a, const AstAttrList *b);

#endif
