/* test_sdk_facts: what sdk_extract_facts says about headers.
 *   test_sdk_facts                       a small framework written by the test itself
 *   test_sdk_facts --compare <a> <b>     two facts files, differences by column
 *   test_sdk_facts --work <dir> <sdk> <target> <toolchain bin> <cache> [module ...]
 *        extracted files: order, keys, symbols against the SDK's libraries, and C files for each module:
 *        <M>.facts.check.m, whose static assertions repeat sizes, offsets and values, and
 *        <M>.facts.bodies.m, which has every inline function once more from its row; both copies must
 *        give the same instructions */
#include "../sdk/sdk_build.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

enum { USR, KIND, FLAGS, C_NAME, SELECTOR, SETTER, ENCODING, SETTER_ENCODING, C_TYPE, SIZE, ALIGN, OFFSET,
       BITS, INT_VALUE, FLOAT_VALUE, STR_VALUE, VALUE_KIND, ERROR_PARAM, HANDLER_PARAM, C_BODY, C_PARAMS, STRUCT_FIELDS,
       NOESCAPE_PARAMS, COLUMNS };

typedef struct Row { StrView v[COLUMNS]; } Row;
typedef struct Table { SdkTsv tsv; Arena arena; Row *rows; uint32_t count, cap; StrView head[COLUMNS]; SdkMap by_usr; } Table;

static void *need(void *p) {
    if (!p) { fprintf(stderr, "out of memory\n"); exit(2); }
    return p;
}

static bool table_open(Table *t, const char *path) {
    memset(t, 0, sizeof(*t));
    arena_init(&t->arena, 1u << 20);
    if (!sdk_tsv_open(&t->tsv, path)) { fprintf(stderr, "%s: %s\n", path, strerror(errno)); return false; }
    int n = sdk_tsv_row(&t->tsv, &t->arena, t->head, COLUMNS);
    bool ok = n == COLUMNS && sv_eq_cstr(t->head[0], "#usr");
    while (ok) {
        if (t->count == t->cap) t->rows = need(realloc(t->rows, (t->cap = t->cap ? t->cap * 2 : 1024) * sizeof(*t->rows)));
        n = sdk_tsv_row(&t->tsv, &t->arena, t->rows[t->count].v, COLUMNS);
        if (n == 0) return true;
        ok = n == COLUMNS;
        t->count += ok;
    }
    fprintf(stderr, "%s:%u: not a row of facts\n", path, t->tsv.line);
    return false;
}

static void table_close(Table *t) {
    sdk_tsv_close(&t->tsv);
    sdk_map_free(&t->by_usr);
    free(t->rows);
    arena_free(&t->arena);
}

static int sv_cmp(StrView a, StrView b) {
    int c = memcmp(a.ptr, b.ptr, a.len < b.len ? a.len : b.len);
    return c ? c : (a.len > b.len) - (a.len < b.len);
}

static uint64_t number(StrView s) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%.*s", (int)s.len, s.ptr);
    return strtoull(buf, NULL, 10);
}

/* ---- Compare ---- */

static void show(const char *what, uint32_t *shown, StrView usr, StrView a, StrView b) {
    if ((*shown)++ >= 20) return;
    printf("%s\t%.*s\t%.*s\t%.*s\n", what, (int)usr.len, usr.ptr, (int)a.len, a.ptr, (int)b.len, b.ptr);
}

static int compare(const char *pa, const char *pb) {
    Table a, b;
    if (!table_open(&a, pa) || !table_open(&b, pb)) return 2;
    uint32_t only_a = 0, only_b = 0, same = 0, differ[COLUMNS] = { 0 }, i = 0, j = 0;
    while (i < a.count || j < b.count) {
        int c = i == a.count ? 1 : j == b.count ? -1 : sv_cmp(a.rows[i].v[USR], b.rows[j].v[USR]);
        if (c < 0) { show("only in first", &only_a, a.rows[i].v[USR], sv_empty(), sv_empty()); i++; continue; }
        if (c > 0) { show("only in second", &only_b, b.rows[j].v[USR], sv_empty(), sv_empty()); j++; continue; }
        const Row *x = &a.rows[i++], *y = &b.rows[j++];
        bool equal = true;
        for (int k = 1; k < COLUMNS; k++) {
            if (sv_eq(x->v[k], y->v[k])) continue;
            char name[32];
            snprintf(name, sizeof(name), "%.*s", (int)a.head[k].len, a.head[k].ptr);
            show(name, &differ[k], x->v[USR], x->v[k], y->v[k]);
            equal = false;
        }
        same += equal;
    }
    printf("rows: %u and %u, equal %u, only in first %u, only in second %u\n", a.count, b.count, same, only_a, only_b);
    bool any = only_a || only_b;
    for (int k = 1; k < COLUMNS; k++) {
        if (differ[k]) printf("%.*s: %u differ\n", (int)a.head[k].len, a.head[k].ptr, differ[k]);
        any = any || differ[k];
    }
    table_close(&a);
    table_close(&b);
    return any ? 1 : 0;
}

/* ---- Symbols of the SDK's libraries ---- */

typedef struct Libraries { SdkMap symbols, classes; Arena arena; uint32_t files; } Libraries;

static void read_tbd(Libraries *l, const char *path) {
    SdkTsv t;
    if (!sdk_tsv_open(&t, path)) return;
    const char *p = arena_copy_bytes(&l->arena, t.text, t.size), *end = p + t.size;
    sdk_tsv_close(&t);
    l->files++;
    enum { NOTHING, SYMBOLS, CLASSES } in = NOTHING;
    while (p < end) {
        if (strchr(" \n\r,[]{}'\"", *p)) { p++; continue; }
        const char *start = p;
        while (p < end && !strchr(" \n\r,[]{}'\"", *p)) p++;
        uint32_t n = (uint32_t)(p - start);
        if (start[n - 1] == ':') {
            StrView key = sv_make(start, n - 1);
            if (sv_eq_cstr(key, "targets")) continue;
            in = sv_eq_cstr(key, "symbols") || sv_eq_cstr(key, "weak-symbols") || sv_eq_cstr(key, "thread-local-symbols") ? SYMBOLS
               : sv_eq_cstr(key, "objc-classes") ? CLASSES : NOTHING;
        } else if (in == SYMBOLS && n > 1 && *start == '_') {
            sdk_map_put(&l->symbols, sv_make(start + 1, n - 1), 1);
        } else if (in == CLASSES) {
            sdk_map_put(&l->classes, sv_make(start, n), 1);
        }
    }
}

static void read_libraries(Libraries *l, const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d)); ) {
        if (e->d_name[0] == '.' || e->d_type == DT_LNK) continue;
        size_t n = strlen(dir) + strlen(e->d_name) + 2;
        char *path = need(malloc(n));
        snprintf(path, n, "%s/%s", dir, e->d_name);
        const char *dot = strrchr(e->d_name, '.');
        if (e->d_type == DT_DIR && strcmp(e->d_name, "include") != 0 && strcmp(e->d_name, "Headers") != 0) read_libraries(l, path);
        else if (e->d_type == DT_REG && dot && strcmp(dot, ".tbd") == 0) read_tbd(l, path);
        free(path);
    }
    closedir(d);
}

/* ---- The check of one module ---- */

typedef struct Missing { const Row *row; bool unavailable; } Missing;

typedef struct Check {
    const char *dir, *sdk, *target, *bin, *cache;
    Libraries lib;
    uint32_t rows, sizes, offsets, values, bits, unnamed, symbols, inline_only, missing, classes, class_missing;
    uint32_t modules, failed, duplicates, not_checked, unavailable;
    uint32_t bodies, no_body, same_code, other_code, not_compiled, uses, builtin_uses, unknown_uses;
    Missing *absent;             /* of the current module */
    uint32_t absent_count, absent_cap;
    uint32_t by_kind[SDK_FOREIGN_CF_CLASS + 1];
    SdkMap seen;
    Arena arena;
} Check;

static bool is_unnamed(StrView type) { return memmem(type.ptr, type.len, "(unnamed", 8) != NULL; }

static void assert_record(Check *c, const Table *t, const Row *r, FILE *o) {
    StrView type = r->v[C_TYPE], fields = r->v[STRUCT_FIELDS];
    if (!r->v[SIZE].len) return;
    if (is_unnamed(type)) { c->unnamed++; return; }
    fprintf(o, "FACTS_A(sizeof(%.*s) == %.*s && _Alignof(%.*s) == %.*s);\n", (int)type.len, type.ptr, (int)r->v[SIZE].len, r->v[SIZE].ptr,
            (int)type.len, type.ptr, (int)r->v[ALIGN].len, r->v[ALIGN].ptr);
    c->sizes++;
    for (uint32_t i = 0; i < fields.len; ) {
        const char *start = fields.ptr + i, *comma = memchr(start, ',', fields.len - i);
        uint32_t n = comma ? (uint32_t)(comma - start) : fields.len - i, at = 0;
        i += n + 1;
        if (!sdk_map_get(&t->by_usr, sv_make(start, n), &at)) {
            printf("field without row: %.*s\n", (int)n, start);
            c->failed++;
            continue;
        }
        const Row *f = &t->rows[at];
        if (!f->v[C_NAME].len) { c->unnamed++; continue; }
        if (number(f->v[FLAGS]) & SDK_FOREIGN_BITFIELD) { c->bits++; continue; }
        fprintf(o, "#undef %.*s\n", (int)f->v[C_NAME].len, f->v[C_NAME].ptr);    /* some have a macro of that name */
        fprintf(o, "FACTS_A(__builtin_offsetof(%.*s, %.*s) == %.*s);\n", (int)type.len, type.ptr, (int)f->v[C_NAME].len, f->v[C_NAME].ptr,
                (int)f->v[OFFSET].len, f->v[OFFSET].ptr);
        c->offsets++;
    }
}

static void assert_value(Check *c, const Row *r, FILE *o) {
    StrView name = r->v[C_NAME], v = r->v[INT_VALUE];
    uint64_t kind = number(r->v[VALUE_KIND]);
    if (kind == 1 && v.len && *v.ptr == '-')
        fprintf(o, "FACTS_A(%.*s < 0 && (long long)(%.*s) == %lldLL - 1);\n", (int)name.len, name.ptr, (int)name.len, name.ptr,
                (long long)(number(v) + 1));
    else if (kind == 1)
        fprintf(o, "FACTS_A(!(%.*s < 0) && (unsigned long long)(%.*s) == %.*sULL);\n", (int)name.len, name.ptr, (int)name.len, name.ptr,
                (int)v.len, v.ptr);
    else if (kind == 2 && !memchr("in", *r->v[FLOAT_VALUE].ptr, 2))
        fprintf(o, "FACTS_A(%.*s == %.*s);\n", (int)name.len, name.ptr, (int)r->v[FLOAT_VALUE].len, r->v[FLOAT_VALUE].ptr);
    else { c->not_checked++; return; }
    c->values++;
}

static void check_symbol(Check *c, const Row *r) {
    uint64_t kind = number(r->v[KIND]);
    if (kind == SDK_FOREIGN_OBJC_CLASS) {
        c->classes++;
        if (sdk_map_get(&c->lib.classes, r->v[C_NAME], NULL)) return;
        c->class_missing++;
    } else {
        if (number(r->v[FLAGS]) & SDK_FOREIGN_INLINE_ONLY) { c->inline_only++; return; }
        c->symbols++;
        if (sdk_map_get(&c->lib.symbols, r->v[C_NAME], NULL)) return;
        c->missing++;
    }
    if (c->absent_count == c->absent_cap)
        c->absent = need(realloc(c->absent, (c->absent_cap = c->absent_cap ? c->absent_cap * 2 : 64) * sizeof(*c->absent)));
    c->absent[c->absent_count++] = (Missing){ r, false };
}

static void index_rows(Check *c, Table *t, const char *module) {
    for (uint32_t i = 0; i < t->count; i++) {
        StrView usr = t->rows[i].v[USR];
        sdk_map_put(&t->by_usr, usr, i);
        if (i && sv_cmp(t->rows[i - 1].v[USR], usr) >= 0) {
            printf("%s: not in order or twice: %.*s\n", module, (int)usr.len, usr.ptr);
            c->failed++;
        }
        if (sdk_map_get(&c->seen, usr, NULL)) c->duplicates++;
        else sdk_map_put(&c->seen, arena_copy_sv(&c->arena, usr), 1);
    }
}

/* The module and all its submodules, which the extractor lists in its report. */
static void write_imports(const char *path, const char *module, FILE *o) {
    SdkTsv t;
    Arena arena;
    StrView v[3];
    if (strncmp(module, "_Swift", 6) == 0) fputs("#pragma clang module import SwiftShims\n", o);
    fprintf(o, "#pragma clang module import %s\n", module);
    if (!sdk_tsv_open(&t, path)) return;
    arena_init(&arena, 4096);
    while (sdk_tsv_row(&t, &arena, v, 3) == 3)
        if (sv_eq_cstr(v[0], "submodule")) fprintf(o, "#pragma clang module import %.*s\n", (int)v[1].len, v[1].ptr);
    arena_free(&arena);
    sdk_tsv_close(&t);
}

static bool compile_check(const Check *c, const char *file, const char *log, const char *assembly) {
    char clang[1024], cache[1024], resources[1024], shims[1024];
    snprintf(clang, sizeof(clang), "%s/clang", c->bin);
    snprintf(cache, sizeof(cache), "-fmodules-cache-path=%s/check", c->cache);
    snprintf(shims, sizeof(shims), "%s/usr/lib/swift/shims", c->sdk);
    snprintf(resources, sizeof(resources), "%s/../lib/swift/clang", c->bin);
    static const char *const features[] = {      /* the vector functions of the compiler need them */
        "+fullfp16", "+bf16", "+v8.5a", "+sha3", "+sha2", "+fp8", "+faminmax", "+fp16fml", "+i8mm", "+fp8fma", "+dotprod",
        "+aes", "+sm4", "+crc", "+ls64", "+fp8dot4", "+fp8dot2", "+rand", "+gcs"
    };
    char *argv[160] = { clang, assembly ? "-S" : "-fsyntax-only", "-x", "objective-c", "-std=gnu11", "-fobjc-arc", "-fblocks", "-target", (char *)(uintptr_t)c->target,
                     "-isysroot", (char *)(uintptr_t)c->sdk, "-resource-dir", resources, "-isystem", shims, "-fexperimental-bounds-safety-attributes", "-fmodules", cache, "-w", "-ferror-limit=0", "-fno-builtin",
                     "-D__swift__=51000", "-D_ISO646_H_", "-D__ISO646_H", "-Xclang", "-fmodule-feature", "-Xclang", "swift",
                     (char *)(uintptr_t)file, assembly ? "-O2" : NULL, "-o", (char *)(uintptr_t)assembly, NULL };
    size_t argc = 0;
    while (argv[argc]) argc++;
    for (size_t i = 0; assembly && strstr(file, "/_Builtin_intrinsics.") && i < sizeof(features) / sizeof(features[0]); i++) {
        argv[argc++] = "-Xclang";
        argv[argc++] = "-target-feature";
        argv[argc++] = "-Xclang";
        argv[argc++] = (char *)(uintptr_t)features[i];
    }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 2, log, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    pid_t pid = 0;
    int status = 1, rc = posix_spawn(&pid, clang, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) return false;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* What the libraries do not have is no fault when the compiler refuses to use it here as well. */
static void explain_missing(Check *c, const char *module, const char *imports, const char *file, const char *log, FILE *missing) {
    FILE *o = fopen(file, "w");
    if (!o || !c->absent_count) { if (o) fclose(o); return; }
    write_imports(imports, module, o);
    fputs("#line 1 \"uses\"\n", o);
    for (uint32_t i = 0; i < c->absent_count; i++) {
        const Row *r = c->absent[i].row;
        StrView usr = r->v[USR], name = r->v[C_NAME];
        const char *at = NULL;
        for (uint32_t k = 0; k < usr.len; k++) if (usr.ptr[k] == '@') at = usr.ptr + k + 1;
        if (number(r->v[KIND]) != SDK_FOREIGN_OBJC_CLASS && at) name = sv_make(at, (uint32_t)(usr.ptr + usr.len - at));
        if (number(r->v[KIND]) == SDK_FOREIGN_OBJC_CLASS) fprintf(o, "Class use%u(void) { return [%.*s class]; }\n", i, (int)name.len, name.ptr);
        else fprintf(o, "const void *use%u(void) { return (const void *)&%.*s; }\n", i, (int)name.len, name.ptr);
    }
    fclose(o);
    compile_check(c, file, log, NULL);
    char *line = NULL;
    size_t cap = 0;
    FILE *in = fopen(log, "r");
    while (in && getline(&line, &cap, in) > 0) {
        if (strncmp(line, "uses:", 5) != 0 || !strstr(line, "unavailable")) continue;
        unsigned long n = strtoul(line + 5, NULL, 10);
        if (n >= 1 && n <= c->absent_count) c->absent[n - 1].unavailable = true;
    }
    if (in) fclose(in);
    free(line);
    for (uint32_t i = 0; i < c->absent_count; i++) {
        const Row *r = c->absent[i].row;
        c->unavailable += c->absent[i].unavailable;
        fprintf(missing, "%s\t%s\t%.*s\t%.*s\n", module, c->absent[i].unavailable ? "unavailable" : "not found",
                (int)r->v[C_NAME].len, r->v[C_NAME].ptr, (int)r->v[USR].len, r->v[USR].ptr);
    }
}

/* ---- Bodies of inline functions ---- */

/* The end of the parameter type that starts at `i`; stops at a comma or the last parenthesis. */
static uint32_t type_end(StrView t, uint32_t i) {
    int depth = 0;
    for (; i < t.len; i++) {
        char ch = t.ptr[i];
        if ((ch == ',' || ch == ')') && depth == 0) return i;
        depth += (ch == '(' || ch == '[' || ch == '<') - (ch == ')' || ch == ']' || ch == '>');
    }
    return i;
}

/* The parenthesis that opens the parameters of "R (A, B)". */
static uint32_t parameters_start(StrView t) {
    int depth = 0;
    for (uint32_t i = t.len; i-- > 0; ) {
        depth += (t.ptr[i] == ')') - (t.ptr[i] == '(');
        if (t.ptr[i] == '(' && depth == 0) return i;
    }
    return 0;
}

/* A vector type stands behind the parameters: "float (int) __attribute__((ext_vector_type(4)))". */
static StrView cut_suffix(StrView *t) {
    static const char word[] = "__attribute__";
    StrView whole = *t;
    while (t->len && t->ptr[t->len - 1] == ')') {
        uint32_t at = parameters_start(*t), n = sizeof(word) - 1;
        if (at < n || memcmp(t->ptr + at - n, word, n) != 0) break;
        t->len = at - n;
        while (t->len && t->ptr[t->len - 1] == ' ') t->len--;
    }
    return sv_make(t->ptr + t->len, whole.len - t->len);
}

/* A body has no macros left, so none of its names may be one here. */
static void undefine_names(StrView body, FILE *o) {
    char quote = 0;
    fputc('\n', o);
    for (uint32_t i = 0; i < body.len; i++) {
        char ch = body.ptr[i];
        if (quote) { if (ch == '\\') i++; else if (ch == quote) quote = 0; continue; }
        if (ch == '"' || ch == '\'') { quote = ch; continue; }
        if (!isalnum((unsigned char)ch) && ch != '_') continue;
        uint32_t end = i;
        while (end < body.len && (isalnum((unsigned char)body.ptr[end]) || body.ptr[end] == '_')) end++;
        StrView name = sv_make(body.ptr + i, end - i);
        if (!isdigit((unsigned char)ch) && !sv_eq_cstr(name, "bool")) fprintf(o, "#undef %.*s\n", (int)name.len, name.ptr);
        i = end - 1;
    }
}

static bool write_copy(const Row *r, uint32_t n, FILE *o) {
    StrView type = r->v[C_TYPE], names = r->v[C_PARAMS], body = r->v[C_BODY], usr = r->v[USR];
    StrView suffix = cut_suffix(&type);
    uint32_t open = parameters_start(type), at = 0, count = 0;
    const char *name = NULL;
    char *params = NULL, *args = NULL;
    size_t params_size = 0, args_size = 0;
    if (sv_starts_with_cstr(usr, "c:@F@")) name = usr.ptr + 5;
    if (!open || !name || is_unnamed(type)) return false;
    if (memmem(type.ptr, type.len, "__bf16", 6) || memmem(body.ptr, body.len, "bfloat16", 8)) return false;    /* the stock compiler crashes */
    int name_len = 0;
    while (name + name_len < usr.ptr + usr.len && (isalnum((unsigned char)name[name_len]) || name[name_len] == '_')) name_len++;
    FILE *p = need(open_memstream(&params, &params_size)), *a = need(open_memstream(&args, &args_size));
    for (uint32_t i = open + 1; names.len && i < type.len; ) {
        uint32_t end = type_end(type, i), stop = at;
        while (stop < names.len && names.ptr[stop] != ',') stop++;
        fprintf(p, "%s__typeof__(%.*s) %.*s", count ? ", " : "", (int)(end - i), type.ptr + i, (int)(stop - at), names.ptr + at);
        fprintf(a, "%s%.*s", count ? ", " : "", (int)(stop - at), names.ptr + at);
        count++;
        at = stop + 1;
        i = end + 1;
        if (end >= type.len || type.ptr[end] == ')') break;
    }
    fclose(p);
    fclose(a);
    bool none = open >= 5 && memcmp(type.ptr, "void ", 5) == 0 && open == 5;
    const char *list = count ? params : "void", *back = none ? "" : "return ";
    char result[4096];
    if (snprintf(result, sizeof(result), "__typeof__(%.*s %.*s)", (int)open, type.ptr, (int)suffix.len, suffix.ptr) >= (int)sizeof(result)) list = NULL;
    if (!list) { free(params); free(args); return false; }
    undefine_names(body, o);
    fprintf(o, "#line %u \"body\"\nstatic inline %s facts_body_%u(%s) %.*s\n", n, result, n, list, (int)body.len, body.ptr);
    fprintf(o, "#line %u \"body\"\n__attribute__((noinline, flatten)) %s facts_copy_%u(%s) { %sfacts_body_%u(%s); }\n",
            n, result, n, list, back, n, args);
    fprintf(o, "#line %u \"body\"\n__attribute__((noinline, flatten)) %s facts_real_%u(%s) { %s%.*s(%s); }\n",
            n, result, n, list, back, name_len, name, args);
    free(params);
    free(args);
    return true;
}

typedef struct Code { char *copy, *real; bool bad; } Code;

/* The length of a label's first part, whose number is different in every function: "LBB12_3" becomes "LBB_3". */
static size_t label(const char *p) {
    static const char *const starts[] = { "LBB", "lCPI", "Ltmp", "Lloh", "LJTI", "l_.str.", "facts_copy_", "facts_real_", "facts_body_" };
    for (size_t i = 0; i < sizeof(starts) / sizeof(starts[0]); i++)
        if (strncmp(p, starts[i], strlen(starts[i])) == 0) return strlen(starts[i]);
    return 0;
}

static void add_line(char **text, const char *line) {
    size_t n = *text ? strlen(*text) : 0, m = strlen(line);
    *text = need(realloc(*text, n + m + 1));
    char *out = *text + n;
    while (*line) {
        size_t k = label(line);
        if (k) {
            if (*line != 'f') { memcpy(out, line, k); out += k; }
            for (line += k; *line >= '0' && *line <= '9'; ) line++;
        } else if (*line == ';') break;
        else *out++ = *line++;
    }
    *out = 0;
}

static void read_assembly(const char *path, Code *codes, uint32_t count) {
    FILE *in = fopen(path, "r");
    char *line = NULL, **into = NULL;
    size_t cap = 0;
    while (in && getline(&line, &cap, in) > 0) {
        bool copy = strncmp(line, "_facts_copy_", 12) == 0, real = strncmp(line, "_facts_real_", 12) == 0;
        if (copy || real) {
            unsigned long n = strtoul(line + 12, NULL, 10);
            into = n < count ? (copy ? &codes[n].copy : &codes[n].real) : NULL;
        } else if (strstr(line, ".cfi_endproc")) into = NULL;
        else if (into && line[0] == '\t' && line[1] == '.') continue;
        else if (into) add_line(into, line);
    }
    if (in) fclose(in);
    free(line);
}

static bool mark_bad_bodies(const char *module, const char *log, Code *codes, uint32_t count) {
    FILE *in = fopen(log, "r");
    char *line = NULL;
    size_t cap = 0;
    bool any = false;
    while (in && getline(&line, &cap, in) > 0) {
        if (!strstr(line, " error: ")) continue;
        const char *at = strstr(line, "body:");
        unsigned long n = at ? strtoul(at + 5, NULL, 10) : count;
        if (n < count && !codes[n].bad) { codes[n].bad = true; any = true; printf("  %s: %s", module, line); }
    }
    if (in) fclose(in);
    free(line);
    return any;
}

static void write_bodies(const Table *t, const char *module, const char *imports, const char *file, const Code *codes) {
    FILE *o = need(fopen(file, "w"));
    write_imports(imports, module, o);
    for (uint32_t i = 0; i < t->count; i++)
        if (t->rows[i].v[C_BODY].len && !codes[i].bad) write_copy(&t->rows[i], i, o);
    fclose(o);
}

static void check_bodies(Check *c, const Table *t, const char *module, const char *imports) {
    char file[1024], log[1024], assembly[1024];
    snprintf(file, sizeof(file), "%s/%s.facts.bodies.m", c->dir, module);
    snprintf(log, sizeof(log), "%s/%s.facts.bodies.log", c->dir, module);
    snprintf(assembly, sizeof(assembly), "%s/%s.facts.bodies.s", c->dir, module);
    uint32_t have = 0;
    for (uint32_t i = 0; i < t->count; i++) {
        bool inlined = number(t->rows[i].v[KIND]) == SDK_FOREIGN_FUNCTION && (number(t->rows[i].v[FLAGS]) & SDK_FOREIGN_INLINE_ONLY);
        have += t->rows[i].v[C_BODY].len != 0;
        c->no_body += inlined && !t->rows[i].v[C_BODY].len;
    }
    c->bodies += have;
    if (!have) return;
    Code *codes = need(calloc(t->count, sizeof(*codes)));
    bool ok = false;
    for (int round = 0; round < 8 && !ok; round++) {     /* without those that have errors */
        write_bodies(t, module, imports, file, codes);
        ok = compile_check(c, file, log, assembly);
        if (!ok && !mark_bad_bodies(module, log, codes, t->count)) break;
    }
    if (ok) read_assembly(assembly, codes, t->count);
    for (uint32_t i = 0; i < t->count; i++) {
        if (!t->rows[i].v[C_BODY].len) continue;
        const Code *k = &codes[i];
        if (!k->copy || !k->real) c->not_compiled++;
        else if (strcmp(k->copy, k->real) == 0) c->same_code++;
        else { c->other_code++; printf("  other instructions: %s %.*s\n", module, (int)t->rows[i].v[USR].len, t->rows[i].v[USR].ptr); }
        free(k->copy);
        free(k->real);
    }
    free(codes);
}

/* Everything that a body names must have a row in some module. Runs when all modules are read. */
static void check_uses(Check *c, const char *module) {
    char path[1024];
    SdkTsv t;
    StrView v[3];
    snprintf(path, sizeof(path), "%s/%s.facts.report.tsv", c->dir, module);
    if (!sdk_tsv_open(&t, path)) return;
    while (sdk_tsv_row(&t, &c->arena, v, 3) == 3) {
        if (!sv_eq_cstr(v[0], "body uses")) continue;
        c->uses++;
        if (sdk_map_get(&c->seen, v[2], NULL)) continue;
        if (sv_starts_with_cstr(v[2], "c:@F@__builtin_") || sv_starts_with_cstr(v[2], "c:@F@__c11_") || sv_starts_with_cstr(v[2], "c:@F@__sync_")) { c->builtin_uses++; continue; }
        c->unknown_uses++;
        printf("  no row: %.*s in %s %.*s\n", (int)v[2].len, v[2].ptr, module, (int)v[1].len, v[1].ptr);
    }
    sdk_tsv_close(&t);
}

static void check_module(Check *c, const char *module, FILE *missing) {
    char path[1024], file[1024], log[1024], rep[1024], uses[1024], uses_log[1024];
    snprintf(path, sizeof(path), "%s/%s.facts.tsv", c->dir, module);
    snprintf(rep, sizeof(rep), "%s/%s.facts.report.tsv", c->dir, module);
    snprintf(file, sizeof(file), "%s/%s.facts.check.m", c->dir, module);
    snprintf(log, sizeof(log), "%s/%s.facts.check.log", c->dir, module);
    snprintf(uses, sizeof(uses), "%s/%s.facts.uses.m", c->dir, module);
    snprintf(uses_log, sizeof(uses_log), "%s/%s.facts.uses.log", c->dir, module);
    Table t;
    c->modules++;
    c->absent_count = 0;
    FILE *o = fopen(file, "w");
    if (!table_open(&t, path) || !o) { c->failed++; if (o) fclose(o); return; }
    index_rows(c, &t, module);
    write_imports(rep, module, o);
    /* Inside an unavailable function the names of unavailable declarations may be used. */
    fputs("#define FACTS_A(x) _Static_assert(x, #x)\n__attribute__((unavailable)) static inline void check(void) {\n", o);
    for (uint32_t i = 0; i < t.count; i++) {
        const Row *r = &t.rows[i];
        uint64_t kind = number(r->v[KIND]);
        c->rows++;
        if (kind && kind <= SDK_FOREIGN_CF_CLASS) c->by_kind[kind]++;
        else { printf("%s: row of unknown kind\n", module); c->failed++; }
        if (kind == SDK_FOREIGN_STRUCT || kind == SDK_FOREIGN_UNION) assert_record(c, &t, r, o);
        else if (kind == SDK_FOREIGN_CONSTANT || kind == SDK_FOREIGN_ENUM_CASE) assert_value(c, r, o);
        else if (kind == SDK_FOREIGN_FUNCTION || kind == SDK_FOREIGN_GLOBAL || kind == SDK_FOREIGN_OBJC_CLASS) check_symbol(c, r);
    }
    fputs("}\n", o);
    if (fclose(o) != 0 || !compile_check(c, file, log, NULL)) { printf("%s: the check does not compile, see %s\n", module, log); c->failed++; }
    explain_missing(c, module, rep, uses, uses_log, missing);
    check_bodies(c, &t, module, rep);
    table_close(&t);
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static char **all_modules(const char *dir, int *count) {
    static const char tail[] = ".facts.tsv";
    char **names = NULL;
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d)); ) {
        size_t n = strlen(e->d_name), m = sizeof(tail) - 1;
        if (n <= m || strcmp(e->d_name + n - m, tail) != 0) continue;
        names = need(realloc(names, (size_t)(*count + 1) * sizeof(*names)));
        names[(*count)++] = need(strndup(e->d_name, n - m));
    }
    if (d) closedir(d);
    if (names) qsort(names, (size_t)*count, sizeof(*names), by_name);
    return names;
}

static int check_work(int argc, char **argv) {
    Check c = { .dir = argv[2], .sdk = argv[3], .target = argv[4], .bin = argv[5], .cache = argv[6] };
    char path[1024];
    int count = argc - 7;
    char **found = count ? NULL : all_modules(c.dir, &count), **names = found ? found : argv + 7;
    snprintf(path, sizeof(path), "%s/facts.missing.tsv", c.dir);
    FILE *missing = fopen(path, "w");
    if (!missing || !count) { fprintf(stderr, "nothing to check in %s\n", c.dir); return 2; }
    arena_init(&c.arena, 1u << 20);
    arena_init(&c.lib.arena, 1u << 20);
    read_libraries(&c.lib, c.sdk);
    for (int i = 0; i < count; i++) check_module(&c, names[i], missing);
    fclose(missing);
    for (int i = 0; i < count; i++) check_uses(&c, names[i]);
    printf("modules %u, rows %u, keys in more than one module %u\n", c.modules, c.rows, c.duplicates);
    for (uint32_t k = 1; k <= SDK_FOREIGN_CF_CLASS; k++) printf("kind %u: %u\n", k, c.by_kind[k]);
    printf("assertions: %u sizes, %u offsets, %u values; not asserted: %u bit fields, %u unnamed, %u strings or no value\n",
           c.sizes, c.offsets, c.values, c.bits, c.unnamed, c.not_checked);
    printf("%u library files: symbols %u, not found %u; inline only %u; classes %u, not found %u; "
           "of those not found %u are unavailable here (facts.missing.tsv)\n",
           c.lib.files, c.symbols, c.missing, c.inline_only, c.classes, c.class_missing, c.unavailable);
    printf("inline functions: %u with body, %u without; same instructions %u, other %u, not compared %u\n",
           c.bodies, c.no_body, c.same_code, c.other_code, c.not_compiled);
    printf("bodies name %u things: %u are the compiler's own, %u have no row\n", c.uses, c.builtin_uses, c.unknown_uses);
    printf("test_sdk_facts --work: %u failed\n", c.failed);
    for (int i = 0; found && i < count; i++) free(found[i]);
    free(found);
    sdk_map_free(&c.lib.symbols);
    sdk_map_free(&c.lib.classes);
    sdk_map_free(&c.seen);
    free(c.absent);
    arena_free(&c.lib.arena);
    arena_free(&c.arena);
    return c.failed ? 1 : 0;
}

/* ---- The small framework ---- */

static const char header[] =
    "#include <T/Text.inc>\n"
    "typedef signed char Small; typedef unsigned long Count; typedef _Bool BOOL;\n"
    "#define T_ENUM(t, n) enum __attribute__((enum_extensibility(open))) n : t n; enum n : t\n"
    "#define T_CLOSED(t, n) enum __attribute__((enum_extensibility(closed))) n : t n; enum n : t\n"
    "#define T_OPTIONS(t, n) enum __attribute__((flag_enum, enum_extensibility(open))) n : t n; enum n : t\n"
    "@class NSError, TOther;\n"
    "typedef T_ENUM(long, TMode) { TModeA = -2, TModeB };\n"
    "typedef T_CLOSED(unsigned char, TShut) { TShutA = 255 };\n"
    "typedef T_OPTIONS(Count, TSet) { TSetA = 1, TSetAll = ~0ul };\n"
    "enum { TLoose = 7 };\n"
    "extern int TDomain;\n"
    "enum __attribute__((ns_error_domain(TDomain))) TFailure : int { TFailureA = 3 };\n"
    "#define T_MOST __INT_MAX__\n#define T_SIX (__SIZEOF_INT__ + 2)\n"
    "typedef struct { char a; union { int i; double d; }; unsigned lo : 3, hi : 5; struct { char p, q; }; } TMixed;\n"
    "struct TOpaque;\n"
    "typedef struct __attribute__((objc_bridge(id))) TThing *TThingRef;\n"
    "typedef const struct __attribute__((objc_bridge(TOther))) TText *TTextRef;\n"
    "typedef struct __attribute__((objc_bridge_mutable(TColor))) TText *TMutableTextRef;\n"
    "typedef struct __attribute__((objc_bridge(TOther))) TPlain *TPlainRef;\n"
    "typedef int TKey __attribute__((swift_newtype(struct)));\n"
    "#define T_AUDIT _Pragma(\"clang arc_cf_code_audited begin\")\n"
    "#define T_AUDIT_END _Pragma(\"clang arc_cf_code_audited end\")\n"
    "TThingRef TThingCreateLoose(void);\n"
    "T_AUDIT\n"
    "TThingRef TThingCreate(int);\n"
    "TThingRef TThingRecreated(void);\n"
    "T_AUDIT_END\n"
    "int TGetSize(int t) __attribute__((swift_name(\"getter:TKey.size(self:)\")));\n"
    "void TSetSize(int t, int v) __attribute__((swift_name(\"setter:TKey.size(self:_:)\")));\n"
    "int TScale(int by, int t) __attribute__((swift_name(\"TKey.scaled(by:self:)\")));\n"
    "int TNewKey(int self_size) __attribute__((swift_name(\"TKey.init(selfSize:)\")));\n"
    "int TPrint(const char *, ...);\n"
    "int TOpen(void) __asm(\"_TOpen$NEW\");\n"
    "void TNoEscFn(void (__attribute__((noescape)) ^ _Nullable block)(void), void (^ _Nullable esc)(void));\n"
    "#define T_ADD(a, b) ((a) + (b)) /* gone */\n"
    "static inline int TInline(int x, Small y) {\n  // gone\n  Count n = T_ADD(x, 2);\n  _Static_assert(sizeof(x) == 4, \"int\");\n  return   T_ADD(n, y) ? 'a' : TOpen();\n}\n"
    "static inline void TBlock(int x, void (^run)(int)) {\n  void (^b)(void) = ^{ run(x); /* gone */ };\n  if (@available(iOS 99.0, *)) b();\n}\n"
    "static inline void TNoText(int x, void (^run)(int)) { void (^b)(void) = ^{ run(T_ADD(x, 1)); }; b(); }\n"
    "static inline id TBridge(void *p) { return (__bridge id)p; }\n"
    "extern int TWeak __attribute__((weak_import));\n"
    "static const int TStatic = -4;\n"
    "#define T_NUMBER 42\n#define T_ALIAS T_NUMBER\n#define T_REAL (-1.5)\n#define T_TEXT \"a\\tb\"\n"
    "#define T_SHIFT (1u << 31)\n#define T_CAST ((Small)-3)\n#define T_CALL(x) x\n#define T_WORD const\n"
    "#define T_GONE 1\n#undef T_GONE\n#define T_TWICE 1\n#undef T_TWICE\n#define T_TWICE 2\n"
    "__attribute__((objc_root_class)) @interface TOther\n@end\n"
    "__attribute__((objc_runtime_name(\"_TReal\"))) @interface TColor : TOther\n"
    "@property (nonatomic, getter=isOn) BOOL on;\n"
    "@property (nonatomic, readonly, class) Count total;\n"
    "- (instancetype)initWithRed:(double)red __attribute__((objc_designated_initializer));\n"
    "+ (instancetype)colorWithRed:(double)red;\n"
    "+ (instancetype)shared;\n"
    "+ (instancetype)colorWithBlue:(double)blue;\n"
    "- (instancetype)initWithBlue:(double)blue __attribute__((unavailable));\n"
    "- (instancetype)initWithGreen:(double)green __attribute__((unavailable));\n"
    "- (id)copyThing;\n"
    "- (BOOL)load:(int)x error:(NSError **)error;\n"
    "- (void)run:(int)x completionHandler:(void (^)(int))handler;\n"
    "- (void)ask:(int)x decide:(void (^)(int))decide late:(int)late __attribute__((swift_async(not_swift_private, 2)));\n"
    "- (void)never:(int)x completionHandler:(void (^)(int))handler __attribute__((swift_async(none)));\n"
    "- (void)batch:(void (__attribute__((noescape)) ^ _Nullable)(void))updates done:(void (^ _Nullable)(BOOL))done;\n"
    "- (void)outerEsc:(void (^ _Nullable)(void (__attribute__((noescape)) ^inner)(void)))outer;\n"
    "- (void)log:(id)x, ...;\n"
    "@end\n"
    "@protocol TSource\n- (void)must;\n@optional\n- (void)may;\n@property (readonly) int mayValue;\n@end\n"
    "@interface TColor (More)\n- (instancetype)initWithGray:(double)gray __attribute__((unavailable));\n- (void)extra;\n@end\n@compatibility_alias TOldName TOther;\n";

typedef struct Expect { const char *usr; int column; const char *value; } Expect;


static const Expect expected[] = {
    { "c:@SA@TMixed", SIZE, "24" }, { "c:@SA@TMixed", ALIGN, "8" }, { "c:@SA@TMixed", KIND, "8" },
    { "c:@SA@TMixed@FI@a", OFFSET, "0" }, { "c:@SA@TMixed@FI@#1", OFFSET, "8" }, { "c:@SA@TMixed@FI@#1", SIZE, "8" },
    { "c:@SA@TMixed@FI@lo", OFFSET, "128" }, { "c:@SA@TMixed@FI@hi", OFFSET, "131" }, { "c:@SA@TMixed@FI@hi", BITS, "5" },
    { "c:@SA@TMixed@d", OFFSET, "8" }, { "c:@SA@TMixed@d", C_TYPE, "double" }, { "c:@SA@TMixed@q", OFFSET, "18" },
    { "c:@macro@T_MOST", INT_VALUE, "2147483647" }, { "c:@macro@T_SIX", INT_VALUE, "6" },
    { "c:@TOldName", C_TYPE, "TOther" }, { "c:@TOldName", KIND, "16" },
    { "c:@SA@TMixed", STRUCT_FIELDS, "c:@SA@TMixed@FI@a,c:@SA@TMixed@FI@#1,c:@SA@TMixed@FI@lo,c:@SA@TMixed@FI@hi,c:@SA@TMixed@FI@#4" },
    { "c:@E@TMode", KIND, "11" }, { "c:@E@TMode", C_TYPE, "long" }, { "c:@E@TMode@TModeB", INT_VALUE, "-1" },
    { "c:@E@TMode@TModeA", KIND, "14" }, { "c:@E@TShut", FLAGS, "512" }, { "c:@E@TShut@TShutA", INT_VALUE, "255" },
    { "c:@E@TSet", KIND, "12" }, { "c:@E@TSet@TSetAll", INT_VALUE, "18446744073709551615" }, { "c:@E@TSet@TSetA", KIND, "7" },
    { "c:@Ea@TLoose@TLoose", KIND, "7" }, { "c:@E@TFailure", KIND, "13" }, { "c:@E@TFailure", STR_VALUE, "TDomain" }, { "c:@E@TFailure@TFailureA", KIND, "14" },
    { "c:@T@TThingRef", KIND, "17" }, { "c:@T@TThingRef", SELECTOR, "" }, { "c:@T@TTextRef", SELECTOR, "TOther" },
    { "c:@T@TMutableTextRef", KIND, "17" }, { "c:@T@TMutableTextRef", SELECTOR, "TColor" },
    { "c:@T@TPlainRef", KIND, "17" }, { "c:@T@TPlainRef", SELECTOR, "" }, { "c:@T@TKey", KIND, "15" }, { "c:@T@TKey", C_TYPE, "int" }, { "c:@T@Count", KIND, "16" },
    { "c:@F@TThingCreateLoose", FLAGS, "0" }, { "c:@F@TThingCreate", FLAGS, "1" }, { "c:@F@TThingRecreated", FLAGS, "0" },
    { "c:@F@TGetSize", SETTER, "TSetSize" }, { "c:@F@TSetSize", SETTER, "" },
    { "c:@F@TGetSize", FLAGS, "65536" }, { "c:@F@TGetSize", OFFSET, "0" }, { "c:@F@TScale", FLAGS, "65536" },
    { "c:@F@TScale", OFFSET, "1" }, { "c:@F@TNewKey", FLAGS, "65536" }, { "c:@F@TNewKey", OFFSET, "4294967295" },
    { "c:@F@TPrint", FLAGS, "16" }, { "c:@F@TOpen", C_NAME, "TOpen$NEW" }, { "c:@F@TInline", FLAGS, "8" },
    { "c:@F@TInline", C_BODY, "{ Count n = ((x) + (2)); _Static_assert(sizeof (x) == 4, \"int\"); return ((n) + (y)) ? 'a' : TOpen(); }" },
    { "c:@F@TBlock", C_BODY, "{ void (^b)(void) = ^{ run(x); }; if (@available(iOS 99.0, *)) b(); }" },
    { "c:@F@TNoText", C_BODY, "" }, { "c:@F@TNoText", C_PARAMS, "x,run" },
    { "c:@F@TBridge", C_BODY, "{ return (__bridge id)p; }" },
    { "c:@F@TInline", C_PARAMS, "x,y" }, { "c:@F@TPrint", C_BODY, "" },
    { "c:@TWeak", FLAGS, "2048" }, { "c:@TStatic", INT_VALUE, "-4" }, { "c:@TStatic", FLAGS, "8" },
    { "c:@macro@T_NUMBER", INT_VALUE, "42" }, { "c:@macro@T_ALIAS", INT_VALUE, "42" }, { "c:@macro@T_REAL", FLOAT_VALUE, "-1.5" },
    { "c:@macro@T_TEXT", STR_VALUE, "a\tb" }, { "c:@macro@T_TEXT", VALUE_KIND, "3" }, { "c:@macro@T_SHIFT", INT_VALUE, "2147483648" },
    { "c:@macro@T_CAST", INT_VALUE, "-3" }, { "c:@macro@T_TWICE", INT_VALUE, "2" },
    { "c:@macro@T_CALL", USR, NULL }, { "c:@macro@T_WORD", USR, NULL }, { "c:@macro@T_GONE", USR, NULL },
    { "c:objc(cs)TColor", C_NAME, "_TReal" }, { "c:objc(cs)TColor", KIND, "1" }, { "c:objc(pl)TSource", KIND, "2" },
    { "c:objc(cs)TColor(py)on", SELECTOR, "isOn" }, { "c:objc(cs)TColor(py)on", SETTER, "setOn:" },
    { "c:objc(cs)TColor(py)on", ENCODING, "B16@0:8" }, { "c:objc(cs)TColor(py)on", SETTER_ENCODING, "v20@0:8B16" },
    { "c:objc(cs)TColor(im)isOn", USR, NULL }, { "c:objc(cs)TColor(cpy)total", SETTER, "" },
    { "c:objc(cs)TColor(cpy)total", ENCODING, "Q16@0:8" },
    { "c:objc(cs)TColor(im)initWithRed:", FLAGS, "8323" }, { "c:objc(cs)TColor(im)initWithRed:", ENCODING, "@24@0:8d16" },
    { "c:objc(cs)TColor(im)initWithBlue:", FLAGS, "3" }, { "c:objc(cs)TColor(im)initWithGreen:", FLAGS, "8195" },
    { "c:objc(cs)TColor(im)initWithGray:", FLAGS, "3" },
    { "c:objc(cs)TColor(cm)colorWithRed:", FLAGS, "256" }, { "c:objc(cs)TColor(cm)shared", FLAGS, "0" },
    { "c:objc(cs)TColor(im)copyThing", FLAGS, "1" }, { "c:objc(cs)TColor(im)load:error:", FLAGS, "32" },
    { "c:objc(cs)TColor(im)load:error:", ERROR_PARAM, "1" }, { "c:objc(cs)TColor(im)run:completionHandler:", HANDLER_PARAM, "1" },
    { "c:objc(cs)TColor(im)ask:decide:late:", HANDLER_PARAM, "1" }, { "c:objc(cs)TColor(im)never:completionHandler:", HANDLER_PARAM, "" },
    { "c:objc(cs)TColor(im)batch:done:", NOESCAPE_PARAMS, "0" },
    { "c:objc(cs)TColor(im)outerEsc:", NOESCAPE_PARAMS, "" },
    { "c:@F@TNoEscFn", NOESCAPE_PARAMS, "0" },
    { "c:objc(cs)TColor(im)log:", FLAGS, "16" }, { "c:objc(cs)TColor(im)extra", KIND, "3" },
    { "c:objc(pl)TSource(im)must", FLAGS, "0" }, { "c:objc(pl)TSource(im)may", FLAGS, "4" }, { "c:objc(pl)TSource(py)mayValue", FLAGS, "4" },
    { "c:@T@TFromText", C_TYPE, "short" }, { "c:@S@TOpaque", SIZE, "" },
};

static bool write_text(const char *dir, const char *name, const char *text) {
    char path[1200];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    if (!f) return false;
    fputs(text, f);
    return fclose(f) == 0;
}

static bool make_framework(const char *root, char *path, size_t cap) {
    static const char *const parts[] = { "/System", "/Library", "/Frameworks", "/T.framework", "/Headers" };
    snprintf(path, cap, "%s", root);
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
        size_t n = strlen(path);
        snprintf(path + n, cap - n, "%s", parts[i]);
        if (mkdir(path, 0755) != 0) return false;
    }
    if (!write_text(path, "T.h", header) || !write_text(path, "Text.inc", "typedef short TFromText;\n")) return false;
    char *cut = strrchr(path, '/');
    snprintf(cut, cap - (size_t)(cut - path), "/Modules");
    return mkdir(path, 0755) == 0 && write_text(path, "module.modulemap",
        "framework module T { header \"T.h\" textual header \"Text.inc\" export * }\n");
}

static uint32_t check_rows(const char *path) {
    uint32_t bad = 0;
    Table t;
    if (!table_open(&t, path)) return 1;
    for (uint32_t i = 0; i < t.count; i++) sdk_map_put(&t.by_usr, t.rows[i].v[USR], i);
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        const Expect *e = &expected[i];
        uint32_t at = 0;
        bool found = sdk_map_get(&t.by_usr, sv_from_cstr(e->usr), &at);
        if (!e->value ? !found : found && sv_eq_cstr(t.rows[at].v[e->column], e->value)) continue;
        StrView got = found ? t.rows[at].v[e->column] : sv_from_cstr("no row");
        printf("FAIL %s: %.*s is '%.*s', expected '%s'\n", e->usr, (int)t.head[e->column].len, t.head[e->column].ptr,
               (int)got.len, got.ptr, e->value ? e->value : "no row");
        bad++;
    }
    table_close(&t);
    return bad;
}

static void remove_tree(const char *dir) {
    char *argv[] = { "/bin/rm", "-rf", (char *)(uintptr_t)dir, NULL };
    pid_t pid = 0;
    int status = 0;
    if (posix_spawn(&pid, argv[0], NULL, NULL, argv, environ) == 0) waitpid(pid, &status, 0);
}

static int check_small(void) {
    char root[512], path[1200], bin[1024], err[1024] = "";
    const char *tmp = getenv("TMPDIR"), *developer = getenv("DEVELOPER_DIR");
    snprintf(root, sizeof(root), "%s/sdk_facts.XXXXXX", tmp && *tmp ? tmp : "/tmp");
    snprintf(bin, sizeof(bin), "%s/Toolchains/XcodeDefault.xctoolchain/usr/bin",
             developer && *developer ? developer : "/Applications/Xcode.app/Contents/Developer");
    snprintf(path, sizeof(path), "%s/../lib/libclang.dylib", bin);
    if (access(path, R_OK) != 0) { printf("test_sdk_facts: SKIPPED, no %s\n", path); return 0; }
    if (!mkdtemp(root) || !make_framework(root, path, sizeof(path))) { perror(root); return 1; }
    uint32_t total = (uint32_t)(sizeof(expected) / sizeof(expected[0])) + 1, bad = 0;
    SdkExtract x = { root, "arm64-apple-ios27.3-simulator", bin, root, root };
    if (!sdk_extract_facts(&x, "T", err, sizeof(err))) { printf("FAIL %s\n", err); bad = total; }
    snprintf(path, sizeof(path), "%s/T.facts.tsv", root);
    if (!bad) bad = check_rows(path);
    if (sdk_extract_facts(&x, "Absent", err, sizeof(err))) { printf("FAIL a module that does not exist\n"); bad++; }
    remove_tree(root);
    printf("test_sdk_facts: %u passed, %u failed\n", total - bad, bad);
    return bad ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc == 1) return check_small();
    if (argc == 4 && strcmp(argv[1], "--compare") == 0) return compare(argv[2], argv[3]);
    if (argc >= 7 && strcmp(argv[1], "--work") == 0) return check_work(argc, argv);
    fprintf(stderr, "usage: %s [--compare <a> <b> | --work <dir> <sdk> <target> <toolchain bin> <cache> [module ...]]\n", argv[0]);
    return 2;
}
