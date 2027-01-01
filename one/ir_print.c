/*
 * ir_print.c: the text form of a module, a function and a lowered signature. The form of each instruction is in
 * ir_syntax. Values and blocks are numbered in the order of the text, so that the same IR always gives the same text.
 */
#include "ir_priv.h"
#include "one_abi.h"

#include <stdlib.h>

/* ---- Writing ---- */

char *irt_room(OneText *t, uint32_t bytes) {
    if (!t->items || bytes >= t->cap - t->count) {
        uint64_t cap = ((uint64_t)t->count + bytes + 64) * 2;
        if ((uint64_t)t->count + bytes >= UINT32_MAX) { fputs("rapidc: a text of more than 4 GB\n", stderr); abort(); }
        if (cap > UINT32_MAX) cap = UINT32_MAX;
        char *items = arena_alloc(t->arena, (size_t)cap, 1);
        if (!items) items = one_alloc(t->arena, (size_t)cap);        /* ends the process with a message */
        if (t->count) memcpy(items, t->items, t->count);
        t->items = items;
        t->cap = (uint32_t)cap;
        items[t->count] = 0;
    }
    return t->items + t->count;
}

void irt_number(OneText *t, uint64_t n) {
    char digits[20];
    uint32_t at = sizeof digits;
    do digits[--at] = (char)('0' + n % 10); while (n /= 10);
    irt_bytes(t, digits + at, (uint32_t)sizeof digits - at);
}

static void hex(OneText *t, uint64_t n, uint32_t width) {
    static const char digits[] = "0123456789ABCDEF";
    char text[16];
    uint32_t at = sizeof text;
    do text[--at] = digits[n & 15]; while ((n >>= 4) || sizeof text - at < width);
    irt_bytes(t, text + at, (uint32_t)sizeof text - at);
}

void irt_quoted(OneText *t, const char *p, uint32_t len) {
    irt_char(t, '"');
    for (uint32_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c == '"' || c == '\\') { irt_char(t, '\\'); irt_char(t, (char)c); }
        else if (c == '\n') irt_str(t, "\\n");
        else if (c == '\t') irt_str(t, "\\t");
        else if (c < 0x20 || c >= 0x7f) { irt_str(t, "\\x"); hex(t, c, 2); }
        else irt_char(t, (char)c);
    }
    irt_char(t, '"');
}

static void symbol(OneText *t, const char *s) {
    irt_char(t, '@');
    const char *p = s;
    while (ir_is_name_char(*p) || *p == '.') p++;
    if (*p || p == s) irt_quoted(t, s, (uint32_t)strlen(s));
    else irt_str(t, s);
}

/* ---- Signatures ---- */

static const char *const conv_names[] = {
    [IR_IN_OWNED] = "@owned ", [IR_IN_GUARANTEED] = "@guaranteed ", [IR_IN_TRIVIAL] = "", [IR_INDIRECT_IN] = "@in ",
    [IR_INDIRECT_IN_GUARANTEED] = "@in_guaranteed ", [IR_INDIRECT_INOUT] = "@inout ",
    [IR_INDIRECT_ALIASABLE] = "@inout_aliasable ", [IR_PACK_GUARANTEED] = "@pack_guaranteed ",
    [IR_PACK_OWNED] = "@pack_owned ", [IR_PACK_INOUT] = "@pack_inout ", [IR_OUT_OWNED] = "@owned ",
    [IR_OUT_TRIVIAL] = "", [IR_OUT_UNOWNED] = "@unowned ", [IR_OUT_AUTORELEASED] = "@autoreleased ",
    [IR_OUT_INNER_POINTER] = "@unowned_inner_pointer ", [IR_OUT_GUARANTEED] = "@guaranteed ",
    [IR_OUT_GUARANTEED_ADDRESS] = "@guaranteed_address ", [IR_OUT_INOUT] = "@inout ",
    [IR_INDIRECT_OUT] = "@out ", [IR_PACK_OUT] = "@pack_out ",
};
static const char *const rep_names[] = {
    [IR_REP_THICK] = "@callee_guaranteed ", [IR_REP_THIN] = "@convention(thin) ",
    [IR_REP_METHOD] = "@convention(method) ",
    [IR_REP_CLOSURE] = "@convention(closure) ", [IR_REP_OBJC_METHOD] = "@convention(objc_method) ",
    [IR_REP_C] = "@convention(c) ", [IR_REP_BLOCK] = "@convention(block) ",
    [IR_REP_KEYPATH_GETTER] = "@convention(keypath_accessor_getter) ",
    [IR_REP_KEYPATH_SETTER] = "@convention(keypath_accessor_setter) ",
    [IR_REP_KEYPATH_EQUALS] = "@convention(keypath_accessor_equals) ",
    [IR_REP_KEYPATH_HASH] = "@convention(keypath_accessor_hash) ",
};

/* ---- What C adds: `@c_signed`, `@c_homogeneous(0:4:4:0:float, 4:4:4:0:float)` ----
 * A piece is offset:size:width:bits:class, then :s and :z for what is extended. */
static const char *const foreign_names[] = {
    [ABI_F_AUTO] = "@c_auto", [ABI_F_SIGNED] = "@c_signed", [ABI_F_UNSIGNED] = "@c_unsigned",
    [ABI_F_RECORD] = "@c_record", [ABI_F_HOMOGENEOUS] = "@c_homogeneous",
};
static const char *const class_names[] = {
    [ABI_WORD] = "word", [ABI_PAIR] = "pair", [ABI_FLOAT] = "float", [ABI_VECTOR] = "vector",
};

static void print_foreign_slot(OneText *t, const AbiForeignSlot *s) {
    if (s->kind == ABI_F_AUTO && !s->member_count) return;
    irt_str(t, foreign_names[s->kind]);
    for (uint32_t i = 0; i < s->member_count; i++) {
        const AbiPiece *p = &s->members[i];
        const uint32_t numbers[] = {p->offset, p->size, p->width, p->bits};
        irt_str(t, i ? ", " : "(");
        for (uint32_t n = 0; n < 4; n++) { irt_number(t, numbers[n]); irt_char(t, ':'); }
        irt_str(t, class_names[p->cls]);
        if (p->sign_extend) irt_str(t, ":s");
        if (p->zero_extend) irt_str(t, ":z");
    }
    irt_str(t, s->member_count ? ") " : " ");
}

/* ---- The other words of a signature ---- */

static void print_slot(OneText *t, const IrSlotTy *s, bool is_implicit) {
    if (s->sending) irt_str(t, "@sil_sending ");
    if (s->isolated) irt_str(t, "@sil_isolated ");
    if (is_implicit) irt_str(t, "@sil_implicit_leading_param ");
    irt_str(t, conv_names[s->conv]);
    ty_print(t, s->ty);
}

/* SIL writes `@error T` for owned and for trivial errors. The reader asks the type then; `any Error` is the only one
 * that is owned beyond doubt, so all others are named here. */
static void print_error(OneText *t, const IrSlotTy *e) {
    IrSlotTy rest = *e;
    if (e->conv == IR_INDIRECT_OUT) {
        irt_str(t, "@error_indirect ");
        rest.conv = IR_OUT_TRIVIAL;
    } else {
        irt_str(t, "@error ");
        if (e->conv == IR_OUT_TRIVIAL) irt_str(t, "@trivial ");
        if (e->conv == IR_OUT_OWNED && e->ty->kind == TY_EXIST) rest.conv = IR_OUT_TRIVIAL;
    }
    print_slot(t, &rest, false);
}

/* One result stands without parentheses, except a tuple, which would look like several. */
static bool needs_parens(const IrSig *s) {
    if (s->yield_count + s->result_count + (s->error ? 1 : 0) != 1) return true;
    return s->result_count && s->results[0].conv == IR_OUT_TRIVIAL && s->results[0].ty->kind == TY_TUPLE;
}

static void print_convention(OneText *t, const IrSig *s) {
    const AbiForeign *f = s->foreign;
    if (f && (f->variadic || f->fixed_args)) {
        irt_str(t, f->variadic ? "@c_variadic(" : "@c_fixed(");
        irt_number(t, f->fixed_args);
        irt_str(t, ") ");
    }
    if (s->rep != IR_REP_WITNESS) {
        if (s->rep != IR_REP_THICK) irt_str(t, rep_names[s->rep]);
        return;
    }
    const char *proto = ir_sig_proto_name(s);
    irt_str(t, "@convention(witness_method");
    if (proto) { irt_str(t, ": "); irt_str(t, proto); }
    irt_str(t, ") ");
}

void ir_print_sig(OneText *t, const IrSig *s) {
    if (s->pseudogeneric) irt_str(t, "@pseudogeneric ");
    if (s->erased_iso) irt_str(t, "@isolated(any) ");
    if (s->coro == IR_CORO_YIELD_ONCE) irt_str(t, "@yield_once ");
    if (s->coro == IR_CORO_YIELD_ONCE_2) irt_str(t, "@yield_once_2 ");
    print_convention(t, s);
    if (s->caller_iso) irt_str(t, "@caller_isolated ");
    if (s->noescape) irt_str(t, "@noescape ");
    if (s->sendable) irt_str(t, "@Sendable ");
    if (s->async) irt_str(t, "@async ");
    if (s->rep == IR_REP_THICK) irt_str(t, rep_names[s->rep]);
    if (s->generics) { ty_print_sig(t, s->generics); irt_char(t, ' '); }
    irt_char(t, '(');
    for (uint32_t i = 0; i < s->param_count; i++) {
        if (i) irt_str(t, ", ");
        if (s->foreign && s->foreign->params) print_foreign_slot(t, &s->foreign->params[i]);
        print_slot(t, &s->params[i], !i && s->caller_iso);
    }
    irt_str(t, ") -> ");
    bool parens = needs_parens(s);
    const char *between = "";
    if (s->foreign) print_foreign_slot(t, &s->foreign->result);
    if (parens) irt_char(t, '(');
    for (uint32_t i = 0; i < s->yield_count; i++, between = ", ") {
        irt_str(t, between);
        irt_str(t, "@yields ");
        print_slot(t, &s->yields[i], false);
    }
    for (uint32_t i = 0; i < s->result_count; i++, between = ", ") {
        irt_str(t, between);
        print_slot(t, &s->results[i], false);
    }
    if (s->error) { irt_str(t, between); print_error(t, s->error); }
    if (parens) irt_char(t, ')');
}

/* ---- What is printed over and over is copied from its first place in the text ---- */

typedef struct Pr {
    OneText *t;
    OneCx *cx;
    IrMap known;                       /* thing -> place and length of its text */
    IrStage stage;                     /* of the module */
    const GenSig *in;                  /* of the function */
    IrMap variables, variable_names;   /* of the function: Dcl -> number among those of one name; name -> how many */
    uint32_t *value_numbers;           /* by IrValue.id, from 1; 0: not in the text */
    uint32_t *block_numbers;           /* by IrBlock.id */
} Pr;

static bool print_known(Pr *p, const void *thing) {
    uint64_t at = *ir_map_at(p->cx->scratch, &p->known, thing, NULL, NULL);
    if (!at) return false;
    irt_bytes(p->t, p->t->items + (at >> 32), (uint32_t)at);
    return true;
}
static void remember(Pr *p, const void *thing, uint32_t start) {
    *ir_map_at(p->cx->scratch, &p->known, thing, NULL, NULL) = (uint64_t)start << 32 | (p->t->count - start);
}

static void type_name(Pr *p, const Ty *ty) {
    if (print_known(p, ty)) return;
    uint32_t start = p->t->count;
    ty_print(p->t, ty);
    remember(p, ty, start);
}
static void type(Pr *p, const Ty *ty) {
    irt_char(p->t, '$');
    type_name(p, ty);
}
static void signature(Pr *p, const IrSig *sig) {
    irt_char(p->t, '$');
    if (print_known(p, sig)) return;
    uint32_t start = p->t->count;
    ir_print_sig(p->t, sig);
    remember(p, sig, start);
}

static void substitutions(Pr *p, const Substs *subs) {
    if (!subs || print_known(p, subs)) return;
    uint32_t start = p->t->count;
    ty_print_substs(p->t, subs);
    remember(p, subs, start);
}

static void conformances(Pr *p, const Conf *const *confs, uint32_t count) {
    irt_char(p->t, '(');
    for (uint32_t i = 0; i < count; i++) {
        if (i) irt_str(p->t, ", ");
        if (print_known(p, confs[i])) continue;
        uint32_t start = p->t->count;
        ty_print_conf(p->t, confs[i]);
        remember(p, confs[i], start);
    }
    irt_char(p->t, ')');
}

/* ---- Declarations ---- */

static void reference(Pr *p, const Dcl *d) {
    if (print_known(p, d)) return;
    uint32_t start = p->t->count;
    ir_write_ref(p->t, p->cx, d, IR_OP_NONE, 0);
    remember(p, d, start);
}

/* With its formal type. What it looks like depends on the kind of call. */
static void method_reference(Pr *p, const Dcl *d, IrOp op, uint32_t flags) {
    const void *form = (const void *)(uintptr_t)((uint32_t)op << 1 | ((flags & IR_F_ALLOCATING) ? 1u : 0u));
    uint64_t *known = ir_map_at(p->cx->scratch, &p->known, d, form, NULL);
    if (*known) { irt_bytes(p->t, p->t->items + (*known >> 32), (uint32_t)*known); return; }
    uint32_t start = p->t->count;
    ir_write_ref(p->t, p->cx, d, op, flags);
    *ir_map_at(p->cx->scratch, &p->known, d, form, NULL) = (uint64_t)start << 32 | (p->t->count - start);
}

/* Variables of a function cannot be looked up by name. They are described, and numbered if two have one name. */
static void variable(Pr *p, const Dcl *d) {
    OneText *t = p->t;
    bool is_param = d->kind == DCL_PARAM;
    if (!is_param && (d->kind != DCL_VAR || !dcl_is_local(d))) { reference(p, d); return; }
    uint64_t *number = ir_map_at(p->cx->scratch, &p->variables, d, NULL, NULL);
    if (!*number) {
        const void *name = (const void *)(uintptr_t)(ir_hash_bytes(d->name.ptr, d->name.len) | 1);
        *number = ++*ir_map_at(p->cx->scratch, &p->variable_names, name, NULL, NULL);
    }
    uint64_t n = *number;
    irt_str(t, d->flags & DCL_F_LET ? "let, name " : "var, name ");
    irt_quoted(t, d->name.ptr, d->name.len);
    if (n > 1) { irt_char(t, '#'); irt_number(t, n); }
    if (!is_param) return;
    irt_str(t, ", argno ");
    if (d->sub == UINT32_MAX) irt_str(t, "self");
    else irt_number(t, d->sub);
}

/* ---- Instructions ---- */

static void value(Pr *p, const IrValue *v) {
    irt_char(p->t, '%');
    uint32_t n = p->value_numbers[v->id];
    if (n) irt_number(p->t, n - 1);
    else irt_str(p->t, "removed");                          /* a mistake of a pass: the reader refuses it */
}

static void list(Pr *p, IrValue *const *v, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (i) irt_str(p->t, ", ");
        value(p, v[i]);
    }
}
static void values(Pr *p, IrValue *const *v, uint32_t count) {
    irt_char(p->t, '(');
    list(p, v, count);
    irt_char(p->t, ')');
}

static void successor(Pr *p, const IrInst *i, uint32_t n) {
    const IrSucc *s = &i->at.succs[n];
    irt_str(p->t, "bb");
    irt_number(p->t, p->block_numbers[s->block->id]);
    if (s->count) values(p, i->operands + s->first, s->count);
}

static void cases(Pr *p, const IrInst *i) {
    for (uint32_t c = 0; c < i->at.case_count; c++) {
        const IrCase *k = &i->at.cases[c];
        if (k->is_default) {
            irt_str(p->t, ", default ");
        } else {
            irt_str(p->t, ", case ");
            if (k->decl) reference(p, k->decl);
            else irt_number(p->t, k->number);
            irt_str(p->t, ": ");
        }
        if (i->at.succ_count) successor(p, i, c);
        else value(p, i->operands[c + 1]);
    }
}

static void result_types(Pr *p, const IrInst *i) {
    if (i->result_count == 1) { type(p, i->results[0]->ty); return; }
    if (!i->result_count) { irt_str(p->t, "$()"); return; }
    irt_char(p->t, '(');
    for (uint32_t r = 0; r < i->result_count; r++) {
        if (r) irt_str(p->t, ", ");
        type(p, i->results[r]->ty);
    }
    irt_char(p->t, ')');
}

static void bracketed(Pr *p, const char *word) {
    irt_char(p->t, '[');
    irt_str(p->t, word);
    irt_str(p->t, "] ");
}

/* The attributes, one bit for each letter, that the reader finds by itself. */
static uint32_t derivable(const Pr *p, const IrInst *i, const GenSig *in) {
    uint32_t letters;
    switch (i->op) {
    case IR_TUPLE_OP: case IR_SELECT_ENUM_OP: case IR_SELECT_ENUM_ADDR_OP: case IR_PROJECT_BLOCK_STORAGE_OP:
        letters = IR_ATTR('T');
        break;
    case IR_INIT_EXISTENTIAL_ADDR_OP: letters = IR_ATTR('U') | IR_ATTR('C'); break;
    case IR_INIT_EXISTENTIAL_REF_OP: case IR_INIT_EXISTENTIAL_META_OP: case IR_ALLOC_ERROR_BOX_OP:
    case IR_WITNESS_METHOD_OP:
        letters = IR_ATTR('C');
        break;
    case IR_PARTIAL_APPLY_OP: letters = IR_ATTR('P'); break;
    default: return 0;
    }
    IrAttrs at = i->at;
    if (letters & IR_ATTR('T')) at.ty = NULL;
    if (letters & IR_ATTR('U')) at.ty2 = NULL;
    if (letters & IR_ATTR('P')) at.sig = NULL;
    if (letters & IR_ATTR('C')) at.conf_count = 0;
    ir_fill(p->cx, i->op, i->operands, ir_own_operands(i), in, &at);
    if (at.ty != i->at.ty) letters &= ~IR_ATTR('T');
    if (at.ty2 != i->at.ty2) letters &= ~IR_ATTR('U');
    if (at.sig != i->at.sig) letters &= ~IR_ATTR('P');
    if (at.conf_count != i->at.conf_count) letters &= ~IR_ATTR('C');
    for (uint32_t c = 0; c < at.conf_count && c < i->at.conf_count; c++) {
        if (at.confs[c] != i->at.confs[c]) letters &= ~IR_ATTR('C');
    }
    return letters;
}

static bool is_present(const IrInst *i, char element, uint32_t succ, uint32_t derived) {
    switch (element) {
    case 'T': return i->at.ty && !(derived & IR_ATTR('T'));
    case 'U': return i->at.ty2 && !(derived & IR_ATTR('U'));
    case 'P': return i->at.sig && !(derived & IR_ATTR('P'));
    case 'C': return !(derived & IR_ATTR('C'));
    case 'V': return i->at.decl != NULL;
    case 'J': case 'R': case 'X': return true;
    case 'H': return i->at.func2 != NULL;
    case 'M': return i->at.number != 0;
    case 'B': return succ < i->at.succ_count;
    default: return element >= '1' && element <= '9' && (uint32_t)(element - '1') < ir_own_operands(i);
    }
}

/* The signature a call is written with: what the callee is declared as, not what it is for these arguments. */
static const IrSig *called(const IrInst *i) {
    if (i->op != IR_PARTIAL_APPLY_OP && i->at.sig) return i->at.sig;
    const Ty *ty = i->operand_count ? i->operands[0]->ty : NULL;
    return ty_is(ty, TY_LFUNC) ? ty->as.lfunc : NULL;
}

/* A type as `$type`, `$*type` or `type`. */
static void written_type(Pr *p, const Ty *ty, char before) {
    if (before != '\'') irt_char(p->t, '$');
    if (before == '&') irt_char(p->t, '*');
    type_name(p, ty);
}

/* The name of a number, or what the reader refuses: a pass may have put any number there. */
static const char *name_of(const char *const *names, size_t count, uint64_t number) {
    return number < count ? names[number] : "?";
}
#define NAME_OF(names, number) name_of(names, sizeof (names) / sizeof *(names), number)

static bool is_element(char c) { return (c >= 'A' && c <= 'Z') || (c >= '1' && c <= '9'); }

/* "00FF", as SIL writes bytes. */
static void byte_string(OneText *t, StrView s) {
    irt_char(t, '"');
    for (uint32_t i = 0; i < s.len; i++) hex(t, (unsigned char)s.ptr[i], 2);
    irt_char(t, '"');
}

static void element(Pr *p, const IrInst *i, char c, char before, uint32_t *succ) {
    const IrAttrs *at = &i->at;
    OneText *t = p->t;
    switch (c) {
    case 'T': written_type(p, at->ty, before); break;
    case 'U': written_type(p, at->ty2, before); break;
    case 'W':
        if (at->number > TY_META_OBJC) irt_char(t, '?');
        else type(p, ty_metatype_as(p->cx, at->ty, (TyMetaRep)at->number));
        break;
    case 'P': signature(p, at->sig); break;
    case 'J': if (called(i)) signature(p, called(i)); break;
    case 'R': result_types(p, i); break;
    case 'D':
        if (ir_names_method(i->op)) method_reference(p, at->decl, i->op, at->flags);
        else reference(p, at->decl);
        break;
    case 'V': variable(p, at->decl); break;
    case 'S': substitutions(p, at->subs); break;
    case 'C': conformances(p, at->confs, at->conf_count); break;
    case 'F':
        symbol(t, at->func->symbol);
        if (i->op == IR_FUNCTION_REF_OP) { irt_str(t, " : "); signature(p, at->func->sig); }
        break;
    case 'H': symbol(t, at->func2->symbol); break;
    case 'G':
        symbol(t, at->global->symbol);
        if (i->op != IR_ALLOC_GLOBAL_OP) { irt_str(t, " : "); written_type(p, at->global->ty, '&'); }
        break;
    case 'I': irt_number(t, at->index); break;
    case 'N': irt_number(t, at->number); break;
    case 'X':
        if (i->op == IR_STRING_LITERAL_OP && at->number == IR_STR_BYTES) byte_string(t, at->text);
        else irt_quoted(t, at->text.ptr, at->text.len);
        break;
    case 'Z': irt_bytes(t, at->text.ptr, at->text.len); break;
    case 'Y': irt_str(t, "0x"); hex(t, at->number, 1); break;
    case 'O':
        if (i->op == IR_UNCHECKED_OWNERSHIP_OP) {
            irt_str(t, ir_own_names[i->operands[0]->own]);
            irt_str(t, " to ");
            irt_str(t, NAME_OF(ir_own_names, at->number));
            break;
        }
        irt_number(t, at->number >> 16);
        irt_char(t, '.');
        irt_number(t, at->number >> 8 & 255);
        irt_char(t, '.');
        irt_number(t, at->number & 255);
        break;
    case 'L': irt_str(t, at->flags & IR_F_MUTABLE ? "mutable_access" : "immutable_access"); break;
    case 'A': bracketed(p, NAME_OF(ir_access_names, at->number)); break;
    case 'M':
        if (i->op == IR_DESTROY_NOT_ESCAPED_OP) { bracketed(p, at->number == 1 ? "objc" : "?"); break; }
        if (i->op == IR_COND_BR_OP) { bracketed(p, NAME_OF(ir_known_names, at->number)); break; }
        bracketed(p, i->op == IR_MARK_UNINIT_OP ? NAME_OF(ir_uninit_names, at->number)
                                                : NAME_OF(ir_move_names, at->number));
        break;
    case 'Q': irt_str(t, NAME_OF(ir_take_names, at->number)); break;
    case 'E': irt_str(t, NAME_OF(ir_string_names, at->number)); break;
    case 'B': successor(p, i, (*succ)++); break;
    case 'K': cases(p, i); break;
    default: value(p, i->operands[c - '1']); break;
    }
}

/* The flags that nothing else in the text says. A wrong await is one of them, and refused by the reader. */
static uint32_t other_flags(const IrInst *i) {
    uint32_t others = i->at.flags & ~(uint32_t)IR_F_IMPLICIT & ~ir_op_need(i->op)->written;
    if (ir_is_call(i->op) && called(i) && called(i)->async) others ^= IR_F_AWAIT;
    if (ir_names_method(i->op) && i->at.decl->kind == DCL_INIT) others &= ~(uint32_t)IR_F_ALLOCATING;
    return others;
}

static void pattern(Pr *p, const IrInst *i, const char *s) {
    uint32_t succ = 0, named = 0, own = ir_own_operands(i), derived = derivable(p, i, p->in);
    char before = 0;
    for (; *s; before = *s++) {
        if (*s == '{') {
            const char *e = s;
            while (!is_element(*e)) e++;
            if (!is_present(i, *e, succ, derived)) s = strchr(s, '}');
        } else if (*s == '}' || *s == '\'' || *s == '&') {
            continue;
        } else if (*s == '[') {
            const char *end = strpbrk(s, " ]");
            if (*end == ' ') { irt_char(p->t, '['); continue; }
            if (i->at.flags & ir_flag_named(s + 1, (uint32_t)(end - s - 1))) {
                irt_bytes(p->t, s, (uint32_t)(end - s) + 1);
                irt_char(p->t, ' ');
            }
            s = end;
        } else if (*s == '~' && own - named != 1) {
            values(p, i->operands + named, own - named);
        } else if (*s == '~' || (*s == '*' && s[1] != ' ')) {
            list(p, i->operands + named, own - named);
        } else if (is_element(*s)) {
            if (*s <= '9' && (uint32_t)(*s - '0') > named) named = (uint32_t)(*s - '0');
            element(p, i, *s, before, &succ);
        } else {
            irt_char(p->t, *s);
        }
    }
}

static void place(OneText *t, const char *before, SrcLoc loc) {
    irt_str(t, before);
    irt_number(t, loc.line);
    irt_char(t, ':');
    irt_number(t, loc.col);
}

static void instruction(Pr *p, const IrInst *i) {
    OneText *t = p->t;
    irt_str(t, "  ");
    if (i->result_count == 1) value(p, i->results[0]);
    else if (i->result_count) values(p, i->results, i->result_count);
    if (i->result_count) irt_str(t, " = ");
    irt_str(t, ir_op_info[i->op].name);
    irt_char(t, ' ');
    if (i->at.flags & IR_F_IMPLICIT) bracketed(p, "implicit");
    uint32_t others = other_flags(i);
    if (others) { irt_str(t, "[flags=0x"); hex(t, others, 1); irt_str(t, "] "); }
    pattern(p, i, ir_syntax[i->op]);
    if (t->items[t->count - 1] == ' ') t->items[--t->count] = 0;    /* nothing follows the name or a flag */
    if (i->loc.line) place(t, ", loc ", i->loc);
    irt_char(t, '\n');
}

/* ---- Blocks and functions ---- */

static void number_values(Pr *p, const IrFunc *f) {
    p->value_numbers = ONE_NEW_N(p->cx->scratch, uint32_t, f->value_count + 1);
    p->block_numbers = ONE_NEW_N(p->cx->scratch, uint32_t, f->block_count + 1);
    uint32_t next = 1;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        const IrBlock *block = f->blocks.items[b];
        p->block_numbers[block->id] = b;
        for (uint32_t i = 0; i < block->params.count; i++) p->value_numbers[block->params.items[i]->id] = next++;
        for (const IrInst *i = block->first; i; i = i->next) {
            for (uint32_t r = 0; r < i->result_count; r++) p->value_numbers[i->results[r]->id] = next++;
        }
    }
}

static const char *const own_names[] = {
    [IR_NONE] = "", [IR_OWNED] = "@owned ", [IR_GUARANTEED] = "@guaranteed ", [IR_UNOWNED] = "@unowned ",
};

static void block_head(Pr *p, const IrBlock *block) {
    OneText *t = p->t;
    irt_str(t, "bb");
    irt_number(t, p->block_numbers[block->id]);
    for (uint32_t i = 0; i < block->params.count; i++) {
        const IrValue *v = block->params.items[i];
        irt_str(t, i ? ", " : "(");
        value(p, v);
        irt_str(t, " : ");
        irt_str(t, own_names[v->own]);
        irt_str(t, v->is_addr ? "$*" : "$");
        type_name(p, v->ty);
    }
    irt_str(t, block->params.count ? "):\n" : ":\n");
}

static const char *const linkage_names[] = {
    [IR_PUBLIC] = "public ", [IR_PUBLIC_NON_ABI] = "non_abi ", [IR_HIDDEN] = "hidden ", [IR_SHARED] = "shared ",
    [IR_PRIVATE] = "private ", [IR_EXTERNAL] = "external ", [IR_EXTERNAL_WEAK] = "[weak_imported] ",
};

/* No word: public with a body, external without one. */
static void function_linkage(OneText *t, const IrFunc *f) {
    if (f->linkage != (f->is_declaration ? IR_EXTERNAL : IR_PUBLIC)) irt_str(t, linkage_names[f->linkage]);
}

static void function_attributes(Pr *p, const IrFunc *f) {
    OneText *t = p->t;
    if (f->is_transparent) irt_str(t, "[transparent] ");
    if (f->is_thunk) irt_str(t, "[thunk] ");
    if (f->is_dynamic_replaceable) irt_str(t, "[dynamically_replacable] ");
    if (f->stage != p->stage) irt_str(t, f->stage == IR_CANONICAL ? "[canonical] " : "[raw] ");
    if (f->refused) irt_str(t, "[refused] ");
    if (f->loc.line) { place(t, "[loc=", f->loc); irt_str(t, "] "); }
    if (f->end.line) { place(t, "[end=", f->end); irt_str(t, "] "); }
    if (f->decl) { irt_str(t, "[decl="); reference(p, f->decl); irt_str(t, "] "); }
    if (f->generics != f->sig->generics) {
        irt_str(t, "[generics=");
        if (f->generics) ty_print_sig(t, f->generics);
        else irt_str(t, "none");
        irt_str(t, "] ");
    }
    if (!f->is_declaration) irt_str(t, "[ossa] ");
}

static void function(Pr *p, const IrFunc *f) {
    OneText *t = p->t;
    if (f->context) irt_str(t, "// the generic arguments are words of the closure context\n");
    irt_str(t, "sil ");
    function_linkage(t, f);
    p->in = f->generics;
    function_attributes(p, f);
    symbol(t, f->symbol);
    irt_str(t, " : ");
    signature(p, f->sig);
    if (f->is_declaration) { irt_char(t, '\n'); return; }
    irt_str(t, " {\n");
    number_values(p, f);
    p->variables = p->variable_names = (IrMap){NULL, 0, 0};
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        if (b) irt_char(t, '\n');
        block_head(p, f->blocks.items[b]);
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) instruction(p, i);
    }
    irt_str(t, "}\n");
}

void ir_print_func(OneText *out, const IrFunc *f) {
    Pr p = {.t = out, .cx = f->module->cx, .stage = f->stage};
    function(&p, f);
}

/* ---- Globals and key paths ---- */

static void symbol_attribute(OneText *t, const char *name, const char *s) {
    irt_char(t, '[');
    irt_str(t, name);
    irt_char(t, '=');
    symbol(t, s);
    irt_str(t, "] ");
}

static void global(Pr *p, const IrGlobal *g) {
    OneText *t = p->t;
    bool external = g->linkage == IR_EXTERNAL || g->linkage == IR_EXTERNAL_WEAK;
    irt_str(t, "sil_global ");
    if (g->linkage != IR_PUBLIC) irt_str(t, linkage_names[g->linkage]);
    if (g->is_let) irt_str(t, "[let] ");
    if (g->is_static) irt_str(t, "[static] ");
    if (g->is_used) irt_str(t, "[used] ");
    if (g->section.len) { irt_str(t, "[section="); irt_quoted(t, g->section.ptr, g->section.len); irt_str(t, "] "); }
    if (g->is_declaration != external) irt_str(t, g->is_declaration ? "[declaration] " : "[definition] ");
    if (g->addressor) symbol_attribute(t, "addressor", g->addressor->symbol);
    if (g->init_once) symbol_attribute(t, "once", g->init_once->symbol);
    if (g->token) symbol_attribute(t, "token", g->token);
    if (g->decl) { irt_str(t, "[decl="); reference(p, g->decl); irt_str(t, "] "); }
    symbol(t, g->symbol);
    irt_str(t, " : ");
    type(p, g->ty);
    if (g->byte_count) {
        irt_str(t, ", bytes ");
        byte_string(t, sv_make((const char *)g->bytes, g->byte_count));
    }
    for (uint32_t i = 0; i < g->ref_count; i++) {
        irt_str(t, ", at ");
        irt_number(t, g->refs[i].at);
        irt_char(t, ' ');
        symbol(t, g->refs[i].func->symbol);
    }
    irt_char(t, '\n');
}

static const char *const part_names[] = {
    [IR_KP_STORED] = "stored", [IR_KP_GETTABLE] = "gettable", [IR_KP_SETTABLE] = "settable", [IR_KP_CHAIN] = "chain",
    [IR_KP_FORCE] = "force", [IR_KP_WRAP] = "wrap", [IR_KP_TUPLE] = "tuple",
};

static void part_function(OneText *t, const char *before, const IrFunc *f) {
    if (!f) return;
    irt_str(t, before);
    symbol(t, f->symbol);
}

static void key_path_part(Pr *p, const IrKeyPathPart *part) {
    OneText *t = p->t;
    irt_str(t, "  ");
    irt_str(t, part_names[part->kind]);
    irt_char(t, ' ');
    if (part->decl) { reference(p, part->decl); substitutions(p, part->subs); irt_char(t, ' '); }
    irt_str(t, ": ");
    type(p, part->ty);
    if (part->index) { irt_str(t, ", index "); irt_number(t, part->index); }
    part_function(t, ", get ", part->getter);
    part_function(t, ", set ", part->setter);
    part_function(t, ", equals ", part->equals);
    part_function(t, ", hash ", part->hash);
    if (part->arg_count) {
        irt_str(t, ", args (");
        for (uint32_t i = 0; i < part->arg_count; i++) {
            if (i) irt_str(t, ", ");
            type(p, part->arg_types[i]);
        }
        irt_char(t, ')');
        if (part->hashable) { irt_str(t, " conforms "); conformances(p, part->hashable, part->arg_count); }
    }
    irt_char(t, '\n');
}

static void key_path(Pr *p, const IrKeyPath *kp, uint32_t number) {
    OneText *t = p->t;
    irt_str(t, "sil_keypath ");
    irt_number(t, number);
    irt_char(t, ' ');
    if (kp->generics) { ty_print_sig(t, kp->generics); irt_char(t, ' '); }
    type(p, kp->root);
    irt_str(t, " to ");
    type(p, kp->value);
    irt_str(t, " {\n");
    for (uint32_t i = 0; i < kp->part_count; i++) key_path_part(p, &kp->parts[i]);
    irt_str(t, "}\n");
}

static void opaque(Pr *p, const IrOpaque *o) {
    OneText *t = p->t;
    const char *name = dcl_full_name(p->cx, o->owner);
    const IrRef ref = {.name = sv_from_cstr(name ? name : "?"), .full = true};
    irt_str(t, "opaque @");
    irt_quoted(t, ref.name.ptr, ref.name.len);
    if (ir_find_ref(p->cx, &ref) != o->owner && ty_known(dcl_type(p->cx, o->owner))) {
        const char *type = ty_str(p->cx, dcl_type(p->cx, o->owner));
        irt_char(t, '#');
        irt_quoted(t, type, (uint32_t)strlen(type));
    }
    irt_str(t, " {");
    for (uint32_t i = 0; i < o->count; i++) {
        const char *type = ty_str(p->cx, o->types[i]);
        irt_str(t, i ? ", " : " ");
        irt_quoted(t, type, (uint32_t)strlen(type));
    }
    irt_str(t, " }\n");
}

/* Canonical if all bodies are. */
static IrStage stage_of(const IrModule *m) {
    bool any = false;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        if (m->funcs.items[i]->is_declaration) continue;
        if (m->funcs.items[i]->stage == IR_RAW) return IR_RAW;
        any = true;
    }
    return any ? IR_CANONICAL : IR_RAW;
}

void ir_print(OneText *out, const IrModule *m) {
    Pr p = {.t = out, .cx = m->cx, .stage = stage_of(m)};
    irt_str(out, p.stage == IR_CANONICAL ? "sil_stage canonical\n\n" : "sil_stage raw\n\n");
    if (m->names->decls.len) {
        irt_str(out, "decls {");
        irt_bytes(out, m->names->decls.ptr, m->names->decls.len);
        irt_str(out, "}\n\n");
    }
    for (uint32_t i = 0; i < m->names->opaques.count; i++) opaque(&p, &m->names->opaques.items[i]);
    if (m->names->opaques.count) irt_char(out, '\n');
    for (uint32_t i = 0; i < m->globals.count; i++) global(&p, m->globals.items[i]);
    if (m->globals.count) irt_char(out, '\n');
    for (uint32_t i = 0; i < m->keypaths.count; i++) { key_path(&p, m->keypaths.items[i], i); irt_char(out, '\n'); }
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        if (i) irt_char(out, '\n');
        function(&p, m->funcs.items[i]);
    }
}
