#include "arena.h"
#include "ast.h"
#include "parser.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

typedef struct FileList {
    char **paths;
    size_t len;
    size_t cap;
} FileList;

static void file_list_push(FileList *fl, const char *path) {
    if (fl->len == fl->cap) {
        size_t ncap = fl->cap == 0 ? 256 : fl->cap * 2;
        fl->paths = (char **)realloc(fl->paths, sizeof(char *) * ncap);
        fl->cap = ncap;
    }
    fl->paths[fl->len++] = strdup(path);
}

static void file_list_free(FileList *fl) {
    for (size_t i = 0; i < fl->len; i++) free(fl->paths[i]);
    free(fl->paths);
    fl->paths = NULL;
    fl->len = 0;
    fl->cap = 0;
}

static bool has_swift_ext(const char *name) {
    size_t n = strlen(name);
    return n > 6 && strcmp(name + n - 6, ".swift") == 0;
}

static void collect_swift_files(const char *dir_path, FileList *out) {
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *ent;
    char buf[4096];
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.' &&
            (ent->d_name[1] == '\0' || (ent->d_name[1] == '.' && ent->d_name[2] == '\0'))) {
            continue;
        }
        int written = snprintf(buf, sizeof(buf), "%s/%s", dir_path, ent->d_name);
        if (written <= 0 || (size_t)written >= sizeof(buf)) continue;
        struct stat st;
        if (stat(buf, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            /* Skip build artifacts */
            if (strcmp(ent->d_name, ".build") == 0 || strcmp(ent->d_name, "DerivedData") == 0) {
                continue;
            }
            collect_swift_files(buf, out);
        } else if (S_ISREG(st.st_mode) && has_swift_ext(ent->d_name)) {
            file_list_push(out, buf);
        }
    }
    closedir(d);
}

static int cmp_str_ptr(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

typedef struct ErrBucket {
    char key[160];
    char sample_file[256];
    uint32_t sample_line;
    uint32_t sample_col;
    char sample_snip[128];
    uint32_t count;
} ErrBucket;

static int cmp_bucket_desc(const void *a, const void *b) {
    const ErrBucket *ba = (const ErrBucket *)a;
    const ErrBucket *bb = (const ErrBucket *)b;
    if (bb->count != ba->count) return (bb->count > ba->count) ? 1 : -1;
    return strcmp(ba->key, bb->key);
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

static void extract_line_snippet(const char *src, uint32_t len, uint32_t offset, char *out, size_t out_cap) {
    if (out_cap == 0) return;
    if (offset > len) offset = len;
    uint32_t s = offset;
    while (s > 0 && src[s - 1] != '\n' && src[s - 1] != '\r') s--;
    while (s < len && (src[s] == ' ' || src[s] == '\t')) s++;
    uint32_t e = offset;
    while (e < len && src[e] != '\n' && src[e] != '\r') e++;
    uint32_t n = e - s;
    if (n >= out_cap) n = (uint32_t)(out_cap - 1);
    for (uint32_t i = 0; i < n; i++) {
        char c = src[s + i];
        out[i] = (c == '\t') ? ' ' : c;
    }
    out[n] = '\0';
}

static bool read_file_into(const char *path, char **buf, size_t *cap, uint32_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return false; }
    fseek(f, 0, SEEK_SET);
    size_t need = (size_t)sz + 1;
    if (need > *cap) {
        size_t ncap = (*cap == 0) ? 65536 : *cap;
        while (ncap < need) ncap *= 2;
        char *nb = (char *)realloc(*buf, ncap);
        if (!nb) { fclose(f); return false; }
        *buf = nb;
        *cap = ncap;
    }
    size_t rd = fread(*buf, 1, (size_t)sz, f);
    fclose(f);
    (*buf)[rd] = '\0';
    *out_len = (uint32_t)rd;
    return true;
}

typedef struct ErrTable {
    ErrBucket *items;
    size_t len;
    size_t cap;
} ErrTable;

static void err_table_add(ErrTable *et, const char *msg, StrView tok, const char *file,
                          uint32_t line, uint32_t col, const char *snip) {
    char key[160];
    uint32_t tlen = tok.len > 24 ? 24 : tok.len;
    snprintf(key, sizeof(key), "%s (got '%.*s')", msg ? msg : "unknown", (int)tlen, tok.ptr ? tok.ptr : "");
    for (size_t i = 0; i < et->len; i++) {
        if (strcmp(et->items[i].key, key) == 0) {
            et->items[i].count++;
            return;
        }
    }
    if (et->len == et->cap) {
        size_t ncap = et->cap == 0 ? 64 : et->cap * 2;
        et->items = (ErrBucket *)realloc(et->items, sizeof(ErrBucket) * ncap);
        et->cap = ncap;
    }
    ErrBucket *b = &et->items[et->len++];
    memset(b, 0, sizeof(*b));
    strncpy(b->key, key, sizeof(b->key) - 1);
    strncpy(b->sample_file, file, sizeof(b->sample_file) - 1);
    b->sample_line = line;
    b->sample_col = col;
    strncpy(b->sample_snip, snip, sizeof(b->sample_snip) - 1);
    b->count = 1;
}

static void run_corpus(const char *label, const char *path, int top_n) {
    FileList fl = {0};
    collect_swift_files(path, &fl);
    if (fl.len > 1) qsort(fl.paths, fl.len, sizeof(char *), cmp_str_ptr);

    Arena arena;
    arena_init(&arena, 256u * 1024u);

    char *buf = NULL;
    size_t buf_cap = 0;
    uint32_t ok_count = 0;
    uint64_t total_bytes = 0;
    uint64_t total_nodes = 0;
    uint64_t total_decls = 0;
    double parse_ms = 0.0;
    double t_total_start = now_ms();

    ErrTable et = {0};

    for (size_t i = 0; i < fl.len; i++) {
        uint32_t flen = 0;
        if (!read_file_into(fl.paths[i], &buf, &buf_cap, &flen)) {
            err_table_add(&et, "io error", sv_empty(), fl.paths[i], 0, 0, "");
            continue;
        }
        total_bytes += flen;
        arena_reset(&arena);

        ParseResult res;
        memset(&res, 0, sizeof(res));
        double t0 = now_ms();
        SourceFile *sf = parse_source_file(&arena, buf, flen, &res);
        double t1 = now_ms();
        parse_ms += (t1 - t0);
        (void)sf;

        total_nodes += res.node_count;
        total_decls += res.decl_count;

        if (res.ok) {
            ok_count++;
        } else {
            char snip[128];
            extract_line_snippet(buf, flen, res.first_error.loc.offset, snip, sizeof(snip));
            err_table_add(&et, res.first_error.msg, res.first_error.tok_text,
                          fl.paths[i], res.first_error.loc.line, res.first_error.loc.col, snip);
        }
    }

    double total_ms = now_ms() - t_total_start;
    double mb = (double)total_bytes / (1024.0 * 1024.0);
    double mbps_parse = parse_ms > 0.0 ? (mb / (parse_ms / 1000.0)) : 0.0;
    double pct = fl.len > 0 ? (100.0 * (double)ok_count / (double)fl.len) : 0.0;

    printf("=== %s ===\n", label);
    printf("  files:       %u / %zu (%.2f%%)\n", ok_count, fl.len, pct);
    printf("  size:        %.2f MB (%llu bytes)\n", mb, (unsigned long long)total_bytes);
    printf("  parse time:  %.2f ms (%.1f MB/s)\n", parse_ms, mbps_parse);
    printf("  total time:  %.2f ms (incl. disk I/O)\n", total_ms);
    printf("  AST:         %llu decls, %llu nodes\n",
           (unsigned long long)total_decls, (unsigned long long)total_nodes);

    if (et.len > 0 && top_n > 0) {
        qsort(et.items, et.len, sizeof(ErrBucket), cmp_bucket_desc);
        printf("  top failures (%zu distinct):\n", et.len);
        size_t limit = (size_t)top_n < et.len ? (size_t)top_n : et.len;
        for (size_t i = 0; i < limit; i++) {
            const ErrBucket *b = &et.items[i];
            const char *base = strrchr(b->sample_file, '/');
            base = base ? base + 1 : b->sample_file;
            printf("    %4u x %s\n", b->count, b->key);
            printf("           e.g. %s:%u:%u | %s\n", base, b->sample_line, b->sample_col, b->sample_snip);
        }
    }
    printf("\n");

    free(et.items);
    free(buf);
    arena_free(&arena);
    file_list_free(&fl);
}

int main(int argc, char **argv) {
    int top_n = 10;
    int start_arg = 1;
    if (argc >= 3 && strcmp(argv[1], "--top") == 0) {
        top_n = atoi(argv[2]);
        start_arg = 3;
    }

    if (start_arg < argc) {
        for (int i = start_arg; i < argc; i++) {
            run_corpus(argv[i], argv[i], top_n);
        }
        return 0;
    }

    fprintf(stderr, "usage: %s [--top N] <dir> [dir ...]\n", argv[0]);
    return 2;
}
