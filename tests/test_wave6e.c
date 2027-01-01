#define _POSIX_C_SOURCE 200809L

#include "../src/arena.h"
#include "../src/ast.h"
#include "../src/clang_import.h"
#include "../src/macro_expand.h"
#include "../src/parser.h"
#include "../sdk/rapidmod.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static char *slurp_file(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)sz + 1);
    size_t got = sz > 0 ? fread(buf, 1, (size_t)sz, fp) : 0;
    fclose(fp);
    buf[got] = '\0';
    if (out_len) *out_len = got;
    return buf;
}

/* ============================================================================
 * Minimal Swift AST Printer (for differential verification vs Apple swiftc)
 * ========================================================================== */

static void emit_sv(FILE *out, StrView s) {
    if (s.len && s.ptr) fwrite(s.ptr, 1, s.len, out);
}

/* A node this printer does not know must break the compile of its output, not vanish from it. */
static void emit_unprinted(FILE *out, const char *what, int kind) {
    fprintf(out, " UNPRINTED_%s_%d ", what, kind);
}

static void emit_indent(FILE *out, int ind) {
    for (int i = 0; i < ind; i++) fputs("    ", out);
}

static void emit_attrs(FILE *out, AstAttrList attrs) {
    for (uint32_t i = 0; i < attrs.count; i++) {
        emit_sv(out, attrs.items[i].name);
        if (attrs.items[i].has_args) {
            const StrView raw = attrs.items[i].raw_args;
            const bool parens = raw.len && raw.ptr[0] == '(';
            if (!parens) fputc('(', out);
            emit_sv(out, raw);
            if (!parens) fputc(')', out);
        }
        fputc(' ', out);
    }
}

static void emit_mods(FILE *out, uint64_t m) {
    static const struct { uint64_t bit; const char *text; } k_mods[] = {
        { MOD_PUBLIC, "public" }, { MOD_PRIVATE, "private" }, { MOD_FILEPRIVATE, "fileprivate" },
        { MOD_INTERNAL, "internal" }, { MOD_PACKAGE, "package" }, { MOD_OPEN, "open" },
        { MOD_PRIVATE_SET, "private(set)" }, { MOD_FILEPRIV_SET, "fileprivate(set)" },
        { MOD_INTERNAL_SET, "internal(set)" }, { MOD_PACKAGE_SET, "package(set)" },
        { MOD_PUBLIC_SET, "public(set)" }, { MOD_OPEN_SET, "open(set)" },
        { MOD_NONISOLATED, "nonisolated" }, { MOD_DISTRIBUTED, "distributed" }, { MOD_FINAL, "final" },
        { MOD_STATIC, "static" }, { MOD_CLASS, "class" }, { MOD_OVERRIDE, "override" }, { MOD_DYNAMIC, "dynamic" },
        { MOD_MUTATING, "mutating" }, { MOD_NONMUTATING, "nonmutating" }, { MOD_CONSUMING, "consuming" },
        { MOD_BORROWING, "borrowing" }, { MOD_LAZY, "lazy" }, { MOD_WEAK, "weak" }, { MOD_UNOWNED, "unowned" },
        { MOD_UNOWNED_SAFE, "unowned(safe)" }, { MOD_UNOWNED_UNSAFE, "unowned(unsafe)" },
        { MOD_REQUIRED, "required" }, { MOD_CONVENIENCE, "convenience" }, { MOD_INDIRECT, "indirect" },
        { MOD_PREFIX, "prefix" }, { MOD_POSTFIX, "postfix" }, { MOD_INFIX, "infix" },
    };
    /* `unowned(unsafe)` may carry the plain bit as well */
    if (m & (MOD_UNOWNED_SAFE | MOD_UNOWNED_UNSAFE)) m &= ~MOD_UNOWNED;
    for (size_t i = 0; i < sizeof(k_mods) / sizeof(k_mods[0]); i++) {
        if (m & k_mods[i].bit) fprintf(out, "%s ", k_mods[i].text);
        m &= ~k_mods[i].bit;
    }
    if (m) emit_unprinted(out, "MODIFIER", 0);
}

static void emit_ident(FILE *out, AstIdent id) {
    fputs(id.backticked ? "`" : "", out);
    emit_sv(out, id.name);
    fputs(id.backticked ? "`" : "", out);
}

static void emit_type(FILE *out, const AstType *t);

/* async throws(E) */
static void emit_effects(FILE *out, bool is_async, bool is_throws, const AstType *throws_type) {
    if (is_async) fputs(" async", out);
    if (is_throws || throws_type) fputs(" throws", out);
    if (throws_type) {
        fputc('(', out);
        emit_type(out, throws_type);
        fputc(')', out);
    }
}

static void emit_type(FILE *out, const AstType *t) {
    if (!t) return;
    switch (t->kind) {
        case TYPE_NAMED:
            if (t->as.named.base) {
                emit_type(out, t->as.named.base);
                fputc('.', out);
            }
            emit_ident(out, t->as.named.name);
            if (t->as.named.generic_arg_count > 0) {
                fputc('<', out);
                for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) {
                    if (i) fputs(", ", out);
                    emit_type(out, t->as.named.generic_args[i]);
                }
                fputc('>', out);
            }
            break;
        case TYPE_OPTIONAL:
            emit_type(out, t->as.unary.inner);
            fputc('?', out);
            break;
        case TYPE_IUO:
            emit_type(out, t->as.unary.inner);
            fputc('!', out);
            break;
        case TYPE_ARRAY:
            fputc('[', out);
            emit_type(out, t->as.unary.inner);
            fputc(']', out);
            break;
        case TYPE_DICT:
            fputc('[', out);
            emit_type(out, t->as.dict.key);
            fputs(": ", out);
            emit_type(out, t->as.dict.value);
            fputc(']', out);
            break;
        case TYPE_FUNC:
            fputc('(', out);
            for (uint32_t i = 0; i < t->as.func.param_count; i++) {
                if (i) fputs(", ", out);
                emit_type(out, t->as.func.params[i]);
            }
            fputc(')', out);
            emit_effects(out, t->as.func.is_async, t->as.func.is_throws, t->as.func.throws_type);
            fputs(" -> ", out);
            emit_type(out, t->as.func.ret_type);
            break;
        case TYPE_SELF:
            fputs("Self", out);
            break;
        case TYPE_ANY:
            fputs("Any", out);
            break;
        case TYPE_TUPLE:
            fputc('(', out);
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
                if (i) fputs(", ", out);
                if (t->as.tuple.elems[i].label.len) {
                    emit_sv(out, t->as.tuple.elems[i].label);
                    fputs(": ", out);
                }
                emit_type(out, t->as.tuple.elems[i].type);
            }
            fputc(')', out);
            break;
        case TYPE_OPAQUE:
            fputs("some ", out);
            emit_type(out, t->as.unary.inner);
            break;
        case TYPE_EXISTENTIAL:
            fputs("any ", out);
            emit_type(out, t->as.unary.inner);
            break;
        case TYPE_COMPOSITION:
            for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
                if (i) fputs(" & ", out);
                emit_type(out, t->as.comp.types[i]);
            }
            break;
        case TYPE_SUPPRESSED:
            fputc('~', out);
            emit_type(out, t->as.unary.inner);
            break;
        case TYPE_METATYPE:
            emit_type(out, t->as.metatype.base);
            fputs(t->as.metatype.is_protocol ? ".Protocol" : ".Type", out);
            break;
        case TYPE_ATTRIBUTED:
            emit_sv(out, t->as.attributed.specifier);
            if (t->as.attributed.specifier.len) fputc(' ', out);
            emit_attrs(out, t->as.attributed.attrs);
            emit_type(out, t->as.attributed.inner);
            break;
        default:
            emit_unprinted(out, "TYPE", (int)t->kind);
            break;
    }
}

/* <T, U: P> */
static void emit_generics(FILE *out, const AstGenericClause *g) {
    if (g->param_count == 0) return;
    fputc('<', out);
    for (uint32_t i = 0; i < g->param_count; i++) {
        if (i) fputs(", ", out);
        emit_attrs(out, g->params[i].attrs);
        if (g->params[i].is_pack) fputs("each ", out);
        emit_ident(out, g->params[i].name);
        if (g->params[i].constraint) {
            fputs(": ", out);
            emit_type(out, g->params[i].constraint);
        }
    }
    fputc('>', out);
}

/* where T: P, U == V */
static void emit_where(FILE *out, const AstWhereClause *w) {
    for (uint32_t i = 0; i < w->req_count; i++) {
        fputs(i ? ", " : " where ", out);
        emit_type(out, w->reqs[i].lhs);
        fputs(w->reqs[i].kind == REQ_CONFORM ? ": " : " == ", out);
        emit_type(out, w->reqs[i].rhs);
    }
}

static void emit_stmt(FILE *out, const AstStmt *s, int ind);
static void emit_decl(FILE *out, const AstDecl *d, int ind);

static void emit_block(FILE *out, AstStmt *const *body, uint32_t count, int ind) {
    fputs("{\n", out);
    for (uint32_t i = 0; i < count; i++) {
        emit_stmt(out, body[i], ind + 1);
        fputc('\n', out);
    }
    emit_indent(out, ind);
    fputc('}', out);
}

static void emit_expr(FILE *out, const AstExpr *e, int ind);

/* [weak a = b] (x: Int, y) async throws -> Int in */
static void emit_closure_header(FILE *out, const AstExpr *e, int ind) {
    const AstType *ret = e->as.closure.ret_type, *throws_type = e->as.closure.throws_type;
    const bool effects = e->as.closure.is_async || e->as.closure.is_throws || throws_type;
    bool parens = effects || ret;
    emit_attrs(out, e->as.closure.attrs);
    for (uint32_t i = 0; i < e->as.closure.param_count; i++) {
        const AstClosureParam *p = &e->as.closure.params[i];
        parens |= p->type || p->second_name.name.len || p->attrs.count || p->is_variadic;
    }
    for (uint32_t i = 0; i < e->as.closure.capture_count; i++) {
        const AstCaptureItem *c = &e->as.closure.captures[i];
        fputs(i ? ", " : "[", out);
        emit_mods(out, c->mods);
        emit_ident(out, c->name);
        if (c->init) {
            fputs(" = ", out);
            emit_expr(out, c->init, ind);
        }
    }
    if (e->as.closure.capture_count) fputs(parens || e->as.closure.param_count ? "] " : "]", out);
    if (parens) fputc('(', out);
    for (uint32_t i = 0; i < e->as.closure.param_count; i++) {
        const AstClosureParam *p = &e->as.closure.params[i];
        if (i) fputs(", ", out);
        emit_attrs(out, p->attrs);
        emit_ident(out, p->first_name);
        if (p->second_name.name.len) {
            fputc(' ', out);
            emit_ident(out, p->second_name);
        }
        if (p->type) {
            fputs(": ", out);
            emit_type(out, p->type);
        }
        if (p->is_variadic) fputs("...", out);
    }
    if (parens) fputc(')', out);
    emit_effects(out, e->as.closure.is_async, e->as.closure.is_throws, throws_type);
    if (ret) {
        fputs(" -> ", out);
        emit_type(out, ret);
    }
    if (parens || e->as.closure.param_count || e->as.closure.capture_count || e->as.closure.attrs.count) {
        fputs(" in ", out);
    }
}

static void emit_expr(FILE *out, const AstExpr *e, int ind) {
    if (!e) return;
    switch (e->kind) {
        case EXPR_INT:
        case EXPR_FLOAT:
        case EXPR_STRING:
            emit_sv(out, e->as.lit);
            break;
        case EXPR_BOOL:
            fputs(e->as.bool_val ? "true" : "false", out);
            break;
        case EXPR_NIL:
            fputs("nil", out);
            break;
        case EXPR_SELF:
            fputs("self", out);
            break;
        case EXPR_SUPER:
            fputs("super", out);
            break;
        case EXPR_IDENT:
            emit_ident(out, e->as.ident);
            break;
        case EXPR_IMPLICIT_MEMBER:
            fputc('.', out);
            emit_ident(out, e->as.ident);
            break;
        case EXPR_TYPE:
            emit_type(out, e->as.type_expr.type);
            break;
        case EXPR_KEYPATH:
            fputc('\\', out);
            if (e->as.keypath.root_type) emit_type(out, e->as.keypath.root_type);
            emit_sv(out, e->as.keypath.path_raw);
            break;
        case EXPR_MEMBER:
            emit_expr(out, e->as.member.base, ind);
            fputc('.', out);
            emit_ident(out, e->as.member.member);
            break;
        case EXPR_OPTIONAL_CHAIN:
            emit_expr(out, e->as.member.base, ind);
            fputc('?', out);
            if (e->as.member.member.name.len) {
                fputc('.', out);
                emit_ident(out, e->as.member.member);
            }
            break;
        case EXPR_FORCE_UNWRAP:
            emit_expr(out, e->as.unary.inner, ind);
            fputc('!', out);
            break;
        case EXPR_TRY:
            fputs("try", out);
            emit_sv(out, e->as.try_expr.qualifier);
            fputc(' ', out);
            emit_expr(out, e->as.try_expr.expr, ind);
            break;
        case EXPR_AWAIT:
            fputs("await ", out);
            emit_expr(out, e->as.unary.inner, ind);
            break;
        case EXPR_CALL:
            emit_expr(out, e->as.call.callee, ind);
            if (e->as.call.arg_count > 0 || e->as.call.trailer_count == 0) {
                fputc('(', out);
                for (uint32_t i = 0; i < e->as.call.arg_count; i++) {
                    if (i) fputs(", ", out);
                    if (e->as.call.args[i].label.len) {
                        emit_sv(out, e->as.call.args[i].label);
                        fputs(": ", out);
                    }
                    emit_expr(out, e->as.call.args[i].value, ind);
                }
                fputc(')', out);
            }
            for (uint32_t i = 0; i < e->as.call.trailer_count; i++) {
                fputc(' ', out);
                if (e->as.call.trailers[i].label.len) {
                    emit_sv(out, e->as.call.trailers[i].label);
                    fputs(": ", out);
                }
                emit_expr(out, e->as.call.trailers[i].closure, ind);
            }
            break;
        case EXPR_BINARY:
            emit_expr(out, e->as.op_expr.lhs, ind);
            fputc(' ', out);
            emit_sv(out, e->as.op_expr.op);
            fputc(' ', out);
            emit_expr(out, e->as.op_expr.rhs, ind);
            break;
        case EXPR_ASSIGN:
            emit_expr(out, e->as.op_expr.lhs, ind);
            fputc(' ', out);
            emit_sv(out, e->as.op_expr.op.len ? e->as.op_expr.op : sv_from_cstr("="));
            fputc(' ', out);
            emit_expr(out, e->as.op_expr.rhs, ind);
            break;
        case EXPR_PREFIX:
            emit_sv(out, e->as.op_expr.op);
            emit_expr(out, e->as.op_expr.rhs, ind);
            break;
        case EXPR_STRING_INTERP:
            for (uint32_t i = 0; i < e->as.interp.part_count; i++) {
                const AstExpr *pt = e->as.interp.parts[i];
                if (pt->kind == EXPR_STRING) {
                    emit_sv(out, pt->as.lit);
                } else {
                    emit_expr(out, pt, ind);
                }
            }
            break;
        case EXPR_TUPLE:
            fputc('(', out);
            for (uint32_t i = 0; i < e->as.tuple.elem_count; i++) {
                if (i) fputs(", ", out);
                if (e->as.tuple.elems[i].label.len) {
                    emit_sv(out, e->as.tuple.elems[i].label);
                    fputs(": ", out);
                }
                emit_expr(out, e->as.tuple.elems[i].value, ind);
            }
            fputc(')', out);
            break;
        case EXPR_ARRAY:
            fputc('[', out);
            for (uint32_t i = 0; i < e->as.array.elem_count; i++) {
                if (i) fputs(", ", out);
                emit_expr(out, e->as.array.elems[i], ind);
            }
            fputc(']', out);
            break;
        case EXPR_CLOSURE:
            fputs("{ ", out);
            emit_closure_header(out, e, ind);
            for (uint32_t i = 0; i < e->as.closure.body_count; i++) {
                if (i) fputs("; ", out);
                emit_stmt(out, e->as.closure.body[i], 0);
            }
            fputs(" }", out);
            break;
        case EXPR_POUND_EXPR:
            emit_sv(out, e->as.pound.name);
            if (e->as.pound.arg_count > 0) {
                fputc('(', out);
                for (uint32_t i = 0; i < e->as.pound.arg_count; i++) {
                    if (i) fputs(", ", out);
                    if (e->as.pound.args[i].label.len) {
                        emit_sv(out, e->as.pound.args[i].label);
                        fputs(": ", out);
                    }
                    emit_expr(out, e->as.pound.args[i].value, ind);
                }
                fputc(')', out);
            }
            for (uint32_t i = 0; i < e->as.pound.trailer_count; i++) {
                fputc(' ', out);
                if (e->as.pound.trailers[i].label.len) {
                    emit_sv(out, e->as.pound.trailers[i].label);
                    fputs(": ", out);
                }
                emit_expr(out, e->as.pound.trailers[i].closure, ind);
            }
            break;
        case EXPR_INOUT:
            fputc('&', out);
            emit_expr(out, e->as.unary.inner, ind);
            break;
        case EXPR_WILDCARD:
            fputc('_', out);
            break;
        default:
            emit_unprinted(out, "EXPR", (int)e->kind);
            break;
    }
}

static void emit_pattern(FILE *out, const AstPattern *p) {
    if (!p) return;
    switch (p->kind) {
        case PAT_IDENT: emit_ident(out, p->as.ident); break;
        case PAT_WILDCARD: fputc('_', out); break;
        default: emit_unprinted(out, "PATTERN", (int)p->kind); break;
    }
}

static void emit_conditions(FILE *out, const AstCondition *conds, uint32_t count, int ind) {
    for (uint32_t i = 0; i < count; i++) {
        if (i) fputs(", ", out);
        switch (conds[i].kind) {
            case COND_EXPR:
                emit_expr(out, conds[i].expr, ind);
                break;
            case COND_BINDING:
                fputs(conds[i].is_var ? "var " : "let ", out);
                emit_pattern(out, conds[i].pattern);
                if (conds[i].type) {
                    fputs(": ", out);
                    emit_type(out, conds[i].type);
                }
                if (conds[i].expr) {
                    fputs(" = ", out);
                    emit_expr(out, conds[i].expr, ind);
                }
                break;
            default:
                emit_unprinted(out, "CONDITION", (int)conds[i].kind);
                break;
        }
    }
}

static void emit_stmt(FILE *out, const AstStmt *s, int ind) {
    if (!s) return;
    switch (s->kind) {
        case STMT_DECL:
            emit_decl(out, s->as.decl, ind);
            break;
        case STMT_EXPR:
            emit_indent(out, ind);
            emit_expr(out, s->as.expr, ind);
            break;
        case STMT_RETURN:
            emit_indent(out, ind);
            fputs("return", out);
            if (s->as.expr) {
                fputc(' ', out);
                emit_expr(out, s->as.expr, ind);
            }
            break;
        case STMT_GUARD:
            emit_indent(out, ind);
            fputs("guard ", out);
            emit_conditions(out, s->as.if_stmt.conds, s->as.if_stmt.cond_count, ind);
            fputs(" else ", out);
            emit_block(out, s->as.if_stmt.else_body, s->as.if_stmt.else_count, ind);
            break;
        case STMT_DEFER:
            emit_indent(out, ind);
            fputs("defer ", out);
            emit_block(out, s->as.block.body, s->as.block.body_count, ind);
            break;
        case STMT_IF:
            emit_indent(out, ind);
            fputs("if ", out);
            emit_conditions(out, s->as.if_stmt.conds, s->as.if_stmt.cond_count, ind);
            fputc(' ', out);
            emit_block(out, s->as.if_stmt.then_body, s->as.if_stmt.then_count, ind);
            if (s->as.if_stmt.else_if) {
                fputs(" else\n", out);
                emit_stmt(out, s->as.if_stmt.else_if, ind);
            } else if (s->as.if_stmt.else_count > 0) {
                fputs(" else ", out);
                emit_block(out, s->as.if_stmt.else_body, s->as.if_stmt.else_count, ind);
            }
            break;
        default:
            emit_unprinted(out, "STMT", (int)s->kind);
            break;
    }
}

static void emit_params(FILE *out, const AstParam *params, uint32_t count) {
    fputc('(', out);
    for (uint32_t i = 0; i < count; i++) {
        if (i) fputs(", ", out);
        emit_attrs(out, params[i].attrs);
        if (params[i].label.len && !sv_eq(params[i].label, params[i].name.name)) {
            emit_sv(out, params[i].label);
            fputc(' ', out);
        }
        emit_ident(out, params[i].name);
        if (params[i].type) {
            fputs(": ", out);
            emit_type(out, params[i].type);
        }
        if (params[i].is_variadic) fputs("...", out);
        if (params[i].default_val) {
            fputs(" = ", out);
            emit_expr(out, params[i].default_val, 0);
        }
    }
    fputc(')', out);
}

static void emit_decl(FILE *out, const AstDecl *d, int ind) {
    if (!d) return;
    switch (d->kind) {
        case DECL_IMPORT:
            emit_indent(out, ind);
            emit_attrs(out, d->attrs);
            emit_mods(out, d->mods);
            fputs("import ", out);
            emit_sv(out, d->as.import_decl.import_kind);
            if (d->as.import_decl.import_kind.len) fputc(' ', out);
            emit_sv(out, d->as.import_decl.path);
            fputc('\n', out);
            break;
        case DECL_CLASS:
        case DECL_STRUCT:
        case DECL_ACTOR:
        case DECL_ENUM:
        case DECL_PROTOCOL: {
            const char *kw = d->kind == DECL_CLASS ? "class" :
                             d->kind == DECL_STRUCT ? "struct" :
                             d->kind == DECL_ACTOR ? "actor" :
                             d->kind == DECL_ENUM ? "enum" : "protocol";
            emit_indent(out, ind);
            emit_attrs(out, d->attrs);
            emit_mods(out, d->mods);
            fprintf(out, "%s ", kw);
            emit_ident(out, d->as.type_decl.name);
            emit_generics(out, &d->as.type_decl.generics);
            if (d->as.type_decl.inherit_count > 0) {
                fputs(": ", out);
                for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++) {
                    if (i) fputs(", ", out);
                    emit_type(out, d->as.type_decl.inherits[i]);
                }
            }
            emit_where(out, &d->as.type_decl.where_clause);
            fputs(" {\n", out);
            for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
                emit_decl(out, d->as.type_decl.members[i], ind + 1);
            }
            emit_indent(out, ind);
            fputs("}\n", out);
            break;
        }
        case DECL_FUNC:
        case DECL_INIT: {
            emit_indent(out, ind);
            emit_attrs(out, d->attrs);
            uint64_t fmods = d->mods & ~(MOD_RETHROWS | MOD_THROWS | MOD_ASYNC);
            emit_mods(out, fmods);
            if (d->kind == DECL_INIT) {
                fputs("init", out);
                emit_sv(out, d->as.func_decl.failable);
            } else {
                fputs("func ", out);
                emit_ident(out, d->as.func_decl.name);
            }
            emit_generics(out, &d->as.func_decl.generics);
            emit_params(out, d->as.func_decl.params, d->as.func_decl.param_count);
            if (d->mods & MOD_ASYNC) fputs(" async", out);
            if (d->mods & MOD_RETHROWS) fputs(" rethrows", out);
            else emit_effects(out, false, d->mods & MOD_THROWS, d->as.func_decl.throws_type);
            if (d->as.func_decl.ret_type) {
                fputs(" -> ", out);
                emit_type(out, d->as.func_decl.ret_type);
            }
            emit_where(out, &d->as.func_decl.where_clause);
            if (d->as.func_decl.has_body) {
                fputs(" {\n", out);
                for (uint32_t i = 0; i < d->as.func_decl.body_count; i++) {
                    emit_stmt(out, d->as.func_decl.body[i], ind + 1);
                    fputc('\n', out);
                }
                emit_indent(out, ind);
                fputs("}\n", out);
            } else {
                fputc('\n', out);
            }
            break;
        }
        case DECL_VAR:
        case DECL_LET: {
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
                const AstPatternBinding *b = &d->as.var_decl.bindings[i];
                emit_indent(out, ind);
                emit_attrs(out, d->attrs);
                emit_mods(out, d->mods);
                fputs(d->kind == DECL_LET ? "let " : "var ", out);
                emit_pattern(out, b->pattern);
                if (b->type) {
                    fputs(": ", out);
                    emit_type(out, b->type);
                }
                if (b->init) {
                    fputs(" = ", out);
                    emit_expr(out, b->init, ind);
                }
                if (b->has_accessor_block) {
                    fputs(" {\n", out);
                    for (uint32_t k = 0; k < b->accessor_count; k++) {
                        const AstAccessor *acc = &b->accessors[k];
                        emit_indent(out, ind + 1);
                        emit_attrs(out, acc->attrs);
                        emit_mods(out, acc->mods);
                        emit_sv(out, acc->kind);
                        if (acc->param_name.name.len) {
                            fputc('(', out);
                            emit_ident(out, acc->param_name);
                            fputc(')', out);
                        }
                        emit_effects(out, acc->is_async, acc->is_throws, acc->throws_type);
                        if (!acc->has_body) { /* a requirement: `{ get set }` */
                            fputc('\n', out);
                            continue;
                        }
                        fputs(" {\n", out);
                        for (uint32_t s = 0; s < acc->body_count; s++) {
                            emit_stmt(out, acc->body[s], ind + 2);
                            fputc('\n', out);
                        }
                        emit_indent(out, ind + 1);
                        fputs("}\n", out);
                    }
                    emit_indent(out, ind);
                    fputs("}\n", out);
                } else {
                    fputc('\n', out);
                }
            }
            break;
        }
        case DECL_STMT:
            emit_stmt(out, d->as.stmt_decl.stmt, ind);
            fputc('\n', out);
            break;
        case DECL_POUND_EXPR:
            emit_indent(out, ind);
            emit_expr(out, d->as.pound_decl.expr, ind);
            fputc('\n', out);
            break;
        default:
            emit_unprinted(out, "DECL", (int)d->kind);
            break;
    }
}

/* ============================================================================
 * CLI Subcommands
 * ========================================================================== */

static void print_diag_hook(void *ctx, const MacroDiag *d) {
    FILE *fp = (FILE *)ctx;
    fprintf(fp, "DIAG %s:%u:%u:%.*s:%s\n",
            d->kind == MACRO_DIAG_ERROR ? "ERROR" : "WARNING",
            d->loc.line, d->loc.col,
            (int)d->name.len, d->name.ptr,
            d->msg ? d->msg : "");
}

static int cmd_macro(int argc, char **argv, bool emit_swift_only) {
    const char *path = NULL;
    const char *defines[32]; uint32_t dcnt = 0;
    const char *imports[32]; uint32_t icnt = 0;
    MacroConfig cfg;
    macro_config_init_defaults(&cfg);

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--os") == 0 && i + 1 < argc) cfg.os = argv[++i];
        else if (strcmp(argv[i], "--arch") == 0 && i + 1 < argc) cfg.arch = argv[++i];
        else if (strcmp(argv[i], "--env") == 0 && i + 1 < argc) cfg.target_env = argv[++i];
        else if (strcmp(argv[i], "--module") == 0 && i + 1 < argc) cfg.module_name = argv[++i];
        else if (strcmp(argv[i], "--file-path") == 0 && i + 1 < argc) cfg.file_path = argv[++i];
        else if (strcmp(argv[i], "--file-id") == 0 && i + 1 < argc) cfg.file_id = argv[++i];
        else if (strcmp(argv[i], "--swift") == 0 && i + 1 < argc) {
            const char *v = argv[++i];
            int maj = 6, min = 0, pat = 0;
            sscanf(v, "%d.%d.%d", &maj, &min, &pat);
            cfg.swift_major = maj; cfg.swift_minor = min; cfg.swift_patch = pat;
        }
        else if (strcmp(argv[i], "-D") == 0 && i + 1 < argc && dcnt < 32) defines[dcnt++] = argv[++i];
        else if (strcmp(argv[i], "--can-import") == 0 && i + 1 < argc && icnt < 32) imports[icnt++] = argv[++i];
        else if (strcmp(argv[i], "--keep-previews") == 0) cfg.keep_preview_stubs = true;
        else if (strcmp(argv[i], "--warn-unknown") == 0) cfg.warn_unknown_attrs = true;
        else if (!path) path = argv[i];
    }
    if (!path) { fprintf(stderr, "missing swift file path\n"); return 2; }
    if (!cfg.file_path) cfg.file_path = path;
    cfg.defines = defines;
    cfg.define_count = dcnt;
    cfg.importable_modules = imports;
    cfg.importable_count = icnt;
    if (!emit_swift_only) {
        cfg.on_diag = print_diag_hook;
        cfg.on_diag_ctx = stderr;
    }

    size_t len = 0;
    char *src = slurp_file(path, &len);
    if (!src) { fprintf(stderr, "cannot read %s\n", path); return 2; }

    Arena a;
    arena_init(&a, 64 * 1024);
    double t0 = now_ms();
    ParseResult pr;
    SourceFile *sf = parse_source_file(&a, src, (uint32_t)len, &pr);
    if (!sf) { fprintf(stderr, "parse failed\n"); free(src); arena_free(&a); return 1; }
    double t1 = now_ms();

    MacroExpandResult mr;
    bool ok = macro_expand_file(&a, sf, &cfg, &mr);
    double t2 = now_ms();

    for (uint32_t i = 0; i < sf->decl_count; i++) {
        emit_decl(stdout, sf->decls[i], 0);
    }
    if (!emit_swift_only) {
        fprintf(stderr, "STATS ok=%d errors=%u warnings=%u if_eval=%u taken=%u dropped=%u pound=%u previews=%u obs_cls=%u obs_props=%u unsupported=%u unexpanded=%u parse_ms=%.3f expand_ms=%.3f\n",
                ok ? 1 : 0, mr.error_count, mr.warning_count,
                mr.stats.if_configs_evaluated, mr.stats.if_configs_taken_branches,
                mr.stats.if_configs_dropped_branches, mr.stats.pound_exprs_expanded,
                mr.stats.previews_stripped, mr.stats.observable_classes_expanded,
                mr.stats.observable_props_rewritten, mr.stats.unsupported_macros,
                mr.stats.unexpanded_uses, t1 - t0, t2 - t1);
    }

    arena_free(&a);
    free(src);
    return 0;
}

static int cmd_import(int argc, char **argv, bool is_modulemap) {
    const char *path = NULL;
    const char *rmod_out = NULL;
    const char *inc_dirs[32]; uint32_t icnt = 0;
    const char *fw_dirs[32]; uint32_t fcnt = 0;
    const char *defs[32]; uint32_t dcnt = 0;
    const char *mm_name = NULL;
    bool dump = false;
    bool dump_objc = false;
    bool dump_typedefs = false;

    ClangImportConfig cfg;
    clang_import_config_init(&cfg);

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-I") == 0 && i + 1 < argc && icnt < 32) inc_dirs[icnt++] = argv[++i];
        else if (strcmp(argv[i], "-F") == 0 && i + 1 < argc && fcnt < 32) fw_dirs[fcnt++] = argv[++i];
        else if (strcmp(argv[i], "-D") == 0 && i + 1 < argc && dcnt < 32) defs[dcnt++] = argv[++i];
        else if (strcmp(argv[i], "--module") == 0 && i + 1 < argc) { cfg.module_name = argv[++i]; mm_name = cfg.module_name; }
        else if (strcmp(argv[i], "--platform") == 0 && i + 1 < argc) cfg.platform = argv[++i];
        else if (strcmp(argv[i], "--minos") == 0 && i + 1 < argc) cfg.minos = argv[++i];
        else if (strcmp(argv[i], "--rmod") == 0 && i + 1 < argc) rmod_out = argv[++i];
        else if (strcmp(argv[i], "--dump") == 0) dump = true;
        else if (strcmp(argv[i], "--objc") == 0) dump_objc = true;
        else if (strcmp(argv[i], "--typedefs") == 0) dump_typedefs = true;
        else if (!path) path = argv[i];
    }
    if (!path) { fprintf(stderr, "missing input path\n"); return 2; }
    cfg.include_dirs = inc_dirs;
    cfg.include_dir_count = icnt;
    cfg.framework_dirs = fw_dirs;
    cfg.framework_dir_count = fcnt;
    cfg.defines = defs;
    cfg.define_count = dcnt;

    Arena a;
    arena_init(&a, 128 * 1024);
    ClangModule *mod = is_modulemap
        ? clang_import_modulemap(&a, path, mm_name, &cfg)
        : clang_import_header(&a, path, &cfg);
    if (!mod || mod->error_msg[0] != '\0') {
        fprintf(stderr, "import error: %s\n", mod ? mod->error_msg : "null");
        arena_free(&a);
        return 1;
    }

    int rc = 0;
    if (rmod_out) {
        rc = clang_import_write_rapidmod(mod, rmod_out, cfg.platform, cfg.minos);
        if (rc != 0) fprintf(stderr, "rmod_write failed: %s\n", rmod_out);
    }

    printf("IMPORT module=%.*s structs=%u enums=%u funcs=%u consts=%u typedefs=%u ifaces=%u headers=%u bytes=%u macros=%u dirs=%u skipped=%u elapsed_ms=%.3f\n",
           (int)mod->name.len, mod->name.ptr,
           mod->struct_count, mod->enum_count, mod->func_count,
           mod->const_count, mod->typedef_count, mod->interface_count,
           mod->stats.headers_parsed, mod->stats.bytes_lexed,
           mod->stats.macros_defined, mod->stats.directives_processed,
           mod->stats.skipped_errors, mod->stats.elapsed_ms);

    if (mod->link_lib_count || mod->link_framework_count) {
        printf("LINKS libs=%u fws=%u", mod->link_lib_count, mod->link_framework_count);
        for (uint32_t i = 0; i < mod->link_lib_count; i++)
            printf(" -l%.*s", (int)mod->link_libs[i].len, mod->link_libs[i].ptr);
        for (uint32_t i = 0; i < mod->link_framework_count; i++)
            printf(" -framework:%.*s", (int)mod->link_frameworks[i].len, mod->link_frameworks[i].ptr);
        printf("\n");
    }

    if (dump) {
        for (uint32_t i = 0; i < mod->struct_count; i++) {
            const ClangStruct *st = &mod->structs[i];
            if (!st->is_defined) continue;
            printf("STRUCT %.*s size=%u align=%u stride=%u fields=%u\n",
                   (int)st->name.len, st->name.ptr, st->size, st->align, st->stride, st->field_count);
            for (uint32_t j = 0; j < st->field_count; j++) {
                const ClangField *f = &st->fields[j];
                printf("  FIELD %.*s c=%.*s swift=%.*s off=%u size=%u align=%u\n",
                       (int)f->name.len, f->name.ptr,
                       (int)f->c_type.len, f->c_type.ptr,
                       (int)f->swift_type.len, f->swift_type.ptr,
                       f->byte_offset, f->size, f->align);
            }
        }
        for (uint32_t i = 0; i < mod->enum_count; i++) {
            const ClangEnum *en = &mod->enums[i];
            printf("ENUM %.*s base=%.*s swift=%.*s size=%u options=%d cases=%u\n",
                   (int)en->name.len, en->name.ptr,
                   (int)en->c_underlying_type.len, en->c_underlying_type.ptr,
                   (int)en->swift_underlying_type.len, en->swift_underlying_type.ptr,
                   en->size, en->is_options ? 1 : 0, en->case_count);
            for (uint32_t j = 0; j < en->case_count; j++) {
                printf("  CASE %.*s = %.*s\n",
                       (int)en->cases[j].name.len, en->cases[j].name.ptr,
                       (int)en->cases[j].raw_value_str.len, en->cases[j].raw_value_str.ptr);
            }
        }
        for (uint32_t i = 0; i < mod->func_count; i++) {
            const ClangFunc *fn = &mod->funcs[i];
            printf("FUNC %.*s sym=%.*s ret=%.*s params=%u\n",
                   (int)fn->name.len, fn->name.ptr,
                   (int)fn->mangled_sym.len, fn->mangled_sym.ptr,
                   (int)fn->swift_return_type.len, fn->swift_return_type.ptr,
                   fn->param_count);
        }
        for (uint32_t i = 0; i < mod->const_count; i++) {
            const ClangConst *cc = &mod->consts[i];
            printf("CONST %.*s type=%.*s val=%.*s\n",
                   (int)cc->name.len, cc->name.ptr,
                   (int)cc->swift_type.len, cc->swift_type.ptr,
                   (int)cc->value.len, cc->value.ptr);
        }
    }
    if (dump_objc) {
        for (uint32_t i = 0; i < mod->interface_count; i++) {
            const ClangObjCInterface *ifc = &mod->interfaces[i];
            printf("OBJC %s %.*s super=%.*s protos=%u props=%u methods=%u\n",
                   ifc->is_protocol ? "protocol" : "interface",
                   (int)ifc->name.len, ifc->name.ptr,
                   (int)ifc->superclass.len, ifc->superclass.ptr,
                   ifc->protocol_count, ifc->property_count, ifc->method_count);
            for (uint32_t j = 0; j < ifc->property_count; j++) {
                const ClangObjCProperty *pr = &ifc->properties[j];
                printf("  PROP %.*s type=%.*s ro=%d null=%d getter=%.*s\n",
                       (int)pr->name.len, pr->name.ptr,
                       (int)pr->swift_type.len, pr->swift_type.ptr,
                       pr->is_readonly ? 1 : 0, pr->is_nullable ? 1 : 0,
                       (int)pr->getter_name.len, pr->getter_name.ptr);
            }
            for (uint32_t j = 0; j < ifc->method_count; j++) {
                const ClangObjCMethod *om = &ifc->methods[j];
                printf("  METH %c%.*s ret=%.*s params=%u opt=%d\n",
                       om->is_class_method ? '+' : '-',
                       (int)om->selector.len, om->selector.ptr,
                       (int)om->swift_return_type.len, om->swift_return_type.ptr,
                       om->param_count, om->is_optional ? 1 : 0);
            }
        }
    }
    if (dump_typedefs) {
        for (uint32_t i = 0; i < mod->typedef_count; i++) {
            const ClangTypedef *td = &mod->typedefs[i];
            printf("TYPEDEF %.*s -> %.*s (size=%u align=%u fptr=%d)\n",
                   (int)td->name.len, td->name.ptr,
                   (int)td->swift_target.len, td->swift_target.ptr,
                   td->size, td->align, td->is_func_ptr ? 1 : 0);
        }
    }

    arena_free(&a);
    return rc;
}

static int cmd_dump_rmod(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "missing rmod path\n"); return 2; }
    RMod *m = rmod_open(argv[2]);
    if (!m) { fprintf(stderr, "rmod_open failed: %s\n", argv[2]); return 1; }
    rmod_dump(m, stdout);
    for (int i = 3; i < argc; i++) {
        const RModDeclRef *ref = rmod_find_decl(m, argv[i]);
        printf("LOOKUP %s found=%d kind=%u index=%u\n",
               argv[i], ref ? 1 : 0, ref ? ref->kind : 0, ref ? ref->index : 0);
    }
    rmod_close(m);
    return 0;
}

static int cmd_unit(void) {
    Arena a;
    arena_init(&a, 64 * 1024);

    /* 1. #if evaluator unit check */
    const char *src =
        "#if (os(iOS) || os(tvOS)) && targetEnvironment(simulator) && DEBUG && swift(>=6.0)\n"
        "let hit: Int = 1\n"
        "#else\n"
        "let hit: Int = 0\n"
        "#endif\n";
    ParseResult pr;
    SourceFile *sf = parse_source_file(&a, src, (uint32_t)strlen(src), &pr);
    assert(sf && pr.ok);
    const char *defs[] = {"DEBUG"};
    MacroConfig cfg;
    macro_config_init_defaults(&cfg);
    cfg.os = "iOS";
    cfg.target_env = "simulator";
    cfg.defines = defs;
    cfg.define_count = 1;
    MacroExpandResult mr;
    assert(macro_expand_file(&a, sf, &cfg, &mr));
    assert(sf->decl_count == 1);
    assert(sf->decls[0]->kind == DECL_LET);
    assert(sf->decls[0]->as.var_decl.bindings[0].init->kind == EXPR_INT);
    assert(sv_eq_cstr(sf->decls[0]->as.var_decl.bindings[0].init->as.lit, "1"));

    /* 2. clang_import_buffer unit check */
    const char *hdr =
        "#define MAGIC_NUM (1 << 5)\n"
        "struct Pair { char tag; double val; };\n"
        "extern int32_t add_pair(const struct Pair *p, int32_t delta);\n";
    ClangImportConfig ccfg;
    clang_import_config_init(&ccfg);
    ClangModule *mod = clang_import_buffer(&a, "unit.h", hdr, (uint32_t)strlen(hdr), &ccfg);
    assert(mod);
    const ClangStruct *pair = clang_mod_find_struct(mod, "Pair");
    assert(pair && pair->size == 16 && pair->align == 8);
    assert(pair->fields[0].byte_offset == 0 && pair->fields[1].byte_offset == 8);
    const ClangFunc *fn = clang_mod_find_func(mod, "add_pair");
    assert(fn && fn->param_count == 2 && sv_eq_cstr(fn->mangled_sym, "_add_pair"));
    const ClangConst *mc = clang_mod_find_const(mod, "MAGIC_NUM");
    assert(mc && sv_eq_cstr(mc->value, "32"));

    arena_free(&a);
    printf("UNIT OK\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s {macro|emit-swift|import-header|import-modulemap|dump-rmod|unit} ...\n", argv[0]);
        return 2;
    }
    if (strcmp(argv[1], "macro") == 0) return cmd_macro(argc, argv, false);
    if (strcmp(argv[1], "emit-swift") == 0) return cmd_macro(argc, argv, true);
    if (strcmp(argv[1], "import-header") == 0) return cmd_import(argc, argv, false);
    if (strcmp(argv[1], "import-modulemap") == 0) return cmd_import(argc, argv, true);
    if (strcmp(argv[1], "dump-rmod") == 0) return cmd_dump_rmod(argc, argv);
    if (strcmp(argv[1], "unit") == 0) return cmd_unit();
    fprintf(stderr, "unknown subcommand: %s\n", argv[1]);
    return 2;
}
