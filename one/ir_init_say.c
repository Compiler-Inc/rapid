/*
 * ir_init_say.c: what is wrong with a program whose memory is used before it is set or set too often, in the words of the
 * stock compiler. ir_init.c finds the use; only here is it given a name and a sentence.
 */
#include "ir_pass.h"

static bool is_self(const InMem *mem) { return mem->kind != IR_UNINIT_VAR && mem->kind != IR_UNINIT_OUT; }

/* The `defer` that something is written in. Its body stands wherever it is left, so the text has to tell. */
const IrSpan *in_defer(const In *in, const InMem *mem, SrcLoc at) {
    for (uint32_t i = 0; i < in->f->defers.count; i++) {
        const IrSpan *s = &in->f->defers.items[i];
        if (!ir_span_has(s, at)) continue;
        return mem && ir_span_has(s, mem->mark->loc) ? NULL : s;      /* a variable of its own */
    }
    return NULL;
}

/* One place gets one error, however many uses the instructions there make. */
static bool say_at(In *in, OneStage stage, SrcLoc loc, const char *text) {
    in->is_wrong = true;
    for (uint32_t i = 0; i < in->said.count; i++)
        if (in->said.items[i].line == loc.line && in->said.items[i].col == loc.col) return false;
    *ONE_PUSH(in->arena, &in->said) = loc;
    return one_refuse_at(in->cx, ONE_HERE, stage, ONE_WHY_SOURCE, ONE_CAP_BASE, loc, "%s", text);
}

bool in_source(In *in, const IrInst *at, const char *text) {
    const IrSpan *defer = in_defer(in, NULL, at->loc);
    return say_at(in, ONE_VERIFY, defer ? defer->first : at->loc, text);
}

/* ---- Names ---- */

static uint32_t parent_of(const InMem *mem, uint32_t node) {
    for (uint32_t p = 0; p < mem->nodes.count; p++) {
        const InNode *n = &mem->nodes.items[p];
        if (node >= n->child && node < n->child + n->child_count) return p;
    }
    return IN_NONE;
}

static void write_name(OneText *t, const InMem *mem, uint32_t node) {
    const InNode *n = &mem->nodes.items[node];
    const uint32_t parent = node ? parent_of(mem, node) : IN_NONE;
    const Dcl *var = mem->mark->at.decl;
    if (parent == IN_NONE) {
        if (is_self(mem) || !var) one_text(t, "self");
        else one_text_sv(t, var->name);
        return;
    }
    write_name(t, mem, parent);
    const InNode *p = &mem->nodes.items[parent];
    const uint32_t index = node - p->child;
    const StrView label = n->field ? n->field->name : ty_is(p->ty, TY_TUPLE) ? p->ty->as.tuple.elems[index].label : (StrView){0};
    if (label.len) one_text(t, ".%.*s", (int)label.len, label.ptr);
    else one_text(t, ".%u", index);
}

const char *in_name_of(In *in, const InMem *mem, uint32_t node) {
    OneText t = {.arena = in->arena};
    write_name(&t, mem, node);
    return t.items ? t.items : "";
}

/* The smallest part of the tree that holds the element. */
static uint32_t leaf_of(const InMem *mem, uint32_t element) {
    uint32_t best = 0;
    for (uint32_t n = 0; n < mem->nodes.count; n++) {
        const InNode *x = &mem->nodes.items[n];
        if (n == mem->super_node || n == mem->ref_node) continue;
        if (element >= x->first && element < x->first + x->count && x->count <= mem->nodes.items[best].count) best = n;
    }
    return best;
}

/* ---- Sentences ---- */

bool in_say_twice(In *in, const InMem *mem, const InEvent *e, uint32_t element) {
    const uint32_t node = mem->nodes.items[e->node].count == 1 ? e->node : leaf_of(mem, element);
    return in_source(in, e->inst, one_printf(in->arena, "immutable value '%s' may only be initialized once", in_name_of(in, mem, node)));
}

/* `address` lies in a `let` of a self that another init makes. The stock compiler points to the name of the property. */
bool in_say_delegated(In *in, const IrInst *at, const IrValue *address) {
    const IrInst *property = NULL, *part = NULL, *below = NULL;
    for (const IrInst *i = address->def; i && i->operand_count; i = i->operands[0]->def) {
        const bool is_field = i->op == IR_STRUCT_ELEMENT_ADDR_OP || i->op == IR_REF_ELEMENT_ADDR_OP;
        if (i->op == IR_TUPLE_ELEMENT_ADDR_OP) below = i;
        if (is_field && (i->at.decl->flags & DCL_F_LET)) { property = i; part = below; }
    }
    const StrView name = property ? property->at.decl->name : (StrView){0};
    const char *text = part ? "cannot assign to property: '%.*s' is a 'let' constant"
                            : "'let' property '%.*s' may not be initialized directly; use \"self.init(...)\" or \"self = ...\" instead";
    return say_at(in, ONE_CHECK, (part ? part : property ? property : at)->loc,
                  one_printf(in->arena, text, (int)name.len, name.ptr ? name.ptr : ""));
}

/* ---- Used before it is set ---- */

/* The value goes on unchanged, only under another number. */
static bool passes_on(IrOp op) {
    return op == IR_COPY_VALUE_OP || op == IR_BEGIN_BORROW_OP || op == IR_MOVE_VALUE_OP || op == IR_UPCAST_OP ||
           op == IR_UNCHECKED_REF_CAST_OP;
}

static bool uses(const IrInst *i, const IrValue *v) {
    for (uint32_t n = 0; n < i->operand_count; n++) if (i->operands[n] == v) return true;
    return false;
}

/* What a use of all of self is for: the first instruction behind it that does more than to pass the value on. */
static const IrInst *purpose(const InEvent *e) {
    const IrInst *at = e->inst;
    if (!at->result_count || at->results[0]->is_addr || ir_is_apply(at)) return at;
    if (at->op == IR_PARTIAL_APPLY_OP || at->op == IR_ADDRESS_TO_POINTER_OP) return at;
    const IrValue *v = at->results[0];
    for (const IrInst *i = at->next; i; i = i->next) {
        if (!uses(i, v) || i->op == IR_END_BORROW_OP || i->op == IR_DEBUG_VALUE_OP || i->op == IR_VALUE_METATYPE_OP) continue;
        if (!passes_on(i->op)) return i;
        v = i->results[0];
    }
    return at;
}

/* Self is handed to whoever called the init. */
static bool gives_back(const In *in, const InEvent *e) {
    const IrInst *i = e->inst;
    const IrBlock *entry = in->f->blocks.items[0];
    if (i->op == IR_COPY_ADDR_OP) {
        const IrValue *to = i->operands[1];
        while (to->def && to->def->op == IR_INIT_ENUM_DATA_ADDR_OP) to = to->def->operands[0];
        return !to->def && to->block == entry;
    }
    i = purpose(e);
    if (i->op == IR_ENUM_OP) {
        const InEvent whole = {.inst = (IrInst *)i};
        i = purpose(&whole);
    }
    return i->op == IR_RETURN_OP || i->op == IR_BR_OP;
}

static const Dcl *called(const IrInst *call) {
    if (call->op != IR_APPLY_OP && call->op != IR_TRY_APPLY_OP && call->op != IR_BEGIN_APPLY_OP) return NULL;
    const IrInst *callee = call->operands[0]->def;
    if (!callee) return NULL;
    return callee->op == IR_FUNCTION_REF_OP ? callee->at.func->decl : callee->at.decl;
}

/* How the use of an object is named before its init is done: "'self' used in method call 'm'". */
static const char *use_of_object(In *in, const InMem *mem, const InEvent *e) {
    if (in_defer(in, mem, e->inst->loc)) return "'self' used in method call '$defer'";       /* its name in stock */
    const IrInst *user = purpose(e);
    const bool looks_up = user->op == IR_CLASS_METHOD_OP || user->op == IR_SUPER_METHOD_OP || user->op == IR_OBJC_METHOD_OP ||
                          user->op == IR_OBJC_SUPER_METHOD_OP;
    const Dcl *d = looks_up ? user->at.decl : called(user);
    if (user->op == IR_REF_ELEMENT_ADDR_OP) d = user->at.decl;
    if (d && d->kind == DCL_ACCESSOR) d = d->parent;
    if (d && d->kind == DCL_FUNC)
        return one_printf(in->arena, "'self' used in method call '%.*s'", (int)d->name.len, d->name.ptr);
    if (d && d->kind == DCL_SUBSCRIPT) return "'self' used in property access 'subscript'";
    if (d && d->kind == DCL_VAR && d->name.len)
        return one_printf(in->arena, "'self' used in property access '%.*s'", (int)d->name.len, d->name.ptr);
    return "'self' used";
}

/* Memory is reached step by step; it is used where the last step reads or changes it. */
static const IrInst *touch(const IrInst *at) {
    const IrInst *i = at;
    while (i && i->result_count == 1 && i->results[0]->is_addr) {
        const IrValue *v = i->results[0];
        for (i = i->next; i && !uses(i, v); i = i->next) {}
    }
    return i ? i : at;
}

typedef enum Manner { USED, CAPTURED, NAMED, LENT, POINTED_TO } Manner;

static bool is_box(const IrValue *v) {
    while (v->def && passes_on(v->def->op)) v = v->def->operands[0];
    return v->def && v->def->op == IR_ALLOC_BOX_OP;
}

/* A closure captures its variables. A constant that it lists, or that a local function takes along, is read for that before. */
static Manner manner_of_capture(const In *in, const InEvent *e, const IrInst *closure, bool is_let) {
    const IrInst *made = closure->operands[0]->def;
    const Dcl *d = made && made->op == IR_FUNCTION_REF_OP ? made->at.func->decl : NULL;
    const SrcLoc at = e->inst->loc;
    if (at.line != closure->loc.line || at.col != closure->loc.col) return USED;
    if (d && d->kind == DCL_FUNC && is_let) return USED;
    return made && (made->op == IR_CLASS_METHOD_OP || (d && dcl_nominal(in->cx, d))) ? USED : CAPTURED;
}

static Manner manner_of(const In *in, const InEvent *e, bool is_let) {
    const IrInst *i = purpose(e);
    if (i->op == IR_PARTIAL_APPLY_OP) return manner_of_capture(in, e, i, is_let);
    if (i->op == IR_ADDRESS_TO_POINTER_OP) return POINTED_TO;
    if (!ir_is_apply(i) || i != e->inst) return USED;
    const IrSig *sig = ir_call_sig(in->cx, i, in->f->generics);
    for (uint32_t n = 1; sig && n < i->operand_count; n++) {
        const IrSlotTy *slot = i->operands[n] == e->value ? ir_arg_slot(sig, n - 1) : NULL;
        const bool receiver = n + 1 == i->operand_count && (sig->rep == IR_REP_METHOD || sig->rep == IR_REP_WITNESS);
        if (slot && slot->conv == IR_INDIRECT_INOUT && !receiver) return LENT;
        if (slot && (slot->conv == IR_INDIRECT_ALIASABLE || is_box(i->operands[n]))) return called(i) && called(i)->kind == DCL_FUNC ? NAMED : CAPTURED;
    }
    return USED;
}

static uint32_t first_unset(const InMem *mem, uint32_t node, const uint8_t *state) {
    const InNode *n = &mem->nodes.items[node];
    for (uint32_t k = n->first; k < n->first + n->count; k++) if (state[k] != IN_SET) return k;
    return IN_NONE;
}

/* The tag test, the in-place projection and its uses all read the same stored property.
 * Diagnose that one read at the property, including through nested projections. */
static const IrInst *payload_read(const InEvent *e) {
    const IrInst *at = e->inst;
    if (e->kind != IN_READ) return at;
    bool opened = at->op == IR_SWITCH_ENUM_ADDR_OP || at->op == IR_ENUM_DATA_ADDR_OP;
    for (const IrValue *v = e->value; v && v->is_addr && v->def && v->def->operand_count; v = v->def->operands[0]) {
        const IrInst *i = v->def;
        if (i->op == IR_ENUM_DATA_ADDR_OP) opened = true;
        if (opened && (i->op == IR_STRUCT_ELEMENT_ADDR_OP || i->op == IR_REF_ELEMENT_ADDR_OP)) at = i;
    }
    return at;
}

/* A part of a struct in a variable is used where the variable stands. */
static const IrInst *reached_by(const InEvent *e) {
    const IrInst *at = e->inst;
    if (at->op != IR_LOAD_OP && at->op != IR_COPY_ADDR_OP && at->op != IR_LOAD_BORROW_OP && at->op != IR_FIX_LIFETIME_OP) return at;
    for (const IrInst *i = e->value ? e->value->def : NULL; i && i->operand_count; i = i->operands[0]->def)
        if (i->op == IR_STRUCT_ELEMENT_ADDR_OP) at = i;
    return at;
}

/* A property of a struct is set of which nothing else is there. */
static bool stores_member(const InMem *mem, const InEvent *e) {
    const IrInst *i = e->inst;
    if (is_self(mem) || (i->op != IR_STORE_OP && i->op != IR_ASSIGN_OP && i->op != IR_COPY_ADDR_OP) || i->operands[1] != e->value) return false;
    for (i = e->value->def; i && i->operand_count; i = i->operands[0]->def) if (i->op == IR_STRUCT_ELEMENT_ADDR_OP) return true;
    return false;
}

static bool say_element(In *in, const InMem *mem, const InEvent *e, uint32_t element) {
    const Dcl *var = mem->mark->at.decl;
    const bool is_let = !is_self(mem) && var && (var->flags & DCL_F_LET);
    /* For a class the reference diagnostic takes this word from its first element, even for a later property. */
    const bool constant = mem->is_class && mem->nodes.items[0].count ? mem->let[0] : is_let;
    const char *what = constant ? "constant" : "variable";
    const bool lent = !is_let && in_defer(in, mem, e->inst->loc);
    const char *name = in_name_of(in, mem, element == IN_NONE ? 0 : leaf_of(mem, element));
    const char *lead = "", *tail = "used before being initialized";
    if (stores_member(mem, e))
        return in_source(in, e->inst, one_printf(in->arena, "struct '%s' must be completely initialized before a member is stored to", name));
    switch (lent ? LENT : manner_of(in, e, is_let)) {
    case USED: break;
    case CAPTURED: tail = "captured by a closure before being initialized"; break;
    case NAMED: tail = "used by function definition before being initialized"; break;
    case LENT: tail = "passed by reference before being initialized"; break;
    case POINTED_TO: lead = "address of "; tail = "taken before it is initialized"; break;
    }
    const IrInst *at = is_self(mem) ? payload_read(e) : e->inst;
    return in_source(in, at == e->inst ? reached_by(e) : at, one_printf(in->arena, "%s%s '%s' %s", lead, what, name, tail));
}

/* The init of an enum, or one that calls another init of self. */
static bool made_as_a_whole(const InMem *mem) {
    const Dcl *type = ty_decl(mem->mark->results[0]->ty);
    return mem->kind == IR_UNINIT_DELEGATING_SELF || (type && type->kind == DCL_ENUM);
}

/* A stored property of the superclass stands where it is read or set, whether or not that goes through an accessor. One that is
 * only lent does not: there all of self is used. */
static const IrInst *inherited(In *in, const InEvent *e, bool *is_lent) {
    const IrInst *user = purpose(e), *at = e->inst;
    const Dcl *d = user->op == IR_CLASS_METHOD_OP ? user->at.decl : NULL;
    const IrInst *callee = ir_is_apply(user) ? user->operands[0]->def : NULL;     /* `super.a` calls the accessor directly */
    if (callee && callee->op == IR_FUNCTION_REF_OP) d = callee->at.func->decl;
    DclStorage st;
    *is_lent = false;
    if (user->op == IR_REF_ELEMENT_ADDR_OP) {
        at = touch(user);
        *is_lent = ir_is_apply(at);
    } else if (d && d->kind == DCL_FUNC && ir_is_apply(user)) {    /* passing self to a call points to the callee */
        at = user;
    } else if (d && d->kind == DCL_ACCESSOR && d->parent->kind == DCL_VAR && dcl_storage(in->cx, d->parent, &st) && st.stored) {
        at = user;
        if (!callee) for (at = user->next; at && !uses(at, user->results[0]); at = at->next) {}
        *is_lent = d->acc != DCL_GET && d->acc != DCL_SET;
    }
    return *is_lent || !at ? e->inst : at;
}

/* What reads or changes a property of an object is a use of self, and stands where self does. One of a struct that is only lent
 * stands where the property does. */
static const IrInst *behind(const In *in, const InEvent *e) {
    const IrInst *i = e->value ? e->value->def : NULL;
    if (manner_of(in, e, false) == LENT)
        for (const IrInst *at = i; at && at->operand_count && at->results[0]->is_addr; at = at->operands[0]->def)
            if (at->op == IR_STRUCT_ELEMENT_ADDR_OP) return at;
    while (i && i->operand_count && i->results[0]->is_addr && i->op != IR_REF_ELEMENT_ADDR_OP) i = i->operands[0]->def;
    if (!i || i->op != IR_REF_ELEMENT_ADDR_OP) return e->inst;
    return i->operands[0]->def ? i->operands[0]->def : e->inst;
}

static bool say_self(In *in, const InMem *mem, const InEvent *e, const uint8_t *state) {
    const uint32_t field = first_unset(mem, 0, state);
    const bool derived = mem->kind == IR_UNINIT_DERIVED_SELF && mem->super_node != IN_NONE;
    const bool awaits_super = derived && state[mem->nodes.items[mem->super_node].first] != IN_SET;
    if (gives_back(in, e)) {
        return say_at(in, ONE_VERIFY, in->f->end, made_as_a_whole(mem) ? "'self.init' isn't called on all paths before returning from initializer"
                              : awaits_super ? "'super.init' isn't called on all paths before returning from initializer"
                                             : "return from initializer without initializing all stored properties");
    }
    if (made_as_a_whole(mem)) return in_source(in, behind(in, e), "'self' used before 'self.init' call or assignment to 'self'");
    const bool is_part = e->node && e->node != mem->super_node && e->node != mem->ref_node;
    if (!mem->is_class) {
        const Manner how = manner_of(in, e, false);
        if (how == CAPTURED || (is_part && how != USED)) return say_element(in, mem, e, is_part ? first_unset(mem, e->node, state) : field);
        return in_source(in, payload_read(e), "'self' used before all stored properties are initialized");
    }
    if (is_part) return say_element(in, mem, e, first_unset(mem, e->node, state));
    if (manner_of(in, e, false) == CAPTURED) return in_source(in, e->inst, "'self' captured by a closure before all members were initialized");
    const char *use = use_of_object(in, mem, e);
    if (awaits_super) {
        bool is_lent;
        const IrInst *at = inherited(in, e, &is_lent);
        return in_source(in, at, one_printf(in->arena, "%s before 'super.init' call", is_lent ? "'self' used" : use));
    }
    if (strlen(use) > strlen("'self' used")) {
        return in_source(in, e->inst, one_printf(in->arena, "%s before all stored properties are initialized", use));
    }
    return say_element(in, mem, e, field);
}

bool in_say_unset(In *in, const InMem *mem, const InEvent *e, const uint8_t *state) {
    return is_self(mem) ? say_self(in, mem, e, state) : say_element(in, mem, e, first_unset(mem, e->node, state));
}

/* ---- Calls of another init ---- */

bool in_say_self_twice(In *in, const InEvent *e) { return in_source(in, e->inst, "'super.init' called multiple times in initializer"); }

/* The compiler calls super.init itself at the end of an init that does not. */
bool in_say_super_early(In *in, const InMem *mem, const InEvent *e, const uint8_t *state) {
    const SrcLoc end = in->f->end;
    const bool implicit = e->inst->loc.line == end.line && e->inst->loc.col == end.col;
    return in_source(in, e->inst, one_printf(in->arena, "property '%s' not initialized at %ssuper.init call",
                                       in_name_of(in, mem, leaf_of(mem, first_unset(mem, 0, state))),
                                       implicit ? "implicitly generated " : ""));
}
