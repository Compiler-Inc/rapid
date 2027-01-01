/*
 * test_flow.c: wrong and right programs, from source to canonical IR, against what the stock compiler says about them.
 *
 * programs.txt holds small programs, each behind a line `//// name`. Lines `//! 4:5 text` in front of the source are the
 * errors of the stock compiler (6.4.4, -emit-sil, mode 6); without one the program is right. Every error has to be found
 * at its place, no other one, and nothing may be refused for another reason. The library is tests/one/prelude.swift.
 *
 *     test_flow              all programs
 *     test_flow <name>       one of them, with what we say about it
 *     test_flow random init|access <seed> <functions>     prints a random program (random_flow.c)
 *     test_flow stock <file.swift> <file>    our errors for that program against those that stock wrote to the file: for
 *                                            each function, whether it is wrong, and where its first error is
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

#include "../../../one/pipe.c"

#include "check.h"
#include "random_flow.c"

static char *library, *programs;
static size_t library_size;

bool add_small_library(OneCx *cx) {
    const char *why = NULL;
    if (dcl_add_prelude(cx, library, library_size, &why)) return true;
    fprintf(stderr, "prelude: %s\n", why ? why : "cannot be read");
    return false;
}
bool no_headers(OneCx *cx) { (void)cx; return true; }
const GateIndex *no_index(OneCx *cx) { static const char none; (void)cx; return (const GateIndex *)(const void *)&none; }

static char *read_text(const char *path, size_t *size) {
    char *text = (char *)read_file(path, size), *closed = realloc(text, *size + 1);
    if (!closed) exit(2);
    closed[*size] = 0;
    return closed;
}

typedef struct Place { uint32_t line, col; } Place;
typedef struct Program {
    char name[64];
    const char *source;
    size_t size;
    ONE_VEC(Place) errors;
} Program;

/* Reads one program and goes behind it; false at the end. The text is cut where the next one begins. */
static bool next_program(Arena *arena, char **at, Program *p) {
    char *text = *at;
    *p = (Program){0};
    if (!text || strncmp(text, "//// ", 5)) return false;
    snprintf(p->name, sizeof p->name, "%.*s", (int)strcspn(text + 5, "\n"), text + 5);
    for (text = strchr(text, '\n') + 1; !strncmp(text, "//! ", 4); text = strchr(text, '\n') + 1) {
        Place e = {0};
        if (sscanf(text + 4, "%u:%u", &e.line, &e.col) != 2) exit(2);
        *ONE_PUSH(arena, &p->errors) = e;
    }
    char *end = strstr(text, "\n//// ");
    p->source = text;
    p->size = end ? (size_t)(end + 1 - text) : strlen(text);
    *at = end ? end + 1 : NULL;
    return true;
}

static bool take(Program *p, SrcLoc loc) {
    for (uint32_t i = 0; i < p->errors.count; i++) {
        if (p->errors.items[i].line != loc.line || p->errors.items[i].col != loc.col) continue;
        p->errors.items[i] = p->errors.items[--p->errors.count];
        return true;
    }
    return false;
}

static void judge(Program *p, const OneRefusals *said, bool show) {
    for (uint32_t i = 0; i < said->count; i++) {
        const OneRefusal *r = &said->items[i];
        const bool fits = r->why == ONE_WHY_SOURCE && take(p, r->loc);
        CHECK(fits);
        if (!fits || show)
            fprintf(stderr, "%s: %s: %s, %s at %u:%u: %s\n", p->name, fits ? "right" : "not at stock", one_stage_name(r->stage),
                    one_why_name(r->why), r->loc.line, r->loc.col, r->text ? r->text : "");
    }
    for (uint32_t i = 0; i < p->errors.count; i++)
        fprintf(stderr, "%s: accepted, wrong at %u:%u\n", p->name, p->errors.items[i].line, p->errors.items[i].col);
    CHECK(p->errors.count == 0);
}

static void run_program(Program *p, bool show) {
    static const char *const all[] = {"all"};
    const OneOptions o = {.module_name = "M", .target = "arm64-apple-ios26.0-simulator", .platform = 7, .min_os = 26u << 16,
                          .sdk_version = 26u << 16, .language_mode = 6, .open_caps = all, .open_cap_count = 1,
                          .parse_as_library = true};
    const char *why = NULL;
    const OneInput in = {"flow.swift", p->source, p->size};
    OneModule *m = own_pipe_open(&o, &in, 1, &why);
    CHECK(m != NULL);
    if (!m) return;
    PipeRun r;
    own_pipe_run_begin(&r, pipe_module(m), 0);
    (void)own_pipe_run_source(&r, PIPE_UNTIL_CANONICAL);
    judge(p, &r.cx.refusals, show);
    own_pipe_run_end(&r);
    own_pipe_close(m);
}

/* ---- A program against what stock wrote ---- */

static uint32_t line_count(const char *text) {
    uint32_t n = 2;
    for (; *text; text++) n += *text == '\n';
    return n;
}

/* The first error of each function, by the line where the function starts; col 0: none. */
static void first_error(Place *first, const uint32_t *starts, SrcLoc at) {
    Place *p = &first[starts[at.line]];
    if (!p->col || at.line < p->line || (at.line == p->line && at.col < p->col)) *p = (Place){at.line, at.col};
}

static uint32_t *function_starts(const char *text, uint32_t lines) {
    uint32_t *starts = calloc(lines, sizeof *starts), at = 1;
    if (!starts) exit(2);
    for (uint32_t n = 1; *text; n++) {
        if (!strncmp(text, "func ", 5)) at = n;
        starts[n] = at;
        text += strcspn(text, "\n");
        text += *text == '\n';
    }
    return starts;
}

static void read_stock(const char *path, Place *first, const uint32_t *starts, uint32_t lines) {
    size_t size;
    char *text = read_text(path, &size);
    for (char *l = strtok(text, "\n"); l; l = strtok(NULL, "\n")) {
        const char *at = strstr(l, ".swift:");
        SrcLoc loc = {0};
        if (at && strstr(at, ": error: ") && sscanf(at + 7, "%u:%u", &loc.line, &loc.col) == 2 && loc.line < lines) first_error(first, starts, loc);
    }
    free(text);
}

static int against_stock(const char *path, const char *stock) {
    static const char *const all[] = {"all"};
    const OneOptions o = {.module_name = "M", .target = "arm64-apple-ios26.0-simulator", .platform = 7, .min_os = 26u << 16,
                          .sdk_version = 26u << 16, .language_mode = 6, .open_caps = all, .open_cap_count = 1,
                          .parse_as_library = true};
    size_t size;
    const char *why = NULL;
    char *text = read_text(path, &size);
    const uint32_t lines = line_count(text);
    uint32_t *starts = function_starts(text, lines), wrong = 0, judged = 0, unknown = 0;
    Place *ours = calloc(lines, sizeof *ours), *theirs = calloc(lines, sizeof *theirs);
    bool *refused = calloc(lines, sizeof *refused);
    if (!ours || !theirs || !refused) exit(2);
    read_stock(stock, theirs, starts, lines);
    OneModule *m = own_pipe_open(&o, &(OneInput){path, text, size}, 1, &why);
    if (!m) { fprintf(stderr, "%s\n", why ? why : "the module could not be opened"); return 2; }
    PipeRun r;
    own_pipe_run_begin(&r, pipe_module(m), 0);
    (void)own_pipe_run_source(&r, PIPE_UNTIL_CANONICAL);
    for (uint32_t i = 0; i < r.cx.refusals.count; i++) {
        const OneRefusal *f = &r.cx.refusals.items[i];
        if (f->why == ONE_WHY_SOURCE && f->loc.line < lines) { first_error(ours, starts, f->loc); continue; }
        if (!unknown++) fprintf(stderr, "refused at %u:%u: %s\n", f->loc.line, f->loc.col, f->text ? f->text : "");
        if (f->loc.line < lines) refused[starts[f->loc.line]] = true;
    }
    for (uint32_t n = 1; n < lines; n++) {
        if (starts[n] != n || refused[n]) continue;
        judged++;
        if (ours[n].line == theirs[n].line && ours[n].col == theirs[n].col) continue;
        if (wrong++ < 40) printf("%s:%u: ours %u:%u, stock %u:%u\n", path, n, ours[n].line, ours[n].col, theirs[n].line, theirs[n].col);
    }
    printf("%s: %u functions judged, %u differ, %u refusals of another kind\n", path, judged, wrong, unknown);
    own_pipe_run_end(&r);
    own_pipe_close(m);
    free(text); free(starts); free(ours); free(theirs); free(refused);
    return wrong || unknown;
}

int main(int argc, char **argv) {
    size_t size;
    if (argc == 5 && !strcmp(argv[1], "random")) {
        random_program(stdout, strtoull(argv[3], NULL, 10), (unsigned)strtoul(argv[4], NULL, 10), !strcmp(argv[2], "access"));
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "stock")) {
        library = read_text("tests/one/prelude.swift", &library_size);
        return against_stock(argv[2], argv[3]);
    }
    Arena arena;
    Program p;
    uint32_t count = 0;
    arena_init(&arena, 0);
    library = read_text("tests/one/prelude.swift", &library_size);
    programs = read_text("tests/one/P46/programs.txt", &size);
    for (char *at = strstr(programs, "//// "); next_program(&arena, &at, &p);) {
        if (argc > 1 && strcmp(argv[1], p.name)) continue;
        run_program(&p, argc > 1);
        count++;
    }
    CHECK(count != 0);
    arena_free(&arena);
    free(library);
    free(programs);
    return check_done("errors of the flow of a program");
}
