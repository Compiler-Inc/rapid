/*
 * test_values.c: the value witness tables of compiler/rt_witness.c against those of swiftc. Our tables for the types of
 * values.swift go into one object; values_check.swift, which swiftc compiles together with the same types, uses both on
 * real values and compares bytes, results and reference counts.
 *
 *     test_values              values.swift, from the top of the repository
 *     test_values <seed> <n>   n types made at random
 */
#include "rt_source.h"
#include "sym_rt.h"
#include "parser.h"
#include "../P10/prelude_conf.h"

#include <time.h>
#include <unistd.h>

static char *slurp(OneCx *cx, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *text = arena_alloc(cx->module->arena, (size_t)n + 1u, 1);
    text[fread(text, 1, (size_t)n, f)] = '\0';
    fclose(f);
    return text;
}

/* ---- Random types ---- */

typedef struct { const char *type; const char *values[4]; int count; bool in_struct_only; } Leaf;
static const Leaf kLeaves[] = {
    {"Int8", {"-1", "5"}, 2, false}, {"UInt16", {"65535", "0"}, 2, false}, {"Int32", {"-7", "0"}, 2, false},
    {"Int", {"-1", "0", "77"}, 3, false}, {"Bool", {"true", "false"}, 2, false}, {"Double", {"1.5", "-0.0"}, 2, false},
    {"Float", {"2.5"}, 1, false}, {"String", {"\"x\"", "String(repeating: \"long\", count: 9)"}, 2, false},
    {"C", {"C()"}, 1, false}, {"C?", {"nil", "C()"}, 2, false}, {"O", {"O()"}, 1, false}, {"[Int]", {"[]", "[1, 2]"}, 2, false},
    {"[Int: C]", {"[:]", "[1: C()]"}, 2, false}, {"Any", {"1", "C()", "Large()", "Small()"}, 4, false},
    {"any P", {"C()", "Large()", "Small()"}, 3, false}, {"any Error", {"Small()", "Large()"}, 2, false},
    {"AnyObject", {"C()", "O()"}, 2, false}, {"any P & AnyObject", {"C()"}, 1, false}, {"() -> Void", {"fn(C())", "finish2"}, 2, false},
    {"(() -> Void)?", {"nil", "fn(C())"}, 2, false}, {"@convention(block) () -> Void", {"block(C())"}, 1, false},
    {"C.Type", {"C.self"}, 1, false}, {"Any.Type", {"Int.self", "C.self"}, 2, false}, {"Int?", {"nil", "4"}, 2, false},
    {"Bool??", {"nil", ".some(nil)", "true"}, 3, false}, {"String?", {"nil", "\"y\""}, 2, false}, {"(any P)?", {"nil", "Large()"}, 2, false},
    {"(Int8, C)", {"(1, C())"}, 1, false}, {"(any Error)?", {"nil", "Small()"}, 2, false}, {"ArraySlice<Int>", {"[1]"}, 1, false},
    {"weak C", {"kept", "nil"}, 2, true}, {"unowned C", {"kept"}, 1, true}, {"unowned(unsafe) C", {"kept"}, 1, true},
    {"weak O", {"keptO", "nil"}, 2, true}, {"unowned O", {"keptO"}, 1, true},
};
enum { LEAVES = sizeof kLeaves / sizeof *kLeaves };

static unsigned long long state;
static unsigned rnd(unsigned n) {
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (unsigned)(state >> 33) % n;
}

typedef struct { bool is_enum; int count; char *values[4]; } Made;

typedef struct { char *v; size_t n, cap; } Text;
static void put(Text *t, const char *s) {
    size_t n = strlen(s);
    if (t->n + n + 1 > t->cap && !(t->v = realloc(t->v, t->cap = (t->cap + n) * 2 + 256))) abort();
    memcpy(t->v + t->n, s, n + 1);
    t->n += n;
}

/* A type for a field or payload, and a function to get a value of it. */
typedef struct { const Leaf *leaf; int made; } Pick;
static Pick pick(int upto, bool in_struct) {
    if (upto && rnd(3) == 0) return (Pick){NULL, upto > 6 ? upto - 1 - (int)rnd(6) : (int)rnd((unsigned)upto)};
    for (;;) {
        const Leaf *l = &kLeaves[rnd(LEAVES)];
        if (in_struct || !l->in_struct_only) return (Pick){l, 0};
    }
}
static void put_value(Text *t, const Made *made, Pick p) {
    put(t, p.leaf ? p.leaf->values[rnd((unsigned)p.leaf->count)] : made[p.made].values[rnd((unsigned)made[p.made].count)]);
}

static char *random_types(unsigned long long seed, int n) {
    state = seed;
    Text t = {0};
    char line[256];
    put(&t, "import Foundation\nprotocol P {}\nprotocol Q {}\n@objc protocol OP {}\n");
    Made *made = calloc((size_t)n, sizeof *made);
    for (int i = 0; i < n; i++) {
        Made *m = &made[i];
        m->is_enum = rnd(3) != 0;
        Pick parts[8][4];
        int counts[8], cases = m->is_enum ? 1 + (int)rnd(7) : 1, most = rnd(3) ? 3 : 1;
        snprintf(line, sizeof line, "%s T%d {", m->is_enum ? "enum" : "struct", i);
        put(&t, line);
        for (int k = 0; k < cases; k++) {
            counts[k] = m->is_enum && rnd(4) == 0 ? 0 : 1 + (int)rnd((unsigned)most);
            for (int j = 0; j < counts[k]; j++) parts[k][j] = pick(i, !m->is_enum);
            if (m->is_enum) {
                bool box = counts[k] && rnd(9) == 0;
                snprintf(line, sizeof line, "%s%s case c%d%s", k ? ";" : "", box ? " indirect" : "", k, counts[k] ? "(" : "");
                put(&t, line);
            }
            for (int j = 0; j < counts[k]; j++) {
                const char *type = parts[k][j].leaf ? parts[k][j].leaf->type : NULL;
                char name[32];
                snprintf(name, sizeof name, "T%d", parts[k][j].made);
                if (m->is_enum) {
                    snprintf(line, sizeof line, "%sf%d: %s", j ? ", " : "", j, type ? type : name);
                    put(&t, line);
                } else {
                    const char *space = type && parts[k][j].leaf->in_struct_only ? strchr(type, ' ') : NULL;
                    if (space) snprintf(line, sizeof line, " %.*s var f%d: %s%s;", (int)(space - type), type, j, space + 1,
                                        type[0] == 'w' ? "?" : "");
                    else snprintf(line, sizeof line, " var f%d: %s;", j, type ? type : name);
                    put(&t, line);
                }
            }
            if (m->is_enum && counts[k]) put(&t, ")");
        }
        put(&t, " }\n");
        snprintf(line, sizeof line, "//= T%d ", i);
        put(&t, line);
        m->count = 3;
        for (int v = 0; v < 3; v++) {
            int k = (int)rnd((unsigned)cases);
            Text one = {0};
            snprintf(line, sizeof line, m->is_enum ? "T%d.c%d" : "T%d", i, k);
            put(&one, line);
            if (!m->is_enum || counts[k]) {
                put(&one, "(");
                for (int j = 0; j < counts[k]; j++) {
                    snprintf(line, sizeof line, "%sf%d: ", j ? ", " : "", j);
                    put(&one, line);
                    put_value(&one, made, parts[k][j]);
                }
                put(&one, ")");
            }
            put(&t, v ? ", " : "");
            put(&t, one.v);
            m->values[v] = one.v;
        }
        put(&t, "\n");
    }
    for (int i = 0; i < n; i++)
        for (int v = 0; v < made[i].count; v++) free(made[i].values[v]);
    free(made);
    return t.v;
}

/* ---- The test ---- */

typedef struct { const char *name, *table; } Entry;

int main(int argc, char **argv) {
    OneCx *cx = one_test_cx("M");
    const char *why = NULL, *folder = "tests/one/P33/";
    char *shared = slurp(cx, "tests/one/prelude.swift"), *made = argc > 2 ? random_types(strtoull(argv[1], NULL, 10), atoi(argv[2])) : NULL;
    const char *text = made ? made : slurp(cx, one_printf(cx->arena, "%svalues.swift", folder));
    prelude = shared;
    /* the classes that values_check.swift declares */
    const char *all = text ? one_printf(cx->module->arena, "%s\nfinal class C: P, Q {}\nclass O: NSObject, OP {}\n", text) : NULL;
    SourceFile *file = shared && all && dcl_add_prelude(cx, shared, strlen(shared), &why) ? one_parse_decls(cx, sv_from_cstr(all), &why) : NULL;
    if (!file || !dcl_add_source(cx, file, 0)) { printf("FAIL: %s\n", why ? why : "cannot be entered"); return 1; }
    char dir[] = "/tmp/values.XXXXXX", command[1200];
    if (!mkdtemp(dir)) return 2;
    CgModule *mod = calloc(1, sizeof *mod);
    cg_mod_init(mod, "M");
    RtDecl self = {.kind = RT_DECL_MODULE, .access = RT_ACCESS_PUBLIC, .name = "M"};
    RtEmit e = {.mod = mod, .arena = cx->module->arena, .module = &self};
    FILE *types = fopen(one_printf(cx->arena, "%s/types.swift", dir), "w"), *run = fopen(one_printf(cx->arena, "%s/main.swift", dir), "w");
    fputs("import Foundation\n", run);
    fputs(text, types);
    fputs("\nfunc finish2() {}\n", types);
    Entry *entries = calloc(strlen(text) / 4 + 1, sizeof *entries);
    size_t count = 0;
    int failures = 0;
    double ms = 0;
    Text cases = {0};
    put(&cases, "nonisolated(unsafe) let ourCases: [String: Int] = [\"\": 0");
    for (const char *p = text; (p = strstr(p, "//= ")) != NULL;) {
        p += 4;
        const char *name = one_printf(cx->module->arena, "%.*s", (int)strcspn(p, " "), p);
        const char *values = p + strlen(name) + 1;
        const Dcl *d = dcl_find_type(cx, "M", name);
        const RtDecl *r = d ? sym_rt_decl(cx, d) : NULL;
        clock_t before = clock();
        bool ok = r && rt_emit_value_witnesses(&e, r);
        ms += (double)(clock() - before) * 1000.0 / CLOCKS_PER_SEC;
        if (!ok) {
            printf("FAIL: %s: %s\n", name, !d ? "is not found" : !r ? sym_rt_why(cx) : e.error ? e.error : "no reason");
            e.error = NULL;
            failures++;
            continue;
        }
        entries[count++] = (Entry){name, rt_value_witness_symbol(&e, r)};
        put(&cases, one_printf(cx->arena, ", \"%s\": %zu", name, r->ncases));
        fprintf(run, "do { let made = { [%.*s]", (int)strcspn(values, "\n"), values);
        if (*values == '.') fprintf(run, " as [%s]", name);
        fprintf(run, " }; var none = made().first; none = nil; check(\"%s\", none: withUnsafeBytes(of: &none) { Array($0) }, made) }\n", name);
    }
    fputs("finish()\n", run);
    fclose(run);
    fputs(cases.v, types);
    fputs("]\n", types);
    fclose(types);
    MeBuilder *me = &mod->me;
    for (size_t i = 0; i < count; i++) {
        me_def_here(me, one_printf(cx->arena, "l_name.%zu", i), mod->secs.text_const, false, false, false);
        me_emit_cstr(me, mod->secs.text_const, entries[i].name);
    }
    me_align(me, mod->secs.data_const, 3);
    me_def_here(me, "_our_tables", mod->secs.data_const, true, false, false);
    for (size_t i = 0; i < count; i++) {
        me_emit_ptr(me, mod->secs.data_const, one_printf(cx->arena, "l_name.%zu", i));
        me_emit_ptr(me, mod->secs.data_const, entries[i].table);
    }
    me_emit_u64(me, mod->secs.data_const, 0);
    size_t code = mod->me.secs[mod->secs.text].len;
    if (!cg_mod_write_obj(mod, one_printf(cx->arena, "%s/ours.o", dir), CG_PLAT_MACOS)) {
        printf("FAIL: %s\n", me_error(me));
        failures++;
    }
    printf("%zu tables in %.2f ms, %zu bytes of code\n", count, ms, code);
    fflush(stdout);
    snprintf(command, sizeof command, "cp %svalues_check.swift %s/check.swift && cd %s && xcrun swiftc -swift-version 5 -suppress-warnings -Onone "
             "-module-name M types.swift check.swift main.swift ours.o -Xlinker -export_dynamic -o t 2>&1 | grep -A6 'error\\|Undefined' | head -40; "
             "perl -e 'alarm 100; exec @ARGV' ./t", folder, dir, dir);
    if (system(command) != 0) failures++;
    if (getenv("KEEP")) printf("%s\n", dir);
    else { snprintf(command, sizeof command, "rm -rf %s", dir); system(command); }
    cg_mod_free(mod);
    free(mod);
    free(entries);
    free(cases.v);
    free(made);
    one_test_cx_free(cx);
    printf("test_values: %s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
