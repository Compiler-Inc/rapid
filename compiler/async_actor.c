#include "async_actor.h"

/* The main actor's metadata accessor and the getter of its shared instance. */
static const char iso_main_type[] = "_$sScMMa";
static const char iso_main_shared[] = "_$sScM6sharedScMvgZ";

AfIso af_iso_main(void) {
    AfIso iso = { .kind = AF_ISO_GLOBAL, .shared = iso_main_shared };
    iso.type = iso.global = (AfMeta){ .kind = AF_META_ACCESSOR, .symbol = iso_main_type };
    iso.witness = (AfMeta){ .kind = AF_META_SYMBOL, .symbol = "_$sScMScAsWP" };
    return iso;
}

static bool iso_text(const char *symbol) { return symbol && *symbol; }

static bool iso_is_main(const AfIso *iso) {
    return iso->kind == AF_ISO_GLOBAL && iso->shared && !strcmp(iso->shared, iso_main_shared);
}

static bool iso_has(AfMeta meta) { return meta.kind == AF_META_MEM || iso_text(meta.symbol); }

static bool iso_mem(MeBuilder *m, AfMem mem) {
    bool ok = mem.base == 31 || mem.base == 19 || (mem.base >= 22 && mem.base <= 29);
    return ok || me_fail(m, "async actor: operand base does not survive a call");
}

static bool iso_meta(MeBuilder *m, AfMeta meta) {
    if (meta.kind == AF_META_MEM) return iso_mem(m, meta.mem);
    return iso_text(meta.symbol) || me_fail(m, "async actor: missing type or witness");
}

/* Check everything that the operations below rely on. */
static bool iso_valid(MeBuilder *m, const AfIso *iso, bool with_value) {
    if (!me_ok(m)) return false;
    switch (iso->kind) {
        case AF_ISO_NONE:
            return true;
        case AF_ISO_GLOBAL:
            if (iso_text(iso->shared) == iso_text(iso->shared_address))
                return me_fail(m, "async actor: a global actor needs one shared instance symbol");
            if (iso_has(iso->global) && !iso_meta(m, iso->global)) return false;
            break;
        case AF_ISO_ACTOR:
            if (!iso_mem(m, iso->value)) return false;
            break;
        case AF_ISO_ANY: case AF_ISO_OPTIONAL: case AF_ISO_CALLER: case AF_ISO_FUNCTION:
            /* Any actor can be behind these, so its executor is always asked for. */
            if (iso->default_actor) return me_fail(m, "async actor: the actor's kind is not known");
            return iso_mem(m, iso->value);
        default:
            return me_fail(m, "async actor: invalid isolation");
    }
    if (iso_has(iso->type) && !iso_meta(m, iso->type)) return false;
    return (iso->default_actor && !with_value) || iso_meta(m, iso->witness);
}

static void iso_word(MeBuilder *m, int t, uint32_t word) { me_emit_u32(m, t, word); }
static size_t iso_here(MeBuilder *m, int t) {
    MeSec *s = me_section(m, t);
    return s ? s->len : 0;
}

static void iso_copy(MeBuilder *m, int t, AfMem from, AfMem to) {
    af_load(m, t, 0, from, 8);
    af_load(m, t, 1, af_at(from, 8), 8);
    af_store(m, t, 0, to, 8);
    af_store(m, t, 1, af_at(to, 8), 8);
}

/* The implicit isolation parameter keeps flags in bits 60 and 61 of its witness table
 * pointer. They have to go before the pointer is used. */
static void iso_untag(MeBuilder *m, int t, int reg) {
    /* and reg, reg, #0xcfffffffffffffff */
    iso_word(m, t, 0x9242F400u | (uint32_t)reg << 5 | (uint32_t)reg);
}

/* Actor references can be Objective-C objects, unless the class is known. */
static const char *iso_retain(const AfIso *iso) {
    return iso->default_actor ? "_swift_retain" : "_swift_unknownObjectRetain";
}

/* Store the (any Actor)? at actor. The reference is owned for a global actor, otherwise
 * borrowed. The witness is left out when neither the executor nor the value needs it. */
static void iso_actor(MeBuilder *m, int t, const AfIso *iso, AfMem actor, bool with_value) {
    switch (iso->kind) {
        case AF_ISO_NONE:
            af_store(m, t, 31, actor, 8);
            af_store(m, t, 31, af_at(actor, 8), 8);
            return;
        case AF_ISO_GLOBAL:
            if (iso->shared_address) {
                me_emit_bl(m, t, iso->shared_address);
                iso_word(m, t, me_ldr_x_imm(0, 0, 0));
                me_emit_bl(m, t, iso_retain(iso));
            } else {
                if (iso_has(iso->global)) af_meta(m, t, 20, iso->global);
                me_emit_bl(m, t, iso->shared);
            }
            af_store(m, t, 0, actor, 8);
            break;
        case AF_ISO_ACTOR:
            af_load(m, t, 0, iso->value, 8);
            af_store(m, t, 0, actor, 8);
            break;
        case AF_ISO_FUNCTION:
            /* The isolation follows the heap header of the closure context. */
            af_load(m, t, 9, af_at(iso->value, 8), 8);
            iso_copy(m, t, (AfMem){ 9, 16 }, actor);
            return;
        default:
            iso_copy(m, t, iso->value, actor);
            return;
    }
    if (iso->default_actor && !with_value) return;
    af_meta(m, t, 0, iso->witness);
    af_store(m, t, 0, af_at(actor, 8), 8);
}

/* Store the executor of the actor that iso_actor found. */
static void iso_executor(MeBuilder *m, int t, const AfIso *iso, AfMem actor, AfMem executor) {
    if (iso->kind == AF_ISO_NONE) {
        af_store(m, t, 31, executor, 8);
        af_store(m, t, 31, af_at(executor, 8), 8);
        return;
    }
    if (iso->default_actor) {
        af_load(m, t, 0, actor, 8);
        af_store(m, t, 0, executor, 8);
        af_store(m, t, 31, af_at(executor, 8), 8);
        return;
    }
    bool nullable = iso->kind == AF_ISO_OPTIONAL || iso->kind == AF_ISO_CALLER ||
                    iso->kind == AF_ISO_FUNCTION;
    size_t none = 0;
    if (nullable) {
        /* nil is the zero pair, so x0 and x1 = 0 are already the answer. */
        af_load(m, t, 0, actor, 8);
        iso_word(m, t, me_movz_x(1, 0));
        none = me_emit_cbz_x_ph(m, t, 0);
    }
    bool known = (iso->kind == AF_ISO_GLOBAL || iso->kind == AF_ISO_ACTOR) && iso_has(iso->type);
    if (known) {
        af_meta(m, t, 0, iso->type);
    } else {
        af_load(m, t, 0, actor, 8);
        me_emit_bl(m, t, "_swift_getObjectType");
    }
    af_load(m, t, 1, af_at(actor, 8), 8);
    if (iso->kind == AF_ISO_CALLER) iso_untag(m, t, 1);
    af_load(m, t, 20, actor, 8);
    me_emit_bl(m, t, "_$sScA15unownedExecutorScevgTj");
    if (nullable) me_patch_cb(m, t, none, iso_here(m, t));
    af_store(m, t, 0, executor, 8);
    af_store(m, t, 1, af_at(executor, 8), 8);
}

void af_iso_executor(MeBuilder *m, int text, AfIso iso, AfMem actor, AfMem executor) {
    if (!iso_valid(m, &iso, false) || !iso_mem(m, actor) || !iso_mem(m, executor)) return;
    iso_actor(m, text, &iso, actor, false);
    iso_executor(m, text, &iso, actor, executor);
}

void af_iso_release(MeBuilder *m, int text, AfIso iso, AfMem actor) {
    if (!me_ok(m) || iso.kind != AF_ISO_GLOBAL || !iso_mem(m, actor)) return;
    af_load(m, text, 0, actor, 8);
    me_emit_bl(m, text, iso.default_actor ? "_swift_release" : "_swift_unknownObjectRelease");
}

/* Turn the pair in memory from what iso_actor stored into an owned value. */
static void iso_own(MeBuilder *m, int t, const AfIso *iso, AfMem actor, bool owned) {
    if (iso->kind == AF_ISO_CALLER) {
        af_load(m, t, 1, af_at(actor, 8), 8);
        iso_untag(m, t, 1);
        af_store(m, t, 1, af_at(actor, 8), 8);
    }
    if (owned || iso->kind == AF_ISO_NONE) return;
    af_load(m, t, 0, actor, 8);
    me_emit_bl(m, t, iso_retain(iso));
}

void af_iso_value(MeBuilder *m, int text, AfIso iso, AfMem out) {
    if (!iso_valid(m, &iso, true) || !iso_mem(m, out)) return;
    iso_actor(m, text, &iso, out, true);
    iso_own(m, text, &iso, out, iso.kind == AF_ISO_GLOBAL);
}

/* ---- Scopes ---- */

void af_iso_open(AfFunc *f, AfIsoWhere *where, AfIsoScope *scope, AfIso iso, bool with_value) {
    MeBuilder *m = af_builder(f);
    if (!m || !scope) return;
    memset(scope, 0, sizeof(*scope));
    if (!where) { me_fail(m, "async actor: missing position"); return; }
    if (!iso_valid(m, &iso, with_value)) return;
    scope->iso = iso;
    scope->actor = af_slot(f, 16, 8);
    scope->executor = af_slot(f, 16, 8);
    scope->has_value = with_value || !iso.default_actor;
    scope->open = true;
    iso_actor(m, af_text(f), &iso, scope->actor, with_value);
    /* The caller's executor is only looked up when a hop back needs it. */
    if (iso.kind == AF_ISO_CALLER) where->on = scope;
    else iso_executor(m, af_text(f), &iso, scope->actor, scope->executor);
}

static bool iso_open(MeBuilder *m, const AfIsoScope *scope) {
    return me_ok(m) && ((scope && scope->open) || me_fail(m, "async actor: the scope is not open"));
}

static bool iso_same_text(const char *a, const char *b) {
    return a == b || (a && b && !strcmp(a, b));
}

/* Two scopes certainly stand for one executor. Nothing is known about two actor values. */
static bool iso_same(const AfIsoScope *a, const AfIsoScope *b) {
    if (a == b) return true;
    if (!a || !b || a->iso.kind != b->iso.kind) return false;
    if (a->iso.kind == AF_ISO_NONE) return true;
    return a->iso.kind == AF_ISO_GLOBAL && iso_same_text(a->iso.shared, b->iso.shared) &&
           iso_same_text(a->iso.shared_address, b->iso.shared_address);
}

void af_iso_hop(AfFunc *f, AfIsoWhere *where, const AfIsoScope *scope) {
    MeBuilder *m = af_builder(f);
    if (!m || !iso_open(m, scope)) return;
    if (!where) { me_fail(m, "async actor: missing position"); return; }
    if (iso_same(where->on, scope)) return;
    if (scope->iso.kind == AF_ISO_CALLER)
        iso_executor(m, af_text(f), &scope->iso, scope->actor, scope->executor);
    af_hop(f, scope->executor);
    where->on = scope;
}

void af_iso_left(AfIsoWhere *where) { if (where) where->on = NULL; }

void af_iso_close(AfFunc *f, const AfIsoScope *scope) {
    MeBuilder *m = af_builder(f);
    if (m && iso_open(m, scope)) af_iso_release(m, af_text(f), scope->iso, scope->actor);
}

static bool iso_scope_value(MeBuilder *m, const AfIsoScope *scope) {
    return iso_open(m, scope) &&
           (scope->has_value || me_fail(m, "async actor: the scope was opened without its value"));
}

void af_iso_pass(AfFunc *f, const AfIsoScope *scope, int reg, bool implicit) {
    MeBuilder *m = af_builder(f);
    if (!m || !iso_scope_value(m, scope)) return;
    if (reg < 0 || reg > 6) {
        me_fail(m, "async actor: the isolation is passed in two registers");
        return;
    }
    af_load(m, af_text(f), reg, scope->actor, 8);
    af_load(m, af_text(f), reg + 1, af_at(scope->actor, 8), 8);
    if (!implicit && scope->iso.kind == AF_ISO_CALLER) iso_untag(m, af_text(f), reg + 1);
}

void af_iso_scope_value(AfFunc *f, const AfIsoScope *scope, AfMem out) {
    MeBuilder *m = af_builder(f);
    if (!m || !iso_scope_value(m, scope) || !iso_mem(m, out)) return;
    iso_copy(m, af_text(f), scope->actor, out);
    iso_own(m, af_text(f), &scope->iso, out, false);
}

/* The address of a result: the memory itself, or for a type whose layout is known only at
 * run time the address stored there. */
static void iso_result(MeBuilder *m, int t, int reg, AfType type, AfMem out) {
    if (type.abi) af_address(m, t, reg, out);
    else af_load(m, t, reg, out, 8);
}

void af_iso_main_run(AfFunc *f, AfMem body, AfType result, AfMem out) {
    MeBuilder *m = af_builder(f);
    if (!m || !me_ok(m) || !iso_meta(m, result.meta)) return;
    if (body.base != 22 || out.base != 22) {
        me_fail(m, "async actor: operands of MainActor.run must be context slots");
        return;
    }
    int t = af_text(f);
    AfMem type = af_slot(f, 8, 8), self = af_slot(f, 8, 8);
    af_meta(m, t, 0, result.meta);
    af_store(m, t, 0, type, 8);
    af_meta(m, t, 0, af_iso_main().type);
    af_store(m, t, 0, self, 8);
    AfCall call;
    af_call_begin(f, &call, (AfCallee){
        .kind = AF_CALLEE_SYMBOL, .throws = true, .results = AF_RESULTS(0, 0),
        .symbol = "_$sScM3run10resultType4bodyxxm_xyYbKScMYcXEtYaKlFZTu" });
    iso_result(m, t, 0, result, out);
    af_load(m, t, 1, type, 8);          /* resultType: T.Type */
    af_load(m, t, 2, body, 8);
    af_load(m, t, 3, af_at(body, 8), 8);
    af_load(m, t, 4, type, 8);          /* generic argument T */
    af_load(m, t, 20, self, 8);
    af_call_end(f, &call);
}

/* ---- Checks ---- */

/* A private copy of the file name, shared by all checks in the object. */
static bool iso_file(AfModule *a, const char *file, char *symbol, size_t cap, size_t *length,
                     bool *ascii) {
    MeBuilder *m = &a->mod->me;
    if (!file) return me_fail(m, "async actor: a check needs a source file");
    size_t n = strlen(file);
    if (n > UINT16_MAX) return me_fail(m, "async actor: source file name too long");
    *length = n;
    *ascii = true;
    for (size_t i = 0; i < n; ++i)
        if ((unsigned char)file[i] >= 0x80) *ascii = false;
    snprintf(symbol, cap, "l_.iso_file.%016llx", (unsigned long long)me_fnv1a(file));
    int index = me_find_sym(m, symbol);
    if (index >= 0) {
        const MeSym *sym = &m->syms[index];
        const MeSec *s = sym->sec_idx >= 0 ? &m->secs[sym->sec_idx] : NULL;
        if (s && s->data && sym->sec_off + n < s->len &&
            !memcmp(s->data + sym->sec_off, file, n + 1)) return true;
        cg_emit_cstring(a->mod, file, n, symbol, cap);
        return me_ok(m);
    }
    me_def_here(m, symbol, a->mod->secs.cstring, false, false, false);
    me_emit(m, a->mod->secs.cstring, file, n + 1);
    return me_ok(m);
}

void af_iso_check(AfModule *a, AfIso iso, AfIsoSource source, AfMem scratch) {
    MeBuilder *m = &a->mod->me;
    int t = a->text;
    char file[64];
    size_t length;
    bool ascii;
    if (!iso_valid(m, &iso, false) || iso.kind == AF_ISO_NONE) return;
    if (!iso_mem(m, scratch) ||
        !iso_file(a, source.file, file, sizeof(file), &length, &ascii)) return;
    AfMem actor = scratch, executor = af_at(scratch, 16);
    iso_actor(m, t, &iso, actor, false);
    iso_executor(m, t, &iso, actor, executor);
    af_load(m, t, 0, executor, 8);
    af_load(m, t, 1, af_at(executor, 8), 8);
    /* nil isolation has no executor to be on. */
    size_t skip = 0;
    bool nullable = iso.kind == AF_ISO_OPTIONAL || iso.kind == AF_ISO_CALLER ||
                    iso.kind == AF_ISO_FUNCTION;
    if (nullable) skip = me_emit_cbz_x_ph(m, t, 0);
    me_emit_bl(m, t, "_swift_task_isCurrentExecutor");
    iso_word(m, t, 0x37000000u);            /* tbnz w0, #0, done */
    size_t branch = iso_here(m, t) - 4;
    me_emit_adr_sym(m, t, 0, file);
    me_emit_mov_imm64(m, t, 1, length);
    iso_word(m, t, me_movz_w(2, ascii));
    me_emit_mov_imm64(m, t, 3, source.line);
    af_load(m, t, 4, executor, 8);
    af_load(m, t, 5, af_at(executor, 8), 8);
    me_emit_bl(m, t, "_swift_task_reportUnexpectedExecutor");
    if (!me_ok(m)) return;
    uint32_t word = 0x37000000u | (uint32_t)((iso_here(m, t) - branch) / 4) << 5;
    memcpy(m->secs[t].data + branch, &word, 4);
    if (nullable) me_patch_cb(m, t, skip, iso_here(m, t));
    af_iso_release(m, t, iso, actor);
}

/* file: StaticString in x2-x4 and line: UInt in x5. */
static void iso_source(MeBuilder *m, int t, const char *file, size_t length, bool ascii,
                       uint32_t line) {
    me_emit_adr_sym(m, t, 2, file);
    me_emit_mov_imm64(m, t, 3, length);
    iso_word(m, t, me_movz_w(4, ascii ? 2 : 0));
    me_emit_mov_imm64(m, t, 5, line);
}

/* Prepare a call of a generic method on the actor: scratch receives the actor pair and at
 * 16 its type. */
static bool iso_self(MeBuilder *m, int t, const AfIso *iso, AfMem scratch) {
    if (!iso_valid(m, iso, true) || !iso_mem(m, scratch)) return false;
    if (iso->kind != AF_ISO_GLOBAL && iso->kind != AF_ISO_ACTOR && iso->kind != AF_ISO_ANY)
        return me_fail(m, "async actor: this check needs an actor instance");
    iso_actor(m, t, iso, scratch, true);
    if (iso->kind != AF_ISO_ANY && iso_has(iso->type)) {
        af_meta(m, t, 0, iso->type);
    } else {
        af_load(m, t, 0, scratch, 8);
        me_emit_bl(m, t, "_swift_getObjectType");
    }
    af_store(m, t, 0, af_at(scratch, 16), 8);
    return true;
}

void af_iso_precondition(AfModule *a, AfIso iso, bool debug_only, const AfMem *message,
                         AfIsoSource source, AfMem scratch) {
    MeBuilder *m = &a->mod->me;
    int t = a->text;
    char file[64];
    size_t length;
    bool ascii;
    if (!me_ok(m) || (message && !iso_mem(m, *message)) ||
        !iso_file(a, source.file, file, sizeof(file), &length, &ascii) ||
        !iso_self(m, t, &iso, scratch)) return;
    if (message) {
        af_load(m, t, 0, *message, 8);
        af_load(m, t, 1, af_at(*message, 8), 8);
    } else {
        /* String.init() returns the empty string and takes no arguments. */
        cg_emit_got_load_x(m, t, 0, "_$sS2SycfC");
        iso_word(m, t, me_movz_x(1, 0));
    }
    iso_source(m, t, file, length, ascii, source.line);
    af_load(m, t, 6, af_at(scratch, 16), 8);
    af_load(m, t, 7, af_at(scratch, 8), 8);
    af_load(m, t, 20, scratch, 8);
    me_emit_bl(m, t, debug_only
        ? "_$sScAsE14assertIsolated_4file4lineySSyXK_s12StaticStringVSutF"
        : "_$sScAsE20preconditionIsolated_4file4lineySSyXK_s12StaticStringVSutF");
    af_iso_release(m, t, iso, scratch);
}

void af_iso_assume(AfModule *a, AfIso iso, AfMem body, AfType result, AfMem out,
                   AfIsoSource source, AfMem scratch) {
    MeBuilder *m = &a->mod->me;
    int t = a->text;
    char file[64];
    size_t length;
    bool ascii, main = iso_is_main(&iso);
    AfMem type = af_at(scratch, 24);
    if (!me_ok(m) || !iso_mem(m, body) || !iso_mem(m, out) || !iso_meta(m, result.meta) ||
        !iso_file(a, source.file, file, sizeof(file), &length, &ascii)) return;
    if (main) {
        if (!iso_mem(m, scratch)) return;
        af_meta(m, t, 0, iso.global);
        af_store(m, t, 0, scratch, 8);
    } else if (!iso_self(m, t, &iso, scratch)) {
        return;
    }
    af_meta(m, t, 0, result.meta);
    af_store(m, t, 0, type, 8);

    af_load(m, t, 0, body, 8);
    af_load(m, t, 1, af_at(body, 8), 8);
    iso_source(m, t, file, length, ascii, source.line);
    af_load(m, t, 20, scratch, 8);
    iso_result(m, t, 8, result, out);
    iso_word(m, t, me_movz_x(21, 0));
    if (main) {
        af_load(m, t, 6, type, 8);
        me_emit_bl(m, t, "_$sScM14assumeIsolated_4file4linexxyKScMYcXE_s12StaticStringVSutKlFZ");
        return;
    }
    af_load(m, t, 6, af_at(scratch, 16), 8);
    af_load(m, t, 7, type, 8);
    af_load(m, t, 9, af_at(scratch, 8), 8);
    iso_word(m, t, 0xF81F0FE9u);            /* str x9, [sp, #-16]!  Self: Actor */
    me_emit_bl(m, t, "_$sScAsE14assumeIsolated_4file4lineqd__qd__xYiKXE_s12StaticStringVSutKlF");
    iso_word(m, t, me_add_imm(31, 31, 16));
    af_iso_release(m, t, iso, scratch);
}

/* ---- Isolated deinit ---- */

void af_iso_deinit(AfModule *a, const char *symbol, AfLinkage linkage, AfIso iso, const char *work) {
    MeBuilder *m = &a->mod->me;
    int t = a->text;
    if (!me_ok(m)) return;
    if (a->open || !iso_text(symbol) || !iso_text(work) || linkage > AF_WEAK_PRIVATE_EXTERN) {
        me_fail(m, "async actor: invalid isolated deinit");
        return;
    }
    if (iso.kind != AF_ISO_GLOBAL && iso.kind != AF_ISO_ACTOR) {
        me_fail(m, "async actor: a deinit is isolated to a global actor or to self");
        return;
    }
    int index = me_find_sym(m, symbol);
    if (index >= 0 && m->syms[index].sec_idx >= 0) {
        me_fail(m, "async actor: symbol already defined");
        return;
    }
    /* Frame: actor pair, executor pair, self, x29 and x30. */
    AfMem actor = { 31, 0 }, executor = { 31, 16 }, self = { 31, 32 };
    if (iso.kind == AF_ISO_ACTOR) iso.value = self;
    if (!iso_valid(m, &iso, false)) return;
    bool weak = linkage == AF_WEAK_PRIVATE_EXTERN;
    cg_emit_align_text(a->mod);
    me_def_here(m, symbol, t, linkage != AF_LOCAL, weak, weak || linkage == AF_PRIVATE_EXTERN);
    iso_word(m, t, me_sub_imm(31, 31, 64));
    iso_word(m, t, 0xA9037BFDu);            /* stp x29, x30, [sp, #48] */
    iso_word(m, t, me_add_imm(29, 31, 48));
    af_store(m, t, 20, self, 8);
    iso_actor(m, t, &iso, actor, false);
    iso_executor(m, t, &iso, actor, executor);
    af_iso_release(m, t, iso, actor);
    af_load(m, t, 0, self, 8);
    af_meta(m, t, 1, (AfMeta){ .kind = AF_META_SYMBOL, .symbol = work });
    af_load(m, t, 2, executor, 8);
    af_load(m, t, 3, af_at(executor, 8), 8);
    iso_word(m, t, me_movz_x(4, 0));        /* do not copy task-local values */
    af_load(m, t, 20, self, 8);
    iso_word(m, t, 0xA9437BFDu);            /* ldp x29, x30, [sp, #48] */
    iso_word(m, t, me_add_imm(31, 31, 64));
    me_emit_b(m, t, "_swift_task_deinitOnExecutor");
}
