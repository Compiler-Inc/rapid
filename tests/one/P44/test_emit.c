/*
 * test_emit.c: writes objects from the IR in tests/one/P44, with the declarations of the .tt file beside it.
 *
 *     test_emit                         writes all of them into nowhere
 *     test_emit <out.o> <file.ir>       writes one; run.sh links it with stock code, in both directions, and runs that
 *     test_emit --time <file.ir>         says how long reading and writing take
 *     test_emit --damage <n> <file.ir>  writes n spoiled copies into nowhere: anything but a crash is right
 *
 * em_meta.c is not written yet. What stands in for it here finds the metadata of the few types of the fixtures, and keeps
 * that of open elements in `p44_places`, which run/places.c defines. The real functions take their place by themselves.
 */
#include "check.h"
#include "damage.h"
#include "em_internal.h"
#include "layouts.h"

#include <glob.h>
#include <stdlib.h>
#include <time.h>

#define PRELUDE "tests/one/prelude.swift"
#define STAND_IN __attribute__((weak))

/* Of em_pack.c, until em_internal.h has them. */
bool em_pack_argument(EmFn *e, int reg, const AbiArg *a, uint32_t *opened);
void em_pack_close(EmFn *e, uint32_t count);
bool em_pack_tuple_metadata(EmFn *e, int reg, const Ty *tuple);
bool lw_has_expansion(const Ty *t);                          /* of lw_pack.c */

/* ---- Runtime values ---- */

enum { TABLES = 3, PLACE = 8 * (1 + TABLES), PLACES = 64 };

static bool never_run;                                       /* the code may use places twice then */

static bool missing(EmFn *e, const char *what) {
    return one_refuse(e->cx, ONE_EMIT, ONE_WHY_TODO, ONE_CAP_PACKS, e->f->loc, "%s", what);
}

/* x(reg) = the place of an open element. */
static bool place_of(EmFn *e, int reg, const Ty *t) {
    static struct { const IrFunc *of; const Ty *element; } places[PLACES];
    static uint32_t used;
    uint32_t i = 0;
    while (i < used && (places[i].of != e->f || places[i].element != t)) i++;
    if (i == PLACES && never_run) i = used = 0;
    if (i == PLACES) return missing(e, "more open elements than the test has places for");
    if (i == used) used++;
    places[i].of = e->f;
    places[i].element = t;
    em_symbol(e, reg, "p44_places", false);
    em_word(e, 0x91000000u | (i * PLACE) << 10 | (uint32_t)reg << 5 | (uint32_t)reg);
    return em_ok(e);
}

STAND_IN bool em_bind_opened(EmFn *e, const Ty *opened, EmMem metadata, EmMem tables, uint32_t table_count) {
    if (table_count > TABLES) return missing(e, "more tables than the test has places for");
    if (!place_of(e, 9, opened)) return false;
    em_load(e, 10, metadata, 8);
    em_store(e, 10, (EmMem){9, 0}, 8);
    for (uint32_t i = 0; i < table_count; i++) {
        em_load(e, 10, em_at(tables, 8 * i), 8);
        em_store(e, 10, (EmMem){9, 8 + 8 * (int64_t)i}, 8);
    }
    return em_ok(e);
}

/* The arguments of a pack of these types, as an accessor or the runtime wants them. */
static bool array_of(EmFn *e, int reg, const Ty *pack, uint32_t *opened) {
    return em_pack_argument(e, reg, &(AbiArg){.kind = ABI_ARG_METADATA_PACK, .type = pack}, opened);
}

static bool tuple_metadata(EmFn *e, const Ty *t) {
    const Ty **types = ONE_NEW_N(e->cx->arena, const Ty *, t->as.tuple.count + 1);
    uint32_t opened = 0;
    if (!t->as.tuple.count) { em_symbol(e, 0, "$sytN", false); return em_ok(e); }
    for (uint32_t i = 0; i < t->as.tuple.count; i++) types[i] = t->as.tuple.elems[i].type;
    if (!array_of(e, 2, ty_pack(e->cx, types, t->as.tuple.count), &opened)) return false;
    em_const(e, 0, 0);
    em_const(e, 1, t->as.tuple.count);
    em_const(e, 3, 0);
    em_const(e, 4, 0);
    em_runtime(e, "swift_getTupleTypeMetadata");
    em_pack_close(e, opened);
    return em_ok(e);
}

/* The accessor of a generic struct of the test with one parameter pack, or up to three parameters. */
static bool generic_metadata(EmFn *e, const Ty *t) {
    const Dcl *d = t->as.nominal.decl;
    const Ty *arg = t->as.nominal.args[0];
    const uint32_t count = t->as.nominal.arg_count;
    uint32_t opened = 0;
    if (d->kind != DCL_STRUCT || count > 3 || (count > 1 && (t->flags & TY_HAS_PACK))) return missing(e, "metadata of such a type");
    if (ty_is(arg, TY_PACK)) {
        if (!array_of(e, 0, arg, &opened)) return false;
        em_word(e, 0xAA0003E2u);                             /* mov x2, x0; the length changes x11 and x12 only */
        if (!em_pack_argument(e, 1, &(AbiArg){.kind = ABI_ARG_PACK_LENGTH, .type = arg}, &opened)) return false;
    } else {
        if (!array_of(e, 9, ty_pack(e->cx, t->as.nominal.args, count), &opened)) return false;
        for (uint32_t i = 0; i < count; i++) em_load(e, 1 + (int)i, (EmMem){9, 8 * (int64_t)i}, 8);
    }
    em_const(e, 0, 0);
    em_runtime(e, one_printf(e->cx->arena, "$s1M%u%.*sVMa", (unsigned)d->name.len, (int)d->name.len, d->name.ptr));
    em_pack_close(e, opened);
    return em_ok(e);
}

/* An associated type of an open element: a requirement of a protocol of the test. */
static bool assoc_metadata(EmFn *e, const Ty *t) {
    const Ty *base = t->as.assoc.base;
    const Dcl *assoc = t->as.assoc.assoc, *proto = assoc->parent;
    const Conf *conf;
    if (!ty_is(base, TY_PACK_ELEMENT) || ty_conforms(e->cx, base, proto, e->f->generics, &conf) != TY_YES) {
        return missing(e, "metadata of such an associated type");
    }
    if (!em_witness_table(e, 1, conf) || !em_metadata(e, 2, base)) return false;
    const char *name = one_printf(e->cx->arena, "1M%u%.*sP", (unsigned)proto->name.len, (int)proto->name.len, proto->name.ptr);
    const int len = (int)strlen(name) - 1;
    em_symbol(e, 3, one_printf(e->cx->arena, "$s%.*sTL", len, name), false);
    em_symbol(e, 4, one_printf(e->cx->arena, "$s%u%.*s%sTl", (unsigned)assoc->name.len, (int)assoc->name.len, assoc->name.ptr, name), false);
    em_const(e, 0, 0);
    em_runtime(e, "swift_getAssociatedTypeWitness");
    return em_ok(e);
}

STAND_IN bool em_metadata(EmFn *e, int reg, const Ty *t) {
    bool found = false;
    if (!em_lookup_generic(e, reg, ABI_ARG_METADATA, t, NULL, &found)) return false;
    if (found) return true;
    if (ty_is(t, TY_PACK_ELEMENT)) {
        if (!place_of(e, reg, t)) return false;
        em_load(e, reg, (EmMem){(uint8_t)reg, 0}, 8);
        return em_ok(e);
    }
    if (ty_is(t, TY_NOMINAL) && !t->as.nominal.arg_count) {
        const char *symbol = sym_metadata(e->cx, t->as.nominal.decl);
        if (!symbol) return missing(e, "the symbol of metadata");
        em_symbol(e, reg, symbol, false);
        return em_ok(e);
    }
    bool ok = false;
    if (ty_is(t, TY_NOMINAL)) ok = generic_metadata(e, t);
    else if (ty_is(t, TY_ASSOC)) ok = assoc_metadata(e, t);
    else if (ty_is(t, TY_METATYPE)) {
        ok = em_metadata(e, 0, t->as.inner);
        em_runtime(e, "swift_getMetatypeMetadata");
    } else if (ty_is(t, TY_TUPLE)) ok = lw_has_expansion(t) ? em_pack_tuple_metadata(e, 0, t) : tuple_metadata(e, t);
    else ok = missing(e, one_printf(e->cx->arena, "metadata of %s", ty_str(e->cx, t)));
    if (reg) em_word(e, 0xAA0003E0u | (uint32_t)reg);
    return ok && em_ok(e);
}

STAND_IN bool em_metatype(EmFn *e, int reg, const Ty *t) {
    return t->meta == TY_META_THIN ? em_ok(e) : em_metadata(e, reg, t->as.inner);
}

/* The first field lies at the start. */
STAND_IN bool em_field_addr(EmFn *e, int reg, const Ty *base, const Dcl *field, int base_reg) {
    DclList fields;
    if (!dcl_fields(e->cx, base->as.nominal.decl, &fields) || !fields.count || fields.items[0] != field)
        return missing(e, "the offset of a field behind the first");
    if (reg != base_reg) em_word(e, 0xAA0003E0u | (uint32_t)base_reg << 16 | (uint32_t)reg);
    return em_ok(e);
}

STAND_IN bool em_size_align(EmFn *e, int size_reg, int align_reg, const Ty *t) {
    if (!em_metadata(e, 9, t)) return false;
    em_load(e, 9, (EmMem){9, -8}, 8);
    em_load(e, size_reg, (EmMem){9, 64}, 8);
    em_load(e, align_reg, (EmMem){9, 80}, 1);                /* the mask is the lowest byte of the flags */
    em_word(e, 0x91000400u | (uint32_t)align_reg << 5 | (uint32_t)align_reg);
    return em_ok(e);
}

STAND_IN bool em_witness_table(EmFn *e, int reg, const Conf *c) {
    bool found = false;
    if (!em_lookup_generic(e, reg, ABI_ARG_WITNESS, c->type, c->proto, &found)) return false;
    if (found) return true;
    if (c->kind == CONF_CONCRETE && !c->subs) {
        const char *symbol = sym_witness_table(e->cx, c->stated);
        if (!symbol) return missing(e, "the symbol of a witness table");
        em_symbol(e, reg, symbol, false);
        return em_ok(e);
    }
    if (!ty_is(c->type, TY_PACK_ELEMENT)) return missing(e, "a witness table made at run time");
    const GenSig *sig = e->f->generics;
    uint32_t at = 0;
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const GenReq *r = &sig->reqs[i];
        if (r->kind != GEN_CONFORMS || r->subject != c->type->as.pack_element.pack) continue;
        if (r->proto == c->proto) {
            if (!place_of(e, reg, c->type)) return false;
            em_load(e, reg, (EmMem){(uint8_t)reg, 8 + 8 * (int64_t)at}, 8);
            return em_ok(e);
        }
        at += !(r->proto->flags & (DCL_F_MARKER | DCL_F_OBJC));
    }
    return missing(e, "a table that the element has not got");
}

/* ---- Conformances of the library ---- */

STAND_IN bool dcl_image_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl **where, bool *implied,
                                    bool *unavailable) {
    (void)cx, (void)type, (void)proto;
    *where = NULL;
    *implied = *unavailable = false;
    return true;
}

/* ---- Files ---- */

static char *read_whole(Arena *arena, const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    ONE_VEC(char) bytes = {0};
    int c;
    while ((c = getc(file)) != EOF) *ONE_PUSH(arena, &bytes) = (char)c;
    *ONE_PUSH(arena, &bytes) = '\0';
    fclose(file);
    return bytes.items;
}

/* The declarations of the tree, then the functions. */
static const char *whole_text(Arena *arena, const char *ir_path) {
    char *tree = read_whole(arena, one_printf(arena, "%.*s.tt", (int)strlen(ir_path) - 3, ir_path));
    const char *functions = read_whole(arena, ir_path);
    char *bodies = tree ? strstr(tree, "\nbody ") : NULL;
    if (!bodies || !functions) return NULL;
    bodies[1] = '\0';
    return one_printf(arena, "%s%s", tree, functions);
}

static bool emit(OneCx *cx, const char *text, const char *object, const char **why) {
    char *prelude = read_whole(cx->module->arena, PRELUDE);
    *why = "a file is missing";
    if (!text || !prelude || !dcl_add_prelude(cx, prelude, strlen(prelude), why)) return false;
    IrModule *m = ir_parse(cx, text, why);
    if (!m) return false;
    CgModule *cg = calloc(1, sizeof *cg);
    cg_mod_init(cg, "M");
    EmModule *em = em_module_new(cx, m, cg);
    bool ok = em != NULL;
    for (uint32_t i = 0; i < m->funcs.count && ok; i++) {
        IrFunc *f = m->funcs.items[i];
        if (f->is_declaration || !f->blocks.count) continue;
        ok = ir_verify_func(m, f) && (f->stage != IR_RAW || ir_init_pass(m, f)) && em_function(em, f);
    }
    ok = ok && em_finish(em) && cg_mod_write_obj(cg, object, CG_PLAT_MACOS);
    *why = ok ? NULL : "refused";
    cg_mod_free(cg);
    free(cg);
    return ok;
}

static bool one_file(const char *path, const char *object) {
    OneCx *cx = one_test_cx("M");
    const char *why = NULL;
    const bool ok = emit(cx, whole_text(cx->arena, path), object, &why);
    if (!ok) printf("P44: %s: %s\n", path, why ? why : "the object cannot be written");
    for (uint32_t i = 0; i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        printf("    %s, %s, %s: %s\n", one_why_name(r->why), one_cap_name(r->cap), r->place ? r->place : "", r->text);
    }
    one_test_cx_free(cx);
    return ok;
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static int measure(const char *path) {
    OneCx *cx = one_test_cx("M");
    const char *why, *text = whole_text(cx->arena, path);
    const double start = now();
    const bool ok = text && emit(cx, text, "/dev/null", &why);
    printf("%s: %s, reading, checks and writing %.1f ms\n", path, ok ? "written" : "refused", now() - start);
    one_test_cx_free(cx);
    return 0;
}

static int write_damaged(const char *path, uint32_t count) {
    uint32_t written = 0;
    for (uint32_t i = 0; i < count; i++) {
        OneCx *cx = one_test_cx("M");
        const char *why, *text = whole_text(cx->arena, path);
        written += text && emit(cx, damage(cx->arena, text, i), "/dev/null", &why);
        one_test_cx_free(cx);
    }
    printf("%s: %u spoiled copies, %u written\n", path, count, written);
    return 0;
}

int main(int argc, char **argv) {
    never_run = argc > 1 && argv[1][0] == '-';
    if (argc == 3 && !strcmp(argv[1], "--time")) return measure(argv[2]);
    if (argc == 4 && !strcmp(argv[1], "--damage")) return write_damaged(argv[3], (uint32_t)strtoul(argv[2], NULL, 10));
    if (argc == 3) return one_file(argv[2], argv[1]) ? 0 : 1;
    size_t written = 0, failed = 0;
    glob_t found = {0};
    if (glob("tests/one/P44/tt/*.ir", 0, NULL, &found)) return 1;
    for (size_t i = 0; i < found.gl_pathc; i++) one_file(found.gl_pathv[i], "/dev/null") ? written++ : failed++;
    globfree(&found);
    printf("P44: %zu objects written, %zu wait for changes of others\n", written, failed);
    return 0;
}
