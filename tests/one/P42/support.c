/* See support.h. */
#include "support.h"
#include "desugar.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---- Modules ---- */

static uint32_t length_of(const char *const *list) {
    uint32_t n = 0;
    while (list && list[n]) n++;
    return n;
}

P42Module *p42_open(const char *const *sources, uint32_t count, uint32_t language_mode, const char *const *defines,
                    const char *const *features) {
    P42Module *m = calloc(1, sizeof(*m));
    if (!m) abort();
    arena_init(&m->arena, 0);
    arena_init(&m->scratch, 0);
    m->options = (OneOptions){
        .module_name = "Mine", .target = "arm64-apple-ios26.0-simulator", .platform = 7, .min_os = 26u << 16,
        .language_mode = language_mode, .defines = defines, .define_count = length_of(defines),
        .features = features, .feature_count = length_of(features),
    };
    m->module = (OneModule){.arena = &m->arena, .options = &m->options, .file_count = count};
    m->module.files = ONE_NEW_N(&m->arena, OneFile, count);
    m->cx = (OneCx){.arena = &m->arena, .scratch = &m->scratch, .options = &m->options, .module = &m->module};
    m->module.opening = &m->cx;
    StrView *views = ONE_NEW_N(&m->arena, StrView, count);
    for (uint32_t i = 0; i < count; i++) views[i] = sv_from_cstr(sources[i]);
    const OperatorTable *operators = parse_operator_table(&m->arena, views, count);
    for (uint32_t i = 0; i < count; i++) {
        ParseResult r;
        m->module.files[i].path = one_printf(&m->arena, "/m/file%u.swift", i);
        m->module.files[i].text = views[i];
        m->module.files[i].source = parse_source_file_with(&m->arena, views[i].ptr, views[i].len, operators, &r);
        if (!m->module.files[i].source || !r.ok) {
            if (!p42_quiet) fprintf(stderr, "file %u does not parse, line %u: %s\n", i, r.first_error.loc.line,
                    r.first_error.msg ? r.first_error.msg : "?");
            p42_close(m);
            return NULL;
        }
    }
    return m;
}

void p42_close(P42Module *m) {
    arena_free(&m->scratch);
    arena_free(&m->arena);
    free(m);
}

const char *p42_print(P42Module *m, uint32_t file, const char **why) {
    static const DsPrintOptions options = {.keep_dollar = false};
    return ds_print_file(&m->arena, m->module.files[file].source, &options, why);
}

/* ---- Files and programs ---- */

static char *read_all(FILE *f) {
    size_t count = 0, cap = 1u << 16;
    char *text = malloc(cap + 1);
    if (!text) abort();
    for (size_t n; (n = fread(text + count, 1, cap - count, f)) > 0;) {
        count += n;
        if (count < cap) continue;
        cap *= 2;
        text = realloc(text, cap + 1);
        if (!text) abort();
    }
    text[count] = '\0';
    return text;
}

static char source_folder[1024], work_folder[1024];

void p42_enter_work_folder(void) {
    if (!realpath("tests/one/P42", source_folder) && !realpath(".", source_folder)) abort();
    const char *base = getenv("TMPDIR");
    snprintf(work_folder, sizeof(work_folder), "%s/P42.XXXXXX", base && *base ? base : "/tmp");
    if (!mkdtemp(work_folder) || chdir(work_folder) != 0) {
        perror(work_folder);
        exit(2);
    }
}

void p42_leave_work_folder(void) {
    int status;
    if (p42_failures > 0) printf("P42: the files are in %s\n", work_folder);
    else free(p42_run(&status, "rm -rf '%s'", work_folder));
}

char *p42_read(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        char beside[2048];
        snprintf(beside, sizeof(beside), "%s/%s", source_folder, path);
        f = fopen(beside, "rb");
    }
    if (!f) return NULL;
    char *text = read_all(f);
    fclose(f);
    return text;
}

void p42_write(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f || fputs(text, f) < 0 || fclose(f) != 0) {
        perror(path);
        exit(2);
    }
}

char *p42_run(int *status, const char *fmt, ...) {
    char *command = NULL;
    va_list args;
    va_start(args, fmt);
    if (vasprintf(&command, fmt, args) < 0) abort();
    va_end(args);
    fflush(NULL);
    FILE *p = popen(command, "r");
    if (!p) abort();
    char *text = read_all(p);
    int code = pclose(p);
    *status = WIFEXITED(code) ? WEXITSTATUS(code) : 255;
    free(command);
    return text;
}

/* ---- Checks ---- */

int p42_failures, p42_checks;
bool p42_quiet;

void p42_check(bool ok, const char *name, const char *fmt, ...) {
    p42_checks++;
    if (ok) return;
    p42_failures++;
    va_list args;
    va_start(args, fmt);
    printf("FAIL %s: ", name);
    vprintf(fmt, args);
    putchar('\n');
    va_end(args);
}

/* Opened types are numbered at random. */
static void blank_numbers(char *text) {
    static const char k_opened[] = "@opened(\"";
    for (char *at = text; (at = strstr(at, k_opened)) != NULL;) {
        at += sizeof(k_opened) - 1;
        for (; *at && *at != '"'; at++) *at = 'x';
    }
}

bool p42_same(const char *name, char *ours, char *stock) {
    blank_numbers(ours);
    blank_numbers(stock);
    uint32_t line = 1;
    const char *a = ours, *b = stock;
    while (*a && *a == *b) {
        line += *a == '\n';
        a++, b++;
    }
    if (*a == *b) return true;
    while (a > ours && a[-1] != '\n') a--, b--;
    p42_check(false, name, "line %u\n  ours:  %.*s\n  stock: %.*s", line, (int)strcspn(a, "\n"), a,
              (int)strcspn(b, "\n"), b);
    return false;
}
