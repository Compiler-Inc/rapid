/*
 * query_stubs.c: one weak stub for every function that answers a question or makes a tree, a type or an instruction.
 * See stub.h. A function that has no context to refuse in only answers "not known"; whoever asked refuses.
 */
#include "stub.h"

#include "cbody.h"
#include "ck.h"
#include "dcl_image.h"
#include "dcl_in.h"
#include "dcl_lists.h"
#include "dcl_sendable.h"
#include "expand.h"
#include "ir_pass.h"
#include "ir_region.h"
#include "expand_internal.h"
#include "module_image.h"
#include "mx.h"
#include "one_abi.h"
#include "own.h"
#include "pipe.h"
#include "sym.h"
#include "sym_rt.h"
#include "tl.h"
#include "tq.h"
#include "tt_priv.h"

#include <stdio.h>

static const Ty unknown_ty = {.kind = TY_UNKNOWN, .flags = TY_HAS_UNKNOWN};

#undef TODO
#define TODO(cx) (void)one_todo((cx), ONE_DECLS, ONE_CAP_BASE, one_no_loc(), __func__)

/* ---- ty.h ---- */

STUB(TyTable *, ty_table_new, (Arena *arena)) { return NULL; }
STUB(const Ty *, ty_unknown, (OneCx *cx)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_builtin, (OneCx *cx, const char *name)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_nominal,
     (OneCx *cx, const Dcl *decl, const Ty *const *args, uint32_t arg_count)) {
    TODO(cx); return &unknown_ty;
}
STUB(const Ty *, ty_tuple, (OneCx *cx, const TyElem *elems, uint32_t count)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_void, (OneCx *cx)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_func, (OneCx *cx, const TyFunc *f)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_lfunc, (OneCx *cx, const struct IrSig *sig)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_metatype, (OneCx *cx, const Ty *instance)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_metatype_as, (OneCx *cx, const Ty *metatype, TyMetaRep rep)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_metatype_exact, (OneCx *cx, const Ty *instance)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_exist_inverse, (OneCx *cx, uint32_t inverses)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_exist,
     (OneCx *cx, const Dcl *const *protos, uint32_t proto_count, const Ty *superclass, bool any_object,
      const GenReq *reqs, uint32_t req_count)) {
    TODO(cx); return &unknown_ty;
}
STUB(const Ty *, ty_param, (OneCx *cx, uint32_t depth, uint32_t index, bool is_pack)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_assoc,
     (OneCx *cx, const Ty *base, const Dcl *assoc, const GenSig *in)) {
    TODO(cx); return &unknown_ty;
}
STUB(const Ty *, ty_opaque,
     (OneCx *cx, const Dcl *owner, uint32_t index, const Substs *subs)) {
    TODO(cx); return &unknown_ty;
}
STUB(const Ty *, ty_opened, (OneCx *cx, uint32_t id, const Ty *exist)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_pack, (OneCx *cx, const Ty *const *elems, uint32_t count)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_pack_expansion, (OneCx *cx, const Ty *pattern)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_dynamic_self, (OneCx *cx, const Ty *cls)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_ref, (OneCx *cx, TyRefKind kind, const Ty *type)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_integer, (OneCx *cx, int64_t value)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_number, (OneCx *cx, StrView text)) { (void)text; TODO(cx); return NULL; }
STUB(const Ty *, ty_optional, (OneCx *cx, const Ty *wrapped)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_error_box, (OneCx *cx, const Ty *type)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_pack_element, (OneCx *cx, uint32_t id, const Ty *pack)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, ty_block_storage, (OneCx *cx, const Ty *lowered_capture)) { TODO(cx); return &unknown_ty; }
STUB(bool, ty_is_void, (const Ty *t)) { return false; }
STUB(bool, ty_is_never, (OneCx *cx, const Ty *t)) { TODO(cx); return false; }
STUB(const Ty *, ty_wrapped, (OneCx *cx, const Ty *t)) { TODO(cx); return &unknown_ty; }
STUB(const Dcl *, ty_decl, (const Ty *t)) { return NULL; }
STUB(bool, ty_is_class, (OneCx *cx, const Ty *t, const GenSig *sig)) { TODO(cx); return false; }
STUB(const Ty *, ty_superclass, (OneCx *cx, const Ty *t, const GenSig *sig)) { TODO(cx); return &unknown_ty; }
STUB(const Substs *, ty_nominal_substs, (OneCx *cx, const Ty *t, const GenSig *in)) { TODO(cx); return NULL; }
STUB(const Ty *, ty_of_member,
     (OneCx *cx, const Ty *base, const Dcl *d, const GenSig *in)) {
    TODO(cx); return &unknown_ty;
}
STUB(const GenSig *, ty_req_sig, (OneCx *cx, const Dcl *proto)) { TODO(cx); return NULL; }
STUB(const GenSig *, ty_sig,
     (OneCx *cx, const uint32_t *depth_counts, uint32_t depth_count, const GenParam *params, const GenReq *reqs,
      uint32_t req_count)) {
    TODO(cx); return NULL;
}
STUB(const Substs *, ty_substs,
     (OneCx *cx, const GenSig *sig, const Ty *const *types, const GenSig *in)) {
    TODO(cx); return NULL;
}
STUB(const Substs *, ty_substs_with,
     (OneCx *cx, const GenSig *sig, const Ty *const *types, const Conf *const *confs)) {
    TODO(cx); return NULL;
}
STUB(const Substs *, ty_substs_identity, (OneCx *cx, const GenSig *sig)) { TODO(cx); return NULL; }
STUB(const Substs *, ty_substs_plain, (OneCx *cx, const Ty *const *types, uint32_t count)) { TODO(cx); return NULL; }
STUB(const Substs *, ty_substs_compose,
     (OneCx *cx, const Substs *inner, const Substs *outer, const GenSig *in)) {
    TODO(cx); return NULL;
}
STUB(const Ty *, ty_subst,
     (OneCx *cx, const Ty *t, const Substs *subs, const GenSig *in)) {
    TODO(cx); return &unknown_ty;
}
STUB(const Ty *, ty_close_opened, (OneCx *cx, const Ty *t, uint32_t opened_id)) { TODO(cx); return &unknown_ty; }
STUB(const Conf *, ty_subst_conf,
     (OneCx *cx, const Conf *c, const Substs *subs, const GenSig *in)) {
    TODO(cx); return NULL;
}
STUB(const Ty *, ty_replace_opened,
     (OneCx *cx, const Ty *t, uint32_t opened_id, const Ty *by)) {
    TODO(cx); return &unknown_ty;
}
STUB(const Ty *, ty_reduce, (OneCx *cx, const Ty *t, const GenSig *sig)) { TODO(cx); return &unknown_ty; }
STUB(TyAnswer, ty_conforms,
     (OneCx *cx, const Ty *t, const Dcl *proto, const GenSig *sig, const Conf **out)) {
    TODO(cx); return TY_CANNOT_TELL;
}
STUB(const Ty *, ty_witness_type,
     (OneCx *cx, const Conf *c, const Dcl *assoc, const GenSig *in)) {
    TODO(cx); return &unknown_ty;
}
STUB(const Conf *, ty_witness_conf,
     (OneCx *cx, const Conf *c, const Ty *subject, const Dcl *proto, const GenSig *in)) {
    TODO(cx); return NULL;
}
STUB(const Conf *, ty_base_conf, (OneCx *cx, const Conf *c, const Dcl *base_proto)) { TODO(cx); return NULL; }
STUB(void, ty_print, (OneText *out, const Ty *t)) { one_text(out, "?"); }
STUB(void, ty_print_sig, (OneText *out, const GenSig *sig)) { one_text(out, "?"); }
STUB(void, ty_print_substs, (OneText *out, const Substs *subs)) { one_text(out, "?"); }
STUB(void, ty_print_conf, (OneText *out, const Conf *c)) { one_text(out, "?"); }
STUB(const char *, ty_str, (OneCx *cx, const Ty *t)) { TODO(cx); return NULL; }
STUB(const Ty *, ty_parse,
     (OneCx *cx, const char **text, const GenSig *in, const char **why)) {
    *why = "ty_parse is not written yet"; TODO(cx); return &unknown_ty;
}
STUB(const GenSig *, ty_parse_sig,
     (OneCx *cx, const char **text, const char **why)) {
    *why = "ty_parse_sig is not written yet"; TODO(cx); return NULL;
}
STUB(const Substs *, ty_parse_substs,
     (OneCx *cx, const char **text, const GenSig *sig, const GenSig *in, const char **why)) {
    *why = "ty_parse_substs is not written yet"; TODO(cx); return NULL;
}
STUB(const Conf *, ty_parse_conf,
     (OneCx *cx, const char **text, const GenSig *in, const char **why)) {
    *why = "ty_parse_conf is not written yet"; TODO(cx); return NULL;
}

#undef TODO
#define TODO(cx) (void)one_todo((cx), ONE_DECLS, ONE_CAP_BASE, one_no_loc(), __func__)

/* ---- dcl.h ---- */

STUB(DclTable *, dcl_table_new, (Arena *arena)) { return NULL; }
STUB(bool, dcl_can_import,
     (OneCx *cx, StrView path, const char *version, bool underlying, bool *out)) {
    TODO(cx); return false;
}
STUB(const Dcl *, one_walk_scope, (OneCx *cx, const DsScope *scope)) { TODO(cx); return NULL; }
STUB(void, mx_collect_file, (OneCx *cx)) { (void)cx; }
STUB(void, mx_prefetch_collected, (OneCx *cx)) { (void)cx; }
STUB(bool, mx_expand_file, (OneCx *cx)) { TODO(cx); return false; }
STUB(bool, mx_choose, (OneCx *cx)) { TODO(cx); return false; }
STUB(void, mx_close, (struct OneModule *m)) { (void)m; }
STUB(const char *, dcl_macro_impl, (OneCx *cx, const Dcl *macro)) { TODO(cx); return NULL; }
STUB(bool, dcl_imports_home_of, (OneCx *cx, uint32_t file, const Dcl *d)) { TODO(cx); return false; }
STUB(const Dcl *, dcl_abi_decl, (OneCx *cx, const Dcl *d)) { return NULL; }
STUB(const char *, dcl_file_discriminator, (OneCx *cx, uint32_t file)) { TODO(cx); return NULL; }
STUB(DclFile *, dcl_file_of, (OneCx *cx, uint32_t index)) { return NULL; }
STUB(const Dcl *, dcl_nominal_named, (OneCx *cx, const AstType *type, const Dcl *scope, const DclFile *file)) { TODO(cx); return NULL; }
STUB(DclBuiltin, dcl_builtin_base, (OneCx *cx, const AstType *base, const Dcl *scope, const DclFile *file, bool heritage)) {
    TODO(cx); return DCL_NOT_BUILTIN;
}
STUB(const DclVec *, dcl_stated_protocols, (OneCx *cx, const Dcl *type)) { static const DclVec none; TODO(cx); return &none; }
STUB(bool, dcl_image_protocols, (OneCx *cx, const Dcl *type, DclVec *out)) { TODO(cx); return false; }
STUB(void, own_check_decls, (OneCx *cx)) { }
STUB(void, own_check_tree, (OneCx *cx, const TtFile *file)) { }
STUB(bool, dcl_generic_index, (OneCx *cx, const Dcl *d, StrView name, uint32_t *depth, uint32_t *index, bool *is_pack)) { TODO(cx); return false; }
STUB(uint32_t, dcl_sig_param, (const GenSig *sig, uint32_t depth, uint32_t index)) { return UINT32_MAX; }
STUB(bool, dcl_open_images, (OneCx *cx)) { TODO(cx); return false; }
STUB(void, dcl_close_images, (OneModule *module)) { tq_close_module(module); }
STUB(bool, dcl_primary, (OneCx *cx, const Dcl *proto, DclList *out)) {
    (void)proto; (void)out; TODO(cx); return false;
}
STUB(bool, dcl_primary_req, (OneCx *cx, const Dcl *proto, uint32_t index, const Ty *type, GenReq *out)) {
    TODO(cx);
    return false;
}
STUB(void, dcl_func_defaults, (const OneOptions *of_module, TyFunc *f)) { (void)of_module, (void)f; abort(); }
STUB(bool, dcl_add_headers, (OneCx *cx)) { TODO(cx); return false; }
STUB(bool, dcl_add_underlying_module, (OneCx *cx)) { TODO(cx); return false; }
STUB(bool, dcl_add_module_images, (OneCx *cx)) { return !cx->options->module_image_count; }
STUB(const ModuleSource *, dcl_module_sources, (OneCx *cx, uint32_t *count)) { *count = 0; return NULL; }
STUB(const ModuleSource *, dcl_module_sources_of, (OneCx *cx, const Dcl *module, ModuleSource *itself, uint32_t *count)) { *count = 0; return NULL; }
STUB(bool, module_image_write, (OneCx *cx, const char *path, const char **why)) { *why = "not linked"; return false; }
STUB(bool, module_image_prepare, (OneCx *cx, OneModuleOutput *out)) { out->why = "not linked"; return false; }
STUB(ModuleImage *, module_image_open, (Arena *arena, const char *path, const char **why)) { *why = "not linked"; return NULL; }
STUB(ModuleImage *, module_image_open_for, (Arena *arena, const char *path, const OneOptions *options, const char **why)) {
    *why = "not linked";
    return NULL;
}
STUB(void, module_image_close, (ModuleImage *image)) {}
STUB(StrView, module_image_operators, (const ModuleImage *image)) { return sv_empty(); }
STUB(bool, dcl_add_names, (OneCx *cx, SourceFile *file, uint32_t index)) { TODO(cx); return false; }
STUB(bool, dcl_add_members, (OneCx *cx, SourceFile *file, uint32_t index)) { TODO(cx); return false; }
STUB(bool, dcl_add_source, (OneCx *cx, SourceFile *file, uint32_t index)) { TODO(cx); return false; }
STUB(bool, dcl_add_prelude, (OneCx *cx, const char *text, size_t length, const char **why)) {
    *why = "dcl_add_prelude is not written yet"; TODO(cx); return false;
}
STUB(bool, dcl_infer_all, (OneCx *cx)) { TODO(cx); return false; }
STUB(bool, dcl_names_hold, (OneCx *cx)) { (void)cx; return true; }
STUB(const Dcl *, dcl_add_member,
     (OneCx *cx, const Dcl *type_or_ext, const AstDecl *member, uint32_t sub)) {
    TODO(cx); return NULL;
}
STUB(const Dcl *, dcl_of_ast, (OneCx *cx, const AstDecl *decl, uint32_t sub)) { TODO(cx); return NULL; }
STUB(const Dcl *, dcl_add_local,
     (OneCx *cx, const AstDecl *decl, uint32_t sub, const Dcl *parent)) {
    TODO(cx); return NULL;
}
STUB(const Dcl *, dcl_add_implicit, (OneCx *cx, const Dcl *like, const Ty *type)) { TODO(cx); return NULL; }
STUB(bool, dcl_set_opaque,
     (OneCx *cx, const Dcl *owner, const Ty *const *types, uint32_t count)) {
    TODO(cx); return false;
}
STUB(const Dcl *, dcl_this_module, (OneCx *cx)) { TODO(cx); return NULL; }
STUB(const Dcl *, dcl_module, (OneCx *cx, StrView name)) { TODO(cx); return NULL; }
STUB(const Dcl *, dcl_find_type, (OneCx *cx, const char *module, const char *path)) { TODO(cx); return NULL; }
STUB(const Dcl *, dcl_find_type_seen, (OneCx *cx, const char *path, const Dcl *at)) { TODO(cx); return NULL; }
STUB(const Dcl *, dcl_find,
     (OneCx *cx, const char *module, const char *type, const char *full_name, const char *type_text)) {
    TODO(cx); return NULL;
}
STUB(const Dcl *, dcl_known, (OneCx *cx, DclKnown which)) { TODO(cx); return NULL; }
STUB(bool, dcl_lookup, (OneCx *cx, const Dcl *nominal, StrView name, DclList *out)) { TODO(cx); return false; }
STUB(bool, dcl_only_name, (OneCx *cx, const Dcl *d, const Dcl *type)) { return false; }
STUB(DclAttr, dcl_attr,
     (OneCx *cx, const AstAttr *attr, const Dcl *scope, uint32_t file, const Dcl **out)) {
    TODO(cx); return DCL_ATTR_UNKNOWN;
}
STUB(DclAttr, dcl_attr_at,
     (OneCx *cx, const AstAttr *attr, const Dcl *scope, uint32_t file, bool in_body, const Dcl **out)) {
    TODO(cx); return DCL_ATTR_UNKNOWN;
}
STUB(const Dcl *, dcl_attr_alias, (OneCx *cx, const AstAttr *attr, const Dcl *scope, uint32_t file, const Dcl **owner)) {
    TODO(cx); return NULL;
}
STUB(bool, dcl_semantics, (OneCx *cx, const Dcl *d, const StrView **out, uint32_t *count)) { TODO(cx); return false; }
STUB(bool, dcl_has_raw_type, (OneCx *cx, const Dcl *type, bool *out)) { TODO(cx); return false; }
STUB(bool, dcl_raw_type, (OneCx *cx, const Dcl *type, const Ty **out)) { TODO(cx); return false; }
STUB(const Dcl *, dcl_nominal, (OneCx *cx, const Dcl *d)) { TODO(cx); return NULL; }
STUB(const Dcl *, dcl_module_of, (const Dcl *d)) { return NULL; }
STUB(bool, dcl_in_package, (const Dcl *d)) { return false; }
STUB(const char *, dcl_module_abi_name, (OneCx *cx, const Dcl *module)) { TODO(cx); return NULL; }
STUB(bool, dcl_is_local, (const Dcl *d)) { return false; }
STUB(bool, dcl_is_in_code, (const Dcl *d)) { return false; }
STUB(bool, dcl_is_transparent, (const Dcl *d)) { (void)d; return false; }
STUB(DclInline, dcl_inline_hint, (const Dcl *d)) { (void)d; return DCL_INLINE_DEFAULT; }
STUB(bool, dcl_is_readonly_import, (const Dcl *d)) { (void)d; return false; }
STUB(const Dcl *, dcl_context, (const Dcl *d)) { return NULL; }
STUB(const char *, dcl_discriminator, (OneCx *cx, const Dcl *d)) { TODO(cx); return NULL; }
STUB(uint32_t, dcl_local_index, (OneCx *cx, const Dcl *d)) { TODO(cx); return 0; }
STUB(bool, dcl_body_around, (OneCx *cx, const Dcl *d, const struct TtBody **body)) { TODO(cx); return false; }
STUB(void, dcl_set_body_around, (const Dcl *d, const struct TtBody *body)) { (void)d; (void)body; }
STUB(void, dcl_set_local_body, (const Dcl *func, const struct TtBody *body)) { (void)func; (void)body; }
STUB(const struct TtBody *, dcl_local_body, (const Dcl *func)) { (void)func; return NULL; }
STUB(DclReach, dcl_reach, (OneCx *cx, const Dcl *d)) { TODO(cx); return DCL_REACH_UNKNOWN; }
STUB(bool, dcl_built_here, (const Dcl *d)) { (void)d; return false; }
STUB(bool, dcl_from_header, (const Dcl *d)) { (void)d; return false; }
STUB(bool, dcl_has_resilient_metadata, (OneCx *cx, const Dcl *d)) { (void)cx; return d && (d->flags & DCL_F_RESILIENT) != 0; }
STUB(const OneOptions *, dcl_options_of, (const OneCx *cx, const Dcl *d)) { (void)d; return cx->options; }
STUB(DclReach, dcl_home, (OneCx *cx, const Dcl *d)) { TODO(cx); return DCL_REACH_UNKNOWN; }
STUB(bool, dcl_shares_defaults, (OneCx *cx, const Dcl *func)) { TODO(cx); return false; }
STUB(bool, dcl_image_modules, (OneCx *cx, SdkIds *out)) { TODO(cx); return false; }
STUB(const struct SdkForeign *, dcl_foreign, (OneCx *cx, const Dcl *d)) { TODO(cx); return NULL; }
STUB(uint32_t, dcl_introduced, (OneCx *cx, const Dcl *d)) { TODO(cx); return 0; }
STUB(bool, dcl_is_weakly_imported, (OneCx *cx, const Dcl *d)) { TODO(cx); return false; }
STUB(bool, dcl_promises_layout, (const Dcl *type)) { return true; }
STUB(uint32_t, dcl_back_deployed, (OneCx *cx, const Dcl *func)) { TODO(cx); return 0; }
STUB(const char *, dcl_why, (OneCx *cx, const Dcl *d)) { TODO(cx); return NULL; }
__attribute__((weak)) bool dcl_unknown(OneCx *cx, const Dcl *d, const char *fmt, ...) { (void)cx, (void)d, (void)fmt; return false; }
STUB(const char *, dcl_full_name, (OneCx *cx, const Dcl *d)) { TODO(cx); return NULL; }
STUB(bool, dcl_sig, (OneCx *cx, const Dcl *d, const GenSig **out)) { TODO(cx); return false; }
STUB(const GenSig *, dcl_req_sig, (OneCx *cx, const Dcl *proto)) { TODO(cx); return NULL; }
STUB(bool, dcl_proto_reqs, (OneCx *cx, const Dcl *proto, const GenReq **out, uint32_t *count)) {
    TODO(cx); return false;
}
STUB(bool, dcl_proto_family, (OneCx *cx, const Dcl *proto, DclList *out, bool *class_bound)) { TODO(cx); return false; }
STUB(bool, dcl_superclass, (OneCx *cx, const Dcl *cls, const Ty **out)) { TODO(cx); return false; }
STUB(StrView, dcl_generic_name,
     (OneCx *cx, const Dcl *d, uint32_t depth, uint32_t index)) {
    TODO(cx); return sv_empty();
}
STUB(const Ty *, dcl_self_type, (OneCx *cx, const Dcl *type_or_ext)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, dcl_type, (OneCx *cx, const Dcl *d)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, dcl_resolve_open, (OneCx *cx, const AstType *type, const Dcl *scope, bool *left_out)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, dcl_resolve, (OneCx *cx, const AstType *type, const Dcl *scope)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, dcl_resolve_clause, (OneCx *cx, const AstType *type, const Dcl *scope)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, dcl_resolve_param, (OneCx *cx, const AstType *type, const Dcl *scope, TyParam *out, bool *left_out)) { (void)out; TODO(cx); return &unknown_ty; }
STUB(const Ty *, dcl_opaque_underlying, (OneCx *cx, const Dcl *owner, uint32_t index)) { TODO(cx); return &unknown_ty; }
STUB(bool, dcl_opaque_choices,
     (OneCx *cx, const Dcl *owner, uint32_t index, const DclBehind **out, uint32_t *count)) { TODO(cx); return false; }
STUB(uint32_t, dcl_opaque_count, (OneCx *cx, const Dcl *owner)) { TODO(cx); return 0; }
STUB(const GenSig *, dcl_opaque_sig, (OneCx *cx, const Dcl *owner)) { TODO(cx); return NULL; }
STUB(DclSendable, dcl_sendable, (OneCx *cx, const Ty *t, const GenSig *sig)) { return (DclSendable){TY_CANNOT_TELL, t}; }
STUB(bool, dcl_is_unsafe, (const Dcl *d)) { return false; }
STUB(bool, dcl_iso_words, (OneCx *cx, const Dcl *d, DclIsoWords *out)) { TODO(cx); return false; }
STUB(TyAnswer, dcl_is_excused, (OneCx *cx, const Ty *t)) { return TY_NO; }
STUB(bool, dcl_predates_concurrency, (OneCx *cx, const Dcl *d)) { return false; }
STUB(DclIso, dcl_isolation, (OneCx *cx, const Dcl *d)) { TODO(cx); return (DclIso){.kind = DCL_ISO_UNKNOWN}; }
STUB(DclIso, dcl_override_base_iso, (OneCx *cx, const Dcl *d, const Dcl *base)) { (void)d; return dcl_isolation(cx, base); }
STUB(bool, dcl_is_shared_memory, (OneCx *cx, const Dcl *d)) { TODO(cx); return false; }
STUB(bool, dcl_is_older, (OneCx *cx, const Dcl *d, bool *known)) { TODO(cx); return *known = false; }
STUB(bool, dcl_isolation_only_warns, (OneCx *cx, const Dcl *d)) { TODO(cx); return false; }
STUB(bool, dcl_is_from_before_concurrency, (OneCx *cx, const Dcl *d)) { TODO(cx); return false; }
STUB(bool, dcl_uses_concurrency, (OneCx *cx, const Dcl *d)) { TODO(cx); return false; }
STUB(bool, dcl_params, (OneCx *cx, const Dcl *d, const DclParam **out, uint32_t *count)) { TODO(cx); return false; }
STUB(const Dcl *, dcl_self_param, (OneCx *cx, const Dcl *func)) { TODO(cx); return NULL; }
STUB(const Dcl *, dcl_add_fact,
     (OneCx *cx, const Dcl *like, const Ty *type, const GenSig *sig, const DclParam *params, uint32_t param_count,
      const TyRefKind *ref, DclIso iso)) {
    TODO(cx); return NULL;
}
STUB(bool, dcl_storage, (OneCx *cx, const Dcl *var_or_subscript, DclStorage *out)) { TODO(cx); return false; }
STUB(bool, dcl_init_fields, (OneCx *cx, const Dcl *type, DclList *out)) { TODO(cx); return false; }
STUB(bool, dcl_value_replaced, (const Dcl *field)) { return false; }
STUB(bool, dcl_has_init_accessor, (const Dcl *var)) { return false; }
STUB(bool, dcl_raw_layout, (OneCx *cx, const Dcl *type, DclRawLayout *out)) { TODO(cx); return false; }
STUB(const Dcl *, dcl_accessor, (OneCx *cx, const Dcl *var_or_subscript, DclAcc which)) { TODO(cx); return NULL; }
STUB(bool, dcl_sees_setter, (OneCx *cx, const Dcl *d)) { (void)d; TODO(cx); return false; }
STUB(bool, dcl_sees, (const Dcl *d, const Dcl *from)) { (void)d; (void)from; return true; }
STUB(bool, dcl_members, (OneCx *cx, const Dcl *type_or_ext, DclList *out)) { TODO(cx); return false; }
STUB(bool, dcl_protocol_closure, (OneCx *cx, const DclVec *start, DclVec *out)) { TODO(cx); return false; }
STUB(bool, dcl_refines, (OneCx *cx, const Dcl *proto, const Dcl *base, bool *known)) { TODO(cx); (void)proto; (void)base; *known = false; return false; }
STUB(void, dcl_forget, (OneCx *cx, const AstDecl *decl)) { (void)cx; (void)decl; }
STUB(void, dcl_ask_again, (OneCx *cx, bool complete)) { (void)cx; (void)complete; }
STUB(const Dcl *, dcl_library_c_decl, (OneCx *cx, const Dcl *near, StrView name)) { return NULL; }
STUB(const char *, dcl_skip_encoding, (const char *p)) { return NULL; }
STUB(bool, dcl_member_types, (OneCx *cx, const Dcl *type_or_ext, DclList *out)) { return dcl_members(cx, type_or_ext, out); }
/* Worlds that say what the members are have said this too. */
STUB(bool, dcl_assocs, (OneCx *cx, const Dcl *proto, DclList *out)) {
    DclList all;
    ONE_VEC(const Dcl *) found = {0};
    if (!dcl_members(cx, proto, &all)) return false;
    for (uint32_t i = 0; i < all.count; i++) {
        if (all.items[i]->kind == DCL_ASSOC) *ONE_PUSH(cx->arena, &found) = all.items[i];
    }
    *out = (DclList){found.items, found.count};
    return true;
}
STUB(bool, dcl_fields, (OneCx *cx, const Dcl *type, DclList *out)) { TODO(cx); return false; }
STUB(bool, dcl_cases, (OneCx *cx, const Dcl *type, DclList *out)) { TODO(cx); return false; }
STUB(bool, dcl_extensions, (OneCx *cx, const Dcl *type, DclList *out)) { TODO(cx); return false; }
STUB(bool, dcl_top_level, (OneCx *cx, uint32_t file, DclList *out)) { TODO(cx); return false; }
STUB(bool, dcl_script_waits, (OneCx *cx, uint32_t file)) { TODO(cx); return false; }
STUB(bool, dcl_is_script_variable, (const OneCx *cx, const Dcl *d)) { (void)cx; (void)d; return false; }
STUB(bool, dcl_vtable, (OneCx *cx, const Dcl *cls, const DclSlot **out, uint32_t *count)) { TODO(cx); return false; }
STUB(const Dcl *, dcl_override_base, (OneCx *cx, const Dcl *d, bool *known)) { TODO(cx); return NULL; }
STUB(bool, dcl_param_list, (const Dcl *d, const AstParam **params, uint32_t *count)) { return false; }
STUB(bool, dcl_overridden, (OneCx *cx, const Dcl *d, const Dcl **out)) { TODO(cx); return false; }
STUB(bool, dcl_override_fits, (OneCx *cx, const Dcl *d, const Dcl *base, bool *out)) { TODO(cx); return false; }
STUB(bool, dcl_requirements,
     (OneCx *cx, const Dcl *proto, const DclReq **out, uint32_t *count)) {
    TODO(cx); return false;
}
STUB(bool, dcl_protocols_in_build, (OneCx *cx, const Dcl *type, DclList *out)) { (void)type; *out = (DclList){0}; TODO(cx); return false; }
STUB(bool, dcl_conformances,
     (OneCx *cx, const Dcl *type, const DclConf *const **out, uint32_t *count)) {
    TODO(cx); return false;
}
STUB(bool, dcl_may_lack, (OneCx *cx, const Dcl *member, const Ty *base, const GenSig *sig)) {
    (void)member; (void)base; (void)sig;
    TODO(cx); return false;
}
STUB(bool, dcl_find_conformance,
     (OneCx *cx, const Dcl *type, const Dcl *proto, const DclConf **out)) {
    TODO(cx); return false;
}
STUB(bool, dcl_image_conformance,
     (OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl **where, bool *implied, bool *unavailable)) {
    TODO(cx); return false;
}
STUB(bool, dcl_default_witness, (OneCx *cx, const Dcl *req, DclWitness *out)) { TODO(cx); return false; }
STUB(bool, dcl_witness,
     (OneCx *cx, const DclConf *conf, const Dcl *requirement, DclWitness *out)) {
    TODO(cx); return false;
}
STUB(bool, dcl_late_witness, (OneCx *cx, const DclConf *conf, const Dcl *requirement, SrcLoc *at)) {
    TODO(cx); return false;
}
STUB(bool, dcl_lookup_top_operators, (OneCx *cx, const DclFile *file, StrView name, DclVec *out)) {
    (void)file; (void)name; (void)out;
    TODO(cx); return false;
}

#undef TODO
#define TODO(cx) (void)one_todo((cx), ONE_DESUGAR, ONE_CAP_BASE, one_no_loc(), __func__)

/* ---- expand.h ---- */

STUB(bool, one_choose_branches, (OneCx *cx, SourceFile *file)) { TODO(cx); return false; }
STUB(void, one_normal_forms, (OneCx *cx, SourceFile *file)) { TODO(cx); }
STUB(void, one_normal_body, (Arena *arena, AstDecl *decl)) { (void)arena; (void)decl; }
STUB(bool, one_expand_decls, (OneCx *cx, SourceFile *file, uint32_t index)) { TODO(cx); return false; }
STUB(bool, one_expand_body,
     (OneCx *cx, const Dcl *scope, AstStmt *const *stmts, uint32_t count, const Ty *builder, AstStmt *const **out,
      uint32_t *out_count)) {
    TODO(cx); return false;
}
STUB(const AstExpr *, one_expand_expr, (OneCx *cx, const Dcl *scope, const AstExpr *e, const Ty *type)) { TODO(cx); return NULL; }
STUB(void, one_expand_defaults, (OneCx *cx, const Dcl *func, AstDecl *d)) { TODO(cx); }
STUB(bool, one_expand_verify, (OneCx *cx, const SourceFile *file)) { TODO(cx); return false; }
STUB(bool, one_scan_caps, (OneCx *cx, const struct TtFile *file)) { TODO(cx); return false; }

#undef TODO
#define TODO(cx) (void)one_todo((cx), ONE_CHECK, ONE_CAP_BASE, one_no_loc(), __func__)

/* ---- tq.h ---- */

STUB(const TqApi *, tq_check_file, (OneCx *cx)) { TODO(cx); return NULL; }
STUB(bool, tq_found_no_error, (OneCx *cx)) { (void)cx; return true; }
STUB(const TqApi *, tq_check_body, (OneCx *cx, const Dcl *func)) { TODO(cx); return NULL; }
STUB(const TqApi *, tq_check_expr,
     (OneCx *cx, const AstExpr *e, const Ty *want, const Dcl *scope)) {
    TODO(cx); return NULL;
}
STUB(const Ty *, tq_infer_binding,
     (OneCx *cx, const AstDecl *var, uint32_t sub, const Dcl *scope)) {
    TODO(cx); return &unknown_ty;
}
STUB(bool, tq_in_progress, (OneCx *cx)) { (void)cx; return false; }
STUB(const Ty *, tq_default_type, (OneCx *cx, const Dcl *func, uint32_t number)) {
    const DclParam *params;
    uint32_t count;
    return dcl_params(cx, func, &params, &count) && number < count ? params[number].type : &unknown_ty;
}
STUB(bool, tq_opaque_choices,
     (OneCx *cx, const Dcl *owner, uint32_t index, const DclBehind **out, uint32_t *count)) { TODO(cx); return false; }
STUB(const char *, tq_last_gap, (OneCx *cx)) { return "nothing checks here"; }
STUB(const TqApi *, tq_from_script,
     (OneCx *cx, const char *text, const char **why)) {
    *why = "tq_from_script is not written yet"; TODO(cx); return NULL;
}

#undef TODO
#define TODO(cx) (void)one_todo((cx), ONE_TREE, ONE_CAP_BASE, one_no_loc(), __func__)

/* ---- tt.h ---- */

STUB(TtFile *, tt_build_file, (OneCx *cx, const struct TqApi *tq)) { TODO(cx); return NULL; }
STUB(TtBody *, tt_build_body, (OneCx *cx, const struct TqApi *tq, const Dcl *func)) { TODO(cx); return NULL; }
STUB(TtBody *, tt_build_value,
     (OneCx *cx, const struct TqApi *tq, const AstExpr *e, const Ty *want, const Dcl *scope)) {
    TODO(cx); return NULL;
}
STUB(TtExpr *, tt_convert,
     (OneCx *cx, TtExpr *e, const Ty *want, const GenSig *in, bool is_explicit)) {
    TODO(cx); return NULL;
}
STUB(TtExpr *, tt_expr, (OneCx *cx, TtExprKind kind, const Ty *ty, SrcLoc loc)) { TODO(cx); return NULL; }
STUB(TtStmt *, tt_stmt, (OneCx *cx, TtStmtKind kind, SrcLoc loc)) { TODO(cx); return NULL; }
STUB(uint32_t, tt_new_hole, (OneCx *cx)) { TODO(cx); return 0; }
STUB(bool, tt_verify_file, (OneCx *cx, TtFile *file)) { TODO(cx); return false; }
STUB(bool, tt_check_numbers, (OneCx *cx, const TtFile *file)) { TODO(cx); return false; }
STUB(bool, tt_may_need_constant, (OneCx *cx, const Dcl *d)) { return false; }
STUB(void, tt_find_own_constants, (OneCx *cx, const TtBody *body)) { }
STUB(bool, tt_check_numbers_in, (OneCx *cx, const TtBody *body)) { TODO(cx); return false; }
STUB(bool, tt_verify_body, (OneCx *cx, TtBody *body)) { TODO(cx); return false; }
STUB(void, tt_print_file, (OneCx *cx, OneText *out, const TtFile *file)) { one_text(out, "?"); TODO(cx); }
STUB(void, tt_print_body, (OneCx *cx, OneText *out, const TtBody *body)) { one_text(out, "?"); TODO(cx); }
STUB(void, tt_print_expr, (OneCx *cx, OneText *out, const TtExpr *e)) { one_text(out, "?"); TODO(cx); }
STUB(TtFile *, tt_parse,
     (OneCx *cx, const char *text, const char **why)) {
    *why = "tt_parse is not written yet"; TODO(cx); return NULL;
}

#undef TODO
#define TODO(cx) (void)one_todo((cx), ONE_LOWER, ONE_CAP_BASE, one_no_loc(), __func__)

/* ---- ir.h ---- */

__attribute__((weak)) const IrOpInfo ir_op_info[IR_OP_COUNT] = {
    [IR_OP_NONE] = {"none", "", "", "", 0},
#define IR_OP(ID, name, operands, results, attributes, flags) \
    [IR_##ID##_OP] = {#name, operands, results, attributes, IR_OPF_##flags},
#include "ir_ops.def"
};
__attribute__((weak)) const IrBuiltinInfo ir_builtins[IR_BI_COUNT] = {
    [IR_BI_NONE] = {"", "", "", 0, 0},
#define ONE_BUILTIN(ID, name, operands, results, who, flags) \
    [IR_BI_##ID] = {name, operands, results, IR_BI_##who, IR_BIF_##flags},
#include "builtins.def"
#undef ONE_BUILTIN
};

STUB(const IrSig *, ir_sig, (OneCx *cx, const IrSig *sig)) { TODO(cx); return NULL; }
STUB(const IrSig *, ir_sig_subst,
     (OneCx *cx, const IrSig *sig, const Substs *subs, const GenSig *in)) {
    TODO(cx); return NULL;
}
STUB(uint32_t, ir_sig_indirect_results, (const IrSig *sig)) { return 0; }
STUB(const IrSlotTy *, ir_arg_slot, (const IrSig *sig, uint32_t n)) { return NULL; }
STUB(bool, ir_may_call, (const IrInst *i)) { return false; }
STUB(bool, ir_may_suspend, (const IrInst *i)) { return false; }
STUB(bool, ir_may_yield, (const IrInst *i)) { return false; }
STUB(IrBuiltin, ir_find_builtin, (StrView name)) { return IR_BI_NONE; }
STUB(bool, ir_keypath_same, (const IrKeyPath *a, const IrKeyPath *b)) { return false; }
STUB(uint64_t, ir_keypath_hash, (const IrKeyPath *kp)) { return 0; }
STUB(IrModule *, ir_module_new, (OneCx *cx)) { TODO(cx); return NULL; }
STUB(IrFunc *, ir_func,
     (IrModule *m, const char *symbol, IrLinkage linkage, const IrSig *sig, const Dcl *decl)) {
    TODO(m->cx); return NULL;
}
STUB(IrFunc *, ir_find_func, (IrModule *m, const char *symbol)) { TODO(m->cx); return NULL; }
STUB(IrGlobal *, ir_global,
     (IrModule *m, const char *symbol, IrLinkage linkage, const Ty *ty, const Dcl *decl)) {
    TODO(m->cx); return NULL;
}
STUB(uint32_t, ir_add_keypath, (IrModule *m, const IrKeyPath *kp)) { TODO(m->cx); return 0; }
STUB(IrB, ir_builder, (IrFunc *f)) { TODO(f->module->cx); return (IrB){0}; }
STUB(IrBlock *, irb_block, (IrB *b)) { TODO(b->m->cx); return NULL; }
STUB(IrValue *, irb_param,
     (IrB *b, IrBlock *block, const Ty *ty, bool is_addr, IrOwn own)) {
    TODO(b->m->cx); return NULL;
}
STUB(void, irb_at, (IrB *b, IrBlock *block)) { TODO(b->m->cx); }
STUB(uint32_t, irb_new_opened, (IrB *b)) { TODO(b->m->cx); return 0; }
STUB(IrInst *, irb_inst,
     (IrB *b, IrOp op, IrValue *const *operands, uint32_t operand_count, const IrAttrs *at,
      const Ty *const *result_types, uint32_t result_count)) {
    TODO(b->m->cx); return NULL;
}
STUB(IrValue *, irb_alloc_stack, (IrB *b, const Ty *ty, const Dcl *var)) { TODO(b->m->cx); return NULL; }
STUB(void, irb_dealloc_stack, (IrB *b, IrValue *addr)) { TODO(b->m->cx); }
STUB(IrValue *, irb_alloc_box, (IrB *b, const Ty *ty, const Dcl *var)) { TODO(b->m->cx); return NULL; }
STUB(IrValue *, irb_project_box, (IrB *b, IrValue *box, const Ty *ty)) { TODO(b->m->cx); return NULL; }
STUB(IrValue *, irb_load, (IrB *b, IrValue *addr, uint32_t how)) { TODO(b->m->cx); return NULL; }
STUB(IrValue *, irb_load_borrow, (IrB *b, IrValue *addr)) { TODO(b->m->cx); return NULL; }
STUB(void, irb_store, (IrB *b, IrValue *value, IrValue *addr, uint32_t how)) { TODO(b->m->cx); }
STUB(void, irb_assign, (IrB *b, IrValue *value, IrValue *addr)) { TODO(b->m->cx); }
STUB(IrValue *, irb_mark_uninit, (IrB *b, IrValue *v, IrUninit kind, const Dcl *decl)) { TODO(b->m->cx); return NULL; }
STUB(void, irb_copy_addr, (IrB *b, IrValue *from, IrValue *to, uint32_t how)) { TODO(b->m->cx); }
STUB(void, irb_destroy_addr, (IrB *b, IrValue *addr)) { TODO(b->m->cx); }
STUB(IrValue *, irb_begin_access, (IrB *b, IrValue *addr, IrAccess kind, bool dynamic)) { TODO(b->m->cx); return NULL; }
STUB(void, irb_end_access, (IrB *b, IrValue *access)) { TODO(b->m->cx); }
STUB(IrValue *, irb_copy, (IrB *b, IrValue *v)) { TODO(b->m->cx); return NULL; }
STUB(void, irb_destroy, (IrB *b, IrValue *v)) { TODO(b->m->cx); }
STUB(IrValue *, irb_borrow, (IrB *b, IrValue *v)) { TODO(b->m->cx); return NULL; }
STUB(void, irb_end_borrow, (IrB *b, IrValue *v)) { TODO(b->m->cx); }
STUB(IrValue *, irb_int, (IrB *b, const Ty *builtin, int64_t value)) { TODO(b->m->cx); return NULL; }
STUB(IrValue *, irb_float, (IrB *b, const Ty *builtin, uint64_t bits)) { TODO(b->m->cx); return NULL; }
STUB(IrValue *, irb_string, (IrB *b, StrView bytes, IrStrKind kind)) { TODO(b->m->cx); return NULL; }
STUB(IrValue *, irb_func_ref, (IrB *b, IrFunc *f)) { TODO(b->m->cx); return NULL; }
STUB(IrValue *, irb_global_addr, (IrB *b, IrGlobal *g, bool may_need_init)) { TODO(b->m->cx); return NULL; }
STUB(IrValue *, irb_metatype, (IrB *b, const Ty *metatype)) { TODO(b->m->cx); return NULL; }
STUB(IrValue *, irb_index_addr, (IrB *b, IrValue *base, IrValue *n)) { TODO(b->m->cx); return NULL; }
STUB(IrValue *, irb_struct,
     (IrB *b, const Ty *ty, IrValue *const *fields, uint32_t count)) {
    TODO(b->m->cx); return NULL;
}
STUB(IrValue *, irb_field, (IrB *b, IrValue *base, const Dcl *field)) { TODO(b->m->cx); return NULL; }
STUB(const Dcl *, ir_list_link, (OneCx *cx, const DclList *fields, const Ty *self, const GenSig *sig)) { TODO(cx); return NULL; }
STUB(bool, irb_destroy_list, (IrB *b, const Dcl *link, IrValue *self)) { TODO(b->m->cx); return false; }
STUB(IrValue *, irb_tuple,
     (IrB *b, const Ty *ty, IrValue *const *elems, uint32_t count)) {
    TODO(b->m->cx); return NULL;
}
STUB(IrValue *, irb_elem, (IrB *b, IrValue *base, uint32_t index)) { TODO(b->m->cx); return NULL; }
STUB(IrValue *const *, irb_destructure, (IrB *b, IrValue *v, uint32_t *count)) { TODO(b->m->cx); return NULL; }
STUB(IrValue *, irb_enum,
     (IrB *b, const Ty *ty, const Dcl *the_case, IrValue *payload)) {
    TODO(b->m->cx); return NULL;
}
STUB(IrValue *, irb_apply,
     (IrB *b, IrValue *callee, const Substs *subs, IrValue *const *args, uint32_t arg_count, uint32_t flags)) {
    TODO(b->m->cx); return NULL;
}
STUB(void, irb_try_apply,
     (IrB *b, IrValue *callee, const Substs *subs, IrValue *const *args, uint32_t arg_count, uint32_t flags,
      IrBlock *normal, IrBlock *error)) {
    TODO(b->m->cx);
}
STUB(IrValue *, irb_partial_apply,
     (IrB *b, IrValue *callee, const Substs *subs, IrValue *isolation, IrValue *const *captures, uint32_t count,
      const IrSig *result, bool on_stack)) {
    TODO(b->m->cx); return NULL;
}
STUB(IrValue *, irb_builtin,
     (IrB *b, const char *name, const Substs *subs, const Ty *result, IrValue *const *args, uint32_t arg_count)) {
    TODO(b->m->cx); return NULL;
}
STUB(IrValue *, irb_cast, (IrB *b, IrOp op, IrValue *v, const Ty *to)) { TODO(b->m->cx); return NULL; }
STUB(void, irb_cond_fail, (IrB *b, IrValue *flag, const char *message)) { TODO(b->m->cx); }
STUB(void, irb_br, (IrB *b, IrBlock *to, IrValue *const *args, uint32_t count)) { TODO(b->m->cx); }
STUB(void, irb_cond_br, (IrB *b, IrValue *cond, IrBlock *yes, IrBlock *no)) { TODO(b->m->cx); }
STUB(void, irb_switch_enum,
     (IrB *b, IrValue *v, const IrCase *cases, IrBlock *const *blocks, uint32_t count)) {
    TODO(b->m->cx);
}
STUB(void, irb_return, (IrB *b, IrValue *v)) { TODO(b->m->cx); }
STUB(void, irb_return_all, (IrB *b, IrValue *const *values, uint32_t count)) { TODO(b->m->cx); }
STUB(void, irb_throw, (IrB *b, IrValue *error)) { TODO(b->m->cx); }
STUB(void, irb_unreachable, (IrB *b)) { TODO(b->m->cx); }
STUB(IrInst *, ir_insert_before,
     (IrInst *place, IrOp op, IrValue *const *operands, uint32_t operand_count, const IrAttrs *at,
      const Ty *const *result_types, uint32_t result_count)) {
    return NULL;
}
STUB(void, ir_remove, (IrInst *inst)) { }
STUB(void, ir_replace_uses, (IrFunc *f, IrValue *const *by)) { TODO(f->module->cx); }
STUB(void, ir_preds, (IrFunc *f)) { TODO(f->module->cx); }
STUB(IrBlock *const *, ir_order, (IrFunc *f, Arena *arena, uint32_t *count)) { TODO(f->module->cx); return NULL; }
STUB(IrDom *, ir_dom, (IrFunc *f, Arena *arena)) { TODO(f->module->cx); return NULL; }
STUB(bool, ir_dominates, (const IrDom *d, const IrBlock *a, const IrBlock *b)) { return false; }
STUB(bool, ir_verify_func, (IrModule *m, IrFunc *f)) { TODO(m->cx); return false; }
STUB(bool, ir_verify, (IrModule *m)) { TODO(m->cx); return false; }
STUB(void, tt_walk_body, (const TtVisit *v, const TtBody *b)) {}
STUB(void, tt_walk_stmt, (const TtVisit *v, const TtStmt *s)) {}
STUB(void, ir_race_body, (IrFunc *f, const TtBody *body)) {}
STUB(void, ir_race_return, (IrFunc *f, SrcLoc loc)) {}
STUB(void, ir_race_call, (IrFunc *f, IrRaceCall call)) {}
STUB(bool, ir_region_pass, (IrModule *m, IrFunc *f)) { TODO(m->cx); return false; }
STUB(bool, ir_init_pass, (IrModule *m, IrFunc *f)) { TODO(m->cx); return false; }
STUB(void, ir_print_sig, (OneText *out, const IrSig *sig)) { one_text(out, "?"); }
STUB(void, ir_print_func, (OneText *out, const IrFunc *f)) { one_text(out, "?"); }
STUB(void, ir_print, (OneText *out, const IrModule *m)) { one_text(out, "?"); }
STUB(IrModule *, ir_parse,
     (OneCx *cx, const char *text, const char **why)) {
    *why = "ir_parse is not written yet"; TODO(cx); return NULL;
}
STUB(const IrSig *, ir_parse_sig,
     (OneCx *cx, const char **text, const char **why)) {
    *why = "ir_parse_sig is not written yet"; TODO(cx); return NULL;
}

#undef TODO
#define TODO(cx) (void)one_todo((cx), ONE_LOWER, ONE_CAP_BASE, one_no_loc(), __func__)

/* ---- tl.h ---- */

STUB(TlClass, tl_class, (OneCx *cx, const Ty *lowered, const GenSig *sig)) { TODO(cx); return (TlClass){0}; }
STUB(const TlInfo *, tl_info, (OneCx *cx, const Ty *lowered, const GenSig *sig)) { TODO(cx); return NULL; }
STUB(bool, tl_may_not_escape, (OneCx *cx, const Ty *t, const GenSig *sig)) { TODO(cx); return true; }
STUB(const char *, tl_info_gap, (OneCx *cx, const Ty *lowered, const GenSig *sig)) { TODO(cx); return "no layouts here"; }
STUB(bool, tl_field_offset,
     (OneCx *cx, const Ty *aggregate, const Dcl *field, uint32_t index, const GenSig *in, uint32_t *offset)) {
    TODO(cx); return false;
}
STUB(bool, tl_parts,
     (OneCx *cx, const Ty *lowered, const GenSig *in, const Ty *const **types, uint32_t *count)) {
    TODO(cx); return false;
}
STUB(const TlEnum *, tl_enum, (OneCx *cx, const Ty *lowered, const GenSig *in)) { TODO(cx); return NULL; }
STUB(const Ty *, tl_layout_type, (OneCx *cx, const Ty *lowered)) { TODO(cx); return &unknown_ty; }
STUB(const Ty *, tl_field_type, (OneCx *cx, const Ty *t, const Dcl *field, const GenSig *in)) { TODO(cx); return &unknown_ty; }
STUB(TlPattern, tl_of_decl, (OneCx *cx, const Dcl *decl)) { TODO(cx); return (TlPattern){0}; }
STUB(TlPattern, tl_param, (OneCx *cx, TlPattern func, uint32_t index)) { TODO(cx); return (TlPattern){0}; }
STUB(TlPattern, tl_result, (OneCx *cx, TlPattern func)) { TODO(cx); return (TlPattern){0}; }
STUB(TlPattern, tl_elem, (OneCx *cx, TlPattern tuple, uint32_t index)) { TODO(cx); return (TlPattern){0}; }
STUB(TlPattern, tl_of_stored, (OneCx *cx, const Dcl *decl)) { TODO(cx); return (TlPattern){0}; }
STUB(TlPattern, tl_wrapped, (OneCx *cx, TlPattern optional)) { TODO(cx); return (TlPattern){0}; }
STUB(const Ty *, tl_lower, (OneCx *cx, const Ty *type, TlPattern pattern)) { TODO(cx); return &unknown_ty; }
STUB(const IrSig *, tl_sig_of, (OneCx *cx, TlFuncRef f)) { TODO(cx); return NULL; }
STUB(bool, tl_c_self, (OneCx *cx, const Dcl *d, uint32_t *at)) { TODO(cx); return false; }
STUB(const IrSig *, tl_sig_of_body, (OneCx *cx, const struct TtBody *body)) { TODO(cx); return NULL; }
STUB(const IrSig *, tl_sig_of_value, (OneCx *cx, const Ty *func_type, TlPattern pattern)) { TODO(cx); return NULL; }
STUB(const IrSig *, tl_sig_applied, (OneCx *cx, const IrSig *sig, uint32_t captures)) { TODO(cx); return NULL; }
STUB(bool, tl_same_abi, (OneCx *cx, const IrSig *a, const IrSig *b)) { TODO(cx); return false; }
STUB(bool, tl_override_slots, (OneCx *cx, TlFuncRef thunk, const TlSlotPair **pairs, uint32_t *count)) { TODO(cx); return false; }
STUB(bool, tl_capture, (OneCx *cx, uint32_t tt_capture_kind, const Ty *type, IrSlotTy *out)) { TODO(cx); return false; }

#undef TODO
#define TODO(cx) (void)one_todo((cx), ONE_EMIT, ONE_CAP_BASE, one_no_loc(), __func__)

/* ---- one_abi.h ---- */

STUB(bool, abi_explode,
     (OneCx *cx, const Ty *lowered, const GenSig *in, const AbiPiece **pieces, uint32_t *count)) {
    TODO(cx); return false;
}
STUB(const AbiCall *, abi_call, (OneCx *cx, const IrSig *sig)) { TODO(cx); return NULL; }
STUB(const AbiCall *, abi_call_with,
     (OneCx *cx, const IrSig *sig, const Substs *subs, const GenSig *in)) {
    TODO(cx); return NULL;
}
STUB(const AbiCall *, abi_foreign_call,
     (OneCx *cx, const IrSig *sig, bool variadic, uint32_t fixed_args)) {
    TODO(cx); return NULL;
}
STUB(void, abi_print, (OneText *out, const AbiCall *c)) { one_text(out, "?"); }
STUB(const AbiBox *, abi_context, (OneCx *cx, const AbiContext *plan)) { TODO(cx); return NULL; }

#undef TODO
#define TODO(cx) (void)one_todo((cx), ONE_DATA, ONE_CAP_BASE, one_no_loc(), __func__)

/* ---- sym.h ---- */

STUB(const char *, sym_func, (OneCx *cx, TlFuncRef f)) { TODO(cx); return NULL; }
STUB(const char *, sym_closure, (OneCx *cx, const struct TtBody *closure)) { TODO(cx); return NULL; }
STUB(const char *, sym_global, (OneCx *cx, const Dcl *var)) { TODO(cx); return NULL; }
STUB(const char *, sym_global_addressor, (OneCx *cx, const Dcl *var)) { TODO(cx); return NULL; }
STUB(const char *, sym_global_token, (OneCx *cx, const Dcl *var)) { TODO(cx); return NULL; }
STUB(const char *, sym_global_once, (OneCx *cx, const Dcl *var)) { TODO(cx); return NULL; }
STUB(const char *, sym_witness, (OneCx *cx, const DclConf *conf, const Dcl *requirement)) { TODO(cx); return NULL; }
STUB(const char *, sym_vtable_thunk, (OneCx *cx, const Dcl *func, const Dcl *base)) { TODO(cx); return NULL; }
STUB(const char *, sym_reabstraction,
     (OneCx *cx, const IrSig *from, const IrSig *to, const GenSig *sig, const Ty *actor)) {
    TODO(cx); return NULL;
}
STUB(const char *, sym_partial_apply, (OneCx *cx, const char *callee, uint32_t number)) { TODO(cx); return NULL; }
STUB(const char *, sym_method_descriptor, (OneCx *cx, const Dcl *func, bool allocating)) { TODO(cx); return NULL; }
STUB(const char *, sym_dispatch_thunk, (OneCx *cx, const Dcl *func, bool allocating)) { TODO(cx); return NULL; }
STUB(const char *, sym_field_offset, (OneCx *cx, const Dcl *field)) { TODO(cx); return NULL; }
STUB(const char *, sym_async_pointer, (OneCx *cx, const char *func)) { TODO(cx); return NULL; }
STUB(const char *, sym_objc_class, (OneCx *cx, const Dcl *cls)) { TODO(cx); return NULL; }
STUB(const char *, sym_old_class, (OneCx *cx, const Dcl *cls, bool generic)) { TODO(cx); return NULL; }
STUB(const char *, sym_source_name, (OneCx *cx, StrView name)) { TODO(cx); return arena_copy_bytes(cx->arena, name.ptr, name.len); }
STUB(const char *, sym_metadata, (OneCx *cx, const Dcl *type)) { TODO(cx); return NULL; }
STUB(const char *, sym_metadata_accessor, (OneCx *cx, const Dcl *type)) { TODO(cx); return NULL; }
STUB(const char *, sym_metadata_pattern, (OneCx *cx, const Dcl *type)) { TODO(cx); return NULL; }
STUB(const char *, sym_class_stub, (OneCx *cx, const Dcl *cls)) { TODO(cx); return NULL; }
STUB(bool, sym_may_change_above, (OneCx *cx, const Dcl *type)) { TODO(cx); return false; }
STUB(bool, sym_is_linked_late, (OneCx *cx, const Dcl *cls, bool *yes)) { TODO(cx); return false; }
STUB(bool, sym_has_pattern, (OneCx *cx, const Dcl *type)) { (void)type; TODO(cx); return false; }
STUB(const char *, sym_metadata_access, (OneCx *cx, const Ty *type)) { TODO(cx); return NULL; }
STUB(const char *, sym_conformance, (OneCx *cx, const DclConf *conf)) { TODO(cx); return NULL; }
STUB(const char *, sym_witness_table, (OneCx *cx, const DclConf *conf)) { TODO(cx); return NULL; }
STUB(bool, sym_conditions, (OneCx *cx, const DclConf *conf, const SymCondition **out, uint32_t *count)) {
    TODO(cx);
    *out = NULL;
    *count = 0;
    return false;
}
STUB(const char *, sym_witness_table_access, (OneCx *cx, const Conf *conf)) { TODO(cx); return NULL; }
STUB(const char *, sym_protocol, (OneCx *cx, const Dcl *proto)) { TODO(cx); return NULL; }
STUB(const char *, sym_opaque_descriptor, (OneCx *cx, const Dcl *owner, uint32_t index)) { TODO(cx); return NULL; }
STUB(const char *, sym_keypath_accessor,
     (OneCx *cx, const IrKeyPath *path, uint32_t part, uint32_t which)) {
    TODO(cx); return NULL;
}
STUB(const char *, sym_back_deploy_copy, (OneCx *cx, const Dcl *func)) { TODO(cx); return NULL; }
STUB(const char *, sym_enum_case, (OneCx *cx, const Dcl *the_case)) { TODO(cx); return NULL; }
STUB(const char *, sym_requirement, (OneCx *cx, const Dcl *proto, const DclReq *req)) { TODO(cx); return NULL; }
STUB(const char *, sym_back_deploy, (OneCx *cx, const Dcl *func)) { TODO(cx); return NULL; }
STUB(const char *, sym_foreign, (OneCx *cx, const Dcl *func)) { TODO(cx); return NULL; }
STUB(bool, sym_link, (OneCx *cx, TlFuncRef f, SymLink *out)) { TODO(cx); return false; }
STUB(uint32_t, sym_since, (OneCx *cx, const Dcl *d)) { return 0; }
STUB(uint32_t, sym_conformance_since, (OneCx *cx, const DclConf *conf)) { return 0; }
STUB(bool, sym_link_data, (OneCx *cx, const Dcl *d, const DclConf *conf, SymLink *out)) { TODO(cx); return false; }

#undef TODO
#define TODO(cx) (void)one_todo((cx), ONE_LOWER, ONE_CAP_BASE, one_no_loc(), __func__)

/* ---- cbody.h ---- */

STUB(const CbBody *, cb_parse, (OneCx *cx, const Dcl *func)) { TODO(cx); return NULL; }
STUB(bool, cb_lower, (IrModule *m, IrFunc *f, const CbBody *body)) { TODO(m->cx); return false; }
STUB(bool, dcl_c_text, (OneCx *cx, const Dcl *near, StrView name, CbSpace space, CbText *out)) {
    TODO(cx); return false;
}
STUB(uint32_t, dcl_c_overloads, (OneCx *cx, const Dcl *near, StrView name, const StrView **names)) { TODO(cx); return 0; }
STUB(const Dcl *, dcl_c_decl, (OneCx *cx, const Dcl *near, StrView name)) { TODO(cx); return NULL; }

#undef TODO
#define TODO(cx) (void)one_todo((cx), ONE_OBJECT, ONE_CAP_BASE, one_no_loc(), __func__)

/* ---- pipe.h ---- */

STUB(OneModule *, pipe_open,
     (const OneOptions *options, const OneInput *files, uint32_t file_count, const char **why)) {
    *why = "pipe_open is not written yet"; return NULL;
}
STUB(void, pipe_close, (OneModule *m)) { }
STUB(void, tt_const_cache_init, (OneModule *m)) { (void)m; }
STUB(void, tt_const_cache_free, (OneModule *m)) { (void)m; }
STUB(PipeResult, pipe_emit_file,
     (OneModule *m, uint32_t file, const char *out_path, char *why, size_t why_size)) {
    if (why && why_size) snprintf(why, why_size, "%s is not written yet", __func__);
    return PIPE_REFUSED;
}
STUB(bool, pipe_report_to, (OneModule *m, const char *to)) { return false; }
STUB(bool, pipe_dump,
     (OneModule *m, uint32_t file, const char *what, OneText *out)) {
    one_text(out, "?"); return false;
}
STUB(PipeResult, pipe_from_text,
     (const OneOptions *options, const char *what, const char *text, const char *out_path, char *why,
      size_t why_size)) {
    if (why && why_size) snprintf(why, why_size, "%s is not written yet", __func__);
    return PIPE_REFUSED;
}

STUB(const Dcl *, dcl_default_owner, (OneCx *cx, const Dcl *func)) { return func; }
STUB(bool, dl_inherited_init,
     (OneCx *cx, const Dcl *init, const Dcl *base, const GenSig **sig, const Substs **subs)) {
    TODO(cx); return false;
}
STUB(const Substs *, dl_default_substs,
     (OneCx *cx, const Dcl *init, const Dcl *owner, const Substs *use, const GenSig *in)) {
    TODO(cx); return NULL;
}
STUB(bool, dcl_inherits_init, (OneCx *cx, const Dcl *own, const Dcl *init)) { return false; }
STUB(void, dcl_give_local_type, (OneCx *cx, const Dcl *d, const Ty *type)) { TODO(cx); }
STUB(const Dcl *, dcl_image_decl, (OneCx *cx, SdkDeclId id)) { return NULL; }
STUB(const char *, dcl_image_entity, (OneCx *cx, const Dcl *d)) { return NULL; }
STUB(const char *, dcl_image_symbol, (OneCx *cx, const Dcl *d, SdkSymbolKind kind)) { (void)kind; return NULL; }
STUB(SdkImage *, dcl_sdk_image, (OneCx *cx)) { return NULL; }
STUB(SdkImage *, dcl_peek_sdk_image, (OneCx *cx)) { return NULL; }
STUB(void, dcl_find_overlays, (OneCx *cx, DclFile *file)) { }      /* no image, no pairs */
STUB(const SdkScope *, dcl_image_scope, (OneCx *cx)) { return NULL; }
STUB(bool, dcl_image_has_all_imports, (OneCx *cx)) { return false; }
STUB(const char *, dcl_platform_folder, (Arena *arena, const char *sdk)) { return NULL; }
STUB(bool, dcl_image_imports_part, (OneCx *cx, SdkModuleId id)) { return false; }
STUB(bool, dcl_header_has_class, (OneCx *cx, StrView name)) { return false; }
STUB(ModuleDefines, dcl_module_defines, (OneCx *cx, const char *symbol, uint32_t *since)) { return MODULE_DEFINES_UNKNOWN; }
STUB(bool, dcl_image_has_exports_of, (OneCx *cx, const Dcl *d)) { (void)cx; (void)d; return false; }
STUB(uint32_t, dcl_built_in, (OneCx *cx, const Dcl *d)) { return 0; }
STUB(bool, dcl_library_default, (OneCx *cx, const DclConf *conf, const Dcl *requirement, DclWitness *out)) { return false; }
STUB(bool, dcl_inline_default, (OneCx *cx, const DclConf *conf, const Dcl *requirement, DclWitness *out)) { return false; }
STUB(bool, dcl_keeps_boxes, (OneCx *cx, const Dcl *d)) { return false; }
STUB(bool, dcl_image_sees, (OneCx *cx, const Dcl *from, const Dcl *d)) { return true; }
STUB(bool, sym_rt_thunks, (OneCx *cx, struct RtEmit *e, const Dcl *cls, SrcLoc loc)) { TODO(cx); return false; }
STUB(bool, dcl_top_named, (OneCx *cx, uint32_t file, StrView name, DclList *out)) { TODO(cx); return false; }
STUB(bool, dcl_main_waits, (const SourceFile *source)) { return false; }
STUB(void, dcl_note_named, (OneCx *cx, const AstType *type, const Dcl *meant)) { }
STUB(bool, dcl_macros, (OneCx *cx, uint32_t file, StrView module, StrView name, bool freestanding, DclList *out)) { TODO(cx); return false; }
STUB(bool, dcl_macros_of, (OneCx *cx, const Dcl *scope, StrView module, StrView name, bool freestanding, DclList *out)) { TODO(cx); return false; }
STUB(void, dcl_mark_derived, (OneCx *cx, const AstDecl *member)) { TODO(cx); }
STUB(bool, dcl_image_is_linked, (OneCx *cx, SdkModuleId id)) { TODO(cx); return false; }
STUB(bool, sym_c_bytes, (OneCx *cx, const Dcl *type, const SymBytes **out, uint32_t *count)) { (void)cx; (void)type; (void)out; (void)count; return false; }
STUB(void, sym_rt_members, (OneCx *cx, struct RtEmit *e)) { (void)cx; (void)e; }
STUB(const GenSig *, sym_rt_members_in, (OneCx *cx, const GenSig *sig)) { (void)cx; (void)sig; return NULL; }
STUB(void, sym_rt_names, (OneCx *cx, struct RtEmit *e)) { }
STUB(const char *, sym_rt_why, (OneCx *cx)) { return "nothing makes types of records here"; }
STUB(void, tq_close, (OneCx *cx)) { }
STUB(void, tq_close_module, (OneModule *module)) { }
STUB(bool, dl_is_root_class_object_method, (OneCx *cx, const Ty *inst, const Dcl *d)) { (void)cx; (void)inst; (void)d; return false; }
STUB(bool, dcl_matches_objc_req, (OneCx *cx, const Dcl *cls, const Dcl *d, const Dcl *req, bool inherited)) { (void)cx; (void)cls; (void)d; (void)req; (void)inherited; return false; }

/* ---- ck.h: nothing is found wrong ---- */

STUB(bool, ck_error_at, (OneCx *cx, const char *place, SrcLoc loc, const char *id, const char *fmt, ...)) { TODO(cx); return false; }
STUB(void, ck_marks, (OneCx *cx, SourceFile *source)) { }
STUB(void, ck_local_names, (OneCx *cx, SourceFile *source)) { }
STUB(void, ck_places, (OneCx *cx, SourceFile *source)) { }
STUB(bool, ck_file, (OneCx *cx)) { return true; }
STUB(void, ck_written, (OneCx *cx)) { }
STUB(void, ck_check_arguments, (OneCx *cx, const AstType *t, const Dcl *d, const Dcl *from)) { }
STUB(void, ck_unfound, (OneCx *cx, const AstExpr *use, const Dcl *owner, bool in_closure)) { }
STUB(bool, ck_use, (OneCx *cx, const Dcl *d, const Dcl *from, uint32_t file, SrcLoc loc)) { return true; }
STUB(bool, ck_is_written, (OneCx *cx, const Dcl *d)) { return false; }
STUB(bool, ck_check_available, (OneCx *cx, const Dcl *d, const Dcl *from, SrcLoc loc)) { return true; }
STUB(SrcLoc, ck_loc, (OneCx *cx, const Dcl *d)) { return d->loc; }
STUB(const char *, ck_type_text, (OneCx *cx, const Ty *t)) { return ""; }
STUB(const char *, ck_name, (OneCx *cx, const Dcl *d)) { return ""; }
