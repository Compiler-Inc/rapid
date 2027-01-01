/*
 * c_headers.h: the declarations of preprocessed C and Objective-C headers, by name. It does for the tests what an image
 * does for the compiler: it answers "which text declares this name?" and lists the functions that have a body.
 */
#ifndef RAPIDC_TESTS_P41_C_HEADERS_H
#define RAPIDC_TESTS_P41_C_HEADERS_H

#include "arena.h"

typedef struct ChDecl {
    StrView text;                /* one declaration, up to its `;` or closing brace */
    bool is_body;                /* a function with its body */
    StrView name;                /* of a function with a body */
    StrView file;                /* from the line markers; empty without them */
    uint32_t pack;               /* the `#pragma pack` in force; 0: none */
    bool apart;                  /* `#pragma STDC FP_CONTRACT OFF` */
    char *own;                   /* an overloaded function: its text, in which it has the name `f$n` */
} ChDecl;

typedef struct ChHeaders ChHeaders;
/* `text` is what `clang -E` prints. It has to stay valid. */
ChHeaders *ch_open(const char *text, size_t length);
void ch_close(ChHeaders *h);
/* `tag`: the name of a struct, union or enum. A definition is preferred to a declaration. NULL: not declared. */
const ChDecl *ch_find(const ChHeaders *h, StrView name, bool tag);
/* The overloaded functions with that name, by the names they have here: those with a body, or all if none has one. Writes
 * up to `cap` of them; returns how many there are. */
uint32_t ch_overloads(const ChHeaders *h, StrView name, StrView *out, uint32_t cap);
uint32_t ch_count(const ChHeaders *h);
const ChDecl *ch_at(const ChHeaders *h, uint32_t i);
/* Every name that a declaration makes known; one name can come several times. */
uint32_t ch_name_count(const ChHeaders *h);
StrView ch_name_at(const ChHeaders *h, uint32_t i, bool *tag);

#endif /* RAPIDC_TESTS_P41_C_HEADERS_H */
