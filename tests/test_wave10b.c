/*
 * test_wave10b.c — Emit W10BLib.o (macOS), W10BScript.o (macOS), and W10BScript_ios.o (iOS Sim)
 *                  exercising ALL 5 Wave-10B capabilities:
 *   1. Classes, aliasing, subclassing & vtable override dispatch
 *   2. Any existential boxing, as?, as!, is & print(Any)
 *   3. any P protocol existential boxing & witness table dispatch
 *   4. KeyPath read/write (swift_getKeyPath / swift_getAtKeyPath / swift_setAtWritableKeyPath)
 *   5. Generic RLYT fixed/opaque POD & ARC value types (Date/UUID/URL/CGPoint/CGSize/CGRect/Coord)
 */
#include "codegen_fn.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Tiny AST builders ---- */
static CgExpr *mk_expr(CgExprKind k, CgType ty) {
    CgExpr *e = calloc(1, sizeof(CgExpr));
    e->kind = k; e->type = ty;
    return e;
}
static CgStmt *mk_stmt(CgStmtKind k) {
    CgStmt *s = calloc(1, sizeof(CgStmt));
    s->kind = k;
    return s;
}
static CgExpr *e_int(int64_t v) { CgExpr *e = mk_expr(CG_EXPR_INT_LIT, cg_ty_int()); e->u.int_val = v; return e; }
static CgExpr *e_dbl(double v)  { CgExpr *e = mk_expr(CG_EXPR_DOUBLE_LIT, cg_ty_double()); e->u.double_val = v; return e; }
static CgExpr *e_bool(bool v)   { CgExpr *e = mk_expr(CG_EXPR_BOOL_LIT, cg_ty_bool()); e->u.bool_val = v; return e; }
static CgExpr *e_str(const char *s) {
    CgExpr *e = mk_expr(CG_EXPR_STRING_LIT, cg_ty_string());
    e->u.str_val.ptr = s; e->u.str_val.len = strlen(s);
    return e;
}
static CgExpr *e_var(const char *n, CgType ty) { CgExpr *e = mk_expr(CG_EXPR_VAR, ty); e->u.var_name = n; return e; }
static CgExpr *e_self(CgType ty) { return mk_expr(CG_EXPR_SELF, ty); }
static CgExpr *e_field(CgExpr *base, const char *fn, CgType fty) {
    CgExpr *e = mk_expr(CG_EXPR_FIELD, fty);
    e->u.field.base = base; e->u.field.field_name = fn;
    return e;
}
static CgExpr *e_bin(CgBinOp op, CgExpr *l, CgExpr *r, CgType ty) {
    CgExpr *e = mk_expr(CG_EXPR_BINOP, ty);
    e->u.binop.op = op; e->u.binop.lhs = l; e->u.binop.rhs = r;
    return e;
}
static CgExpr *e_sinit(const CgModule *mod, int sidx, CgExpr **args, int nargs) {
    CgExpr *e = mk_expr(CG_EXPR_STRUCT_INIT, cg_ty_struct(mod, sidx));
    e->u.struct_init.struct_idx = sidx; e->u.struct_init.nargs = nargs;
    for (int i = 0; i < nargs; i++) e->u.struct_init.args[i] = args[i];
    return e;
}
static CgExpr *e_cinit(int cidx, CgExpr **args, int nargs) {
    CgExpr *e = mk_expr(CG_EXPR_CLASS_INIT, cg_ty_class(cidx));
    e->u.class_init.class_idx = cidx; e->u.class_init.nargs = nargs;
    for (int i = 0; i < nargs; i++) e->u.class_init.args[i] = args[i];
    return e;
}
static CgExpr *e_cfield(CgExpr *base, const char *fn, CgType fty) {
    CgExpr *e = mk_expr(CG_EXPR_CLASS_FIELD, fty);
    e->u.class_field.base = base; e->u.class_field.field_name = fn;
    return e;
}
static CgExpr *e_cmcall_var(const char *var_name, int cidx, const char *mname, CgType ret,
                            CgExpr **args, const CgType *atys, int nargs) {
    CgExpr *e = mk_expr(CG_EXPR_CLASS_METHOD_CALL, ret);
    e->u.class_method_call.target_var = var_name;
    e->u.class_method_call.class_idx = cidx;
    e->u.class_method_call.method_name = mname;
    e->u.class_method_call.ret_ty = ret;
    e->u.class_method_call.nargs = nargs;
    for (int i = 0; i < nargs; i++) {
        e->u.class_method_call.args[i] = args[i];
        e->u.class_method_call.arg_tys[i] = atys[i];
    }
    return e;
}
static CgExpr *e_box_any(CgExpr *src) {
    CgExpr *e = mk_expr(CG_EXPR_BOX_ANY, cg_ty_any());
    e->u.box_any.src = src;
    return e;
}
static CgExpr *e_cast_opt(const CgModule *mod, CgExpr *src, CgType tgt) {
    CgExpr *e = mk_expr(CG_EXPR_CAST_AS_OPT, cg_ty_optional_any(mod, tgt));
    e->u.dyn_cast.src = src; e->u.dyn_cast.target_ty = tgt;
    return e;
}
static CgExpr *e_cast_force(CgExpr *src, CgType tgt) {
    CgExpr *e = mk_expr(CG_EXPR_CAST_AS_FORCE, tgt);
    e->u.dyn_cast.src = src; e->u.dyn_cast.target_ty = tgt;
    return e;
}
static CgExpr *e_cast_is(CgExpr *src, CgType tgt) {
    CgExpr *e = mk_expr(CG_EXPR_CAST_IS, cg_ty_bool());
    e->u.dyn_cast.src = src; e->u.dyn_cast.target_ty = tgt;
    return e;
}
static CgExpr *e_box_proto(CgExpr *src, int pidx, const char *wp_sym) {
    CgExpr *e = mk_expr(CG_EXPR_BOX_PROTO, cg_ty_proto_exist(pidx));
    e->u.box_proto.src = src; e->u.box_proto.proto_idx = pidx; e->u.box_proto.witness_sym = wp_sym;
    return e;
}
static CgExpr *e_proto_call(CgExpr *exist, int pidx, int slot, CgType ret,
                            CgExpr **args, const CgType *atys, int nargs) {
    CgExpr *e = mk_expr(CG_EXPR_PROTO_CALL, ret);
    e->u.proto_call.existential = exist;
    e->u.proto_call.proto_idx = pidx;
    e->u.proto_call.slot_idx = slot;
    e->u.proto_call.ret_ty = ret;
    e->u.proto_call.nargs = nargs;
    for (int i = 0; i < nargs; i++) {
        e->u.proto_call.args[i] = args[i];
        e->u.proto_call.arg_tys[i] = atys[i];
    }
    return e;
}
static CgExpr *e_kp_read(CgExpr *root, const char *fn, CgType fty, bool writable) {
    CgExpr *e = mk_expr(CG_EXPR_KEYPATH_READ, fty);
    e->u.kp_read.root = root; e->u.kp_read.field_name = fn; e->u.kp_read.is_writable = writable;
    return e;
}
static CgExpr *e_print1(CgExpr *a) {
    CgExpr *e = mk_expr(CG_EXPR_PRINT, cg_ty_void());
    e->u.print_call.args[0] = a; e->u.print_call.arg_tys[0] = a->type; e->u.print_call.nargs = 1;
    return e;
}
static CgExpr *e_print2(CgExpr *a, CgExpr *b) {
    CgExpr *e = mk_expr(CG_EXPR_PRINT, cg_ty_void());
    e->u.print_call.args[0] = a; e->u.print_call.arg_tys[0] = a->type;
    e->u.print_call.args[1] = b; e->u.print_call.arg_tys[1] = b->type;
    e->u.print_call.nargs = 2;
    return e;
}
static CgExpr *e_str_count(CgExpr *s) {
    CgExpr *e = mk_expr(CG_EXPR_STRING_COUNT, cg_ty_int());
    e->u.str_operand = s;
    return e;
}
static CgExpr *e_coalesce(CgExpr *opt, CgExpr *fb) {
    CgExpr *e = mk_expr(CG_EXPR_COALESCE, fb->type);
    e->u.coalesce.opt = opt; e->u.coalesce.fallback = fb;
    return e;
}
static CgExpr *e_call(const char *sym, CgType ret, CgExpr **args, const CgType *atys, int nargs) {
    CgExpr *e = mk_expr(CG_EXPR_CALL, ret);
    e->u.call.sym = sym; e->u.call.ret_ty = ret; e->u.call.nargs = nargs;
    for (int i = 0; i < nargs; i++) { e->u.call.args[i] = args[i]; e->u.call.arg_tys[i] = atys[i]; }
    return e;
}

static CgStmt *s_block(CgStmt **list, int n) {
    CgStmt *s = mk_stmt(CG_STMT_BLOCK);
    s->u.block.stmts = calloc((size_t)(n ? n : 1), sizeof(CgStmt *));
    for (int i = 0; i < n; i++) s->u.block.stmts[i] = list[i];
    s->u.block.count = n;
    return s;
}
static CgStmt *s_var(const char *n, CgType ty, CgExpr *init) {
    CgStmt *s = mk_stmt(CG_STMT_VAR);
    s->u.var_decl.name = n; s->u.var_decl.type = ty; s->u.var_decl.init = init; s->u.var_decl.is_var = true;
    return s;
}
static CgStmt *s_assign(const char *vn, CgExpr *rhs) {
    CgStmt *s = mk_stmt(CG_STMT_ASSIGN);
    s->u.assign.var_name = vn; s->u.assign.rhs = rhs;
    return s;
}
static CgStmt *s_cset_self(const char *fn, CgExpr *rhs) {
    CgStmt *s = mk_stmt(CG_STMT_CLASS_FIELD_SET);
    s->u.class_field_set.is_self = true; s->u.class_field_set.class_idx = -1;
    s->u.class_field_set.field_name = fn; s->u.class_field_set.rhs = rhs;
    return s;
}
static CgStmt *s_cset_var(const char *vn, int cidx, const char *fn, CgExpr *rhs) {
    CgStmt *s = mk_stmt(CG_STMT_CLASS_FIELD_SET);
    s->u.class_field_set.var_name = vn; s->u.class_field_set.class_idx = cidx;
    s->u.class_field_set.field_name = fn; s->u.class_field_set.rhs = rhs;
    return s;
}
static CgStmt *s_kp_write(const char *vn, int sidx, const char *fn, CgExpr *rhs) {
    CgStmt *s = mk_stmt(CG_STMT_KEYPATH_WRITE);
    s->u.kp_write.var_name = vn; s->u.kp_write.struct_idx = sidx;
    s->u.kp_write.field_name = fn; s->u.kp_write.rhs = rhs;
    return s;
}
static CgStmt *s_expr(CgExpr *e) { CgStmt *s = mk_stmt(CG_STMT_EXPR); s->u.expr = e; return s; }
static CgStmt *s_ret(CgExpr *e)  { CgStmt *s = mk_stmt(CG_STMT_RETURN); s->u.ret_expr = e; return s; }
static CgStmt *s_for(const char *it, CgExpr *lo, CgExpr *hi, CgStmt *body) {
    CgStmt *s = mk_stmt(CG_STMT_FOR_RANGE);
    s->u.for_range.iter_name = it; s->u.for_range.start = lo; s->u.for_range.end = hi;
    s->u.for_range.inclusive = false; s->u.for_range.body = body;
    return s;
}
static CgStmt *s_if_let(const char *bn, CgExpr *opt, CgStmt *th, CgStmt *el) {
    CgStmt *s = mk_stmt(CG_STMT_IF_LET);
    s->u.if_let.bind_name = bn; s->u.if_let.opt_expr = opt;
    s->u.if_let.then_br = th; s->u.if_let.else_br = el;
    return s;
}

typedef struct {
    int point_idx;
    int record_idx;
    int card_idx;
    int base_idx;
    int sub_idx;
    int counter_idx;
    int proto_idx;
    char card_wp[CG_SYM_CAP];
    int date_idx, uuid_idx, url_idx, cgpoint_idx, cgsize_idx, cgrect_idx, coord_idx;
} W10BTypes;

static void register_all_types(CgModule *mod, W10BTypes *T) {
    cg_fn_clear_ext_registry(mod);

    /* Struct Point { var x: Int; var y: Int } */
    CgStructDesc sp; memset(&sp, 0, sizeof(sp));
    sp.name = "Point"; sp.is_public = true;
    sp.fields[0] = (CgField){ "x", cg_ty_int(), 0, true };
    sp.fields[1] = (CgField){ "y", cg_ty_int(), 0, true };
    sp.nfields = 2;
    T->point_idx = cg_mod_add_struct(mod, &sp);
    cg_emit_struct_accessors(mod, T->point_idx);
    cg_fn_emit_struct_metadata(mod, T->point_idx);

    /* Struct Record { var id: Int; var name: String } (nontrivial!) */
    CgStructDesc sr; memset(&sr, 0, sizeof(sr));
    sr.name = "Record"; sr.is_public = true;
    sr.fields[0] = (CgField){ "id", cg_ty_int(), 0, true };
    sr.fields[1] = (CgField){ "name", cg_ty_string(), 0, true };
    sr.nfields = 2;
    T->record_idx = cg_mod_add_struct(mod, &sr);
    cg_emit_struct_accessors(mod, T->record_idx);
    cg_fn_emit_struct_metadata(mod, T->record_idx);

    /* Struct Card { var base: Int } conforming to Scorable */
    CgStructDesc sc; memset(&sc, 0, sizeof(sc));
    sc.name = "Card"; sc.is_public = true;
    sc.fields[0] = (CgField){ "base", cg_ty_int(), 0, true };
    sc.nfields = 1;
    T->card_idx = cg_mod_add_struct(mod, &sc);
    cg_emit_struct_accessors(mod, T->card_idx);
    cg_fn_emit_struct_metadata(mod, T->card_idx);

    /* Class Base { var x: Int; func val() -> Int { return x } } */
    CgClassDesc cb; memset(&cb, 0, sizeof(cb));
    cb.name = "Base"; cb.super_class_idx = -1; cb.is_public = true;
    cb.fields[0] = (CgField){ "x", cg_ty_int(), 0, true };
    cb.nfields = 1;
    cb.methods[0] = (CgClassMethodDesc){
        .name = "val", .nparams = 0, .ret_ty = cg_ty_int(),
        .body = s_ret(e_cfield(e_self(cg_ty_class(0)), "x", cg_ty_int())),
    };
    cb.nmethods = 1;
    T->base_idx = cg_fn_add_class(mod, &cb);
    cg_emit_class(mod, T->base_idx);

    /* Class Sub: Base { var y: Int; var tag: String; override func val() -> Int { return x + y * 10 } } */
    CgClassDesc csub; memset(&csub, 0, sizeof(csub));
    csub.name = "Sub"; csub.super_class_idx = T->base_idx; csub.is_public = true;
    csub.fields[0] = (CgField){ "y", cg_ty_int(), 0, true };
    csub.fields[1] = (CgField){ "tag", cg_ty_string(), 0, true };
    csub.nfields = 2;
    CgExpr *sub_val_body = e_bin(CG_OP_ADD,
        e_cfield(e_self(cg_ty_class(T->base_idx + 1)), "x", cg_ty_int()),
        e_bin(CG_OP_MUL, e_cfield(e_self(cg_ty_class(T->base_idx + 1)), "y", cg_ty_int()), e_int(10), cg_ty_int()),
        cg_ty_int());
    csub.methods[0] = (CgClassMethodDesc){
        .name = "val", .nparams = 0, .ret_ty = cg_ty_int(), .is_override = true,
        .body = s_ret(sub_val_body),
    };
    csub.methods[1] = (CgClassMethodDesc){
        .name = "tagLen", .nparams = 0, .ret_ty = cg_ty_int(),
        .body = s_ret(e_str_count(e_cfield(e_self(cg_ty_class(T->base_idx + 1)), "tag", cg_ty_string()))),
    };
    csub.nmethods = 2;
    T->sub_idx = cg_fn_add_class(mod, &csub);
    cg_emit_class(mod, T->sub_idx);

    /* Final class Counter { var count: Int; var label: String; func bump(_ d: Int) -> Int } */
    CgClassDesc ccnt; memset(&ccnt, 0, sizeof(ccnt));
    ccnt.name = "Counter"; ccnt.super_class_idx = -1; ccnt.is_final = true; ccnt.is_public = true;
    ccnt.fields[0] = (CgField){ "count", cg_ty_int(), 0, true };
    ccnt.fields[1] = (CgField){ "label", cg_ty_string(), 0, true };
    ccnt.nfields = 2;
    int cnt_idx = cg_fn_add_class(mod, &ccnt);
    T->counter_idx = cnt_idx;
    /* Re-register with method referencing cnt_idx cleanly */
    ccnt.methods[0] = (CgClassMethodDesc){
        .name = "bump",
        .params = { { "d", NULL, cg_ty_int() } },
        .nparams = 1,
        .ret_ty = cg_ty_int(),
        .is_final = true,
        .body = s_block((CgStmt *[]){
            s_cset_self("count", e_bin(CG_OP_ADD, e_cfield(e_self(cg_ty_class(cnt_idx)), "count", cg_ty_int()),
                                       e_var("d", cg_ty_int()), cg_ty_int())),
            s_ret(e_cfield(e_self(cg_ty_class(cnt_idx)), "count", cg_ty_int())),
        }, 2),
    };
    ccnt.nmethods = 1;
    T->counter_idx = cg_fn_add_class(mod, &ccnt);
    cg_emit_class(mod, T->counter_idx);

    /* Protocol Scorable { func score(_ bonus: Int) -> Int } */
    CgFnProtoDesc pd; memset(&pd, 0, sizeof(pd));
    pd.name = "Scorable"; pd.num_requirements = 1; pd.req_names[0] = "score";
    T->proto_idx = cg_fn_add_proto(mod, &pd);

    /* Emit Card's witness thunk: (x0=bonus, x1=meta, x2=wt, x20=&Card) -> base * 2 + bonus */
    CgFuncDesc wt_fn; memset(&wt_fn, 0, sizeof(wt_fn));
    wt_fn.name = "card_score_tw";
    wt_fn.mangled_sym = "_$sW10B_Card_Scorable_scoreTW";
    wt_fn.params[0] = (CgParam){ "bonus", NULL, cg_ty_int() };
    wt_fn.nparams = 1;
    wt_fn.ret_ty = cg_ty_int();
    wt_fn.owner_struct_idx = T->card_idx;
    wt_fn.is_method = true;
    wt_fn.is_mutating = true; /* receives ptr to Card in x20 directly! */
    wt_fn.body = s_ret(e_bin(CG_OP_ADD,
        e_bin(CG_OP_MUL, e_field(e_self(cg_ty_struct(mod, T->card_idx)), "base", cg_ty_int()), e_int(2), cg_ty_int()),
        e_var("bonus", cg_ty_int()), cg_ty_int()));
    cg_emit_func(mod, &wt_fn);
    const char *wfns[1] = { "_$sW10B_Card_Scorable_scoreTW" };
    cg_fn_emit_proto_conformance(mod, T->proto_idx, cg_ty_struct(mod, T->card_idx), wfns, 1,
                                 T->card_wp, sizeof(T->card_wp));

    /* Opaque Foundation / CoreGraphics / CoreLocation value types */
    T->date_idx    = cg_fn_add_opaque_val(mod, &(CgOpaqueValDesc){ "Foundation", "Date", 8, 8, 8, true, true, 0, 0, "_$s10Foundation4DateVMa" });
    T->uuid_idx    = cg_fn_add_opaque_val(mod, &(CgOpaqueValDesc){ "Foundation", "UUID", 16, 1, 16, true, true, 0, 0, "_$s10Foundation4UUIDVMa" });
    T->url_idx     = cg_fn_add_opaque_val(mod, &(CgOpaqueValDesc){ "Foundation", "URL", 16, 8, 16, false, true, 0, 0, "_$s10Foundation3URLVMa" });
    T->cgpoint_idx = cg_fn_add_opaque_val(mod, &(CgOpaqueValDesc){ "CoreGraphics", "CGPoint", 16, 8, 16, true, false, 0, 2, "_$sSo7CGPointVMa" });
    T->cgsize_idx  = cg_fn_add_opaque_val(mod, &(CgOpaqueValDesc){ "CoreGraphics", "CGSize", 16, 8, 16, true, false, 0, 2, "_$sSo6CGSizeVMa" });
    T->cgrect_idx  = cg_fn_add_opaque_val(mod, &(CgOpaqueValDesc){ "CoreGraphics", "CGRect", 32, 8, 32, true, false, 0, 4, "_$sSo6CGRectVMa" });
    T->coord_idx   = cg_fn_add_opaque_val(mod, &(CgOpaqueValDesc){ "CoreLocation", "CLLocationCoordinate2D", 16, 8, 16, true, false, 0, 2, "_$sSo22CLLocationCoordinate2DVMa" });
}

static bool emit_lib(const char *out_path) {
    CgModule mod;
    cg_mod_init(&mod, "W10BLib");
    W10BTypes T;
    register_all_types(&mod, &T);

    /* ---- Group 1: Classes, aliasing, subclassing & vtable dispatch ---- */
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "testClassAliasing"; f.ret_ty = cg_ty_int(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_block((CgStmt *[]){
            s_var("a", cg_ty_class(T.counter_idx), e_cinit(T.counter_idx, (CgExpr *[]){ e_int(10), e_str("initial_long_heap_label_0123456789") }, 2)),
            s_var("b", cg_ty_class(T.counter_idx), e_var("a", cg_ty_class(T.counter_idx))),
            s_expr(e_cmcall_var("b", T.counter_idx, "bump", cg_ty_int(), (CgExpr *[]){ e_int(32) }, (CgType[]){ cg_ty_int() }, 1)),
            s_cset_var("b", T.counter_idx, "label", e_str("mutated_through_alias_0123456789abcdef")),
            s_ret(e_bin(CG_OP_ADD,
                e_cfield(e_var("a", cg_ty_class(T.counter_idx)), "count", cg_ty_int()),
                e_str_count(e_cfield(e_var("a", cg_ty_class(T.counter_idx)), "label", cg_ty_string())),
                cg_ty_int())),
        }, 5);
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "testInheritDispatch"; f.ret_ty = cg_ty_int(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_block((CgStmt *[]){
            s_var("b0", cg_ty_class(T.base_idx), e_cinit(T.base_idx, (CgExpr *[]){ e_int(7) }, 1)),
            s_var("b1", cg_ty_class(T.base_idx), e_cinit(T.sub_idx, (CgExpr *[]){ e_int(7), e_int(3), e_str("subclass_tag_0123456789") }, 3)),
            s_var("v0", cg_ty_int(), e_cmcall_var("b0", T.base_idx, "val", cg_ty_int(), NULL, NULL, 0)),
            s_var("v1", cg_ty_int(), e_cmcall_var("b1", T.base_idx, "val", cg_ty_int(), NULL, NULL, 0)),
            s_ret(e_bin(CG_OP_ADD, e_bin(CG_OP_MUL, e_var("v0", cg_ty_int()), e_int(100), cg_ty_int()),
                        e_var("v1", cg_ty_int()), cg_ty_int())),
        }, 5);
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "testClassDowncast"; f.ret_ty = cg_ty_int(); f.owner_struct_idx = -1; f.is_public = true;
        f.params[0] = (CgParam){ "isSub", NULL, cg_ty_bool() };
        f.nparams = 1;
        CgStmt *mk_b = mk_stmt(CG_STMT_IF);
        mk_b->u.if_stmt.cond = e_var("isSub", cg_ty_bool());
        mk_b->u.if_stmt.then_br = s_assign("b", e_cinit(T.sub_idx, (CgExpr *[]){ e_int(5), e_int(4), e_str("downcast_ok_0123456789") }, 3));
        mk_b->u.if_stmt.else_br = s_assign("b", e_cinit(T.base_idx, (CgExpr *[]){ e_int(9) }, 1));
        f.body = s_block((CgStmt *[]){
            s_var("b", cg_ty_class(T.base_idx), e_cinit(T.base_idx, (CgExpr *[]){ e_int(0) }, 1)),
            mk_b,
            s_if_let("s", e_cast_opt(&mod, e_var("b", cg_ty_class(T.base_idx)), cg_ty_class(T.sub_idx)),
                s_ret(e_bin(CG_OP_ADD, e_cfield(e_var("s", cg_ty_class(T.sub_idx)), "y", cg_ty_int()),
                            e_str_count(e_cfield(e_var("s", cg_ty_class(T.sub_idx)), "tag", cg_ty_string())), cg_ty_int())),
                s_ret(e_int(-1))),
        }, 3);
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "stressClasses"; f.ret_ty = cg_ty_int(); f.owner_struct_idx = -1; f.is_public = true;
        f.params[0] = (CgParam){ "n", NULL, cg_ty_int() };
        f.nparams = 1;
        f.body = s_block((CgStmt *[]){
            s_var("acc", cg_ty_int(), e_int(0)),
            s_for("i", e_int(0), e_var("n", cg_ty_int()), s_block((CgStmt *[]){
                s_var("c", cg_ty_class(T.counter_idx), e_cinit(T.counter_idx, (CgExpr *[]){ e_var("i", cg_ty_int()), e_str("stress_cls_label_0123456789") }, 2)),
                s_var("alias", cg_ty_class(T.counter_idx), e_var("c", cg_ty_class(T.counter_idx))),
                s_expr(e_cmcall_var("alias", T.counter_idx, "bump", cg_ty_int(), (CgExpr *[]){ e_int(1) }, (CgType[]){ cg_ty_int() }, 1)),
                s_cset_var("alias", T.counter_idx, "label", e_str("updated_cls_label_0123456789abcdef")),
                s_assign("acc", e_bin(CG_OP_ADD, e_var("acc", cg_ty_int()),
                    e_cfield(e_var("c", cg_ty_class(T.counter_idx)), "count", cg_ty_int()), cg_ty_int())),
                s_var("b", cg_ty_class(T.base_idx), e_cinit(T.sub_idx, (CgExpr *[]){ e_int(1), e_int(2), e_str("sub_stress_0123456789") }, 3)),
                s_assign("acc", e_bin(CG_OP_ADD, e_var("acc", cg_ty_int()),
                    e_cmcall_var("b", T.base_idx, "val", cg_ty_int(), NULL, NULL, 0), cg_ty_int())),
            }, 7)),
            s_ret(e_var("acc", cg_ty_int())),
        }, 3);
        cg_emit_func(&mod, &f);
    }

    /* ---- Group 2: Any existential, as?, as!, is ---- */
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "boxInt"; f.params[0] = (CgParam){ "x", NULL, cg_ty_int() }; f.nparams = 1;
        f.ret_ty = cg_ty_any(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_ret(e_box_any(e_var("x", cg_ty_int())));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "boxString"; f.params[0] = (CgParam){ "s", NULL, cg_ty_string() }; f.nparams = 1;
        f.ret_ty = cg_ty_any(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_ret(e_box_any(e_var("s", cg_ty_string())));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "boxDouble"; f.params[0] = (CgParam){ "d", NULL, cg_ty_double() }; f.nparams = 1;
        f.ret_ty = cg_ty_any(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_ret(e_box_any(e_var("d", cg_ty_double())));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "boxBool"; f.params[0] = (CgParam){ "b", NULL, cg_ty_bool() }; f.nparams = 1;
        f.ret_ty = cg_ty_any(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_ret(e_box_any(e_var("b", cg_ty_bool())));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "boxRect"; f.params[0] = (CgParam){ "r", NULL, cg_ty_opaque_val(T.cgrect_idx) }; f.nparams = 1;
        f.ret_ty = cg_ty_any(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_ret(e_box_any(e_var("r", cg_ty_opaque_val(T.cgrect_idx))));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "castAnyInt"; f.params[0] = (CgParam){ "a", NULL, cg_ty_any() }; f.nparams = 1;
        f.ret_ty = cg_ty_optional(cg_ty_int()); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_ret(e_cast_opt(&mod, e_var("a", cg_ty_any()), cg_ty_int()));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "castAnyString"; f.params[0] = (CgParam){ "a", NULL, cg_ty_any() }; f.nparams = 1;
        f.ret_ty = cg_ty_optional(cg_ty_string()); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_ret(e_cast_opt(&mod, e_var("a", cg_ty_any()), cg_ty_string()));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "castAnyDouble"; f.params[0] = (CgParam){ "a", NULL, cg_ty_any() }; f.nparams = 1;
        f.ret_ty = cg_ty_optional(cg_ty_double()); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_ret(e_cast_opt(&mod, e_var("a", cg_ty_any()), cg_ty_double()));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "castAnyBool"; f.params[0] = (CgParam){ "a", NULL, cg_ty_any() }; f.nparams = 1;
        f.ret_ty = cg_ty_optional(cg_ty_bool()); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_ret(e_cast_opt(&mod, e_var("a", cg_ty_any()), cg_ty_bool()));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "isAnyInt"; f.params[0] = (CgParam){ "a", NULL, cg_ty_any() }; f.nparams = 1;
        f.ret_ty = cg_ty_bool(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_ret(e_cast_is(e_var("a", cg_ty_any()), cg_ty_int()));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "isAnyString"; f.params[0] = (CgParam){ "a", NULL, cg_ty_any() }; f.nparams = 1;
        f.ret_ty = cg_ty_bool(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_ret(e_cast_is(e_var("a", cg_ty_any()), cg_ty_string()));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "forceAnyInt"; f.params[0] = (CgParam){ "a", NULL, cg_ty_any() }; f.nparams = 1;
        f.ret_ty = cg_ty_int(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_ret(e_cast_force(e_var("a", cg_ty_any()), cg_ty_int()));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "testBoxPointCast"; f.ret_ty = cg_ty_int(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_block((CgStmt *[]){
            s_var("p", cg_ty_struct(&mod, T.point_idx), e_sinit(&mod, T.point_idx, (CgExpr *[]){ e_int(13), e_int(29) }, 2)),
            s_var("a", cg_ty_any(), e_box_any(e_var("p", cg_ty_struct(&mod, T.point_idx)))),
            s_var("isPt", cg_ty_bool(), e_cast_is(e_var("a", cg_ty_any()), cg_ty_struct(&mod, T.point_idx))),
            s_var("isInt", cg_ty_bool(), e_cast_is(e_var("a", cg_ty_any()), cg_ty_int())),
            s_if_let("q", e_cast_opt(&mod, e_var("a", cg_ty_any()), cg_ty_struct(&mod, T.point_idx)),
                s_ret(e_bin(CG_OP_ADD,
                    e_field(e_var("q", cg_ty_struct(&mod, T.point_idx)), "x", cg_ty_int()),
                    e_field(e_var("q", cg_ty_struct(&mod, T.point_idx)), "y", cg_ty_int()), cg_ty_int())),
                s_ret(e_int(-1))),
        }, 5);
        cg_emit_func(&mod, &f);
    }

    /* ---- Group 3: any P existential & witness dispatch ---- */
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "evalScorable";
        f.params[0] = (CgParam){ "s", NULL, cg_ty_proto_exist(T.proto_idx) };
        f.params[1] = (CgParam){ "bonus", NULL, cg_ty_int() };
        f.nparams = 2; f.ret_ty = cg_ty_int(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_ret(e_proto_call(e_var("s", cg_ty_proto_exist(T.proto_idx)), T.proto_idx, 1,
                                    cg_ty_int(), (CgExpr *[]){ e_var("bonus", cg_ty_int()) },
                                    (CgType[]){ cg_ty_int() }, 1));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "testInternalProto"; f.ret_ty = cg_ty_int(); f.owner_struct_idx = -1; f.is_public = true;
        f.params[0] = (CgParam){ "base", NULL, cg_ty_int() };
        f.params[1] = (CgParam){ "bonus", NULL, cg_ty_int() };
        f.nparams = 2;
        f.body = s_block((CgStmt *[]){
            s_var("c", cg_ty_struct(&mod, T.card_idx), e_sinit(&mod, T.card_idx, (CgExpr *[]){ e_var("base", cg_ty_int()) }, 1)),
            s_var("ex", cg_ty_proto_exist(T.proto_idx), e_box_proto(e_var("c", cg_ty_struct(&mod, T.card_idx)), T.proto_idx, T.card_wp)),
            s_ret(e_proto_call(e_var("ex", cg_ty_proto_exist(T.proto_idx)), T.proto_idx, 1,
                               cg_ty_int(), (CgExpr *[]){ e_var("bonus", cg_ty_int()) },
                               (CgType[]){ cg_ty_int() }, 1)),
        }, 3);
        cg_emit_func(&mod, &f);
    }

    /* ---- Group 4: KeyPath read/write ---- */
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "kpReadX"; f.params[0] = (CgParam){ "p", NULL, cg_ty_struct(&mod, T.point_idx) };
        f.nparams = 1; f.ret_ty = cg_ty_int(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_ret(e_kp_read(e_var("p", cg_ty_struct(&mod, T.point_idx)), "x", cg_ty_int(), false));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "kpWriteX";
        f.params[0] = (CgParam){ "p", NULL, cg_ty_struct(&mod, T.point_idx) };
        f.params[1] = (CgParam){ "v", NULL, cg_ty_int() };
        f.param_is_inout[0] = true;
        f.nparams = 2; f.ret_ty = cg_ty_void(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_kp_write("p", T.point_idx, "x", e_var("v", cg_ty_int()));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "kpReadName"; f.params[0] = (CgParam){ "r", NULL, cg_ty_struct(&mod, T.record_idx) };
        f.nparams = 1; f.ret_ty = cg_ty_string(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_ret(e_kp_read(e_var("r", cg_ty_struct(&mod, T.record_idx)), "name", cg_ty_string(), false));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "kpWriteName";
        f.params[0] = (CgParam){ "r", NULL, cg_ty_struct(&mod, T.record_idx) };
        f.params[1] = (CgParam){ "s", NULL, cg_ty_string() };
        f.param_is_inout[0] = true;
        f.nparams = 2; f.ret_ty = cg_ty_void(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_kp_write("r", T.record_idx, "name", e_var("s", cg_ty_string()));
        cg_emit_func(&mod, &f);
    }
    {
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "stressKeyPath"; f.params[0] = (CgParam){ "n", NULL, cg_ty_int() };
        f.nparams = 1; f.ret_ty = cg_ty_int(); f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_block((CgStmt *[]){
            s_var("r", cg_ty_struct(&mod, T.record_idx), e_sinit(&mod, T.record_idx, (CgExpr *[]){ e_int(1), e_str("kp_init_long_heap_0123456789") }, 2)),
            s_var("acc", cg_ty_int(), e_int(0)),
            s_for("i", e_int(0), e_var("n", cg_ty_int()), s_block((CgStmt *[]){
                s_kp_write("r", T.record_idx, "name", e_str("kp_written_long_heap_0123456789abcdef")),
                s_var("cur", cg_ty_string(), e_kp_read(e_var("r", cg_ty_struct(&mod, T.record_idx)), "name", cg_ty_string(), true)),
                s_assign("acc", e_bin(CG_OP_ADD, e_var("acc", cg_ty_int()), e_str_count(e_var("cur", cg_ty_string())), cg_ty_int())),
            }, 3)),
            s_ret(e_var("acc", cg_ty_int())),
        }, 4);
        cg_emit_func(&mod, &f);
    }

    /* ---- Group 5: Generic RLYT Opaque POD & ARC value types ---- */
    struct { const char *fn; const char *sym; int idx; } op_fns[] = {
        { "passDate",  "_$s7W10BLib8passDatey10Foundation0D0VAEF",           T.date_idx },
        { "passUUID",  "_$s7W10BLib8passUUIDy10Foundation0D0VAEF",           T.uuid_idx },
        { "passURL",   "_$s7W10BLib7passURLy10Foundation0D0VAEF",            T.url_idx },
        { "passPoint", "_$s7W10BLib9passPointySo7CGPointVADF",               T.cgpoint_idx },
        { "passSize",  "_$s7W10BLib8passSizeySo6CGSizeVADF",                 T.cgsize_idx },
        { "passRect",  "_$s7W10BLib8passRectySo6CGRectVADF",                 T.cgrect_idx },
        { "passCoord", "_$s7W10BLib9passCoordySo22CLLocationCoordinate2DVADF", T.coord_idx },
    };
    for (int i = 0; i < 7; i++) {
        CgType ot = cg_ty_opaque_val(op_fns[i].idx);
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = op_fns[i].fn;
        f.mangled_sym = op_fns[i].sym;
        f.params[0] = (CgParam){ "v", NULL, ot };
        f.nparams = 1; f.ret_ty = ot; f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_block((CgStmt *[]){
            s_var("tmp", ot, e_var("v", ot)),
            s_ret(e_var("tmp", ot)),
        }, 2);
        cg_emit_func(&mod, &f);
    }
    /* Non-POD URL ARC stress loop (copies & destroys URL via VWT N times!) */
    {
        CgType ut = cg_ty_opaque_val(T.url_idx);
        CgFuncDesc f; memset(&f, 0, sizeof(f));
        f.name = "stressURL";
        f.mangled_sym = "_$s7W10BLib9stressURLy10Foundation0D0VAE_SitF";
        f.params[0] = (CgParam){ "u", NULL, ut };
        f.params[1] = (CgParam){ "n", NULL, cg_ty_int() };
        f.nparams = 2; f.ret_ty = ut; f.owner_struct_idx = -1; f.is_public = true;
        f.body = s_block((CgStmt *[]){
            s_var("cur", ut, e_var("u", ut)),
            s_for("i", e_int(0), e_var("n", cg_ty_int()), s_block((CgStmt *[]){
                s_var("copy", ut, e_var("cur", ut)),
                s_assign("cur", e_var("copy", ut)),
            }, 2)),
            s_ret(e_var("cur", ut)),
        }, 3);
        cg_emit_func(&mod, &f);
    }

    bool ok = cg_mod_write_obj(&mod, out_path, CG_PLAT_MACOS);
    cg_mod_free(&mod);
    return ok;
}

static bool emit_script(const char *out_path, CgPlatform plat) {
    CgModule mod;
    cg_mod_init(&mod, "W10BScript");
    W10BTypes T;
    register_all_types(&mod, &T);

    CgStmt *body = s_block((CgStmt *[]){
        /* 1. Print Any (Int, Bool, Double, short & long String, Class, boxed Rect) */
        s_expr(e_print1(e_box_any(e_int(42)))),
        s_expr(e_print1(e_box_any(e_bool(true)))),
        s_expr(e_print1(e_box_any(e_dbl(3.5)))),
        s_expr(e_print1(e_box_any(e_str("hi")))),
        s_expr(e_print1(e_box_any(e_str("long_any_string_payload_0123456789abcdef")))),
        /* 2. Dynamic cast as? / is / as! */
        s_var("ai", cg_ty_any(), e_box_any(e_int(99))),
        s_expr(e_print2(e_cast_is(e_var("ai", cg_ty_any()), cg_ty_int()),
                        e_cast_is(e_var("ai", cg_ty_any()), cg_ty_string()))),
        s_expr(e_print2(e_coalesce(e_cast_opt(&mod, e_var("ai", cg_ty_any()), cg_ty_int()), e_int(-1)),
                        e_coalesce(e_cast_opt(&mod, e_var("ai", cg_ty_any()), cg_ty_string()), e_str("nil")))),
        s_expr(e_print1(e_cast_force(e_var("ai", cg_ty_any()), cg_ty_int()))),
        /* 3. Class aliasing & subclass override */
        s_var("a", cg_ty_class(T.counter_idx), e_cinit(T.counter_idx, (CgExpr *[]){ e_int(10), e_str("init_0123456789") }, 2)),
        s_var("b", cg_ty_class(T.counter_idx), e_var("a", cg_ty_class(T.counter_idx))),
        s_expr(e_cmcall_var("b", T.counter_idx, "bump", cg_ty_int(), (CgExpr *[]){ e_int(5) }, (CgType[]){ cg_ty_int() }, 1)),
        s_cset_var("b", T.counter_idx, "label", e_str("aliased_ok_0123456789")),
        s_expr(e_print2(e_cfield(e_var("a", cg_ty_class(T.counter_idx)), "count", cg_ty_int()),
                        e_cfield(e_var("a", cg_ty_class(T.counter_idx)), "label", cg_ty_string()))),
        s_var("base", cg_ty_class(T.base_idx), e_cinit(T.base_idx, (CgExpr *[]){ e_int(7) }, 1)),
        s_var("sub", cg_ty_class(T.base_idx), e_cinit(T.sub_idx, (CgExpr *[]){ e_int(7), e_int(3), e_str("tag_0123456789") }, 3)),
        s_expr(e_print2(e_cmcall_var("base", T.base_idx, "val", cg_ty_int(), NULL, NULL, 0),
                        e_cmcall_var("sub", T.base_idx, "val", cg_ty_int(), NULL, NULL, 0))),
        /* 4. any P protocol existential dispatch */
        s_var("c", cg_ty_struct(&mod, T.card_idx), e_sinit(&mod, T.card_idx, (CgExpr *[]){ e_int(21) }, 1)),
        s_var("ex", cg_ty_proto_exist(T.proto_idx), e_box_proto(e_var("c", cg_ty_struct(&mod, T.card_idx)), T.proto_idx, T.card_wp)),
        s_expr(e_print1(e_proto_call(e_var("ex", cg_ty_proto_exist(T.proto_idx)), T.proto_idx, 1,
                                     cg_ty_int(), (CgExpr *[]){ e_int(8) }, (CgType[]){ cg_ty_int() }, 1))),
        /* 5. KeyPath read/write */
        s_var("rec", cg_ty_struct(&mod, T.record_idx), e_sinit(&mod, T.record_idx, (CgExpr *[]){ e_int(1), e_str("old_kp_0123456789") }, 2)),
        s_kp_write("rec", T.record_idx, "name", e_str("new_kp_value_0123456789")),
        s_expr(e_print1(e_kp_read(e_var("rec", cg_ty_struct(&mod, T.record_idx)), "name", cg_ty_string(), true))),
    }, 23);

    bool ok = cg_fn_emit_script_main(&mod, body);
    ok = ok && cg_mod_write_obj(&mod, out_path, plat);
    cg_mod_free(&mod);
    return ok;
}

static bool emit_trap_script(const char *out_path) {
    CgModule mod;
    cg_mod_init(&mod, "W10BTrap");
    cg_fn_clear_ext_registry(&mod);
    CgStmt *body = s_block((CgStmt *[]){
        s_var("a", cg_ty_any(), e_box_any(e_str("not_an_int"))),
        s_var("n", cg_ty_int(), e_cast_force(e_var("a", cg_ty_any()), cg_ty_int())),
        s_expr(e_print1(e_var("n", cg_ty_int()))),
    }, 3);
    bool ok = cg_fn_emit_script_main(&mod, body);
    ok = ok && cg_mod_write_obj(&mod, out_path, CG_PLAT_MACOS);
    cg_mod_free(&mod);
    return ok;
}

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "usage: %s <lib.o> <script.o> <script_ios.o> <trap.o>\n", argv[0]);
        return 1;
    }
    if (!emit_lib(argv[1])) return 2;
    if (!emit_script(argv[2], CG_PLAT_MACOS)) return 3;
    if (!emit_script(argv[3], CG_PLAT_IOS_SIM)) return 4;
    if (!emit_trap_script(argv[4])) return 5;
    (void)e_call;
    return 0;
}
