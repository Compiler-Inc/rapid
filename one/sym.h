/*
 * sym.h: names of symbols. The only place that asks the mangler. Results are cached in the module.
 * The bridge to the runtime type records is in sym_rt.h, for the few files that need rt_type.h as well.
 * NULL means "not known"; the caller refuses. A name that is only probably right must be NULL.
 */
#ifndef RAPIDC_ONE_SYM_H
#define RAPIDC_ONE_SYM_H

#include "tl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Without the leading underscore of the object format: "$s1M1fyyF". */
const char *sym_func(OneCx *cx, TlFuncRef f);
const char *sym_closure(OneCx *cx, const struct TtBody *closure);
const char *sym_global(OneCx *cx, const Dcl *var);               /* the storage */
const char *sym_global_addressor(OneCx *cx, const Dcl *var);
const char *sym_global_token(OneCx *cx, const Dcl *var);
const char *sym_global_once(OneCx *cx, const Dcl *var);
const char *sym_witness(OneCx *cx, const DclConf *conf, const Dcl *requirement);
const char *sym_vtable_thunk(OneCx *cx, const Dcl *func, const Dcl *base);
const char *sym_reabstraction(OneCx *cx, const IrSig *from, const IrSig *to, const GenSig *sig, const Ty *actor);
const char *sym_partial_apply(OneCx *cx, const char *callee, uint32_t number);
const char *sym_method_descriptor(OneCx *cx, const Dcl *func, bool allocating);
const char *sym_dispatch_thunk(OneCx *cx, const Dcl *func, bool allocating);
const char *sym_field_offset(OneCx *cx, const Dcl *field);
const char *sym_async_pointer(OneCx *cx, const char *func);      /* the async function pointer record */
const char *sym_objc_class(OneCx *cx, const Dcl *cls);
/* _TtC1M3Box. `generic`: what it cannot say, that a class has parameters, is left out; else such a class has no name. */
const char *sym_old_class(OneCx *cx, const Dcl *cls, bool generic);
/* A name or label as symbols and records have it: `two words` with its backticks. */
const char *sym_source_name(OneCx *cx, StrView name);
const char *sym_metadata(OneCx *cx, const Dcl *type);
const char *sym_metadata_accessor(OneCx *cx, const Dcl *type);         /* Ma accessor of a declared type */
const char *sym_metadata_pattern(OneCx *cx, const Dcl *type);          /* of a type whose metadata the runtime makes, see below */
/* The runtime makes the metadata of generic types, and of classes behind one of a module that may change: they have a
 * pattern, and the others have the metadata itself. */
bool sym_has_pattern(OneCx *cx, const Dcl *type);
bool sym_may_change_above(OneCx *cx, const Dcl *type);                 /* a class behind one of a module that may change */
/* So is one behind a generic class: the runtime links them, and OBJC_CLASS_$_ is defined for neither. False: not known. */
bool sym_is_linked_late(OneCx *cx, const Dcl *cls, bool *yes);
const char *sym_class_stub(OneCx *cx, const Dcl *cls);                 /* what Objective-C code names such a class by */
const char *sym_metadata_access(OneCx *cx, const Ty *type);      /* cached accessor made in this object */
const char *sym_conformance(OneCx *cx, const DclConf *conf);
const char *sym_witness_table(OneCx *cx, const DclConf *conf);
/* Whether code may use that table as it is. Otherwise the runtime is asked for it, which is always right. */
TyAnswer sym_table_is_whole(OneCx *cx, const DclConf *conf);
/* The conditions of a conformance that come with a table, in the order in which the runtime wants those tables and keeps
 * them in front of the one that it makes. What the type demands of its parameters is none of them. False: not known. */
typedef struct SymCondition {
    const GenReq *req;
    uint32_t conf;               /* its place in Substs.confs for the signature of the conformance */
} SymCondition;
bool sym_conditions(OneCx *cx, const DclConf *conf, const SymCondition **out, uint32_t *count);
const char *sym_witness_table_access(OneCx *cx, const Conf *conf);   /* the same for a table made at run time */
const char *sym_protocol(OneCx *cx, const Dcl *proto);           /* its descriptor */
const char *sym_opaque_descriptor(OneCx *cx, const Dcl *owner, uint32_t index);
/* `which`: RqKeyPathFunc of rq.h. */
const char *sym_keypath_accessor(OneCx *cx, const IrKeyPath *path, uint32_t part, uint32_t which);
const char *sym_back_deploy(OneCx *cx, const Dcl *func);         /* the thunk that picks */
const char *sym_back_deploy_copy(OneCx *cx, const Dcl *func);    /* the body from the interface that we carry along */
const char *sym_enum_case(OneCx *cx, const Dcl *the_case);       /* the number of a case of a resilient enum (WC) */
/* The descriptor of a requirement that is no function: an associated type (Tl), its conformance (Tn), a base (Tb). */
const char *sym_requirement(OneCx *cx, const Dcl *proto, const DclReq *req);
const char *sym_foreign(OneCx *cx, const Dcl *func);             /* the name of a C function or global */

typedef struct SymLink {
    IrLinkage linkage;
    bool defined_here;           /* this object must contain it */
    bool weak_import;            /* introduced after the deployment target */
} SymLink;
/* The oldest system on which another module's symbol for `d` is there; 0: always. SYM_MAY_BE_MISSING: no version tells. */
#define SYM_MAY_BE_MISSING UINT32_MAX
uint32_t sym_since(OneCx *cx, const Dcl *d);
uint32_t sym_conformance_since(OneCx *cx, const DclConf *conf);
bool sym_link(OneCx *cx, TlFuncRef f, SymLink *out);
/* The same for what belongs to a declaration but is no function: metadata, descriptors, witness tables, storage. */
bool sym_link_data(OneCx *cx, const Dcl *d, const DclConf *conf, SymLink *out);   /* conf NULL: of `d` itself */

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_SYM_H */
