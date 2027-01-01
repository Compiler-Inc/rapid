/*
 * sym_rt.h: from Ty, Dcl and GenSig to the runtime type records of compiler/rt_type.h, which the mangler and the
 * writers of metadata read. Only sym*.c, em_*.c and rec_*.c include this: nothing before emission sees rt_type.h.
 */
#ifndef RAPIDC_ONE_SYM_RT_H
#define RAPIDC_ONE_SYM_RT_H

#include "rt_type.h"
#include "sym.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One-to-one, cached in the module. NULL: something in the type is not known, or it is lowered (TY_HAS_LOWERED), which
 * is a BUG here. `open` lists the opened and pack element types that code around has bound: number i becomes
 * parameter i at depth `sig->depth_count`, and sym_rt_sig adds this depth with what is known about each. */
const RtType *sym_rt_type(OneCx *cx, const Ty *t, const GenSig *sig, const Ty *const *open, uint32_t open_count);
const RtDecl *sym_rt_decl(OneCx *cx, const Dcl *d);
const RtGenericSig *sym_rt_sig(OneCx *cx, const GenSig *sig, const Ty *const *open, uint32_t open_count);
/* Fills RtMethod.thunk of a class and its superclasses and asks for the thunks: needed only by a file that writes the table
 * of the class. */
bool sym_rt_thunks(OneCx *cx, struct RtEmit *e, const Dcl *cls, SrcLoc loc);
/* Lets the rt_* functions ask for the members of types that conform, such as Array<Int>.Index. `cx` is that of the file
 * being compiled: call it again for the next one. */
void sym_rt_members(OneCx *cx, struct RtEmit *e);
/* Install the signature of the parameters used by member lookups and return the previous one to restore.
 * NULL means nothing is known about the parameters. */
const GenSig *sym_rt_members_in(OneCx *cx, const GenSig *sig);
/* The same for names that only the mangler of code can write: those of what is declared inside code. */
void sym_rt_names(OneCx *cx, struct RtEmit *e);
/* The declaration that a record of sym_rt_decl, or one inside another record, was made of. NULL: it was made up. */
const Dcl *sym_rt_source(OneCx *cx, const RtDecl *d);
/* The bytes of a C struct that has bit fields or unnamed nested aggregates, in order: a named field (`field`
 * non-NULL), an unnamed nested struct/union (`type` non-NULL), or bytes that hold bit fields (both NULL). No other
 * type has such bytes: false. */
typedef struct SymBytes { uint32_t at, size; const Dcl *field, *type; } SymBytes;
bool sym_c_bytes(OneCx *cx, const Dcl *type, const SymBytes **out, uint32_t *count);
/* Why the last of them gave NULL. */
const char *sym_rt_why(OneCx *cx);

/* The shape of `any P<A>`, with & Q and a superclass, or of its .Type, for code that makes the metadata at run time:
 * swift_getExtendedExistentialTypeMetadata(symbol, metadata of the arguments), or ..Metadata_unique if it is not shared.
 * The symbol has its underscore. The arguments may depend on anything. */
typedef struct SymShape {
    const char *symbol;
    bool shared;
    const Ty *const *args;
    uint32_t count;
} SymShape;
bool sym_has_shape(const Ty *t);
/* Writes the record, too. False: e->error says why, or sym_rt_why if that is empty. */
bool sym_rt_shape(OneCx *cx, RtEmit *e, const Ty *t, SymShape *out);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_SYM_RT_H */
