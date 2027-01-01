/*
 * generate.c: the value handlers with the real layouts, frame plan, verifier and calling conventions. For each variable
 * in types.swift it writes IR text that copies, builds, takes apart and switches over its type, adds more.ir, and emits
 * all of that. main.swift calls the functions and compares with stock code.
 *
 * em_meta.c does not exist yet: metadata and witness tables come from a table that main.swift fills.
 */
#include "em_internal.h"
#include "ir_priv.h"
#include "parser.h"
#include "sym.h"
#include "tl.h"

#include "stand_in_rt.c"

#include <time.h>

static OneCx *cx;
static OneText text;
static ONE_VEC(const char *) names;          /* of function number i, which is called f<i> in the text */
static uint32_t block_count, value_count;

#define SAY(...) one_text(&text, __VA_ARGS__)
static const char *print(const Ty *t) {
    OneText out = {.arena = cx->arena};
    ty_print(&out, t);
    return one_printf(cx->arena, "%.*s", (int)out.count, out.items);
}
static const char *ref(const Dcl *d) {
    OneText out = {.arena = cx->arena};
    ir_write_ref(&out, cx, d, IR_OP_NONE, 0);
    return one_printf(cx->arena, "%.*s", (int)out.count, out.items);
}

/* ---- Text ---- */

static void begin(const char *name, const char *to, const char *from) {
    SAY("sil [ossa] @f%u : $@convention(thin) (@inout %s, @inout %s) -> Swift.Int {\nbb0(%%0 : $*%s, %%1 : $*%s):\n", names.count,
        to, from, to, from);
    *ONE_PUSH(cx->arena, &names) = name;
    block_count = 1;
    value_count = 2;
}
static uint32_t value(void) { return value_count++; }
static uint32_t block(void) { return block_count++; }
static void give(uint32_t number) {
    uint32_t bits = value(), whole = value();
    SAY("  %%%u = integer_literal $Builtin.Int64, %u\n  %%%u = struct $Swift.Int (%%%u)\n  return %%%u\n", bits, number, whole, bits, whole);
}
static void end(void) { SAY("}\n"); }
static const char *named(const char *what, const char *variable) { return one_printf(cx->arena, "%s %s", what, variable); }
static const char *numbered(const char *what, uint32_t n, const char *variable) {
    return one_printf(cx->arena, "%s%u %s", what, n, variable);
}

/* ---- Programs ---- */

static bool is_trivial(const Ty *t) { return tl_class(cx, t, NULL).trivial; }
static uint32_t load(uint32_t from, bool take, bool trivial) {
    uint32_t v = value();
    SAY("  %%%u = load [%s] %%%u\n", v, trivial ? "trivial" : take ? "take" : "copy", from);
    return v;
}
static void store(uint32_t v, uint32_t to, bool trivial) { SAY("  store %%%u to [%s] %%%u\n", v, trivial ? "trivial" : "init", to); }
static uint32_t copy(uint32_t v, bool trivial) {
    if (trivial) return v;
    uint32_t made = value();
    SAY("  %%%u = copy_value %%%u\n", made, v);
    return made;
}
static void drop(uint32_t v, bool trivial) {
    if (!trivial) SAY("  destroy_value %%%u\n", v);
}

/* Through the registers of a function of the same module, borrowed and given back. */
static void pass_program(const char *var, const char *t, bool trivial) {
    const char *owned = trivial ? "" : "@owned ", *lent = trivial ? "" : "@guaranteed ";
    const char *sig = one_printf(cx->arena, "$@convention(thin) (Swift.Int, %s%s, %s%s) -> (%s%s, %s%s)", lent, t, owned, t, owned, t, owned, t);
    uint32_t callee = names.count;
    SAY("sil [ossa] @f%u : %s {\nbb0(%%0 : $Swift.Int, %%1 : %s$%s, %%2 : %s$%s):\n", callee, sig, lent, t, owned, t);
    *ONE_PUSH(cx->arena, &names) = named("callee", var);
    value_count = 3;
    uint32_t again = copy(1, trivial);
    SAY("  return %%2, %%%u\n}\n", again);
    begin(named("pass", var), t, t);
    uint32_t lend = load(1, false, trivial), give_away = copy(lend, trivial), bits = value(), one = value(), f = value(), a = value(), b = value();
    SAY("  %%%u = integer_literal $Builtin.Int64, 1\n  %%%u = struct $Swift.Int (%%%u)\n  %%%u = function_ref @f%u : %s\n", bits, one, bits, f, callee, sig);
    SAY("  (%%%u, %%%u) = apply %%%u(%%%u, %%%u, %%%u) : %s\n", a, b, f, one, lend, give_away, sig);
    drop(lend, trivial);
    drop(a, trivial);
    store(b, 0, trivial);
    give(0);
    end();
}

static void value_programs(const char *var, const Ty *ty, const char *t) {
    static const char *const ways[][3] = {{"copy", "", "[init] "}, {"assign", "", ""}, {"take", "[take] ", "[init] "}, {"takeAssign", "[take] ", ""}};
    for (uint32_t i = 0; i < 4; i++) {
        begin(named(ways[i][0], var), t, t);
        SAY("  copy_addr %s%%1 to %s%%0\n", ways[i][1], ways[i][2]);
        give(0);
        end();
    }
    begin(named("destroy", var), t, t);
    SAY("  destroy_addr %%1\n");
    give(0);
    end();
    begin(named("onStack", var), t, t);
    uint32_t slot = value();
    SAY("  %%%u = alloc_stack $%s\n  copy_addr %%1 to [init] %%%u\n  copy_addr %%%u to [init] %%0\n  destroy_addr %%%u\n  dealloc_stack %%%u\n",
        slot, t, slot, slot, slot, slot);
    give(0);
    end();
    if (!tl_class(cx, ty, NULL).address_only) pass_program(var, t, is_trivial(ty));
}

static void rebuild_program(const char *var, const char *t, bool tuple, uint32_t count, bool trivial) {
    const char *kind = tuple ? "tuple" : "struct";
    begin(named("rebuild", var), t, t);
    uint32_t v = load(1, false, trivial), first = value_count;
    SAY("  (");
    for (uint32_t i = 0; i < count; i++) SAY("%s%%%u", i ? ", " : "", value());
    SAY(") = destructure_%s %%%u\n  %%%u = %s $%s (", kind, v, value_count, kind, t);
    for (uint32_t i = 0; i < count; i++) SAY("%s%%%u", i ? ", " : "", first + i);
    SAY(")\n");
    store(value(), 0, trivial);
    give(0);
    end();
}

static void part_programs(const char *var, const Ty *ty, const char *t) {
    const Ty *const *types;
    uint32_t count;
    DclList fields = {0};
    bool tuple = ty_is(ty, TY_TUPLE), trivial = is_trivial(ty), in_memory = tl_class(cx, ty, NULL).address_only;
    if (!tl_parts(cx, ty, NULL, &types, &count) || !count || (!tuple && !dcl_fields(cx, ty_decl(ty), &fields))) return;
    if (!in_memory) rebuild_program(var, t, tuple, count, trivial);
    for (uint32_t i = 0; i < count; i++) {
        const char *part = print(types[i]), *kind = tuple ? "tuple" : "struct";
        const char *which = tuple ? one_printf(cx->arena, "%u", i) : ref(fields.items[i]);
        begin(numbered("address", i, var), part, t);
        uint32_t address = value(), pointer = value(), number = value(), wide = value(), whole = value();
        SAY("  %%%u = %s_element_addr %%1, %s\n  %%%u = address_to_pointer %%%u to $Builtin.RawPointer\n", address, kind, which, pointer, address);
        SAY("  %%%u = builtin \"ptrtoint_Int64\"(%%%u) : $Builtin.Int64\n", number, pointer);
        SAY("  %%%u = struct $Swift.Int (%%%u)\n  %%%u = unchecked_trivial_bit_cast %%%u to $Swift.Int\n  return %%%u\n", wide, number, whole, wide,
            whole);
        end();
        if (in_memory) continue;
        begin(numbered("extract", i, var), part, t);
        uint32_t v = load(1, false, trivial), from = v;
        if (!trivial) SAY("  %%%u = begin_borrow %%%u\n", from = value(), v);
        uint32_t taken = value();
        SAY("  %%%u = %s_extract %%%u, %s\n", taken, kind, from, which);
        uint32_t made = copy(taken, is_trivial(types[i]));
        if (!trivial) SAY("  end_borrow %%%u\n", from);
        drop(v, trivial);
        store(made, 0, is_trivial(types[i]));
        give(0);
        end();
    }
}

static bool is_indirect(const Ty *ty, const Dcl *c) { return ((c->flags | ty_decl(ty)->flags) & DCL_F_INDIRECT) != 0; }

static void choose(const char *var, const TlEnum *en, const char *t, bool by_tag, bool in_memory, bool trivial) {
    begin(named(by_tag ? "tag" : in_memory ? "selectAddr" : "select", var), t, t);
    uint32_t v = in_memory ? 1 : load(1, false, trivial), first = value_count;
    for (uint32_t i = 0; i < en->case_count; i++) {
        SAY("  %%%u = integer_literal $Builtin.Int64, %u\n", value(), by_tag ? en->cases[i].tag : 100 + i);
    }
    uint32_t bits = value(), whole = value();
    SAY("  %%%u = select_enum%s %%%u", bits, in_memory ? "_addr" : "", v);
    for (uint32_t i = 0; i < en->case_count; i++) SAY(", case %s: %%%u", ref(en->cases[i].decl), first + i);
    SAY("\n");
    if (!in_memory) drop(v, trivial);
    SAY("  %%%u = struct $Swift.Int (%%%u)\n  return %%%u\n", whole, bits, whole);
    end();
}

/* only == case_count: all cases, else one and a default. */
static void switch_program(const char *var, const TlEnum *en, const char *t, uint32_t only, bool in_memory, bool trivial) {
    const char *what = in_memory ? "switchAddr" : "switch";
    bool all = only == en->case_count;
    begin(all ? named(what, var) : numbered(what, only, var), "Builtin.NativeObject", t);
    uint32_t v = in_memory ? 1 : load(1, false, trivial);
    uint32_t count = all || en->case_count == 1 ? en->case_count : 2, first = block_count;
    SAY("  switch_enum%s %%%u", in_memory ? "_addr" : "", v);
    for (uint32_t k = 0; k < count; k++) {
        if (k && !all) SAY(", default bb%u", first + k);
        else SAY(", case %s: bb%u", ref(en->cases[all ? k : only].decl), first + k);
    }
    SAY("\n");
    for (uint32_t k = 0; k < count; k++) {
        bool otherwise = k && !all;
        const Ty *payload = otherwise ? NULL : en->cases[all ? k : only].payload;
        const char *type = otherwise ? t : payload ? print(payload) : NULL;
        bool plain = otherwise ? trivial : payload && is_trivial(payload);
        if (in_memory || !type) {
            SAY("bb%u:\n", block());
        } else {
            uint32_t given = value(), place = value();
            SAY("bb%u(%%%u : %s$%s):\n  %%%u = unchecked_addr_cast %%0 to $*%s\n", block(), given, plain ? "" : "@owned ", type, place, type);
            store(given, place, plain);
        }
        give(1001 + k);
    }
    end();
}

static void case_programs(const char *var, const Ty *ty, const char *t, const TlCase *c, uint32_t i) {
    const char *payload = c->payload ? print(c->payload) : NULL, *decl = ref(c->decl);
    begin(numbered("inject", i, var), t, payload ? payload : t);
    uint32_t place = value();
    if (payload) SAY("  %%%u = init_enum_data_addr %%0, %s\n  copy_addr [take] %%1 to [init] %%%u\n", place, decl, place);
    SAY("  inject_enum_addr %%0, %s\n", decl);
    give(0);
    end();
    if (payload) {
        begin(numbered("take", i, var), payload, t);
        place = value();
        SAY("  %%%u = take_enum_data_addr %%1, %s\n  copy_addr [take] %%%u to [init] %%0\n", place, decl, place);
        give(0);
        end();
    }
    if (tl_class(cx, ty, NULL).address_only) return;
    bool plain = payload && is_trivial(c->payload), trivial = is_trivial(ty);
    begin(numbered("make", i, var), t, payload ? payload : t);
    uint32_t v = payload ? load(1, true, plain) : 0, made = value();
    if (payload) SAY("  %%%u = enum $%s, %s, %%%u\n", made, t, decl, v);
    else SAY("  %%%u = enum $%s, %s\n", made, t, decl);
    store(made, 0, trivial);
    give(0);
    end();
    if (!payload) return;
    begin(numbered("data", i, var), payload, t);
    uint32_t whole = load(1, true, trivial), part = value();
    SAY("  %%%u = unchecked_enum_data %%%u, %s\n", part, whole, decl);
    store(part, 0, plain);
    give(0);
    end();
}

static void enum_programs(const char *var, const Ty *ty, const char *t) {
    const TlEnum *en = tl_enum(cx, ty, NULL);
    if (!en) {
        printf("%s: no layout of the enum\n", var);
        return;
    }
    bool memory_only = tl_class(cx, ty, NULL).address_only, trivial = is_trivial(ty);
    for (int in_memory = memory_only; in_memory < 2; in_memory++) choose(var, en, t, false, in_memory, trivial);
    choose(var, en, t, true, memory_only, trivial);
    for (uint32_t i = 0; i < en->case_count; i++) {
        if (!is_indirect(ty, en->cases[i].decl)) case_programs(var, ty, t, &en->cases[i], i);
    }
    for (int in_memory = memory_only; in_memory < 2; in_memory++) {
        switch_program(var, en, t, en->case_count, in_memory, trivial);
        for (uint32_t only = 0; only < en->case_count && only < 8; only++) switch_program(var, en, t, only, in_memory, trivial);
    }
}

static void programs_of(const char *var, const Ty *ty) {
    const TlInfo *info = tl_info(cx, ty, NULL);
    if (!info->is.known || !info->fixed) {
        printf("%s: no layout\n", var);
        return;
    }
    const char *t = print(ty);
    value_programs(var, ty, t);
    if (ty_is(ty, TY_TUPLE) || ty_decl(ty)->kind == DCL_STRUCT) part_programs(var, ty, t);
    else if (ty_decl(ty)->kind == DCL_ENUM) enum_programs(var, ty, t);
}

/* ---- em_meta.c ---- */

typedef struct Slot { const Ty *type; const Dcl *proto; } Slot;     /* metadata; with `proto` a witness table */
static ONE_VEC(Slot) slots;
static ONE_VEC(const Ty *) opened;

static void from_slot(EmFn *e, int reg, const Ty *type, const Dcl *proto) {
    uint32_t i = 0;
    while (i < slots.count && (slots.items[i].type != type || slots.items[i].proto != proto)) i++;
    if (i == slots.count) *ONE_PUSH(cx->arena, &slots) = (Slot){type, proto};
    for (int r = 0; r < 16; r++) if (r != reg) em_const(e, r, 0xBAD0u);
    em_symbol(e, reg, one_printf(cx->arena, "slot%u", i), false);
    em_load(e, reg, (EmMem){(uint8_t)reg, 0}, 8);
}
static void opened_place(EmFn *e, int reg, const Ty *type) {
    uint32_t i = 0;
    while (i < opened.count && opened.items[i] != type) i++;
    if (i == opened.count) *ONE_PUSH(cx->arena, &opened) = type;
    em_symbol(e, reg, "opened_types", false);
    em_lea(e, reg, (EmMem){(uint8_t)reg, 32 * (int64_t)(i % 64)});
}
bool em_metadata(EmFn *e, int reg, const Ty *type) {
    if (type->flags & TY_HAS_LOWERED) return one_refuse(cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, e->state->inst->loc, "metadata of a lowered type");
    if (!ty_is(type, TY_OPENED)) {
        from_slot(e, reg, type, NULL);
        return true;
    }
    opened_place(e, reg, type);
    em_load(e, reg, (EmMem){(uint8_t)reg, 0}, 8);
    return true;
}
bool em_witness_table(EmFn *e, int reg, const Conf *conf) {
    from_slot(e, reg, conf->type, conf->proto);
    return true;
}
bool em_bind_opened(EmFn *e, const Ty *type, EmMem metadata, EmMem tables, uint32_t count) {
    opened_place(e, 9, type);
    em_copy_bytes(e, (EmMem){9, 0}, metadata, 8);
    em_copy_bytes(e, (EmMem){9, 8}, tables, 8 * count);
    return true;
}
bool em_metatype(EmFn *e, int reg, const Ty *t) {
    if (t->meta == TY_META_THIN) return true;
    if (!em_metadata(e, t->meta == TY_META_OBJC ? 0 : reg, t->as.inner)) return false;
    if (t->meta != TY_META_OBJC) return true;
    em_runtime(e, "swift_getObjCClassFromMetadata");
    em_word(e, me_mov_x(reg, 0));
    return true;
}
bool em_field_addr(EmFn *e, int reg, const Ty *base, const Dcl *field, int base_reg) {
    (void)base;
    const char *symbol = sym_field_offset(cx, field);
    if (!symbol) return false;
    em_symbol(e, 10, symbol, false);
    em_load(e, 10, (EmMem){10, 0}, 8);
    em_word(e, 0x8B000000u | 10u << 16 | (uint32_t)base_reg << 5 | (uint32_t)reg);
    return true;
}

/* ---- */

static void define_slots(MeBuilder *me, int data) {
    me_align(me, data, 3);
    me_def_here(me, "_opened_types", data, true, false, false);
    for (uint32_t i = 0; i < 64 * 4; i++) me_emit_u64(me, data, 0);
    for (uint32_t i = 0; i < slots.count; i++) {
        Slot s = slots.items[i];
        const char *what = s.proto ? one_printf(cx->arena, "_table %s: %.*s", print(s.type), (int)s.proto->name.len, s.proto->name.ptr)
                                   : one_printf(cx->arena, "_slot %s", print(s.type));
        me_def_here(me, one_printf(cx->arena, "_slot%u", i), data, true, false, false);
        me_def_here_alt(me, what, data, true, false, false);
        me_emit_u64(me, data, 0);
    }
}

static void show_refusals(void) {
    for (uint32_t i = 0; i < cx->refusals.count && i < 40; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        printf("%s, line %u: %s\n", r->place ? r->place : "", r->loc.line, r->text);
    }
}

static double seconds(void) { return (double)clock() / CLOCKS_PER_SEC; }

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    ONE_VEC(char) bytes = {0};
    for (int c; (c = getc(f)) != EOF;) *ONE_PUSH(cx->module->arena, &bytes) = (char)c;
    fclose(f);
    *ONE_PUSH(cx->module->arena, &bytes) = 0;
    return bytes.items;
}

/* Every function in refused.ir has to be refused, for the reason that it is about and not as a mistake of ours. */
static bool check_refused(const char *path) {
    const char *why = "", *source = read_file(path);
    IrModule *m = source ? ir_parse(cx, one_printf(cx->arena, "sil_stage canonical\n%s", source), &why) : NULL;
    static CgModule cg;
    cg_mod_init(&cg, "R");
    EmModule *em = m ? em_module_new(cx, m, &cg) : NULL;
    if (!em) return printf("%s: %s\n", path, why), false;
    bool ok = true;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        uint32_t before = cx->refusals.count;
        bool emitted = em_function(em, m->funcs.items[i]);
        const OneRefusal *r = cx->refusals.count > before ? &cx->refusals.items[before] : NULL;
        if (!emitted && r && r->why == ONE_WHY_UNSUPPORTED) continue;
        printf("%s: %s\n", m->funcs.items[i]->symbol, emitted ? "was emitted" : r ? r->text : "no reason");
        ok = false;
    }
    printf("%u refused as they should be\n", ok ? m->funcs.count : 0);
    return ok;
}

int main(int argc, char **argv) {
    static CgModule cg;
    if (argc != 4) return 2;                        /* folder, object, where the text goes */
    cx = one_test_cx("M");
    text.arena = cx->arena;
    const char *why = "";
    char *prelude = read_file("tests/one/P28/real/prelude.swift"), *more = read_file(one_printf(cx->arena, "%s/more.ir", argv[1]));
    char *source = read_file(one_printf(cx->arena, "%s/types.swift", argv[1]));
    if (!prelude || !more || !source) return 2;
    if (!dcl_add_prelude(cx, prelude, strlen(prelude), &why)) return printf("prelude: %s\n", why), 1;
    ParseResult result = {0};
    SourceFile *file = parse_source_file(cx->module->arena, source, (uint32_t)strlen(source), &result);
    if (!result.ok) return printf("types.swift:%u: %s\n", result.first_error.loc.line, result.first_error.msg), 1;
    *cx->source = *file;
    if (!dcl_add_source(cx, cx->source, 0) || !dcl_infer_all(cx)) printf("some declarations could not be entered\n");
    if (!stand_in_open(cx)) return printf("rt_source: %s\n", stand_in.rt.error), 1;
    for (const char *line = source; line; line = strchr(line, '\n')) {
        if (*line == '\n') line++;
        char name[16];
        if (sscanf(line, "var %15[a-z0-9]:", name) != 1) continue;
        const Dcl *d = dcl_find(cx, "M", NULL, name, NULL);
        const Ty *ty = d ? tl_lower(cx, dcl_type(cx, d), tl_exact()) : ty_unknown(cx);
        if (ty_known(ty)) programs_of(one_printf(cx->arena, "%s", name), ty);
        else printf("%s: no type\n", name);
    }
    SAY("%s\n", more);
    FILE *out = fopen(argv[3], "w");
    if (!out) return 2;
    fprintf(out, "%.*s", (int)text.count, text.items);
    fclose(out);
    uint32_t before = cx->refusals.count;
    IrModule *m = ir_parse(cx, one_printf(cx->arena, "sil_stage canonical\n%.*s", (int)text.count, text.items), &why);
    if (!m) return show_refusals(), printf("IR: %s\n", why), 1;
    if (!ir_verify(m)) printf("the verifier objects\n");
    cg_mod_init(&cg, "M");
    EmModule *em = em_module_new(cx, m, &cg);
    double start = seconds();
    uint32_t done = 0;
    for (uint32_t i = 0; em && i < m->funcs.count; i++) {
        IrFunc *f = m->funcs.items[i];
        unsigned number;
        if (sscanf(f->symbol, "f%u", &number) == 1 && number < names.count) f->symbol = names.items[number];
        bool emitted = em_function(em, f);
        if (!emitted) printf("%s was not emitted\n", f->symbol);
        done += emitted;
        arena_reset(cx->scratch);
    }
    double micros = (seconds() - start) * 1e6;
    if (em) define_slots(em->me, cg.secs.data);
    show_refusals();
    printf("%u of %u functions, %zu bytes, %u refusals before and %u in all, %.0f us\n", done, m->funcs.count, cg.me.secs[cg.secs.text].len, before,
           cx->refusals.count, micros);
    bool ok = em && cx->refusals.count == before && me_ok(em->me) &&
              me_write_obj_plat(em->me, argv[2], PLATFORM_MACOS, 15u << 16, 15u << 16);
    if (em && me_error(em->me)) printf("%s\n", me_error(em->me));
    return ok && check_refused(one_printf(cx->arena, "%s/refused.ir", argv[1])) ? 0 : 1;
}
