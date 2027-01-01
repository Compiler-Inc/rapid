/* sdk_build.c: containers and small files for building the SDK image. */
#include "sdk_build.h"

#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static void *grow(void *p, uint32_t *cap, uint32_t need, size_t size) {
    if (need <= *cap) return p;
    uint32_t n = *cap ? *cap : 16;
    while (n < need) {
        if (n > UINT32_MAX / 2) { fprintf(stderr, "sdk build: table too large\n"); exit(2); }
        n *= 2;
    }
    void *q = realloc(p, (size_t)n * size);
    if (!q) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
    *cap = n;
    return q;
}

static uint32_t hash_ptr(const void *p) {
    uint64_t x = (uint64_t)(uintptr_t)p;
    x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33;
    return (uint32_t)x;
}

bool sdk_build_init(SdkBuild *b, const char *dir, const char *target, FILE *report) {
    memset(b, 0, sizeof(*b));
    arena_init(&b->arena, 1u << 20);
    b->dir = dir;
    b->target = target;
    b->report = report;
    b->modules = grow(NULL, &b->module_cap, 1, sizeof(*b->modules));
    memset(&b->modules[0], 0, sizeof(b->modules[0]));
    b->module_count = 1;
    b->decls = grow(NULL, &b->decl_cap, 1, sizeof(*b->decls));
    memset(&b->decls[0], 0, sizeof(b->decls[0]));
    b->decl_count = 1;
    return true;
}

void sdk_build_free(SdkBuild *b) {
    for (uint32_t i = 0; i < b->module_count; i++) {
        free(b->modules[i].exports);
        free(b->modules[i].imports);
        free(b->modules[i].swift_imports);
        free(b->modules[i].decls);
    }
    for (uint32_t i = 0; i < b->decl_count; i++) free(b->decls[i].members);
    free(b->modules);
    free(b->decls);
    free(b->conformances);
    free(b->type_refs);
    sdk_map_free(&b->hidden_methods);
    sdk_map_free(&b->designating);
    sdk_map_free(&b->header_types);
    free(b->exports);
    arena_free(&b->arena);
    memset(b, 0, sizeof(*b));
}

SdkModuleId sdk_build_add_module(SdkBuild *b, const char *name) {
    b->modules = grow(b->modules, &b->module_cap, b->module_count + 1, sizeof(*b->modules));
    SdkBuildModule *m = &b->modules[b->module_count];
    memset(m, 0, sizeof(*m));
    m->info.name = m->info.abi_name = arena_copy_cstr(&b->arena, name);
    m->info.link_name = m->info.install_name = "";
    return b->module_count++;
}

SdkModuleId sdk_build_find_module(const SdkBuild *b, StrView name) {
    /* A few hundred modules, asked for once per import line. */
    for (uint32_t i = 1; i < b->module_count; i++)
        if (sv_eq_cstr(name, b->modules[i].info.name)) return i;
    return SDK_NONE;
}

SdkDeclId sdk_build_add_decl(SdkBuild *b) {
    b->decls = grow(b->decls, &b->decl_cap, b->decl_count + 1, sizeof(*b->decls));
    memset(&b->decls[b->decl_count], 0, sizeof(b->decls[0]));
    return b->decl_count++;
}

void sdk_build_push(uint32_t **items, uint32_t *count, uint32_t *cap, uint32_t value) {
    *items = grow(*items, cap, *count + 1, sizeof(**items));
    (*items)[(*count)++] = value;
}

void sdk_build_add_member(SdkBuild *b, SdkDeclId parent, SdkDeclId member) {
    SdkBuildDecl *p = &b->decls[parent];
    sdk_build_push(&p->members, &p->member_count, &p->member_cap, member);
}

void sdk_build_add_conformance(SdkBuild *b, const SdkConformance *c) {
    b->conformances = grow(b->conformances, &b->conformance_cap, b->conformance_count + 1,
                           sizeof(*b->conformances));
    b->conformances[b->conformance_count++] = *c;
}

static SdkTypeRef *type_slot(SdkTypeRef *t, uint32_t cap, const AstType *type) {
    uint32_t i = hash_ptr(type) & (cap - 1);
    while (t[i].type && t[i].type != type) i = (i + 1) & (cap - 1);
    return &t[i];
}

void sdk_build_set_type(SdkBuild *b, const AstType *type, SdkDeclId decl) {
    if ((uint64_t)(b->type_ref_count + 1) * 2 > b->type_ref_cap) {
        uint32_t cap = b->type_ref_cap ? b->type_ref_cap * 2 : 1024;
        SdkTypeRef *t = calloc(cap, sizeof(*t));
        if (!t || cap == 0) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
        for (uint32_t i = 0; i < b->type_ref_cap; i++)
            if (b->type_refs[i].type) *type_slot(t, cap, b->type_refs[i].type) = b->type_refs[i];
        free(b->type_refs);
        b->type_refs = t;
        b->type_ref_cap = cap;
    }
    SdkTypeRef *s = type_slot(b->type_refs, b->type_ref_cap, type);
    if (!s->type) b->type_ref_count++;
    s->type = type;
    s->decl = decl;
}

SdkDeclId sdk_build_type(const SdkBuild *b, const AstType *type) {
    return b->type_ref_cap ? type_slot(b->type_refs, b->type_ref_cap, type)->decl : SDK_NONE;
}

void sdk_build_report(SdkBuild *b, SdkModuleId module, const char *what, const char *name, const char *why) {
    if (!b->report) return;
    sdk_tsv_write(b->report, b->modules[module].info.name, false);
    sdk_tsv_write(b->report, what, false);
    sdk_tsv_write(b->report, name, false);
    sdk_tsv_write(b->report, why, true);
}

bool sdk_build_fail(SdkBuild *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b->error, sizeof(b->error), fmt, ap);
    va_end(ap);
    return false;
}

/* ---- Map ---- */

struct SdkMapSlot { StrView key; uint32_t hash, value; bool used; };

static struct SdkMapSlot *map_slot(struct SdkMapSlot *s, uint32_t cap, StrView key, uint32_t h) {
    uint32_t i = h & (cap - 1);
    while (s[i].used && !(s[i].hash == h && sv_eq(s[i].key, key))) i = (i + 1) & (cap - 1);
    return &s[i];
}

void sdk_map_put(SdkMap *m, StrView key, uint32_t value) {
    if ((uint64_t)(m->count + 1) * 2 > m->cap) {
        uint32_t cap = m->cap ? m->cap * 2 : 1024;
        struct SdkMapSlot *s = calloc(cap, sizeof(*s));
        if (!s || cap == 0) { fprintf(stderr, "sdk build: out of memory\n"); exit(2); }
        for (uint32_t i = 0; i < m->cap; i++)
            if (m->slots[i].used) *map_slot(s, cap, m->slots[i].key, m->slots[i].hash) = m->slots[i];
        free(m->slots);
        m->slots = s;
        m->cap = cap;
    }
    uint32_t h = sv_hash(key);
    struct SdkMapSlot *s = map_slot(m->slots, m->cap, key, h);
    if (!s->used) m->count++;
    *s = (struct SdkMapSlot){ key, h, value, true };
}

bool sdk_map_get(const SdkMap *m, StrView key, uint32_t *value) {
    if (!m->cap) return false;
    const struct SdkMapSlot *s = map_slot(m->slots, m->cap, key, sv_hash(key));
    if (s->used && value) *value = s->value;
    return s->used;
}

void sdk_map_free(SdkMap *m) {
    free(m->slots);
    memset(m, 0, sizeof(*m));
}

/* ---- Tab separated files ---- */

bool sdk_tsv_open(SdkTsv *t, const char *path) {
    memset(t, 0, sizeof(*t));
    t->path = path;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0) { close(fd); return false; }
    t->size = (size_t)st.st_size;
    t->text = "";
    if (t->size) {
        void *p = mmap(NULL, t->size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (p == MAP_FAILED) { close(fd); return false; }
        t->text = p;
    }
    close(fd);
    return true;
}

static StrView unescape(Arena *arena, StrView s) {
    if (!memchr(s.ptr, '\\', s.len)) return s;
    char *out = arena_alloc(arena, s.len, 1);
    uint32_t n = 0;
    for (uint32_t i = 0; i < s.len; i++) {
        char c = s.ptr[i];
        if (c == '\\' && i + 1 < s.len) {
            c = s.ptr[++i];
            if (c == 't') c = '\t';
            else if (c == 'n') c = '\n';
        }
        out[n++] = c;
    }
    return sv_make(out, n);
}

int sdk_tsv_row(SdkTsv *t, Arena *arena, StrView *fields, int max) {
    if (t->pos >= t->size) return 0;
    const char *p = t->text + t->pos, *end = t->text + t->size;
    const char *eol = memchr(p, '\n', (size_t)(end - p));
    if (!eol) eol = end;
    t->pos = (size_t)(eol - t->text) + 1;
    t->line++;
    int n = 0;
    for (;;) {
        const char *tab = memchr(p, '\t', (size_t)(eol - p));
        const char *stop = tab ? tab : eol;
        if (n == max) return -1;
        fields[n++] = unescape(arena, sv_make(p, (uint32_t)(stop - p)));
        if (!tab) return n;
        p = tab + 1;
    }
}

void sdk_tsv_close(SdkTsv *t) {
    if (t->size) munmap((void *)(uintptr_t)t->text, t->size);
    memset(t, 0, sizeof(*t));
}

void sdk_tsv_write(FILE *f, const char *field, bool last) {
    for (const char *p = field ? field : ""; *p; p++) {
        if (*p == '\t') fputs("\\t", f);
        else if (*p == '\n') fputs("\\n", f);
        else if (*p == '\\') fputs("\\\\", f);
        else fputc(*p, f);
    }
    fputc(last ? '\n' : '\t', f);
}

/* ---- Processes ---- */

FILE *sdk_run(char *const argv[], int *pid) {
    int fds[2];
    if (pipe(fds) != 0) return NULL;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
    posix_spawn_file_actions_addclose(&fa, fds[0]);
    posix_spawn_file_actions_addclose(&fa, fds[1]);
    pid_t child = 0;
    int rc = posix_spawnp(&child, argv[0], &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc != 0) { close(fds[0]); errno = rc; return NULL; }
    *pid = child;
    return fdopen(fds[0], "r");
}

bool sdk_run_end(FILE *f, int pid) {
    fclose(f);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) return false;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
