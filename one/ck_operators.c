/* ck_operators.c: operators, their declarations and their precedence groups. */
#include "ck.h"
#include "dcl_in.h"
#include "dcl_lists.h"

#define NAME(d) (int)(d)->name.len, (d)->name.ptr

/* The fixities, MOD_PREFIX and so on, that any file of the module sees a declaration for. False: not known. */
static bool declared(OneCx *cx, const Dcl *d, uint64_t *out) {
    const DclMod *own = dcl_rec(d)->mod;
    *out = 0;
    for (uint32_t i = 0; i < own->files.count; i++) {
        DclVec found = {0};
        const DclFile *f = own->files.items[i];
        if (f != dcl_rec(d)->in && *out) continue;
        if (!dcl_operators(cx, f, d->name, false, &found)) return false;
        for (uint32_t k = 0; k < found.count; k++) *out |= dcl_mods(found.items[k]) & (MOD_PREFIX | MOD_POSTFIX | MOD_INFIX);
    }
    return true;
}

/* False: it has an error, and nothing else is said about it. */
bool ck_check_operator(OneCx *cx, const Dcl *d) {
    const AstDecl *a = d->ast;
    const uint32_t count = a->as.func_decl.param_count;
    const uint64_t says = a->mods & (MOD_PREFIX | MOD_POSTFIX);
    uint64_t has;
    if (count == 0 || count > 2) return ck_error(cx, ck_loc(cx, d), "invalid_arg_count_for_operator", "operators must have one or two arguments");
    if (!declared(cx, d, &has)) return true;
    if (count == 1 && !says) {
        const char *word = (has & (MOD_PREFIX | MOD_POSTFIX)) == MOD_PREFIX ? "prefix" : (has & (MOD_PREFIX | MOD_POSTFIX)) == MOD_POSTFIX ? "postfix" : NULL;
        if (word) return ck_error(cx, ck_loc(cx, d), "unary_op_missing_prepos_attribute", "%s unary operator missing '%s' modifier", word, word);
        return ck_error(cx, ck_loc(cx, d), "declared_unary_op_without_attribute", "unary operator implementation must have a 'prefix' or 'postfix' modifier");
    }
    if (!(has & (count == 2 ? MOD_INFIX : says)))
        return ck_error(cx, ck_loc(cx, d), "declared_operator_without_operator_decl", "operator implementation without matching operator declaration");
    return true;
}

static void check_group(OneCx *cx, const Dcl *d, StrView name, SrcLoc loc) {
    DclVec found = {0};
    if (name.len && dcl_operators(cx, dcl_rec(d)->in, name, true, &found) && !found.count)
        (void)ck_error(cx, loc, "unknown_precedence_group", "unknown precedence group '%.*s'", (int)name.len, name.ptr);
}

/* Of the same module. NULL: none. */
static const Dcl *group_here(const Dcl *d, StrView name) {
    const DclMod *mod = dcl_rec(d)->mod;
    for (uint32_t f = 0; f < mod->files.count; f++) {
        const DclVec *top = &mod->files.items[f]->top;
        for (uint32_t i = 0; i < top->count; i++)
            if (top->items[i]->kind == DCL_PRECEDENCE && top->items[i]->ast && sv_eq(top->items[i]->name, name))
                return top->items[i];
    }
    return NULL;
}

/* Does `from` name `to`, step by step? Stock does not ask in which direction. The first group of a circle is named. */
static bool leads_to(OneCx *cx, const Dcl *from, const Dcl *to, DclVec *seen) {
    const uint32_t higher = from->ast->as.precedence_decl.higher_count;
    for (uint32_t i = 0; i < higher + from->ast->as.precedence_decl.lower_count; i++) {
        const Dcl *next = group_here(from, i < higher ? from->ast->as.precedence_decl.higher_than[i] : from->ast->as.precedence_decl.lower_than[i - higher]);
        bool known = next == NULL;
        if (next == to) return true;
        for (uint32_t k = 0; k < seen->count; k++) known |= seen->items[k] == next;
        if (known || next->file < to->file || (next->file == to->file && next->loc.offset < to->loc.offset)) continue;
        *ONE_PUSH(cx->scratch, seen) = next;
        if (leads_to(cx, next, to, seen)) return true;
    }
    return false;
}

static bool is_second(const Dcl *d) {
    const uint64_t fixity = MOD_PREFIX | MOD_POSTFIX | MOD_INFIX;
    const DclVec *top = &dcl_rec(d)->in->top;
    for (uint32_t i = 0; i < top->count && top->items[i] != d; i++) {
        const Dcl *o = top->items[i];
        if (o->kind == d->kind && o->ast && sv_eq(o->name, d->name) && !((dcl_mods(o) ^ dcl_mods(d)) & fixity)) return true;
    }
    return false;
}

void ck_check_operator_decl(OneCx *cx, const Dcl *d) {
    const AstDecl *a = d->ast;
    if (is_second(d)) {
        if (d->kind == DCL_OPERATOR) (void)ck_error(cx, d->loc, "operator_redeclared", "operator redeclared");
        else (void)ck_error(cx, d->loc, "precedence_group_redeclared", "precedence group redeclared");
        return;
    }
    if (d->kind == DCL_OPERATOR) {
        const AstIdent *g = &a->as.operator_decl.precedence_group;
        check_group(cx, d, g->name, g->loc.line ? g->loc : d->loc);
        return;
    }
    /* Where a group stands in the list is not kept: the line of the declaration is right for one that fits a line. */
    for (uint32_t i = 0; i < a->as.precedence_decl.higher_count; i++) check_group(cx, d, a->as.precedence_decl.higher_than[i], d->loc);
    for (uint32_t i = 0; i < a->as.precedence_decl.lower_count; i++) check_group(cx, d, a->as.precedence_decl.lower_than[i], d->loc);
    DclVec seen = {0};
    if (leads_to(cx, d, d, &seen)) (void)ck_error(cx, d->loc, "precedence_group_cycle", "cycle in 'higherThan' relation");
    for (uint32_t i = 0; i < a->as.precedence_decl.lower_count; i++)
        if (group_here(d, a->as.precedence_decl.lower_than[i]))
            (void)ck_error(cx, d->loc, "precedence_group_lower_within_module",
                           "precedence group cannot be given lower precedence than group in same module; make the other precedence group higher than this one instead");
}
