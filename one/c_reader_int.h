/* c_reader_int.h: what c_reader.c and c_objc.c share: tokens and the parser of one declaration. */
#ifndef RAPIDC_ONE_C_READER_INT_H
#define RAPIDC_ONE_C_READER_INT_H

#include "c_reader.h"

typedef struct Tok {
    StrView s;
    char kind;                     /* i: identifier, n: number, s: string, c: character, p: punctuation, 0: end */
} Tok;

typedef struct Parse {
    CrReader *r;
    CrDecl *decl;                  /* NULL: a macro */
    const Tok *t;                  /* closed by one of kind 0 */
    uint32_t at;
    const char *why;
    ONE_VEC(CrEntity *) out;
    uint32_t depth;
    bool in_params;                /* at the outermost suffix of a parameter */
    const CrTypeParam *type_params;    /* of the class around it */
    uint32_t type_param_count;
    bool in_angles;                /* the first `>` of the `>>` at `at` is taken */
} Parse;

typedef struct Specs {
    CrAttrs attrs;
    const CrType *type;
    bool is_typedef, is_static, is_extern, is_inline;
} Specs;

Arena *cp_arena(const CrReader *r);
const Tok *cp_lex_all(CrReader *r, StrView text, uint32_t *count);
bool cp_is(const Tok *t, const char *s);
bool cp_accept(Parse *p, const char *s);
void cp_expect(Parse *p, const char *s);
void cp_close_angle(Parse *p);
int cp_angles(const Tok *t);                                   /* 1 for `<`, -1 for `>`, -2 for `>>` */
void cp_fail(Parse *p, const char *why);                       /* the first reason stays */
uint32_t cp_matching(const Tok *t, uint32_t at);               /* behind the bracket that belongs to the one at `at` */
const char *cp_string_in(CrReader *r, const Tok *t);
bool cp_attributes(Parse *p, CrAttrs *a);
CrNull cp_nullability(Parse *p);
bool cp_starts_type(Parse *p);
bool cp_specifiers(Parse *p, Specs *s, bool in_declaration);
const CrType *cp_declarator(Parse *p, const CrType *base, StrView *name, CrAttrs *attrs);
const CrType *cp_type_name(Parse *p);
const CrType *cp_infer_nonnull(Parse *p, const CrType *t);
CrType *cp_new_type(CrReader *r, CrKind kind);
const CrType *cp_with_marks(Parse *p, const CrType *t, const CrAttrs *a);
const CrType *cp_with_null(CrReader *r, const CrType *t, CrNull null);
/* c_objc.c */
void cp_objc(Parse *p);                                        /* fills p->decl->objc */
CrType *cp_object(Parse *p, StrView name, bool is_class);          /* behind its name, before the pointer */

#endif /* RAPIDC_ONE_C_READER_INT_H */
