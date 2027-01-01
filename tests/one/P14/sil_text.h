/*
 * sil_text.h: IrSig the way the stock compiler prints a function type, and the stock text brought into one form, so that
 * both can be compared as strings. For tests only.
 *
 * Parameters are called $0, $1, ... in order. What stock writes as `@substituted <A> (@in A) -> () for <Int>` is filled
 * in: `(@in Int) -> ()`. The conventions stay those of the pattern, and they are what the comparison is about.
 */
#ifndef RAPIDC_P14_SIL_TEXT_H
#define RAPIDC_P14_SIL_TEXT_H

#include "one_abi.h"
#include "tl.h"

/* ---- Ours ---- */

static const char *text_of(const OneText *t) { return t->items ? t->items : ""; }

typedef struct Sil { OneCx *cx; OneText out; const GenSig *sig; } Sil;

static void sil_sig(Sil *s, const IrSig *sig, bool nested);
static void sil_type(Sil *s, const Ty *t, bool formal_param);

static uint32_t flat_param(const GenSig *sig, uint32_t depth, uint32_t index) {
    uint32_t n = index;
    for (uint32_t i = 0; sig && i < depth && i < sig->depth_count; i++) n += sig->depth_counts[i];
    return n;
}

static void sil_list(Sil *s, const Ty *const *types, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (i) one_text(&s->out, ", ");
        sil_type(s, types[i], false);
    }
}

/* `Two<Int, String>.In<Cls>`: every declaration with the arguments of its own. Returns how many those before it have too. */
static uint32_t sil_named(Sil *s, const Dcl *d, const Ty *t) {
    const GenSig *own;
    const uint32_t from = d->parent && dcl_is_type(d->parent) ? sil_named(s, d->parent, t) : 0;
    one_text(&s->out, "%s%.*s", d->parent && dcl_is_type(d->parent) ? "." : "", (int)d->name.len, d->name.ptr);
    if (!dcl_sig(s->cx, d, &own) || !own || own->param_count <= from || own->param_count > t->as.nominal.arg_count) return from;
    one_text(&s->out, "<");
    for (uint32_t i = from; i < own->param_count; i++) {
        const Ty *arg = t->as.nominal.args[i];
        if (i > from) one_text(&s->out, ", ");
        if (own->params[i].is_pack && ty_is(arg, TY_PARAM)) one_text(&s->out, "repeat ");
        if (ty_is(arg, TY_PACK)) sil_list(s, arg->as.pack.elems, arg->as.pack.count);
        else sil_type(s, arg, false);
    }
    one_text(&s->out, ">");
    return own->param_count;
}

static void sil_nominal(Sil *s, const Ty *t) { sil_named(s, t->as.nominal.decl, t); }

static void sil_exist(Sil *s, const Ty *t) {
    uint32_t n = 0;
    if (t->as.exist.superclass) {
        sil_type(s, t->as.exist.superclass, false);
        n++;
    }
    bool implied = t->as.exist.superclass != NULL;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        const Dcl *p = t->as.exist.protos[i];
        implied |= (p->flags & DCL_F_CLASS_BOUND) != 0;
        one_text(&s->out, "%s%.*s", n++ ? " & " : "", (int)p->name.len, p->name.ptr);
        if (t->as.exist.req_count) {
            one_text(&s->out, "<");
            for (uint32_t k = 0; k < t->as.exist.req_count; k++) {
                if (k) one_text(&s->out, ", ");
                sil_type(s, t->as.exist.reqs[k].type, false);
            }
            one_text(&s->out, ">");
        }
    }
    if (t->as.exist.any_object && !implied) one_text(&s->out, "%sAnyObject", n++ ? " & " : "");
    if (!n) one_text(&s->out, "Any");
}

static bool is_bare_exist(const Ty *t) {
    return !t->as.exist.proto_count && !t->as.exist.superclass;
}

static void sil_func(Sil *s, const Ty *t, bool formal_param) {
    const TyFunc *f = &t->as.func;
    if (f->iso == TY_ISO_ERASED) one_text(&s->out, "@isolated(any) ");
    if (f->iso == TY_ISO_GLOBAL_ACTOR) {
        one_text(&s->out, "@");
        sil_type(s, f->global_actor, false);
        one_text(&s->out, " ");
    }
    if (formal_param && f->escaping) one_text(&s->out, "@escaping ");
    if (f->sendable) one_text(&s->out, "@Sendable ");
    if (f->rep == TY_REP_C) one_text(&s->out, "@convention(c) ");
    if (f->rep == TY_REP_BLOCK) one_text(&s->out, "@convention(block) ");
    one_text(&s->out, "(");
    for (uint32_t i = 0; i < f->param_count; i++) {
        if (i) one_text(&s->out, ", ");
        if (f->params[i].own == TY_OWN_INOUT) one_text(&s->out, "inout ");
        sil_type(s, f->params[i].type, true);
        if (f->params[i].variadic) one_text(&s->out, "...");
    }
    one_text(&s->out, ")%s%s -> ", f->async ? " async" : "", f->thrown ? " throws" : "");
    sil_type(s, f->result, false);
}

static void sil_type(Sil *s, const Ty *t, bool formal_param) {
    static const char *const metas[] = {"", "@thin ", "@thick ", "@objc_metatype "};
    static const char *const refs[] = {"@sil_weak ", "@sil_unowned ", "@sil_unmanaged "};
    bool around;
    switch (t->kind) {
    case TY_BUILTIN: one_text(&s->out, "Builtin.%.*s", (int)t->as.builtin.len, t->as.builtin.ptr); return;
    case TY_NOMINAL: sil_nominal(s, t); return;
    case TY_TUPLE:
        one_text(&s->out, "(");
        for (uint32_t i = 0; i < t->as.tuple.count; i++) {
            const TyElem *e = &t->as.tuple.elems[i];
            if (i) one_text(&s->out, ", ");
            if (e->label.len) one_text(&s->out, "%.*s: ", (int)e->label.len, e->label.ptr);
            sil_type(s, e->type, false);
        }
        one_text(&s->out, ")");
        return;
    case TY_FUNC: sil_func(s, t, formal_param); return;
    case TY_LFUNC: sil_sig(s, t->as.lfunc, true); return;
    case TY_METATYPE:
        one_text(&s->out, "%s", metas[t->meta]);
        if (ty_is(t->as.inner, TY_EXIST)) {
            one_text(&s->out, "(any ");
            sil_exist(s, t->as.inner);
            one_text(&s->out, ").Type");
            return;
        }
        around = ty_is(t->as.inner, TY_FUNC) || (ty_is(t->as.inner, TY_PARAM) && t->as.inner->as.param.is_pack);
        if (around) one_text(&s->out, "(");
        sil_type(s, t->as.inner, false);
        one_text(&s->out, around ? ").Type" : ".Type");
        return;
    case TY_EXIST_META:
        one_text(&s->out, "%sany ", metas[t->meta]);
        sil_exist(s, t->as.inner);
        one_text(&s->out, ".Type");
        return;
    case TY_EXIST:
        if (!is_bare_exist(t)) one_text(&s->out, "any ");
        sil_exist(s, t);
        return;
    case TY_PARAM:
        one_text(&s->out, "%s$%u%s", t->as.param.is_pack ? "each " : "",
                 flat_param(s->sig, t->as.param.depth, t->as.param.index), "");
        return;
    case TY_ASSOC:
        around = ty_is(t->as.assoc.base, TY_PARAM) && t->as.assoc.base->as.param.is_pack;
        if (around) one_text(&s->out, "(");
        sil_type(s, t->as.assoc.base, false);
        one_text(&s->out, "%s.", around ? ")" : "");
        one_text(&s->out, "%.*s", (int)t->as.assoc.assoc->name.len, t->as.assoc.assoc->name.ptr);
        return;
    case TY_OPAQUE:
        one_text(&s->out, "some%u", t->as.opaque.index);
        if (!t->as.opaque.subs || !t->as.opaque.subs->sig) return;
        one_text(&s->out, "<");
        sil_list(s, t->as.opaque.subs->types, t->as.opaque.subs->sig->param_count);
        one_text(&s->out, ">");
        return;
    case TY_PACK:
        one_text(&s->out, "Pack{");
        sil_list(s, t->as.pack.elems, t->as.pack.count);
        one_text(&s->out, "}");
        return;
    case TY_PACK_EXPANSION:
        one_text(&s->out, "repeat ");
        sil_type(s, t->as.inner, false);
        return;
    case TY_SELF:
        one_text(&s->out, "@dynamic_self ");
        sil_type(s, t->as.inner, false);
        return;
    case TY_REF:
        one_text(&s->out, "%s", refs[t->as.ref.kind]);
        sil_type(s, t->as.ref.type, false);
        return;
    case TY_INTEGER: one_text(&s->out, "%lld", (long long)t->as.integer); return;
    default: one_text(&s->out, "?"); return;
    }
}

static const char *conv_text(IrConv c) {
    switch (c) {
    case IR_IN_OWNED:
    case IR_OUT_OWNED: return "@owned ";
    case IR_IN_GUARANTEED:
    case IR_OUT_GUARANTEED: return "@guaranteed ";
    case IR_OUT_GUARANTEED_ADDRESS: return "@guaranteed_address ";
    case IR_IN_TRIVIAL:
    case IR_OUT_TRIVIAL: return "";
    case IR_INDIRECT_IN: return "@in ";
    case IR_INDIRECT_IN_GUARANTEED: return "@in_guaranteed ";
    case IR_INDIRECT_INOUT:
    case IR_OUT_INOUT: return "@inout ";
    case IR_INDIRECT_ALIASABLE: return "@inout_aliasable ";
    case IR_PACK_GUARANTEED: return "@pack_guaranteed ";
    case IR_PACK_OWNED: return "@pack_owned ";
    case IR_PACK_INOUT: return "@pack_inout ";
    case IR_OUT_UNOWNED: return "@unowned ";
    case IR_OUT_AUTORELEASED: return "@autoreleased ";
    case IR_OUT_INNER_POINTER: return "@unowned_inner_pointer ";
    case IR_INDIRECT_OUT: return "@out ";
    case IR_PACK_OUT: return "@pack_out ";
    }
    return "? ";
}

static bool is_foreign_rep(IrRep r) { return r == IR_REP_C || r == IR_REP_OBJC_METHOD || r == IR_REP_BLOCK; }

static void sil_slot(Sil *s, const IrSlotTy *t, IrRep rep) {
    if (t->isolated) one_text(&s->out, "@sil_isolated ");
    if (t->sending) one_text(&s->out, "@sil_sending ");
    /* A plain object there is one without ownership, see TL_IN_UNOWNED in tl_sig_foreign.c. */
    bool plain = is_foreign_rep(rep) && t->conv == IR_IN_GUARANTEED;
    one_text(&s->out, "%s", plain ? "" : conv_text(t->conv));
    sil_type(s, t->ty, false);
}

static void sil_req(Sil *s, const GenReq *r) {
    /* SIL spells equal pack lengths as a single expansion of both packs. */
    if (r->kind == GEN_SAME_SHAPE) {
        one_text(&s->out, "(repeat (");
        sil_type(s, r->subject, false);
        one_text(&s->out, ", ");
        sil_type(s, r->type, false);
        one_text(&s->out, ")) : Any");
        return;
    }
    const Ty *root = r->subject;
    while (ty_is(root, TY_ASSOC)) root = root->as.assoc.base;
    bool pack = ty_is(root, TY_PARAM) && s->sig->params[flat_param(s->sig, root->as.param.depth, root->as.param.index)].is_pack;
    if (pack) one_text(&s->out, root->as.param.is_pack ? "repeat " : "repeat each ");
    sil_type(s, r->subject, false);
    if (r->kind == GEN_ANY_OBJECT) one_text(&s->out, " : AnyObject");
    else if (r->kind == GEN_CONFORMS) one_text(&s->out, " : %.*s", (int)r->proto->name.len, r->proto->name.ptr);
    else {
        one_text(&s->out, r->kind == GEN_SUPERCLASS ? " : " : r->kind == GEN_SAME_TYPE ? " == " : " ~ ");
        if (r->type) sil_type(s, r->type, false);
    }
}

static void sil_generics(Sil *s, const GenSig *g) {
    uint32_t n = 0;
    one_text(&s->out, "<");
    for (uint32_t i = 0; i < g->param_count; i++) one_text(&s->out, "%s$%u", i ? ", " : "", i);
    for (uint32_t i = 0; i < g->param_count; i++) {
        if (g->params[i].not_copyable) one_text(&s->out, "%s$%u : ~Copyable", n++ ? ", " : " where ", i);
        if (g->params[i].is_value) one_text(&s->out, "%s$%u : Int", n++ ? ", " : " where ", i);
    }
    for (uint32_t i = 0; i < g->req_count; i++) {
        one_text(&s->out, n++ ? ", " : " where ");
        sil_req(s, &g->reqs[i]);
    }
    one_text(&s->out, "> ");
}

static void sil_attributes(Sil *s, const IrSig *sig, bool nested) {
    if (sig->coro == IR_CORO_YIELD_ONCE) one_text(&s->out, "@yield_once ");
    if (sig->erased_iso) one_text(&s->out, "@isolated(any) ");
    if (nested && sig->rep == IR_REP_BLOCK) one_text(&s->out, "@convention(block) ");
    if (nested && sig->rep == IR_REP_C) one_text(&s->out, "@convention(c) ");
    if (nested && sig->rep == IR_REP_THIN) one_text(&s->out, "@convention(thin) ");
    if (sig->rep == IR_REP_WITNESS) {
        one_text(&s->out, "@convention(witness_method: %.*s) ", (int)sig->witness_proto->name.len,
                 sig->witness_proto->name.ptr);
    }
    if (!nested && sig->rep == IR_REP_THIN) one_text(&s->out, "@convention(thin) ");
    if (sig->rep == IR_REP_METHOD) one_text(&s->out, "@convention(method) ");
    if (sig->rep == IR_REP_OBJC_METHOD) one_text(&s->out, "@convention(objc_method) ");
    if (!nested && sig->rep == IR_REP_C) one_text(&s->out, "@convention(c) ");
    if (sig->pseudogeneric) one_text(&s->out, "@pseudogeneric ");
    if (sig->caller_iso) one_text(&s->out, "@caller_isolated ");
    if (sig->noescape) one_text(&s->out, "@noescape ");
    if (sig->sendable) one_text(&s->out, "@Sendable ");
    if (sig->async) one_text(&s->out, "@async ");
    if (sig->rep == IR_REP_THICK) one_text(&s->out, "@callee_guaranteed ");
}

static void sil_sig(Sil *s, const IrSig *sig, bool nested) {
    const GenSig *before = s->sig;
    if (sig->generics) s->sig = sig->generics;
    sil_attributes(s, sig, nested);
    if (sig->generics) sil_generics(s, sig->generics);
    one_text(&s->out, "(");
    for (uint32_t i = 0; i < sig->param_count; i++) {
        if (i) one_text(&s->out, ", ");
        sil_slot(s, &sig->params[i], sig->rep);
    }
    one_text(&s->out, ") -> ");
    uint32_t outs = sig->yield_count + sig->result_count + (sig->error ? 1u : 0u), n = 0;
    if (outs != 1) one_text(&s->out, "(");
    for (uint32_t i = 0; i < sig->yield_count; i++) {
        one_text(&s->out, "%s@yields ", n++ ? ", " : "");
        sil_slot(s, &sig->yields[i], sig->rep);
    }
    for (uint32_t i = 0; i < sig->result_count; i++) {
        if (n++) one_text(&s->out, ", ");
        sil_slot(s, &sig->results[i], sig->rep);
    }
    if (sig->error) {
        one_text(&s->out, "%s%s", n++ ? ", " : "", sig->error->conv == IR_INDIRECT_OUT ? "@error_indirect " : "@error ");
        sil_type(s, sig->error->ty, false);
    }
    if (outs != 1) one_text(&s->out, ")");
    s->sig = before;
}

static const char *sil_text(OneCx *cx, const IrSig *sig) {
    Sil s = {.cx = cx, .out = {.arena = cx->arena}};
    sil_sig(&s, sig, false);
    return text_of(&s.out);
}

/* ---- Theirs ---- */

typedef struct Span { const char *at; size_t len; } Span;
typedef struct Names { Span from[32]; const char *to[32]; uint32_t count; } Names;       /* enough for the probes */

static char *copy_span(Arena *a, Span s) {
    char *out = one_alloc(a, s.len + 1);
    memcpy(out, s.at, s.len);
    return out;
}

/* The end of the text up to `stop` outside of all brackets; the length if there is none. `->` is no bracket. */
static size_t find_outside(const char *s, size_t from, const char *stop) {
    int depth = 0;
    size_t i = from, n = strlen(stop);
    for (; s[i]; i++) {
        if (!depth && !strncmp(s + i, stop, n)) return i;
        if (s[i] == '-' && s[i + 1] == '>') i++;
        else if (strchr("(<{[", s[i])) depth++;
        else if (strchr(")>}]", s[i])) depth--;
    }
    return i;
}

static bool is_word(char c) {
    return c == '_' || c == '$' || (c & 0x80) || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

/* "A, each B where A : P": the names. Returns the text behind the names. */
static const char *read_names(Arena *a, const char *list, Names *out) {
    size_t end = find_outside(list, 0, " where ");
    const char *text = copy_span(a, (Span){list, end});
    for (size_t at = 0; text[at];) {
        size_t next = find_outside(text, at, ", ");
        size_t from = at;
        if (!strncmp(text + from, "each ", 5)) from += 5;
        else if (!strncmp(text + from, "let ", 4)) from += 4;
        size_t stop = from;
        while (is_word(text[stop])) stop++;
        if (out->count < 32) out->from[out->count++] = (Span){text + from, stop - from};
        at = text[next] ? next + 2 : next;
    }
    return list + end;
}

/* Every name replaced at once. `repeat each X` for a pack X = Pack{..} gives what is in the braces. */
static const char *put_names(Arena *a, const char *s, const Names *names) {
    OneText out = {.arena = a};
    for (size_t i = 0; s[i];) {
        bool pack = !strncmp(s + i, "repeat each ", 12);
        size_t from = pack ? i + 12 : i, end = from;
        if (!is_word(s[from])) {
            one_text(&out, "%c", s[i++]);
            continue;
        }
        while (is_word(s[end])) end++;
        const char *to = NULL;
        bool member = i && s[i - 1] == '.';
        for (uint32_t k = 0; k < names->count && !member; k++) {
            if (names->from[k].len == end - from && !strncmp(names->from[k].at, s + from, end - from)) to = names->to[k];
        }
        if (to && pack && !strncmp(to, "Pack{", 5)) one_text(&out, "%.*s", (int)(strlen(to) - 6), to + 5);
        else if (to) one_text(&out, "%s%s", pack ? "repeat each " : "", to);
        else one_text(&out, "%.*s", (int)(end - i), s + i);
        i = end;
    }
    return text_of(&out);
}

static const char *fill_in(Arena *a, const char *s) {
    static const char mark[] = "@substituted <";
    const char *hit = strstr(s, mark);
    if (!hit) return s;
    size_t before = (size_t)(hit - s), list = before + sizeof mark - 1, close = find_outside(s, list, ">");
    size_t body = close + 2, end = find_outside(s, body, " for <");
    if (!s[end]) return s;
    size_t args = end + 6, stop = find_outside(s, args, ">");
    Names names = {0};
    read_names(a, copy_span(a, (Span){s + list, close - list}), &names);
    const char *given = fill_in(a, copy_span(a, (Span){s + args, stop - args}));
    for (uint32_t i = 0, at = 0; i < names.count; i++) {
        size_t next = find_outside(given, at, ", ");
        names.to[i] = copy_span(a, (Span){given + at, next - at});
        at = (uint32_t)(given[next] ? next + 2 : next);
    }
    const char *inner = put_names(a, fill_in(a, copy_span(a, (Span){s + body, end - body})), &names);
    return one_printf(a, "%.*s%s%s", (int)before, s, inner, fill_in(a, s + stop + 1));
}

static const char *drop(Arena *a, const char *s, const char *what, const char *by) {
    OneText out = {.arena = a};
    size_t n = strlen(what);
    for (const char *hit; (hit = strstr(s, what)); s = hit + n) one_text(&out, "%.*s%s", (int)(hit - s), s, by);
    one_text(&out, "%s", s);
    return text_of(&out);
}

/* `-> (@owned X)` is `-> @owned X`; `-> (A, B)` and `-> ()` stay. */
static const char *drop_brackets(Arena *a, const char *s) {
    const char *hit = s;
    while ((hit = strstr(hit, "-> ("))) {
        size_t open = (size_t)(hit - s) + 4, comma = find_outside(s, open, ","), close = find_outside(s, open, ")");
        /* find_outside stops at the bracket that closes this one, since the text behind has more closing ones. */
        size_t depth = 1, i = open;
        for (; s[i]; i++) {
            if (s[i] == '-' && s[i + 1] == '>') i++;
            else if (s[i] == '(') depth++;
            else if (s[i] == ')' && !--depth) break;
        }
        close = i;
        const char *follows = s + close + 1;
        bool whole = !*follows || *follows == ',' || *follows == ')' || *follows == '>' || *follows == '}';
        if (close > open && comma > close && whole && strncmp(follows, " ->", 3) != 0) {
            s = one_printf(a, "%.*s%.*s%s", (int)(open - 1), s, (int)(close - open), s + open, follows);
            hit = s + open - 1;
        } else {
            hit = s + open;
        }
    }
    return s;
}

/* The first list of names in front of the parameters: those of the function itself. */
static const char *number_names(Arena *a, const char *s) {
    size_t open = 0;
    while (s[open] == '@') {                    /* attributes, with brackets or without */
        while (s[open] && s[open] != ' ' && s[open] != '(') open++;
        if (s[open] == '(') while (s[open] && s[open++] != ')') continue;
        if (s[open] == ' ') open++;
    }
    if (s[open] != '<') return s;
    Names names = {0};
    size_t at = open, close = open;
    OneText where = {.arena = a};
    while (s[at] == '<') {                      /* one list for each depth */
        close = find_outside(s, at + 1, ">");
        const char *rest = read_names(a, copy_span(a, (Span){s + at + 1, close - at - 1}), &names);
        if (*rest) one_text(&where, "%s", rest);
        at = close + 1;
    }
    OneText list = {.arena = a};
    for (uint32_t i = 0; i < names.count; i++) {
        names.to[i] = one_printf(a, "$%u", i);
        one_text(&list, "%s$%u", i ? ", " : "", i);
    }
    return one_printf(a, "%.*s<%s%s>%s", (int)open, s, text_of(&list), put_names(a, text_of(&where), &names),
                      put_names(a, s + at, &names));
}

static const char *drop_opaque_names(Arena *a, const char *s) {
    const char *hit;
    while ((hit = strstr(s, "@_opaqueReturnTypeOf("))) {
        const char *comma = strstr(hit, ", "), *end = strstr(hit, ") __");
        if (!comma || !end) break;
        s = one_printf(a, "%.*ssome%.*s%s", (int)(hit - s), s, (int)(end - comma - 2), comma + 2, end + 4);
    }
    return s;
}

static const char *stock_text(Arena *a, const char *s) {
    s = drop(a, s, "@sil_implicit_leading_param ", "");
    s = drop(a, s, "@callee_unowned ", "");
    s = drop(a, s, "@escaping @callee_guaranteed ", "@callee_guaranteed ");
    s = drop_opaque_names(a, s);
    s = number_names(a, s);
    return drop_brackets(a, fill_in(a, s));
}

#endif /* RAPIDC_P14_SIL_TEXT_H */
