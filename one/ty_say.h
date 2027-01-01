/*
 * ty_say.h: a type as the messages of the stock compiler write it: short names, `[Int]`, `T?`, `any P`, the names of
 * generic parameters. ty_print is the exact form for tests and tools; this one is for people.
 */
#ifndef RAPIDC_ONE_TY_SAY_H
#define RAPIDC_ONE_TY_SAY_H

#include "dcl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* In cx->arena. `scope`: the declaration in whose signature the type stands, for the names of its parameters; or NULL. */
const char *ty_say(OneCx *cx, const Ty *t, const Dcl *scope);
/* "struct", "generic struct", "enum", "class", "actor", "protocol", "extension". */
const char *ty_say_kind(const Dcl *type);
/* "global function", "static method", "initializer", "getter"; "closure" for NULL. */
const char *ty_say_code(const Dcl *func);
/* `g` for `g(_:)`, and `g(a:)`, `init(_:)`, `subscript(_:)`. */
const char *ty_say_name(OneCx *cx, const Dcl *func);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_TY_SAY_H */
