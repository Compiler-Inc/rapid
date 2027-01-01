/*
 * test_wave29a.c — whole programs built from several files and modules.
 *
 * Every tests/wave29a/NAME.txt is one program:
 *     //=== Lib          starts a module (the last one holds the entry point)
 *     //--- a.swift      starts a file of it
 *     //=== expect       the output of the program, recorded from an all-stock build
 *     //=== native Lib/a.swift Main/b.swift     files that must not fall back
 * The files are compiled here (in this process, so sanitizers see it). Files that fall back come from the
 * stock compiler, once at -Onone and once at -O. The linked program must print the recorded output.
 * A program without stock files is linked and run once.
 */
#include "../src/sema.h"

#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

enum { MAX_FILES = 12, MAX_MODS = 4, MAX_CASES = 400, WORKERS = 4, TEXT = 65536 };

typedef struct { char module[32], name[64], path[512], obj[512]; bool native; char why[256]; } ProgFile;

static int failed(const char *name, const char *fmt, ...) {
    va_list ap;
    printf("FAIL: %s: ", name);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    return 1;
}

static int run(char *out, size_t cap, const char *fmt, ...) {
    char cmd[16384];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof(cmd), fmt, ap);
    va_end(ap);
    FILE *p = popen(cmd, "r");
    if (!p) return -1;
    size_t n = fread(out, 1, cap - 1, p);
    out[n] = '\0';
    int st = pclose(p);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static bool write_file(const char *path, const char *from, const char *to) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(from, 1, (size_t)(to - from), f) == (size_t)(to - from);
    return fclose(f) == 0 && ok;
}

/* Compiles one module; files that fall back keep the reason. */
static void compile_module(const char *dir, const char *module, ProgFile *files, int nfiles,
                           const char **imports, size_t nimports, char *rapidmod, size_t cap) {
    const char *inputs[MAX_FILES];
    int at[MAX_FILES], n = 0;
    for (int i = 0; i < nfiles; i++) {
        if (strcmp(files[i].module, module) == 0) { inputs[n] = files[i].path; at[n++] = i; }
    }
    snprintf(rapidmod, cap, "%s/%s.rapidmod", dir, module);
    SemaOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.module_name = module;
    opts.target = SEMA_TARGET_MACOS;
    opts.minos_ver = sema_encode_version("15.0");
    opts.sdk_ver = sema_encode_version("15.0");
    opts.enable_testing = true;
    opts.import_rapidmods = imports;
    opts.import_count = nimports;
    opts.emit_rapidmod_path = rapidmod;
    SemaContext ctx;
    sema_init(&ctx, &opts);
    if (sema_load_inputs(&ctx, inputs, (size_t)n) && sema_resolve(&ctx)) {
        for (int i = 0; i < n; i++) {
            ProgFile *f = &files[at[i]];
            f->native = sema_emit_file(&ctx, (size_t)i, f->obj, f->why, sizeof(f->why));
        }
        sema_write_rapidmod(&ctx, rapidmod);
    }
    sema_free(&ctx);
}

static int run_case(const char *path, const char *name, const char *dir) {
    static char text[TEXT], expect[TEXT], out[TEXT];
    char native[1024] = "", mods[MAX_MODS][32], rapidmods[MAX_MODS][512];
    ProgFile *files = calloc(MAX_FILES, sizeof(*files));
    int nfiles = 0, nmods = 0, rc = 0;
    FILE *f = fopen(path, "rb");
    if (!f || !files) { free(files); return failed(name, "cannot read"); }
    text[fread(text, 1, sizeof(text) - 1, f)] = '\0';
    fclose(f);
    expect[0] = '\0';
    char *body = NULL;
    for (char *line = text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        next = next ? next + 1 : line + strlen(line);
        const bool mod = strncmp(line, "//=== ", 6) == 0, file = strncmp(line, "//--- ", 6) == 0;
        if (!mod && !file) continue;
        if (body && nfiles && !write_file(files[nfiles - 1].path, body, line)) rc = failed(name, "cannot write");
        body = NULL;
        char word[1024];
        snprintf(word, sizeof(word), "%.*s", (int)strcspn(line + 6, "\n"), line + 6);
        if (strcmp(word, "expect") == 0) { snprintf(expect, sizeof(expect), "%s", next); break; }
        if (strncmp(word, "native ", 7) == 0) { snprintf(native, sizeof(native), "%s ", word + 6); continue; }
        if (mod) {
            if (nmods == MAX_MODS) { free(files); return failed(name, "too many modules"); }
            snprintf(mods[nmods++], sizeof(mods[0]), "%.31s", word);
            continue;
        }
        if (nfiles == MAX_FILES || nmods == 0) { free(files); return failed(name, "bad file list"); }
        ProgFile *pf = &files[nfiles++];
        snprintf(pf->module, sizeof(pf->module), "%s", mods[nmods - 1]);
        snprintf(pf->name, sizeof(pf->name), "%.63s", word);
        snprintf(pf->path, sizeof(pf->path), "%s/%s_%s", dir, pf->module, pf->name);
        if (strcmp(pf->name, "main.swift") == 0) snprintf(pf->path, sizeof(pf->path), "%s/main.swift", dir);
        snprintf(pf->obj, sizeof(pf->obj), "%s/%s_%s.o", dir, pf->module, pf->name);
        body = next;
    }
    const char *imports[MAX_MODS];
    for (int m = 0; m < nmods; m++) {
        compile_module(dir, mods[m], files, nfiles, imports, (size_t)m, rapidmods[m], sizeof(rapidmods[m]));
        imports[m] = rapidmods[m];
    }
    bool stock = false;
    for (int i = 0; i < nfiles; i++) {
        char want[128];
        snprintf(want, sizeof(want), " %s/%s ", files[i].module, files[i].name);
        if (!files[i].native && strstr(native, want)) rc |= failed(name, "%s fell back: %s", want, files[i].why);
        if (!files[i].native) stock = true;
    }
    const char *modes[] = { "-Onone", "-O" };
    for (int k = 0; k < (stock ? 2 : 1); k++) {
        char objs[8192] = "";
        for (int m = 0; m < nmods; m++) {
            char srcs[8192] = "";
            bool script = false, need = m + 1 < nmods;
            for (int i = 0; i < nfiles; i++) {
                if (strcmp(files[i].module, mods[m]) != 0) continue;
                size_t len = strlen(srcs), ol = strlen(objs);
                snprintf(srcs + len, sizeof(srcs) - len, " '%s'", files[i].path);
                if (strcmp(files[i].name, "main.swift") == 0) script = true;
                if (files[i].native) { snprintf(objs + ol, sizeof(objs) - ol, " '%s'", files[i].obj); continue; }
                need = true;
                const char *base = strrchr(files[i].path, '/') + 1;
                snprintf(objs + ol, sizeof(objs) - ol, " '%s/s/%.*s.o'", dir, (int)(strlen(base) - 6), base);
            }
            if (stock && need &&
                run(out, sizeof(out), "mkdir -p '%s/s' && cd '%s/s' && swiftc -c %s %s -target arm64-apple-macos15.0 "
                    "-enable-testing -module-name %s -emit-module -emit-module-path '%s/%s.swiftmodule' -I '%s' %s 2>&1",
                    dir, dir, modes[k], script ? "" : "-parse-as-library", mods[m], dir, mods[m], dir, srcs) != 0) {
                rc |= failed(name, "stock compiler: %.600s", out);
            }
        }
        int st = run(out, sizeof(out), "swiftc -target arm64-apple-macos15.0 -lswiftCore -lobjc %s "
                     "-o '%s/prog' 2>&1", objs, dir);
        if (st != 0) { rc |= failed(name, "link %s: %.900s", modes[k], out); break; }
        st = run(out, sizeof(out), "perl -e 'alarm 20; exec @ARGV' '%s/prog' 2>/dev/null", dir);
        if (st != 0 || strcmp(out, expect) != 0) {
            rc |= failed(name, "%s exit %d, printed [%.700s], expected [%.700s]", modes[k], st, out, expect);
        }
    }
    free(files);
    return rc;
}

static int by_name(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

int main(int argc, char **argv) {
    static char names[MAX_CASES][128];
    const char *root = "tests/wave29a";
    char tmp[] = "/tmp/w29a_test_XXXXXX";
    int count = 0, bad = 0;
    DIR *d = opendir(root);
    if (!d || !mkdtemp(tmp)) { printf("FAIL: run from the source root\n"); return 1; }
    for (struct dirent *e; (e = readdir(d));) {
        const char *dot = strrchr(e->d_name, '.');
        if (!dot || strcmp(dot, ".txt") != 0 || (argc > 1 && !strstr(e->d_name, argv[1]))) continue;
        if (count == MAX_CASES) { printf("FAIL: too many cases\n"); return 1; }
        snprintf(names[count++], sizeof(names[0]), "%s", e->d_name);
    }
    closedir(d);
    qsort(names, (size_t)count, sizeof(names[0]), by_name);
    fflush(stdout);
    pid_t kids[WORKERS];
    for (int w = 0; w < WORKERS; w++) {
        kids[w] = fork();
        if (kids[w] != 0) continue;
        int wrong = 0;
        for (int i = w; i < count; i += WORKERS) {
            char path[512], dir[512];
            snprintf(path, sizeof(path), "%s/%s", root, names[i]);
            snprintf(dir, sizeof(dir), "%s/%d", tmp, i);
            if (mkdir(dir, 0755) != 0 || run_case(path, names[i], dir) != 0) wrong++;
            else printf("PASS: %s\n", names[i]);
            fflush(stdout);
        }
        _exit(wrong > 250 ? 250 : wrong);
    }
    for (int w = 0; w < WORKERS; w++) {
        int st = 0;
        waitpid(kids[w], &st, 0);
        bad += WIFEXITED(st) ? WEXITSTATUS(st) : 1000;
    }
    char cmd[64], out[64];
    snprintf(cmd, sizeof(cmd), "%s", tmp);
    (void)run(out, sizeof(out), "rm -rf '%s'", cmd);
    printf("SUMMARY: %d programs, %d failed\n", count, bad);
    return count == 0 || bad ? 1 : 0;
}
