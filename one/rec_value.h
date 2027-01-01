/*
 * rec_value.h: value functions of types whose size depends on their arguments. For rec_type.c.
 */
#ifndef RAPIDC_ONE_REC_VALUE_H
#define RAPIDC_ONE_REC_VALUE_H

#include "em.h"
#include "rt_type.h"

/* Symbols of the functions for extra values, as the object file has them; NULL: the runtime has its own. */
typedef struct RecExtra { const char *get, *store; } RecExtra;

/* Adds the functions to the module: those that copy, move and destroy, and the one that completes the metadata. */
bool rec_value_functions(EmModule *em, const RqItem *item, const RtDecl *d, RecExtra *extra);

/* The same for a type whose size is known and that cannot be copied: the functions that destroy a value or take it over
 * another one. rt_emit_value_witnesses writes the table and what is only bytes. */
bool rec_unique_functions(EmModule *em, const RqItem *item, const RtDecl *d, const RtLayout *l);

/* For a class the function that completes the metadata, and the one that destroys the fields of a subclass (fE), as far as
 * rt_emit_class does not write them. `wrote_destroyer`: the second one is among them.
 * `objc_destroyer`: symbol of the function through which Objective-C destroys the fields of any class, or NULL. */
bool rec_class_functions(EmModule *em, const RqItem *item, const RtDecl *d, const char *objc_destroyer, bool *wrote_destroyer);

#endif /* RAPIDC_ONE_REC_VALUE_H */
