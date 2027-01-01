/*
 * make.c: writes the two sides of the comparison.
 *     make swift            a Swift file with one function ref_<n>(block) for each case, for the stock compiler
 *     make table            a C table of the cases and both functions, for drive.c
 *     make object <path>    our own functions our_<n>(block)
 *     make speed <path>     the same many times over: the time for each call has to stay the same
 */
#include "cases.h"
#include "em_builtin.h"
#include "frame.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

/* References and metatypes count as a pointer: `Any.Type`, `AnyObject`, `BridgeObject`. */
static bool is_reference(const char *type) { return strstr(type, "Object") || strstr(type, "Any"); }

static BiType shape(const char *type) {
    BiType t;
    if (is_reference(type) || !strcmp(type, "Job")) type = "RawPointer";
    if (!bi_shape(sv_from_cstr(type), &t)) { fprintf(stderr, "no shape: %s\n", type); exit(1); }
    return t;
}

static const char *swift_type(const char *type) {
    static char text[32];
    snprintf(text, sizeof text, "%s%s", strstr(type, "Any") ? "" : "Builtin.", type);
    return text;
}

static void write_swift(const Case *c, int index) {
    printf("@_cdecl(\"ref_%d\") public func ref_%d(_ b: UnsafeMutableRawPointer) {\n", index, index);
    if (c->rule == OURS) { printf("}\n"); return; }
    int given = c->rule == CONSTANT ? 1 : c->rule == COPY_BYTES ? 3 : c->operand_count;
    for (int k = 0; k < given; k++)
        printf("  let a%d: %s = Builtin.loadRaw((b + %d)._rawValue)\n", k, swift_type(c->operands[k]), k * SLOT);
    if (c->result_count == 1) printf("  let r: %s = ", swift_type(c->results[0]));
    else printf("  %s", c->result_count ? "let r = " : "");
    printf("Builtin.%s(", c->name);
    if (c->type[0]) printf("%s%s.self", strchr("IBSV", c->type[0]) ? "Swift." : "", c->type);
    for (int k = 0; k < c->operand_count; k++) {
        if (k || c->type[0]) printf(", ");
        if (k < given) printf("a%d", k);
        else printf("Builtin.zeroInitializer()");
    }
    printf(")\n");
    int at = c->operand_count * SLOT;
    bool bridge = c->rule == BRIDGE;
    if (c->result_count == 1) printf("  Builtin.initialize(r, (b + %d)._rawValue)\n", at);
    if (c->result_count == 2) {
        printf("  Builtin.initialize(%s, (b + %d)._rawValue)\n", bridge ? "r.isObjCObject" : "r.0", at);
        printf("  Builtin.initialize(%s, (b + %u)._rawValue)\n", bridge ? "r.isObjCTaggedPointer" : "r.1", (unsigned)at + shape(c->results[0]).size);
    }
    printf("}\n");
}

static void write_type(const char *type) {
    BiType t = shape(type);
    printf("{%d, %d, %u, %u, %u, %u}", t.fp, t.literal, t.bits, t.lanes, t.lane_size, t.size);
}

/* ---- The same functions as IR text, for the whole path: reader, verifier, frame, emitter ---- */

/* The type argument without an SDK: a word has the layout of Int. Other types need metadata, and existentials need
 * their declarations. */
static const char *ir_argument(const Case *c) {
    return !c->type[0] ? "" : !strcmp(c->type, "Void") ? "<()>" : c->layout_known ? "<Builtin.Int64>" : NULL;
}
static bool in_ir(const Case *c) {
    if (c->rule == OURS) return false;
    for (int k = 0; k < c->operand_count; k++) if (strstr(c->operands[k], "Any")) return false;
    return ir_argument(c) && !strstr(c->results[0], "Any");
}

static const char *ir_type(const char *type) {
    static char text[48];
    snprintf(text, sizeof text, "Builtin.%s", type);
    return text;
}

typedef enum Own { OWN_NONE, OWN_TAKEN, OWN_BORROWED } Own;
static Own ownership(const Case *c, const char *type) {
    if (!strstr(type, "Object")) return OWN_NONE;
    return !strcmp(c->name, "castBitPatternFromBridgeObject") || !strcmp(c->name, "classifyBridgeObject") ? OWN_BORROWED : OWN_TAKEN;
}

static void write_result_type(const Case *c) {
    if (c->result_count == 1) printf("%s", ir_type(c->results[0]));
    else if (!c->result_count) printf("()");
    else {
        printf("(%s, ", ir_type(c->results[0]));
        printf("%s)", ir_type(c->results[1]));
    }
}

/* The address of byte `at` of the block. Returns the number of the next value. */
static int write_address(int next, int at, const Case *c, int operand) {
    printf("  %%%d = integer_literal $Builtin.Word, %d\n  %%%d = index_raw_pointer %%0, %%%d\n", next, at, next + 1, next);
    printf("  %%%d = pointer_to_address %%%d to $*", next + 2, next + 1);
    if (operand < 0) write_result_type(c);
    else printf("%s", ir_type(c->operands[operand]));
    printf("\n");
    return next + 3;
}

static void write_ir(const Case *c, int index) {
    printf("\nsil [canonical] [ossa] @our_%d : $@convention(thin) (Builtin.RawPointer) -> () {\nbb0(%%0 : $Builtin.RawPointer):\n", index);
    int next = 1, values[MAX_OPERANDS];
    for (int k = 0; k < c->operand_count; k++) {
        Own own = ownership(c, c->operands[k]);
        next = write_address(next, k * SLOT, c, k);
        printf("  %%%d = %s %%%d\n", next, own == OWN_NONE ? "load [trivial]" : own == OWN_TAKEN ? "load [take]" : "load_borrow", next - 1);
        values[k] = next++;
    }
    int result = c->result_count ? next++ : -1;
    if (c->result_count) printf("  %%%d = ", result);
    else printf("  ");
    printf("builtin \"%s\"%s(", c->name, ir_argument(c));
    for (int k = 0; k < c->operand_count; k++) printf("%s%%%d", k ? ", " : "", values[k]);
    printf(") : $");
    write_result_type(c);
    if (c->result_count) {
        printf("\n");
        next = write_address(next, c->operand_count * SLOT, c, -1);
        Own own = c->result_count == 1 ? ownership(c, c->results[0]) : OWN_NONE;
        printf("  store %%%d to [%s] %%%d", result, own == OWN_NONE ? "trivial" : "init", next - 1);
    }
    for (int k = c->operand_count; k-- > 0;)
        if (ownership(c, c->operands[k]) == OWN_BORROWED) printf("\n  end_borrow %%%d", values[k]);
    printf("\n  return\n}\n");
}

static void write_table(const Case *cases, int count, bool only_ir) {
    for (int k = 0; k < count; k++) printf("void ref_%d(void *), our_%d(void *);\n", k, k);
    printf("static const Row rows[] = {\n");
    for (int k = 0; k < count; k++) {
        const Case *c = &cases[k];
        if (only_ir && !in_ir(c)) continue;
        printf("{\"%s\", ref_%d, our_%d, %d, %d, {", c->name, k, k, c->rule, c->operand_count);
        for (int n = 0; n < c->operand_count; n++) { write_type(c->operands[n]); printf(", "); }
        printf("{0}}, ");
        if (c->result_count) write_type(c->results[0]);
        else printf("{0}");
        printf(", \"%s\"", c->type);
        printf("},\n");
    }
    printf("};\n");
}

static const Ty *builtin(OneCx *cx, const char *name) {
    Ty *t = ONE_NEW(cx->arena, Ty);
    if (!strcmp(name, "Any.Type")) {
        t->kind = TY_EXIST_META;
        t->meta = TY_META_THICK;
        return t;
    }
    t->kind = TY_BUILTIN;
    t->as.builtin = sv_from_cstr(name);
    return t;
}

static const Ty *result_type(OneCx *cx, const Case *c) {
    if (c->result_count == 1) return builtin(cx, c->results[0]);
    TyElem *elems = ONE_NEW_N(cx->arena, TyElem, 2);
    for (int k = 0; k < 2; k++) elems[k].type = builtin(cx, c->results[k]);
    Ty *t = ONE_NEW(cx->arena, Ty);
    t->kind = TY_TUPLE;
    t->as.tuple.elems = elems;
    t->as.tuple.count = 2;
    return t;
}

static IrValue *value(OneCx *cx, const Ty *type, uint32_t id) {
    IrValue *v = ONE_NEW(cx->arena, IrValue);
    v->ty = type;
    v->id = id;
    return v;
}

static bool write_function(EmFn *e, const Case *c, int index) {
    OneCx *cx = e->cx;
    IrValue *operands[MAX_OPERANDS], *result = NULL;
    for (int k = 0; k < c->operand_count; k++) operands[k] = value(cx, builtin(cx, c->operands[k]), (uint32_t)k);
    const Ty *type = c->type[0] ? frame_type(cx, c->metadata, c->layout_known) : NULL;
    const Substs subs = {.types = &type};
    if (c->result_count) result = value(cx, result_type(cx, c), (uint32_t)c->operand_count);
    IrInst inst = {.op = IR_BUILTIN_OP, .operands = operands, .operand_count = (uint32_t)c->operand_count,
                   .results = &result, .result_count = c->result_count ? 1 : 0, .at = {.text = sv_from_cstr(c->name), .subs = type ? &subs : NULL}};
    frame_open(e, one_printf(cx->arena, "_our_%d", index));
    bool done = em_op_builtin(e, &inst);
    frame_close(e);
    if (!done) {
        const OneRefusals *all = &cx->refusals;
        fprintf(stderr, "%s: %s\n", c->name, all->count ? all->items[all->count - 1].text : "refused without a reason");
        cx->refusals.count = 0;
    }
    return done;
}

/* All cases `rounds` times. */
static int write_object(const Case *cases, int count, int rounds, const char *path) {
    OneCx *cx = one_test_cx("M");
    MeBuilder *me = ONE_NEW(cx->arena, MeBuilder);
    me_init(me);
    me->subsections_via_symbols = true;
    EmModule em = {.cx = cx, .me = me};
    IrFunc f = {0};
    EmFn e = {.em = &em, .cx = cx, .f = &f};
    int refused = 0;
    for (int k = 0; k < count * rounds; k++) refused += !write_function(&e, &cases[k % count], k);
    bool ok = me_write_obj_plat(me, path, PLATFORM_MACOS, 26u << 16, 26u << 16);
    if (!ok) fprintf(stderr, "object: %s\n", me_error(me));
    me_free(me);
    one_test_cx_free(cx);
    return refused || !ok;
}

static int measure(const Case *cases, int count, const char *path) {
    for (int rounds = 10; rounds <= 160; rounds *= 4) {
        clock_t start = clock();
        if (write_object(cases, count, rounds, path)) return 1;
        double seconds = (double)(clock() - start) / CLOCKS_PER_SEC;
        printf("%d calls, %.2f us each\n", count * rounds, seconds * 1e6 / (count * rounds));
    }
    return 0;
}

int main(int argc, char **argv) {
    int count;
    const Case *cases = all_cases(&count);
    if (argc == 3 && !strcmp(argv[1], "object")) return write_object(cases, count, 1, argv[2]);
    if (argc == 3 && !strcmp(argv[1], "speed")) return measure(cases, count, argv[2]);
    bool only_ir = argc == 3 && !strcmp(argv[1], "table") && !strcmp(argv[2], "ir");
    if (only_ir || (argc == 2 && !strcmp(argv[1], "table"))) { write_table(cases, count, only_ir); return 0; }
    if (argc == 2 && !strcmp(argv[1], "ir")) {
        printf("sil_stage canonical\n");
        for (int k = 0; k < count; k++) if (in_ir(&cases[k])) write_ir(&cases[k], k);
        return 0;
    }
    if (argc != 2 || strcmp(argv[1], "swift")) return 2;
    printf("import Swift\n");
    for (int k = 0; k < count; k++) write_swift(&cases[k], k);
    return 0;
}
