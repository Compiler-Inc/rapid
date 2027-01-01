/*
 * test_whole.c: the functions that a file defines. Each probe goes from its typed tree to IR, through the initialization pass,
 * with the verifier before and after it. Its list of functions is compared with that of the stock compiler
 * (probes/<name>.functions, made by stock.sh from <name>.swift). For the probe `stubs` the inits that stop the program are
 * compared as well (stubs.stops).
 *
 * What cannot be right yet stands in probes/waiting, each line with the exact message; a message that is not there fails. A
 * probe that meets a function which nobody has written yet ("... is not written yet") is named and not judged.
 *
 *     test_whole                       all probes
 *     test_whole <file.tt> [raw]       prints the IR of one; raw: before the pass
 *     test_whole <file.swift> <form> [library]   from source: "tt", "ir-raw", "ir"
 *
 * The opening of a module is included here to give it the small library, no C headers and no promises to other files.
 */
#define pipe_open own_pipe_open
#define pipe_close own_pipe_close
#define pipe_emit_file own_pipe_emit_file
#define pipe_prepare_partitions own_pipe_prepare_partitions
#define pipe_run_begin own_pipe_run_begin
#define pipe_run_source own_pipe_run_source
#define pipe_run_tree own_pipe_run_tree
#define pipe_run_ir own_pipe_run_ir
#define pipe_run_write own_pipe_run_write
#define pipe_run_end own_pipe_run_end
#define pipe_reasons own_pipe_reasons
#define pipe_record own_pipe_record
#define dcl_open_images add_small_library
#define dcl_add_headers no_headers
#define gate_index no_index

#include "dcl.h"
#include "ir.h"
#include "lw.h"
static bool add_small_library_of(OneCx *cx);
#include "../../../one/pipe.c"

#include "check.h"

static const char *library = "tests/one/prelude.swift";

static char *read_text(const char *path, size_t *size) {
    char *text = (char *)read_file(path, size);
    char *closed = realloc(text, *size + 1);
    if (!closed) exit(2);
    closed[*size] = 0;
    return closed;
}

bool add_small_library(OneCx *cx) { return add_small_library_of(cx); }
bool no_headers(OneCx *cx) { (void)cx; return true; }
const GateIndex *no_index(OneCx *cx) { static const char none; (void)cx; return (const GateIndex *)(const void *)&none; }

static bool add_small_library_of(OneCx *cx) {
    static char *text;
    static size_t size;
    const char *why = NULL;
    if (!text) text = read_text(library, &size);
    if (dcl_add_prelude(cx, text, size, &why)) return true;
    fprintf(stderr, "prelude: %s\n", why ? why : "cannot be read");
    return false;
}

/* The caller frees `text`, which holds the result, and closes the module. */
static OneModule *run(const char *path, const char *form, char **source, Arena *arena, OneText *out, bool *ok) {
    static const char *const all[] = {"all"};
    const char *why = NULL;
    size_t size = 0;
    *source = read_text(path, &size);
    static OneOptions o;
    o = (OneOptions){.module_name = "M", .target = "arm64-apple-ios26.0-simulator", .platform = 7, .min_os = 26u << 16,
                     .sdk_version = 26u << 16, .language_mode = strstr(path, "globals") || strstr(path, "script5") ? 5 : 6, .open_caps = all, .open_cap_count = 1, .verify_each = true,
                     .parse_as_library = !strstr(path, "script")};
    const OneInput in = {path, *source, size};
    OneModule *m = own_pipe_open(&o, &in, 1, &why);
    *out = (OneText){.arena = arena};
    *ok = m && pipe_dump(m, 0, form, out);
    return m;
}

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* ---- What is known to be missing ---- */

typedef struct Said { char *line; bool met; } Said;
static struct { Said *items; size_t count; char *text; } waiting;

static void read_waiting(void) {
    size_t size = 0;
    waiting.text = read_text("tests/one/P22/probes/waiting", &size);
    waiting.items = calloc(size + 1, sizeof *waiting.items);
    if (!waiting.items) exit(2);
    for (char *line = strtok(waiting.text, "\n"); line; line = strtok(NULL, "\n")) {
        if (*line != '#') waiting.items[waiting.count++].line = line;
    }
}

static bool silent;                      /* the probe is not judged */

/* Shows a difference. 1: a new one. */
static size_t differs(OneCx *cx, const char *name, const char *what, const char *which) {
    const char *line = one_printf(cx->arena, "%s: %s: %s", name, what, which);
    for (size_t i = 0; i < waiting.count; i++) {
        if (strcmp(waiting.items[i].line, line)) continue;
        waiting.items[i].met = true;
        return 0;
    }
    if (!silent) fprintf(stderr, "%s\n", line);
    return 1;
}

typedef ONE_VEC(char *) Lines;

/* Sorts `got`; `wanted` has one line for each, sorted. */
static size_t compare_lists(OneCx *cx, const char *name, Lines *got, char *wanted) {
    if (got->count) qsort(got->items, got->count, sizeof *got->items, by_text);
    size_t i = 0, wrong = 0;
    for (char *line = strtok(wanted, "\n"); line || i < got->count;) {
        const int order = !line ? -1 : i == got->count ? 1 : strcmp(got->items[i], line);
        if (order < 0) wrong += differs(cx, name, "too many", got->items[i]);
        if (order > 0) wrong += differs(cx, name, "missing", line);
        if (order <= 0) i++;
        if (order >= 0) line = strtok(NULL, "\n");
    }
    return wrong;
}

/* The inits that stop the program: the symbol and what _unimplementedInitializer is given, which is the names of the class
 * and of the init, the file, line and column. "hop": it goes to an executor. "more": it touches self or its properties,
 * which stock does not. stock.sh writes the same from raw SIL. */
static size_t compare_stops(OneCx *cx, const char *name, const char *ir, char *wanted) {
    static const struct { const char *in, *out; } others[] = {
        {"hop_to_executor", " hop"}, {"mark_uninit", " more"}, {"vpfi", " more"}, {"ref_element_addr", " more"}};
    char *text = one_printf(cx->arena, "%s", ir);
    const char *line = "";
    Lines got = {0};
    for (char *at = strtok(text, "\n"); at; at = strtok(NULL, "\n")) {
        const char *found = strstr(at, "[ossa] @");
        if (!strncmp(at, "sil ", 4)) {
            if (found) found += strlen("[ossa] @");
            line = found ? one_printf(cx->arena, "%.*s", (int)strcspn(found, " :"), found) : "";
        } else if ((found = strstr(at, "string_literal utf8 "))) {
            found += strlen("string_literal utf8 ");
            line = one_printf(cx->arena, "%s %.*s\"", line, (int)(1 + strcspn(found + 1, "\"")), found);
        } else if ((found = strstr(at, "$Builtin.IntLiteral, "))) {
            line = one_printf(cx->arena, "%s %d", line, atoi(found + strlen("$Builtin.IntLiteral, ")));
        } else if (strstr(at, " = function_ref ") && strstr(at, "25_unimplementedInitializer")) {
            *ONE_PUSH(cx->arena, &got) = one_printf(cx->arena, "%s", line);
        }
        for (size_t i = 0; i < sizeof others / sizeof *others; i++) {
            if (strncmp(at, "sil ", 4) && strstr(at, others[i].in)) line = one_printf(cx->arena, "%s%s", line, others[i].out);
        }
    }
    return compare_lists(cx, name, &got, wanted);
}

/* Every definition: a line `sil ... [ossa] @symbol : ... {`. */
static size_t compare(OneCx *cx, const char *name, char *ir, char *wanted) {
    Lines got = {0};
    for (char *line = strtok(ir, "\n"); line; line = strtok(NULL, "\n")) {
        char *at = strstr(line, "[ossa] @");
        const size_t length = strlen(line);
        if (strncmp(line, "sil ", 4) || !at || line[length - 1] != '{') continue;
        at += strlen("[ossa] @");
        at[strcspn(at, " :")] = 0;
        if (*at && !strstr(at, "15unownedExecutor")) *ONE_PUSH(cx->arena, &got) = at;
    }
    return compare_lists(cx, name, &got, wanted);
}

static void show_refusals(const OneCx *cx, const char *path) {
    for (uint32_t i = 0; i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        fprintf(stderr, "%s: %s, %s, %s at %u:%u: %s\n", path, one_stage_name(r->stage), one_why_name(r->why), one_cap_name(r->cap),
                r->loc.line, r->loc.col, r->text ? r->text : "");
    }
}

/* False after messages. What could be lowered is printed all the same. */
static bool lower(const char *path, bool raw, OneCx *cx, OneText *out) {
    size_t size = 0;
    char *source = read_text(path, &size);
    const char *why = NULL;
    OneOptions *o = (OneOptions *)(uintptr_t)cx->options;
    o->parse_as_library = !strstr(path, "script");
    o->language_mode = strstr(path, "globals") || strstr(path, "script5") ? 5 : 6;     /* as in stock.sh: that probe has variables that anybody can set */
    /* names of private declarations contain that of the file */
    cx->module->files[0].path = one_printf(cx->module->arena, "%.*s.swift", (int)(strstr(path, ".tt") - path), path);
    if (!add_small_library_of(cx)) exit(2);
    TtFile *file = tt_parse(cx, source, &why);
    if (!file) fprintf(stderr, "%s: %s\n", path, why ? why : "cannot be read");
    bool ok = file && tt_verify_file(cx, file);
    if (file) {
        IrModule *m = ir_module_new(cx);
        ok = lw_file(m, file) && ok;
        for (uint32_t i = 0; i < m->funcs.count; i++) {
            IrFunc *f = m->funcs.items[i];
            if (!f->blocks.count || f->refused) continue;
            const uint32_t before = cx->refusals.count;
            const bool fine = ir_verify_func(m, f) && (raw || (ir_init_pass(m, f) && ir_verify_func(m, f)));
            if (!fine || before != cx->refusals.count) fprintf(stderr, "%s: wrong: %s\n", path, f->symbol);
            ok = ok && fine;
        }
        ir_print(out, m);
    }
    free(source);
    return ok && !cx->refusals.count;
}

/* What stops the judging: a function that is not written yet, or NULL. */
static const char *unwritten(const OneCx *cx) {
    for (uint32_t i = 0; i < cx->refusals.count; i++) {
        const char *text = cx->refusals.items[i].text;
        if (text && strstr(text, "is not written yet")) return text;
    }
    return NULL;
}

static void check_probe(const char *name) {
    size_t size = 0, wrong = 0;
    OneCx *cx = one_test_cx("M");
    OneText text = {.arena = cx->arena};
    const bool fine = lower(one_printf(cx->arena, "tests/one/P22/probes/%s.tt", name), false, cx, &text);
    const char *missing = unwritten(cx);
    silent = missing != NULL;
    for (uint32_t i = 0; i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        wrong += differs(cx, name, "refused", r->text ? r->text : "");
    }
    if (!fine && !cx->refusals.count) wrong++;               /* `lower` has said why */
    if (!strcmp(name, "stubs")) {
        char *stops = read_text("tests/one/P22/probes/stubs.stops", &size);
        CHECK(size != 0);
        wrong += compare_stops(cx, name, text.items ? text.items : "", stops);
        free(stops);
    }
    char *wanted = read_text(one_printf(cx->arena, "tests/one/P22/probes/%s.functions", name), &size);
    CHECK(size != 0);
    wrong += compare(cx, name, text.items ? text.items : one_printf(cx->arena, "%s", ""), wanted);
    if (missing) printf("%s: NOT JUDGED, %zu new differences: %s\n", name, wrong, missing);
    else CHECK(wrong == 0);
    free(wanted);
    one_test_cx_free(cx);
}

static bool show_source(const char *path, const char *form) {
    char *source;
    Arena arena;
    OneText text;
    bool ok;
    arena_init(&arena, 0);
    OneModule *m = run(path, form, &source, &arena, &text, &ok);
    if (text.items) fputs(text.items, stdout);
    own_pipe_close(m);
    arena_free(&arena);
    free(source);
    return ok;
}

int main(int argc, char **argv) {
    if (argc >= 2 && strstr(argv[1], ".tt")) {
        OneCx *cx = one_test_cx("M");
        OneText text = {.arena = cx->arena};
        const bool ok = lower(argv[1], argc > 2, cx, &text);
        show_refusals(cx, argv[1]);
        if (text.items) fputs(text.items, stdout);
        one_test_cx_free(cx);
        return ok ? 0 : 1;
    }
    if (argc == 4) library = argv[3];
    if (argc >= 3) return show_source(argv[1], argv[2]) ? 0 : 1;
    static const char *const probes[] = {"structs", "classes", "stubs", "actors", "globals", "script", "entry", "isolated", "async",
                                         "inits", "written_globals", "ended_script"};
    read_waiting();
    for (size_t i = 0; i < sizeof probes / sizeof *probes; i++) check_probe(probes[i]);
    for (size_t i = 0; i < waiting.count; i++) {
        if (!waiting.items[i].met) printf("not met: %s\n", waiting.items[i].line);
    }
    free(waiting.items);
    free(waiting.text);
    return check_done("whole functions");
}
