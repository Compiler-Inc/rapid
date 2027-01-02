/*
 * driver.c — Unified CLI driver for rapid (C23 Swift compiler).
 */
#define _DARWIN_C_SOURCE
#define ME_PROVIDES_OUTPUT_HOOK
#include "sema.h"
#include "crash.h"
#include "out_file.h"
#include "macho_emit.h"
#include "lexer.h"
#include "diagnostics.h"
#include "swift_header_emit.h"
#include "swift_interface_emit.h"
#include "c_options.h"
#include "driver_args.h"
#include "driver_ask.h"
#include "driver_options.h"
#include "output_map.h"
#include "../one/module_output.h"
#include "../tools/symbol_graph.h"
#include "../tools/build_cache.h"
#include "../sdk/sdk_image_format.h"

#define MAX_IMPORT_MODS      256

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <limits.h>
#include <stdarg.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <dirent.h>
#include <libgen.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#ifdef __APPLE__
#include <mach/mach.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static bool has_swift_ext(const char *name) {
    size_t n = strlen(name);
    return n > 6 && strcmp(name + n - 6, ".swift") == 0;
}

static int cmp_str_ptr(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void collect_swift_files(const char *dir_path, StrList *out) {
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *ent;
    char buf[4096];
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.' &&
            (ent->d_name[1] == '\0' || (ent->d_name[1] == '.' && ent->d_name[2] == '\0'))) {
            continue;
        }
        int w = snprintf(buf, sizeof(buf), "%s/%s", dir_path, ent->d_name);
        if (w <= 0 || (size_t)w >= sizeof(buf)) continue;
        struct stat st;
        if (lstat(buf, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (strcmp(ent->d_name, ".build") == 0 ||
                strcmp(ent->d_name, "DerivedData") == 0 ||
                strcmp(ent->d_name, ".git") == 0) {
                continue;
            }
            collect_swift_files(buf, out);
        } else if (S_ISREG(st.st_mode) && has_swift_ext(ent->d_name)) {
            sl_push(out, buf);
        }
    }
    closedir(d);
}

/* The first of `files` that lies in the folder `sdk` in or beside the folder of the compiler. */
static bool beside_compiler(const char *const *files, size_t count, char *out, size_t cap) {
    char exe[PATH_MAX], resolved[PATH_MAX];
    uint32_t sz = sizeof(exe);
    if (_NSGetExecutablePath(exe, &sz) || !realpath(exe, resolved)) return false;
    const char *dir = dirname(resolved);
    const char *const dirs[] = {"sdk", "../sdk"};
    for (size_t i = 0; i < 2; ++i) {
        for (size_t j = 0; j < count; ++j) {
            int n = snprintf(out, cap, "%s/%s/%s", dir, dirs[i], files[j]);
            struct stat st;
            if (n > 0 && (size_t)n < cap && stat(out, &st) == 0 && S_ISREG(st.st_mode))
                return true;
        }
    }
    return false;
}

static void json_print_escaped(FILE *out, const char *s) {
    fputc('"', out);
    for (const char *p = s ? s : ""; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"')       fputs("\\\"", out);
        else if (c == '\\') fputs("\\\\", out);
        else if (c == '\n') fputs("\\n", out);
        else if (c == '\r') fputs("\\r", out);
        else if (c == '\t') fputs("\\t", out);
        else if (c < 0x20)  fprintf(out, "\\u%04x", c);
        else                fputc(c, out);
    }
    fputc('"', out);
}

typedef enum { OPT_NONE, OPT_SPEED, OPT_SIZE } Optimization;
typedef struct {
    BCBuildKey build;
    BCArtifacts blob;
    OutFile staged;             /* `temporary` is NULL if there is none */
    mode_t existing;
    bool hit;
} DriverCachedObject;

typedef struct {
    BuildCache *store;
    DriverCachedObject *objects;
    BCDigest config, snapshot;
    BCArtifacts manifest;
    size_t hits, misses, writes;
    bool active, ready, linked_output;
} DriverCache;

/* Every reported diagnostic is also kept for -serialize-diagnostics-path.
 * Positions need the source text, which belongs to the module while it is loaded. */
typedef struct {
    DiagEngine *engine;
    const SemaContext *loaded;
    bool incomplete;
} DriverLog;

typedef struct {
    SemaOptions sema;
    Arena text;                 /* strings that live as long as this */
    OutputMap map;
    const char *map_path, *folder;      /* of -output-file-map, and -working-directory as an absolute path; or NULL */
    char start[PATH_MAX];       /* the folder that the driver was started in, if `folder` is set */
    DriverLog *log;
    const char *dia;
    bool dia_ready;             /* the path is known not to overlap another file */
    const char *cache_dir;
    bool cache_readonly, cache_stats;
    DriverCache cache;
    StrList sources, objects, imports, defines, arg_files;
    StrList c_args;                      /* what follows each -Xcc; one/c_options.h says what it means */
    StrList frontend_args;               /* what follows each -Xfrontend, and the flags that only the frontend knows */
    StrList file_maps, debug_maps, coverage_maps;   /* old=new, see path_map.h */
    StrList key_words;          /* the options as given, but for those that no artifact depends on */
    StrList modulemaps, module_dirs, includes, frameworks, libraries, link_frameworks, allowable_clients, one_open, module_images, implicit_imports, module_aliases, features;
    OnePlugin *plugins;
    size_t plugin_count;
    const char *strict_concurrency;     /* of -strict-concurrency=, or NULL */
    const char *batch, *audit, *out, *header, *module, *sdk_root;
    const char *image_out;
    OneModuleOutput image;
    OutFile staged_image;
    size_t survey_refused;
    char table_path[PATH_MAX], image_path[PATH_MAX], header_path[PATH_MAX], module_path[PATH_MAX];
    const char *interface, *symbol_dir, *symbols, *triple;
    const char *asked_target;          /* the word behind -target */
    char interface_path[PATH_MAX], symbol_path[PATH_MAX], vendor[128];
    char module_name[256];
    uint32_t platform;
    unsigned jobs;              /* most processes at once, never 0 */
    Optimization optimization;
    bool json, debug, debug_variables, library, emit_module, emit_header, compile, typecheck;
    bool emit_interface, emit_symbols, library_evolution;
    bool target_info;                  /* -print-target-info */
    bool help, version, warnings_as_errors, ignore_warnings;
    bool check_twice, once;     /* -enable-deterministic-check, and that this is the second of the two */
    bool key_incomplete;        /* key_words misses one: nothing may be cached */
} Driver;

static void driver_dispose(Driver *d) {
    out_drop(&d->staged_image);
    free(d->image.data);
    DriverCache *c = &d->cache;
    if (d->log) diag_destroy(d->log->engine);
    free(d->log);
    for (size_t i = 0; c->objects && i < d->objects.count; ++i) {
        DriverCachedObject *o = &c->objects[i];
        bc_artifacts_free(&o->blob);
        if (o->staged.temporary) out_drop(&o->staged);
    }
    free(c->objects);
    bc_artifacts_free(&c->manifest);
    bc_close(c->store);
    free(d->plugins);
    sl_free(&d->arg_files);
    sl_free(&d->sources);
    sl_free(&d->objects);
    sl_free(&d->imports);
    sl_free(&d->defines);
    sl_free(&d->file_maps);
    sl_free(&d->debug_maps);
    sl_free(&d->coverage_maps);
    sl_free(&d->key_words);
    sl_free(&d->modulemaps);
    sl_free(&d->module_dirs);
    sl_free(&d->includes);
    sl_free(&d->frameworks);
    sl_free(&d->libraries);
    sl_free(&d->link_frameworks);
    sl_free(&d->allowable_clients);
    sl_free(&d->one_open);
    sl_free(&d->c_args);
    sl_free(&d->frontend_args);
    sl_free(&d->module_images);
    sl_free(&d->implicit_imports);
    sl_free(&d->module_aliases);
    sl_free(&d->features);
    arena_free(&d->text);
    free(d);
}

typedef struct {
    const char *path;
    uint32_t line, col;
    DiagRange range;
} DriverPosition;

static DiagFile driver_diag_file(const Driver *d, const char *path, bool start) {
    DiagEngine *e = d->log->engine;
    const char *known;
    for (DiagFile i = 1; (known = diag_path(e, i)) != NULL; ++i)
        if (!strcmp(known, path)) return i;
    const SemaContext *ctx = d->log->loaded;
    for (size_t i = 0; ctx && i < ctx->file_count; ++i) {
        const SemaFile *f = &ctx->files[i];
        if (f->src && f->path && !strcmp(f->path, path)) return diag_add_source(e, path, f->src, f->src_len);
    }
    /* A manifest or an imported header, or an output, which has no position but the start. */
    struct stat st;
    FILE *f = !start && !stat(path, &st) && S_ISREG(st.st_mode) ? fopen(path, "rb") : NULL;
    char *text = f ? malloc((size_t)st.st_size + 1) : NULL;
    size_t n = text ? fread(text, 1, (size_t)st.st_size, f) : 0;
    if (f) fclose(f);
    DiagFile file = diag_add_source(e, path, text ? text : "", n);
    free(text);
    return file;
}

/* Find the byte offset of a line and byte column. Without a path it is the driver that speaks, and there is no place. */
static DriverPosition driver_position(const Driver *d, const char *path, uint32_t line, uint32_t col) {
    if (!path || !*path || !strcmp(path, "<unknown>")) return (DriverPosition){.path = path && *path ? path : NULL};
    DriverPosition at = {path, line ? line : 1, col ? col : 1, {0}};
    const DiagEngine *e = d->log->engine;
    DiagFile file = driver_diag_file(d, path, at.line == 1 && at.col == 1);
    size_t n = 0;
    const char *text = diag_line(e, file, 1, NULL), *row = diag_line(e, file, at.line, &n);
    size_t offset = row ? (size_t)(row - text) + (at.col - 1 < n ? at.col - 1 : n) : 0;
    while (offset && text && ((unsigned char)text[offset] & 0xc0) == 0x80) --offset;
    at.range = (DiagRange){file, offset, offset};
    return at;
}

/* The value of a string literal on one line, or NULL for any other form. */
static const char *driver_literal(Arena *arena, const char *s, size_t n) {
    size_t hashes = 0;
    while (hashes < n && s[hashes] == '#') ++hashes;
    if (n < 2 * hashes + 2 || s[hashes] != '"' || (s[hashes + 1] == '"' && n > 2 * hashes + 2)) return NULL;
    const char *p = s + hashes + 1, *end = s + n - hashes - 1;
    char *out = arena_alloc(arena, (size_t)(end - p) + 1, 1), *w = out;
    if (!out) return NULL;
    while (p < end) {
        if (*p != '\\' || (size_t)(end - p) < hashes + 2 || strspn(p + 1, "#") < hashes) {
            *w++ = *p++;
            continue;
        }
        p += hashes + 1;
        char c = *p++;
        if (c == 'n') *w++ = '\n';
        else if (c == 'r') *w++ = '\r';
        else if (c == 't') *w++ = '\t';
        else if (c == '"' || c == '\'' || c == '\\') *w++ = c;
        else if (c == 'u' && *p == '{' && isxdigit((unsigned char)p[1])) {
            char *stop;
            unsigned long u = strtoul(p + 1, &stop, 16);
            if (*stop != '}' || !u || u > 0x10ffff || (u >= 0xd800 && u < 0xe000)) return NULL;
            unsigned extra = u < 0x80 ? 0 : u < 0x800 ? 1 : u < 0x10000 ? 2 : 3;
            static const unsigned char lead[] = {0, 0xc0, 0xe0, 0xf0};
            *w++ = (char)(lead[extra] | (u >> (6 * extra)));
            while (extra--) *w++ = (char)(0x80 | ((u >> (6 * extra)) & 0x3f));
            p = stop + 1;
        } else return NULL;
    }
    *w = 0;
    return out;
}

/* The message of a #warning or #error directive is its location and its
 * highlight, as in the reference compiler. The macro expander keeps escapes. */
static void driver_directive(const Driver *d, DriverPosition *at, Arena *arena, SemaDiagnostic *diag) {
    const DiagEngine *e = d->log->engine;
    const char *text = diag_line(e, at->range.file, 1, NULL);
    if (!text) return;
    text += at->range.start;
    if (strncmp(text, "#warning", 8) && strncmp(text, "#error", 6)) return;
    size_t rest = strlen(text);
    if (rest > UINT32_MAX) return;
    Lexer lex;
    lexer_init(&lex, text, (uint32_t)rest);
    Token tok = lexer_next(&lex);
    if (tok.kind != TOK_HASH_IDENT || lexer_next(&lex).kind != TOK_LPAREN) return;
    tok = lexer_next(&lex);
    DiagLocation loc;
    if (tok.kind != TOK_STRING || !diag_locate(e, at->range.file, at->range.start + tok.start, &loc)) return;
    at->range.start += tok.start;
    at->range.end = at->range.start + tok.len;
    at->line = (uint32_t)loc.line;
    at->col = (uint32_t)loc.byte_column;
    const char *message = driver_literal(arena, text + tok.start, tok.len);
    if (message) diag->message = message;
}

static void driver_record(const Driver *d, const DriverPosition *at, DiagSeverity severity,
                          const char *message) {
    Diagnostic diag = {.code = DIAG_CUSTOM, .severity = severity, .range = at->range, .message = message};
    DiagResult result = diag_emit(d->log->engine, &diag);
    if (result == DIAG_INVALID || result == DIAG_NO_MEMORY) d->log->incomplete = true;
}

static void driver_print(const Driver *d, const DriverPosition *at, DiagSeverity severity,
                         const char *message) {
    const char *level = diag_severity_name(severity);
    if (d->json) {
        fputs("{\"file\":", stderr);
        json_print_escaped(stderr, at->path ? at->path : "");
        fprintf(stderr, ",\"line\":%u,\"column\":%u,\"severity\":", at->line, at->col);
        json_print_escaped(stderr, level);
        fputs(",\"message\":", stderr);
        json_print_escaped(stderr, message);
        fputs("}\n", stderr);
    } else if (!at->path) {
        fprintf(stderr, "%s: %s\n", level, message);
    } else if (!at->line) {
        fprintf(stderr, "%s:0: %s: %s\n", at->path, level, message);
    } else {
        fprintf(stderr, "%s:%u:%u: %s: %s\n", at->path, at->line, at->col, level, message);
    }
}

static void driver_diag(const Driver *d, const char *path, uint32_t line, uint32_t col,
                        DiagSeverity severity, const char *message) {
    DriverPosition at = driver_position(d, path, line, col);
    driver_record(d, &at, severity, message);
    driver_print(d, &at, severity, message);
}

static bool driver_error(const Driver *d, const char *path, const char *fmt, ...) {
    char message[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof(message), fmt, ap);
    va_end(ap);
    flockfile(stderr); /* also guards the log, which cache workers share */
    driver_diag(d, path, 1, 1, DIAG_ERROR, message);
    funlockfile(stderr);
    return false;
}

static bool driver_is_error(const Driver *d, const SemaDiagnostic *diag) {
    return diag->severity == SEMA_DIAG_ERROR ||
           (diag->severity == SEMA_DIAG_WARNING && d->warnings_as_errors);
}

/* The first error of one file, or of the module if there is no path. */
static const SemaDiagnostic *driver_first_error(const Driver *d, const SemaContext *ctx, const char *path) {
    for (size_t i = 0; i < ctx->diag_count; ++i)
        if (driver_is_error(d, &ctx->diags[i]) && (!path || !strcmp(ctx->diags[i].file, path)))
            return &ctx->diags[i];
    return NULL;
}

/* A batch leaves a file with an error to the reference compiler, which has the
 * last word on it. Such an error is only a note in the serialized file, so a
 * successful run never stores an error. */
static bool driver_report(const Driver *d, SemaContext *ctx) {
    bool ok = !ctx->has_errors;
    bool quiet = d->batch && !d->json && !d->sema.dump_diag;
    for (size_t i = 0; i < ctx->diag_count; ++i) {
        SemaDiagnostic *diag = &ctx->diags[i];
        DiagSeverity severity = driver_is_error(d, diag) ? DIAG_ERROR :
            diag->severity == SEMA_DIAG_WARNING ? DIAG_WARNING : DIAG_NOTE;
        if (!diag_would_emit(d->log->engine, DIAG_CUSTOM, severity)) continue;
        if (severity == DIAG_ERROR) ok = false;
        if (quiet && !d->dia && severity != DIAG_WARNING) continue;
        DriverPosition at = driver_position(d, diag->file, diag->line, diag->col);
        driver_directive(d, &at, &ctx->arena, diag);
        driver_record(d, &at, d->batch && severity == DIAG_ERROR ? DIAG_NOTE : severity, diag->message);
        if (!quiet || severity == DIAG_WARNING) driver_print(d, &at, severity, diag->message);
    }
    return ok;
}

static bool parse_version(const char *p, uint32_t *result) {
    unsigned parts[3] = {0};
    for (unsigned i = 0; i < 3; ++i) {
        if (*p < '0' || *p > '9') return false;
        do {
            parts[i] = parts[i] * 10 + (unsigned)(*p++ - '0');
            if (parts[i] > (i ? 255u : 65535u)) return false;
        } while (*p >= '0' && *p <= '9');
        if (!*p) {
            if (!parts[0]) return false;
            *result = parts[0] << 16 | parts[1] << 8 | parts[2];
            return true;
        }
        if (*p++ != '.') return false;
    }
    return false;
}

static bool driver_target(Driver *d, const char *triple) {
    const char *os = triple;
    d->triple = NULL;
    d->vendor[0] = 0;
    if (!strncmp(triple, "arm64-", 6) || !strncmp(triple, "aarch64-", 8)) {
        os = strchr(triple, '-') + 1;
        if (!sdk_platform_from_system(os)) {
            const char *vendor = strchr(os, '-');
            if (!vendor || vendor == os) return false;
            size_t len = (size_t)(vendor - os);
            if (len >= sizeof(d->vendor) || strspn(os, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != len)
                return false;
            memcpy(d->vendor, os, len);
            d->vendor[len] = 0;
            d->triple = triple;
            os = vendor + 1;
        }
    }
    const SdkPlatform *p = sdk_platform_from_system(os);
    if (!p) return false;
    os += strcspn(os, "0123456789-");
    size_t n = strspn(os, "0123456789.");
    if (n >= 32) return false;
    if (n) {
        char ver[32];
        memcpy(ver, os, n);
        ver[n] = 0;
        if (!parse_version(ver, &d->sema.minos_ver)) return false;
    }
    d->platform = p->id;
    d->sema.target = p->id == SDK_IOS_SIM ? SEMA_TARGET_IOS_SIM : (SemaTarget)p->id;
    d->sema.target_os = p->name;
    d->sema.target_arch = "arm64";
    d->sema.target_env = p->simulator ? "simulator" : "";
    return true;
}

static bool driver_add(Driver *d, StrList *list, const char *value) {
    if (!value || !*value) return driver_error(d, NULL, "empty argument");
    return sl_push(list, value) || driver_error(d, NULL, "cannot allocate argument");
}

/* False: `a` names no plugin of macros. */
static bool driver_plugin_kind(const char *a, OnePluginKind *kind) {
    static const char *const k_names[] = {
        [ONE_PLUGIN_EXECUTABLE] = "-load-plugin-executable", [ONE_PLUGIN_LIBRARY] = "-load-plugin-library",
        [ONE_PLUGIN_RESOLVED] = "-load-resolved-plugin", [ONE_PLUGIN_PATH] = "-plugin-path",
        [ONE_PLUGIN_EXTERNAL_PATH] = "-external-plugin-path",
    };
    for (size_t i = 0; i < sizeof(k_names) / sizeof(*k_names); i++) {
        if (strcmp(a, k_names[i])) continue;
        *kind = (OnePluginKind)i;
        return true;
    }
    return false;
}

static bool driver_add_plugin(Driver *d, OnePluginKind kind, const char *text) {
    OnePlugin *more = realloc(d->plugins, (d->plugin_count + 1) * sizeof(*more));
    if (!more) return driver_error(d, NULL, "cannot allocate argument");
    d->plugins = more;
    more[d->plugin_count++] = (OnePlugin){kind, text};
    return true;
}

/* Versioned SDK names may be symlinks to an unversioned directory.
 * Prefer the top-level Version string, skipping nested target versions. */
static bool sdk_settings_version(const char *root, uint32_t *version) {
    char path[PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/SDKSettings.json", root);
    struct stat st;
    if (n < 0 || (size_t)n >= sizeof(path) || stat(path, &st) ||
        !S_ISREG(st.st_mode) || st.st_size > 1024 * 1024) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    bool found = false;
    int c, level = 0;
    while ((c = getc(f)) != EOF) {
        if (c == '{' || c == '[') ++level;
        if ((c == '}' || c == ']') && --level < 0) break;
        if (c != '"') continue;
        char token[32];
        size_t len = 0;
        while ((c = getc(f)) != EOF && c != '"') {
            if (c == '\\') {
                if (getc(f) == EOF) break;
                len = sizeof(token);
            } else if (len < sizeof(token)) token[len++] = (char)c;
        }
        if (level != 1 || len != 7 || memcmp(token, "Version", 7)) continue;
        if (fscanf(f, " : \"%31[0123456789.]", token) == 1 && getc(f) == '"')
            found = parse_version(token, version);
        break;
    }
    fclose(f);
    return found;
}

static bool sdk_path_version(const char *path, uint32_t *version) {
    const char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    const char *ver = name + strcspn(name, "0123456789");
    size_t n = strspn(ver, "0123456789.");
    char value[32];
    if (n < 2 || n > sizeof(value) || strcmp(ver + n - 1, ".sdk")) return false;
    memcpy(value, ver, n - 1);
    value[n - 1] = 0;
    return parse_version(value, version);
}

static const char *driver_image_name(const Driver *d, char name[64]) {
    const char *plat = sdk_platform(d->platform)->tag;
    snprintf(name, 64, "sdk-%s-format%u.img", plat, (unsigned)SDK_IMG_VERSION);
    return name;
}

static bool cache_sdk_file(const char *const *files, size_t count, char *out, size_t cap) {
    const char *xdg = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    char base[PATH_MAX];
    int bn = 0;
    if (xdg && *xdg) bn = snprintf(base, sizeof(base), "%s/rapid", xdg);
    else if (home && *home) bn = snprintf(base, sizeof(base), "%s/.cache/rapid", home);
    else return false;
    if (bn <= 0 || (size_t)bn >= sizeof(base)) return false;
    for (size_t j = 0; j < count; ++j) {
        int n = snprintf(out, cap, "%s/%s", base, files[j]);
        struct stat st;
        if (n > 0 && (size_t)n < cap && stat(out, &st) == 0 && S_ISREG(st.st_mode))
            return true;
    }
    return false;
}

static bool driver_sdk(Driver *d) {
    char path[PATH_MAX];
    if (d->sdk_root) {
        char root[PATH_MAX];
        struct stat st;
        if (!realpath(d->sdk_root, root) || stat(root, &st) || !S_ISDIR(st.st_mode))
            return driver_error(d, d->sdk_root, "SDK directory not found");
        if (!d->sema.sdk_ver && !sdk_settings_version(root, &d->sema.sdk_ver))
            (void)sdk_path_version(d->sdk_root, &d->sema.sdk_ver);
        const char *subdirs[] = {"/usr/include", "/System/Library/Frameworks"};
        for (int k = 0; k < 2; ++k) {
            int n = snprintf(path, sizeof(path), "%s%s", root, subdirs[k]);
            if (n < 0 || (size_t)n >= sizeof(path)) return driver_error(d, root, "SDK path too long");
            if (!stat(path, &st) && S_ISDIR(st.st_mode) &&
                !driver_add(d, k ? &d->frameworks : &d->includes, path)) return false;
        }
    }
    const char *plat = sdk_platform(d->platform)->tag;
    char table_name[64];
    snprintf(table_name, sizeof(table_name), "sdk-%s-symmap.bin", plat);
    const char *const cache_tables[] = {table_name};
    const char *const tables[] = {"ios_sim_swift_sdk_full.bin", "ios_sim_swift_sdk.bin"};
    if (!d->sema.sdk_table_path &&
        (cache_sdk_file(cache_tables, 1, d->table_path, sizeof(d->table_path)) ||
         (d->platform == SDK_IOS_SIM && beside_compiler(tables, 2, d->table_path, sizeof(d->table_path)))))
        d->sema.sdk_table_path = d->table_path;
    char name[64];
    const char *const images[] = {driver_image_name(d, name)};
    if (!d->sema.one.sdk_image &&
        (cache_sdk_file(images, 1, d->image_path, sizeof(d->image_path)) ||
         beside_compiler(images, 1, d->image_path, sizeof(d->image_path))))
        d->sema.one.sdk_image = d->image_path;
    return true;
}

static bool is_diag_option(const char *s) {
    return !strcmp(s, "--diagnostics-format") || !strcmp(s, "-diagnostic-format") ||
           !strcmp(s, "-diagnostic-style") || !strcmp(s, "--diagnostic-format");
}

static bool wants_json(size_t count, char *const *args) {
    for (size_t i = 1; i < count && strcmp(args[i], "--"); ++i) {
        if (!strcmp(args[i], "--json") || !strcmp(args[i], "--diagnostics-format=json") ||
            !strcmp(args[i], "-diagnostic-style=json") || !strcmp(args[i], "--json-diagnostics") ||
            (is_diag_option(args[i]) && i + 1 < count && !strcmp(args[i + 1], "json"))) return true;
    }
    return false;
}

/* --one=<mode>, --one-open=<capability>[,...], --one-report=<file>: the sole compilation path. */
static bool driver_one_option(Driver *d, const char *a) {
    SemaOneOptions *o = &d->sema.one;
    if (!strncmp(a, "--one-report=", 13)) {
        o->report = a + 13;
        return a[13] || driver_error(d, NULL, "missing path in '%s'", a);
    }
    if (!strncmp(a, "--one-open=", 11)) {
        char *names = strdup(a + 11), *rest = names, *name;
        bool ok = names != NULL;
        while (ok && (name = strsep(&rest, ",")) != NULL) ok = driver_add(d, &d->one_open, name);
        free(names);
        return ok;
    }
    if (!strcmp(a, "--one-verify-each")) {
        o->verify_each = true;
        return true;
    }
    if (!strcmp(a, "--one=only") || !strcmp(a, "--one=auto")) {
        o->mode = SEMA_ONE_ONLY;
        return true;
    }
    if (!strcmp(a, "--one=off") || !strcmp(a, "--one=shadow"))
        return driver_error(d, NULL, "legacy compilation path has been removed: '%s'", a);
    return driver_error(d, NULL, "unknown argument: '%s'", a);
}

/* ---- Features ----
 * What `-print-supported-features` of the stock compiler 6.4.4 lists: those that language mode 6 turns on, other upcoming
 * ones, and experimental ones. */
static const char *const k_features_of_6[] = {
    "ConciseMagicFile", "ForwardTrailingClosures", "StrictConcurrency", "BareSlashRegexLiterals",
    "DeprecateApplicationMain", "ImportObjcForwardDeclarations", "DisableOutwardActorInference",
    "IsolatedDefaultValues", "GlobalConcurrency", "InferSendableFromCaptures", "ImplicitOpenExistentials",
    "RegionBasedIsolation", "DynamicActorIsolation", "NonfrozenEnumExhaustivity",
    "GlobalActorIsolatedTypesUsability",
};
static const char *const k_later_features[] = {
    "ExistentialAny", "InternalImportsByDefault", "MemberImportVisibility", "InferIsolatedConformances",
    "NonisolatedNonsendingByDefault", "ImmutableWeakCaptures",
};
static const char *const k_experimental_features[] = {
    "MacrosOnImports", "DeferredCodeGen", "MoveOnlyClasses", "NoImplicitCopy", "OldOwnershipOperatorSpellings",
    "MoveOnlyEnumDeinits", "MoveOnlyTuples", "MoveOnlyPartialReinitialization", "ConsumeSelfInDeinit",
    "AccessLevelOnImport", "NoExplicitNonIsolated", "LayoutStringValueWitnesses",
    "LayoutStringValueWitnessesInstantiation", "OpaqueTypeErasure", "ReferenceBindings", "BuiltinModule",
    "PlaygroundExtendedCallbacks", "RawLayout", "Embedded", "Volatile", "SuppressedAssociatedTypes",
    "StructLetDestructuring", "LifetimeDependence", "StaticExclusiveOnly", "ManualOwnership",
    "ClosureIsolation", "ObjCImplementationWithResilientStorage", "Sensitive", "DebugDescriptionMacro",
    "Extern", "SafeInteropWrappers", "SafeInteropWrappersNullAsEmptySpan", "AssumeResilientCxxTypes",
    "ImportNonPublicCxxMembers", "ImportCxxMembersLazily", "CoroutineAccessors", "AddressableParameters",
    "AddressableTypes", "CustomAvailability", "ConcurrencySyntaxSugar", "CompileTimeValues",
    "LiteralExpressions", "ClosureBodyMacro", "AllowRuntimeSymbolDeclarations", "Lifetimes",
    "PreInverseGenericsExcept", "ImportMacroAliases", "SwiftRuntimeAvailability", "StandaloneSwiftAvailability",
    "EmbeddedDynamicExclusivity", "TypedAllocation", "CheckImplementationOnly", "EnforceSPIOperatorGroup",
    "Reparenting", "UnderscoreOwned", "StrictAccessControl",
};

static bool is_listed(const char *name, const char *const *list, size_t count) {
    for (size_t i = 0; i < count; ++i) if (!strcmp(name, list[i])) return true;
    return false;
}
#define IS_LISTED(name, list) is_listed(name, list, sizeof(list) / sizeof(*(list)))

static void driver_drop_feature(Driver *d, const char *name) {
    StrList *on = &d->features;
    size_t kept = 0;
    for (size_t i = 0; i < on->count; ++i) {
        if (!strcmp(on->items[i], name)) free(on->items[i]);
        else on->items[kept++] = on->items[i];
    }
    on->count = kept;
    if (on->items) on->items[kept] = NULL;
}

/* One word of `-enable-` or `-disable-upcoming-feature` or the same with `experimental`. As in the stock compiler the last
 * word about a feature counts, either kind of flag turns on an upcoming one, and nothing is said about a name that no
 * feature has or an experimental one that is given as an upcoming one. */
static bool driver_feature(Driver *d, const char *text, bool enable, bool upcoming) {
    char name[128];
    size_t length = strcspn(text, ":=");
    if (length >= sizeof(name)) return true;
    memcpy(name, text, length);
    name[length] = 0;
    const char *mode = text[length] ? text + length + 1 : NULL;
    /* Each one defines a name of its own. */
    if (!strcmp(name, "AvailabilityMacro") && mode && !upcoming) return !enable || driver_add(d, &d->features, text);
    if (!strcmp(name, "StrictConcurrency") && mode && text[length] == '=') {
        if (strcmp(mode, "complete") && strcmp(mode, "targeted") && strcmp(mode, "minimal")) return true;
        enable = enable && !strcmp(mode, "complete");
        mode = NULL;
    }
    const bool known = IS_LISTED(name, k_features_of_6) || IS_LISTED(name, k_later_features) ||
                       (!upcoming && IS_LISTED(name, k_experimental_features));
    if (!known || (mode && enable)) return true; /* `name:migrate` only asks for warnings */
    driver_drop_feature(d, name);
    return !enable || driver_add(d, &d->features, name);
}

/* After all options, since the language mode may come last. */
static bool driver_settle_features(Driver *d) {
    if (d->strict_concurrency) {
        driver_drop_feature(d, "StrictConcurrency");
        if (!strcmp(d->strict_concurrency, "complete") && !driver_add(d, &d->features, "StrictConcurrency")) return false;
    }
    /* These warnings do not exist yet. Where they are errors, silence would let a program through that has to fail. */
    if (d->warnings_as_errors && !d->ignore_warnings && d->sema.language_mode != 6 && d->strict_concurrency &&
        strcmp(d->strict_concurrency, "minimal"))
        return driver_error(d, NULL, "not supported yet: '-strict-concurrency=%s' with '-warnings-as-errors' before language "
                            "mode 6, because the warnings about data races are not reported", d->strict_concurrency);
    if (d->sema.language_mode != 6) return true;
    for (size_t i = 0; i < sizeof(k_features_of_6) / sizeof(*k_features_of_6); ++i) {
        const char *name = k_features_of_6[i];
        size_t before = d->features.count;
        driver_drop_feature(d, name);
        if (before == d->features.count || !strcmp(name, "StrictConcurrency") || d->ignore_warnings) continue;
        char message[256];
        snprintf(message, sizeof(message), "upcoming feature '%s' already enabled as of the Swift 6 language mode", name);
        driver_diag(d, "<unknown>", 1, 1, DIAG_WARNING, message);
    }
    return true;
}

/* Nothing of C++ is imported yet; `off` is what a build without the option has. */
static bool driver_cxx_mode(Driver *d, const char *mode) {
    if (!strcmp(mode, "off")) return true;
    const char *const modes[] = {"default", "swift-5.9", "swift-6", "upcoming-swift"};
    for (size_t i = 0; i < sizeof(modes)/sizeof(*modes); ++i)
        if (!strcmp(mode, modes[i]))
            return driver_error(d, NULL, "C++ interoperability is not supported: '-cxx-interoperability-mode=%s'", mode);
    return driver_error(d, NULL, "invalid value '%s' in '-cxx-interoperability-mode=%s'", mode, mode);
}

/* Refuses what the importer does not know, and tells the search for modules about the paths. */
static bool driver_c_options(Driver *d) {
    Arena arena;
    arena_init(&arena, 1024);
    CoOptions options;
    const char *why = NULL;
    bool ok = co_read(&arena, (const char *const *)d->c_args.items, (uint32_t)d->c_args.count, &options, &why) ||
              driver_error(d, NULL, "%s", why);
    for (uint32_t i = 0; ok && i < options.dirs.count; ++i) {
        const CoDir *dir = &options.dirs.items[i];
        if (dir->group != CO_QUOTE && !dir->header_map)
            ok = driver_add(d, dir->framework ? &d->frameworks : &d->includes, dir->path);
    }
    for (uint32_t i = 0; ok && i < options.module_maps.count; ++i)
        ok = driver_add(d, &d->modulemaps, options.module_maps.items[i]);
    arena_free(&arena);
    return ok;
}

static bool driver_settle_instruments(Driver *d) {
    char triple[64], wrong[256];
    const uint32_t v = d->sema.minos_ver;
    const bool sim = sdk_platform(d->platform)->simulator;
    snprintf(triple, sizeof(triple), "%s%s%u.%u%s", ask_target_prefix(), sdk_system_name(d->platform), v >> 16,
             v >> 8 & 0xff, sim ? "-simulator" : "");
    if (instrument_settle(&d->sema.one.instrument, d->triple ? d->triple : triple, !sim && d->platform != PLATFORM_MACOS, wrong,
                          sizeof(wrong))) return true;
    return driver_error(d, NULL, "%s", wrong);
}

/* ---- Options ----
 * compiler/driver_options.def has a line for every option; here is what those that count set. */
typedef struct {
    unsigned long jobs, threads;    /* of -j and of -num-threads */
    bool threads_given;
    bool whole, batches;            /* -whole-module-optimization, -enable-batch-mode: the last word about each */
    bool frontend;                  /* the words come from -Xfrontend */
    bool wrong;                     /* something was said about an option, and the rest is still to be looked at */
} DriverParse;

/* The message and whose it is: the stock driver says `error: `, its frontend `<unknown>:0: error: `. */
static const char *driver_blame(const DriverParse *p) { return p->frontend ? "<unknown>" : NULL; }

static bool driver_number(const Driver *d, const DriverParse *p, const OptionWord *w, unsigned long *out) {
    char *end = NULL;
    errno = 0;
    *out = strtoul(w->value, &end, 10);
    if (!errno && isdigit((unsigned char)*w->value) && !*end && *out <= INT_MAX) return true;
    return driver_error(d, driver_blame(p), "invalid value '%s' in '%s'", w->value, w->row->name);
}

static bool is_identifier(const char *s) {
    if (isdigit((unsigned char)*s) || !*s) return false;
    for (; *s; ++s) if (!isalnum((unsigned char)*s) && *s != '_' && (unsigned char)*s < 0x80) return false;
    return true;
}

/* A flag of -D is a name. One with a value is let through as stock does: the condition X is then not true. */
static bool driver_define(Driver *d, DriverParse *p, const char *flag) {
    if (strchr(flag, '=')) {
        char text[1024];
        snprintf(text, sizeof(text), "conditional compilation flags do not have values in Swift; they are either present or "
                 "absent (rather than '%s')", flag);
        driver_diag(d, driver_blame(p), 1, 1, DIAG_WARNING, text);
    } else if (!is_identifier(flag)) {
        driver_error(d, driver_blame(p), "conditional compilation flags must be valid Swift identifiers (rather than '%s')", flag);
        p->wrong = true;
        return true;
    }
    return driver_add(d, &d->defines, flag);
}

static bool driver_language(Driver *d, const DriverParse *p, const OptionWord *w) {
    (void)p;
    if (!strcmp(w->value, "4") || !strcmp(w->value, "4.2")) {
        d->sema.language_mode = 4;
        d->sema.language_mode_minor = w->value[1] == '.' ? 2 : 0;
        return true;
    }
    if (!strcmp(w->value, "5") || !strcmp(w->value, "6")) {
        d->sema.language_mode = (uint32_t)(*w->value - '0');
        d->sema.language_mode_minor = 0;
        return true;
    }
    driver_error(d, "<unknown>", "invalid value '%s' in '%s %s'", w->value, w->text, w->value);
    driver_diag(d, "<unknown>", 1, 1, DIAG_NOTE, "valid arguments to '-language-mode' are '4', '4.2', '5', '6'");
    return false;
}

static bool driver_style(Driver *d, const OptionWord *w) {
    if (!strcmp(w->value, "json")) d->json = true;
    else if (!strcmp(w->value, "llvm") || !strcmp(w->value, "swift") || !strcmp(w->value, "text")) d->json = false;
    else return driver_error(d, "<unknown>", "unsupported argument '%s' to option '%s'", w->value, w->row->name);
    return true;
}

static bool driver_version_value(Driver *d, const OptionWord *w, uint32_t *to) {
    return parse_version(w->value, to) || driver_error(d, NULL, "invalid version '%s' for '%s'", w->value, w->row->name);
}

static bool driver_map(Driver *d, const DriverParse *p, const OptionWord *w, StrList *maps) {
    if (!one_path_map_ok(w->value))
        return driver_error(d, driver_blame(p), "values for '%s' must be in the format 'original=remapped', but '%s' was provided",
                            w->row->name, w->value);
    return driver_add(d, maps, w->value);
}

static bool driver_named_feature(Driver *d, const char *name) {
    driver_drop_feature(d, name);
    return driver_add(d, &d->features, name);
}

/* What one option of the action TAKE does. The later of two that say the same thing wins, since each only sets a field. */
static bool driver_take(Driver *d, DriverParse *p, const OptionWord *w) {
    SemaOptions *o = &d->sema;
    const char *v = w->value;
    char wrong[256];
    switch ((OptionId)w->row->id) {
    case OPTION_NONE: case OPTION_ID_COUNT: break;
    /* what is made */
    case OPTION_OBJECT: d->compile = true; return true;
    case OPTION_TYPECHECK: d->typecheck = o->strict_tc = true; return true;
    case OPTION_OUT: d->out = v; return true;
    case OPTION_MAP: d->map_path = v; return true;
    case OPTION_WORK: d->folder = v; return true;
    case OPTION_MODULE: d->emit_module = true; return true;
    case OPTION_MODULE_PATH: d->emit_module = true; d->module = v; return true;
    case OPTION_RAPIDMOD: d->module = v; return true;
    case OPTION_INTERFACE: d->emit_interface = true; return true;
    case OPTION_INTERFACE_PATH: d->emit_interface = true; d->interface = v; return true;
    case OPTION_SYMBOLS: d->emit_symbols = true; return true;
    case OPTION_SYMBOLS_DIR: d->emit_symbols = true; d->symbol_dir = v; return true;
    case OPTION_SYMBOLS_PATH: d->emit_symbols = true; d->symbols = v; return true;
    case OPTION_HEADER: d->emit_header = true; return true;
    case OPTION_HEADER_PATH: d->header = v; return true;
    case OPTION_DIA_PATH: d->dia = v; return true;
    /* how it is made */
    case OPTION_LEVEL_NONE: d->optimization = OPT_NONE; return true;
    case OPTION_LEVEL_SPEED: d->optimization = OPT_SPEED; return true;
    case OPTION_LEVEL_SIZE: d->optimization = OPT_SIZE; return true;
    case OPTION_DEBUG: d->debug = d->debug_variables = true; return true;
    case OPTION_DEBUG_LINES: d->debug = true; d->debug_variables = false; return true;
    case OPTION_DEBUG_NONE: d->debug = d->debug_variables = false; return true;
    case OPTION_TESTING: o->enable_testing = true; return true;
    case OPTION_LIBRARY: d->library = true; return true;
    case OPTION_EXTENSION: o->one.app_extension = true; return true;
    case OPTION_ALLOWABLE_CLIENT: return driver_add(d, &d->allowable_clients, v);
    case OPTION_EVOLUTION: d->library_evolution = true; return true;
    case OPTION_NO_EVOLUTION: d->library_evolution = false; return true;
    case OPTION_NAME: o->module_name = v; return true;
    case OPTION_ENTRY: o->one.entry_name = v; return true;
    case OPTION_PACKAGE: o->package_name = v; return true;
    case OPTION_TARGET:
        d->asked_target = v;
        return driver_target(d, v) || driver_error(d, NULL, "unsupported target '%s'", v);
    case OPTION_SDK: d->sdk_root = v; return true;
    case OPTION_INSTRUMENT:
        switch (instrument_take(&o->one.instrument, w->text, wrong, sizeof(wrong))) {
        case INSTRUMENT_TAKEN: return true;
        case INSTRUMENT_WRONG: return driver_error(d, NULL, "%s", wrong);
        case INSTRUMENT_OTHER: break;
        }
        break;
    /* the language */
    case OPTION_LANGUAGE: return driver_language(d, p, w);
    case OPTION_UPCOMING: return driver_feature(d, v, true, true);
    case OPTION_NO_UPCOMING: return driver_feature(d, v, false, true);
    case OPTION_EXPERIMENTAL: return driver_feature(d, v, true, false);
    case OPTION_NO_EXPERIMENTAL: return driver_feature(d, v, false, false);
    case OPTION_CONCURRENCY:
        d->strict_concurrency = v;
        return !strcmp(v, "complete") || !strcmp(v, "targeted") || !strcmp(v, "minimal") ||
               driver_error(d, "<unknown>", "invalid value '%s' in '%s'", v, w->text);
    case OPTION_MEMORY: return driver_named_feature(d, "StrictMemorySafety");
    case OPTION_SLASH: return driver_named_feature(d, "BareSlashRegexLiterals");
    case OPTION_ISOLATION:
        o->one.default_main_actor = !strcmp(v, "MainActor");
        return o->one.default_main_actor || !strcmp(v, "nonisolated") ||
               driver_error(d, "<unknown>", "invalid value '%s' in '-default-isolation %s'", v, v);
    case OPTION_DEFINE: return driver_define(d, p, v);
    /* where things are found */
    case OPTION_IMPORTS: return driver_add(d, &d->module_dirs, v) && driver_add(d, &d->includes, v);
    case OPTION_IMPORT_MODULE:
        if (!*v) return driver_error(d, driver_blame(p), "invalid value '%s' in '-import-module'", v);
        for (size_t i = 0; i < d->implicit_imports.count; ++i)
            if (!strcmp(d->implicit_imports.items[i], v)) return true;
        return driver_add(d, &d->implicit_imports, v);
    case OPTION_IMPORT_UNDERLYING_MODULE:
        o->one.import_underlying_module = true;
        return true;
    case OPTION_MODULE_ALIAS: {
        const char *eq = strchr(v, '=');
        if (!eq || eq == v || !eq[1] || strchr(eq + 1, '='))
            return driver_error(d, driver_blame(p), "invalid value '%s' in '-module-alias'; expected Alias=Real", v);
        const size_t alen = (size_t)(eq - v);
        for (size_t i = 0; i < d->module_aliases.count; ++i) {
            const char *have = d->module_aliases.items[i];
            if (!strncmp(have, v, alen) && have[alen] == '=') {
                if (!strcmp(have + alen + 1, eq + 1)) return true;
                return driver_error(d, driver_blame(p), "duplicate module alias '%.*s'", (int)alen, v);
            }
        }
        return driver_add(d, &d->module_aliases, v);
    }
    case OPTION_INCLUDES: return driver_add(d, &d->includes, v);
    case OPTION_FRAMEWORKS: return driver_add(d, &d->frameworks, v);
    case OPTION_BRIDGE: o->bridging_header = v; return true;
    case OPTION_CC: return driver_add(d, &d->c_args, v);
    case OPTION_PLUGIN: {
        OnePluginKind kind;
        return driver_plugin_kind(w->row->name, &kind) && driver_add_plugin(d, kind, v);
    }
    case OPTION_NO_SANDBOX: o->one.plugins_unconfined = true; return true;
    case OPTION_CXX_MODE: return driver_cxx_mode(d, v);
    case OPTION_MODULE_MAP: return driver_add(d, &d->modulemaps, v);
    /* What is linked. The driver says it to the linker, for which there is no job yet; the frontend writes it into objects. */
    case OPTION_LIB: return !p->frontend || driver_add(d, &d->libraries, v);
    case OPTION_FRAMEWORK: return !p->frontend || driver_add(d, &d->link_frameworks, v);
    /* paths in records */
    case OPTION_FILE_MAP: return driver_map(d, p, w, &d->file_maps);
    case OPTION_DEBUG_MAP: return driver_map(d, p, w, &d->debug_maps);
    case OPTION_COVERAGE_MAP: return driver_map(d, p, w, &d->coverage_maps);
    case OPTION_FOLDER: o->one.paths.compilation_dir = v; return true;
    /* messages */
    case OPTION_WARNINGS_ARE_ERRORS: d->warnings_as_errors = true; return true;
    case OPTION_WARNINGS_ARE_WARNINGS: d->warnings_as_errors = false; return true;
    case OPTION_NO_WARNINGS: d->ignore_warnings = true; return true;
    case OPTION_WARN_LONG: {
        unsigned long ms;
        return driver_number(d, p, w, &ms);
    }
    case OPTION_JSON: d->json = true; return true;
    case OPTION_STYLE: return driver_style(d, w);
    /* how the driver works */
    case OPTION_JOBS:
        return driver_number(d, p, w, &p->jobs) && (p->jobs || driver_error(d, NULL, "invalid value '%s' in '-j'", v));
    case OPTION_WHOLE: p->whole = true; return true;
    case OPTION_NOT_WHOLE: p->whole = false; return true;
    case OPTION_BATCHES: p->batches = true; return true;
    case OPTION_NO_BATCHES: p->batches = false; return true;
    case OPTION_THREADS: p->threads_given = true; return driver_number(d, p, w, &p->threads);
    case OPTION_TWICE: d->check_twice = true; return true;
    case OPTION_HELP: d->help = true; return true;
    case OPTION_VERSION: d->version = true; return true;
    case OPTION_TARGET_INFO: d->target_info = true; return true;
    case OPTION_XFRONTEND: return driver_add(d, &d->frontend_args, v);
    case OPTION_FILELIST:
        if (driver_read_list(v, &d->sources, wrong, sizeof(wrong))) return driver_add(d, &d->arg_files, v);
        return driver_error(d, NULL, "%s", wrong);
    /* our own */
    case OPTION_ONE: return driver_one_option(d, w->text);
    case OPTION_ONCE: d->once = true; return true;
    case OPTION_STRICT_TC: o->strict_tc = true; return true;
    case OPTION_NO_DSL: o->disable_swiftui_dsl = true; return true;
    case OPTION_CACHE_READ: d->cache_readonly = true; return true;
    case OPTION_CACHE_STATS: d->cache_stats = true; return true;
    case OPTION_CACHE_DIR: d->cache_dir = v; return true;
    case OPTION_DUMP: o->dump_diag = true; return true;
    case OPTION_SDK_VERSION: return driver_version_value(d, w, &o->sdk_ver);
    case OPTION_MIN_OS: return driver_version_value(d, w, &o->minos_ver);
    case OPTION_IMPORT_RAPIDMOD:
        for (size_t i = 0; i < d->imports.count; ++i) if (!strcmp(d->imports.items[i], v)) return true;
        return driver_add(d, &d->imports, v);
    case OPTION_SDK_TABLE: o->sdk_table_path = v; return true;
    case OPTION_SDK_IMAGE: o->one.sdk_image = v; return true;
    case OPTION_MODULE_IMAGE: return driver_add(d, &d->module_images, v);
    case OPTION_IMAGE_OUT: case OPTION_SURVEY_IMAGE:
        if (d->image_out && d->image.survey != (w->row->id == OPTION_SURVEY_IMAGE))
            return driver_error(d, NULL, "a survey cannot also emit a module image");
        d->image_out = v;
        d->image.survey = w->row->id == OPTION_SURVEY_IMAGE;
        return true;
    case OPTION_BATCH: d->batch = v; return true;
    case OPTION_AUDIT: d->audit = v; return true;
    }
    return driver_error(d, NULL, "option '%s' has a line in driver_options.def and no case in driver_take", w->text);
}

/* Whether a word belongs in the key of the build cache. All does, except what has no effect and what only says where
 * results go, how they are told, and how fast: a new option that nobody thinks of costs a miss, never a stale object. */
static bool driver_in_key(const OptionWord *w) {
    if (w->row->action == OPTION_IDLE) return false;
    switch ((OptionId)w->row->id) {
    case OPTION_OUT: case OPTION_MAP: case OPTION_BATCHES: case OPTION_NO_BATCHES: case OPTION_OBJECT: case OPTION_JOBS: case OPTION_THREADS: case OPTION_BATCH: case OPTION_JSON:
    case OPTION_STYLE: case OPTION_DUMP: case OPTION_DIA_PATH: case OPTION_CACHE_DIR: case OPTION_CACHE_READ:
    case OPTION_CACHE_STATS: case OPTION_MODULE: case OPTION_MODULE_PATH: case OPTION_RAPIDMOD: case OPTION_INTERFACE:
    case OPTION_INTERFACE_PATH: case OPTION_SYMBOLS: case OPTION_SYMBOLS_DIR: case OPTION_SYMBOLS_PATH: case OPTION_HEADER:
    case OPTION_HEADER_PATH: case OPTION_IMAGE_OUT: case OPTION_XFRONTEND: case OPTION_FILELIST: case OPTION_WARN_LONG: return false;
    default: return true;
    }
}

static bool driver_words(Driver *d, DriverParse *p, char *const *words, size_t count, unsigned where) {
    for (size_t at = 0; at < count && !d->help;) {
        const size_t first = at;
        if ((where & OPTION_OWN) && !strcmp(words[at], "--")) { /* inputs, whatever they look like */
            while (++at < count) if (!driver_add(d, &d->sources, words[at])) return false;
            break;
        }
        OptionWord w;
        OptionAnswer answer = option_next(words, count, &at, where, &w);
        if (answer == OPTION_UNKNOWN && where == (OPTION_DRIVER | OPTION_OWN)) {
            const char *joined;
            const OptionRow *row = option_find(w.text, OPTION_FRONTEND, &joined);
            if (row) { /* as in stock: the word goes on, and a value behind it is an input */
                char text[512];
                snprintf(text, sizeof(text), "save unknown driver flag %s as additional swift-frontend flag", w.text);
                driver_diag(d, NULL, 1, 1, DIAG_WARNING, text);
                if (!driver_add(d, &d->frontend_args, w.text)) return false;
                continue;
            }
        }
        if (answer == OPTION_UNKNOWN) return driver_error(d, driver_blame(p), "unknown argument: '%s'", w.text);
        if (answer == OPTION_NO_VALUE) {
            if (p->frontend) return driver_error(d, "<unknown>", "missing argument value for '%s', expected %d argument(s)", w.text,
                                                 w.row->form == OPTION_PAIR ? 2 : 1);
            return driver_error(d, NULL, "missing argument value for '%s'", w.text);
        }
        if (answer == OPTION_INPUT) {
            if (!driver_add(d, &d->sources, w.text)) return false;
            continue;
        }
        if (w.row->action == OPTION_REFUSE)
            return driver_error(d, driver_blame(p), "option '%s' is not supported yet%s%s", w.row->name, *w.row->why ? ": " : "", w.row->why);
        if (w.row->action == OPTION_TAKE && !driver_take(d, p, &w)) return false;
        for (size_t i = first; i < at && driver_in_key(&w); ++i)
            if (!sl_push(&d->key_words, words[i])) d->key_incomplete = true;
    }
    return true;
}

/* The last mode flag wins. A thread count changes the output partition only. */
static bool driver_settle_modes(Driver *d, const DriverParse *p) {
    if (!p->whole || d->typecheck) return true;
    if (p->batches) driver_diag(d, NULL, 1, 1, DIAG_WARNING, "ignoring '-enable-batch-mode' because "
                                "'-whole-module-optimization' was also specified");
    d->sema.one.whole_module = true;
    d->sema.one.split_objects = p->threads != 0 || d->batch != NULL;
    return true;
}

static bool driver_parse(Driver *d, size_t count, char *const *args) {
    DriverParse p = {0};
    d->sema.one.mode = SEMA_ONE_ONLY;
    d->json = wants_json(count, args);
    driver_target(d, "ios-simulator");
    if (!driver_words(d, &p, args + 1, count - 1, OPTION_DRIVER | OPTION_OWN)) return false;
    p.frontend = true; /* the stock driver puts these behind its own */
    if (!driver_words(d, &p, d->frontend_args.items, d->frontend_args.count, OPTION_FRONTEND)) return false;
    if (!d->one_open.count && !driver_add(d, &d->one_open, "all")) return false;
    /* Stock has files compiled by jobs, or in a whole module by threads. Here both are processes, so the larger counts. */
    d->jobs = (unsigned)(p.jobs > p.threads ? p.jobs : p.threads);
    if (!d->jobs) d->jobs = p.threads_given ? 1 : 2;
    return d->help || (!p.wrong && driver_settle_modes(d, &p) && driver_c_options(d) && driver_settle_instruments(d) && driver_settle_features(d));
}

/* Lightweight module context lifecycle for the sole one/ compilation path. */
static void driver_ctx_init(SemaContext *ctx, const SemaOptions *opts) {
    memset(ctx, 0, sizeof(*ctx));
    arena_init(&ctx->arena, 65536);
    if (opts) ctx->opts = *opts;
    if (!ctx->opts.module_name) ctx->opts.module_name = "Main";
    if (!ctx->opts.minos_ver) ctx->opts.minos_ver = ctx->opts.target == SEMA_TARGET_MACOS ? (15u << 16) : (26u << 16);
    if (!ctx->opts.sdk_ver) ctx->opts.sdk_ver = (27u << 16) | (3u << 8);
    const SdkPlatform *platform = sdk_platform(ctx->opts.target ? ctx->opts.target : SDK_IOS_SIM);
    if (!ctx->opts.target_os) ctx->opts.target_os = platform->name;
    if (!ctx->opts.target_arch) ctx->opts.target_arch = "arm64";
    if (!ctx->opts.target_env) ctx->opts.target_env = platform->simulator ? "simulator" : "";
    if (ctx->opts.sdk_table_path && ctx->opts.sdk_table_path[0]) {
        ctx->sdk_v2 = sdk_v2_open(ctx->opts.sdk_table_path);
        if (ctx->sdk_v2) ctx->sdk_is_v2 = true;
        else ctx->sdk = sdk_open(ctx->opts.sdk_table_path);
    }
    if (ctx->opts.import_count > 0 && ctx->opts.import_rapidmods) {
        ctx->imports = calloc(ctx->opts.import_count, sizeof(*ctx->imports));
        for (size_t i = 0; ctx->imports && i < ctx->opts.import_count; ++i) {
            RMod *rm = rmod_open(ctx->opts.import_rapidmods[i]);
            if (rm) ctx->imports[ctx->import_count++] = rm;
        }
    }
}

static void driver_ctx_free(SemaContext *ctx) {
    if (!ctx) return;
    sema_one_close(ctx);
    for (size_t i = 0; i < ctx->file_count; ++i) free(ctx->files[i].src);
    free(ctx->files);
    for (size_t i = 0; i < ctx->import_count; ++i) rmod_close(ctx->imports[i]);
    free(ctx->imports);
    if (ctx->sdk_v2) sdk_v2_close(ctx->sdk_v2);
    if (ctx->sdk) sdk_close(ctx->sdk);
    free(ctx->diags);
    arena_free(&ctx->arena);
    memset(ctx, 0, sizeof(*ctx));
}

static void driver_ctx_add_diag(SemaContext *ctx, SemaDiagSeverity sev, const char *file,
                                uint32_t line, uint32_t col, const char *fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (ctx->diag_count == ctx->diag_cap) {
        size_t ncap = ctx->diag_cap ? ctx->diag_cap * 2 : 16;
        SemaDiagnostic *grown = realloc(ctx->diags, ncap * sizeof(*grown));
        if (!grown) return;
        ctx->diags = grown;
        ctx->diag_cap = ncap;
    }
    ctx->diags[ctx->diag_count++] = (SemaDiagnostic){
        .severity = sev,
        .file = file ? arena_copy_cstr(&ctx->arena, file) : "<unknown>",
        .line = line,
        .col = col,
        .message = arena_copy_cstr(&ctx->arena, buf),
    };
    if (sev == SEMA_DIAG_ERROR) ctx->has_errors = true;
}

static bool driver_ctx_sdk_has_module(const SemaContext *ctx, const char *mod) {
    if (!mod || !*mod) return false;
    if (!strcmp(mod, "Swift")) return true;
    if (ctx->sdk_v2 && sdk_v2_find_module(ctx->sdk_v2, mod, NULL)) return true;
    if (ctx->sdk && sdk_swift_find_module(ctx->sdk, mod, NULL)) return true;
    return false;
}

static bool driver_ctx_load_inputs(SemaContext *ctx, const char *const *paths, size_t count, bool need_ast) {
    ctx->files = calloc(count ? count : 1, sizeof(*ctx->files));
    if (!ctx->files) return false;
    ctx->file_count = count;
    bool all_ok = true;
    for (size_t i = 0; i < count; ++i) {
        SemaFile *sf = &ctx->files[i];
        sf->path = arena_copy_cstr(&ctx->arena, paths[i]);
        FILE *f = fopen(paths[i], "rb");
        if (!f) {
            driver_ctx_add_diag(ctx, SEMA_DIAG_ERROR, paths[i], 1, 1, "cannot open file: %s", strerror(errno));
            all_ok = false;
            continue;
        }
        struct stat st;
        if (fstat(fileno(f), &st) != 0 || st.st_size < 0 || (uint64_t)st.st_size > UINT32_MAX) {
            fclose(f);
            driver_ctx_add_diag(ctx, SEMA_DIAG_ERROR, paths[i], 1, 1, "invalid source size");
            all_ok = false;
            continue;
        }
        size_t n = (size_t)st.st_size;
        char *buf = malloc(n + 1);
        if (!buf || (n > 0 && fread(buf, 1, n, f) != n)) {
            free(buf);
            fclose(f);
            driver_ctx_add_diag(ctx, SEMA_DIAG_ERROR, paths[i], 1, 1, "cannot read file");
            all_ok = false;
            continue;
        }
        fclose(f);
        buf[n] = '\0';
        sf->src = buf;
        sf->src_len = (uint32_t)n;
        sf->parsed = true;
        ctx->parsed_count++;
    }
    if (!need_ast || !count) return all_ok;
    StrView *sources = ARENA_ALLOC_N(&ctx->arena, StrView, count);
    if (!sources) return false;
    for (size_t i = 0; i < count; ++i)
        sources[i] = ctx->files[i].src ? sv_make(ctx->files[i].src, ctx->files[i].src_len) : sv_empty();
    const OperatorTable *operators = parse_operator_table(&ctx->arena, sources, (uint32_t)count);
    for (size_t i = 0; i < count; ++i) {
        SemaFile *sf = &ctx->files[i];
        if (!sf->src) continue;
        sf->ast = parse_source_file_with(&ctx->arena, sf->src, sf->src_len, operators, &sf->parse_res);
        sf->parsed = sf->ast && sf->parse_res.ok;
    }
    return all_ok;
}

/* Each worker inherits the same resolved context. No emission setting is
 * process-wide for library users of the object writer. */
static const Driver *active_driver;
static const SemaContext *active_module;

bool me_prepare_output(MeBuilder *m, const char *path, uint32_t *platform,
                       uint32_t *minos, uint32_t *sdk) {
    (void)path;
    const Driver *d = active_driver;
    const SemaContext *ctx = active_module;
    if (!d || !ctx) return true;
    if (!me_ok(m)) return false;
    /* Multiple source files may request the same synthesized runtime
     * helper. Coalesce definitions while preserving references and locals. */
    for (size_t i = 0; i < m->nsyms; ++i) {
        MeSym *s = &m->syms[i];
        if (s->is_ext && s->sec_idx >= 0 && !strncmp(s->name, "_rapidc_", 8))
            s->is_weak_def = true;
    }
    *platform = d->platform;
    *minos = ctx->opts.minos_ver;
    *sdk = ctx->opts.sdk_ver;
    for (size_t i = 0; i < d->libraries.count; ++i)
        if (!me_add_library(m, d->libraries.items[i])) return false;
    for (size_t i = 0; i < d->link_frameworks.count; ++i)
        if (!me_add_framework(m, d->link_frameworks.items[i])) return false;
    return true;
}

typedef struct ReasonBucket {
    char     key[192];
    uint32_t count;
} ReasonBucket;

static void normalize_reason(const char *src, char *dst, size_t cap) {
    /* Collapse per-file/per-line/per-symbol specifics for cleaner audit grouping */
    if (strncmp(src, "parse error", 11) == 0) {
        snprintf(dst, cap, "parse error");
        return;
    }
    const char *colon = strchr(src, ':');
    const char *quote = strchr(src, '\'');
    if (quote && (!colon || quote < colon)) {
        size_t n = (size_t)(quote - src);
        while (n > 0 && src[n - 1] == ' ') n--;
        if (n >= cap) n = cap - 1;
        memcpy(dst, src, n);
        dst[n] = '\0';
        return;
    }
    if (strncmp(src, "unresolved type layout in ", 26) == 0) {
        snprintf(dst, cap, "unresolved type layout");
        return;
    }
    if (strncmp(src, "unresolved return type in ", 26) == 0) {
        snprintf(dst, cap, "unresolved return type");
        return;
    }
    if (strncmp(src, "unresolved param type in ", 25) == 0) {
        snprintf(dst, cap, "unresolved param type");
        return;
    }
    if (strncmp(src, "unsupported enum features on ", 29) == 0) {
        snprintf(dst, cap, "unsupported enum features (raw/indirect/size)");
        return;
    }
    if (strncmp(src, "unsupported struct field type ", 30) == 0) {
        snprintf(dst, cap, "unsupported struct field type");
        return;
    }
    if (strncmp(src, "unattached extension on ", 24) == 0) {
        snprintf(dst, cap, "unattached extension");
        return;
    }
    if (strncmp(src, "unsupported extension member ", 29) == 0) {
        snprintf(dst, cap, "unsupported extension member");
        return;
    }
    if (strncmp(src, "unlowered extension init ", 25) == 0) {
        snprintf(dst, cap, "unlowered extension init");
        return;
    }
    if (strncmp(src, "unlowered function ", 19) == 0 ||
        strncmp(src, "unlowered method ", 17) == 0 ||
        strncmp(src, "unlowered static method ", 24) == 0 ||
        strncmp(src, "unlowered computed property ", 28) == 0) {
        snprintf(dst, cap, "unlowered func/method/getter");
        return;
    }
    if (strncmp(src, "unlowered subscript ", 20) == 0) {
        snprintf(dst, cap, "unlowered subscript");
        return;
    }
    if (strncmp(src, "unlowered static constant ", 26) == 0) {
        snprintf(dst, cap, "unlowered static constant");
        return;
    }
    snprintf(dst, cap, "%s", src);
}

static void add_reason(ReasonBucket **buckets, size_t *len, size_t *cap, const char *raw) {
    char key[192];
    normalize_reason(raw && *raw ? raw : "unknown", key, sizeof(key));
    for (size_t i = 0; i < *len; i++) {
        if (strcmp((*buckets)[i].key, key) == 0) {
            (*buckets)[i].count++;
            return;
        }
    }
    if (*len == *cap) {
        size_t ncap = *cap ? *cap * 2 : 64;
        *buckets = (ReasonBucket *)realloc(*buckets, ncap * sizeof(ReasonBucket));
        *cap = ncap;
    }
    ReasonBucket *b = &(*buckets)[(*len)++];
    snprintf(b->key, sizeof(b->key), "%s", key);
    b->count = 1;
}

static int cmp_bucket_desc(const void *a, const void *b) {
    const ReasonBucket *ba = (const ReasonBucket *)a;
    const ReasonBucket *bb = (const ReasonBucket *)b;
    if (bb->count != ba->count) return (bb->count > ba->count) ? 1 : -1;
    return strcmp(ba->key, bb->key);
}

static bool load_batch_tsv(Driver *d) {
    FILE *f = fopen(d->batch, "rb");
    if (!f) return driver_error(d, d->batch, "%s", strerror(errno));
    char *line = NULL;
    size_t cap = 0;
    uint32_t number = 0;
    ssize_t len;
    bool ok = true;
    while ((len = getline(&line, &cap, f)) >= 0) {
        ++number;
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
        if (!len || line[0] == '#') continue;
        char *tab = strchr(line, '\t');
        if (!tab || tab == line || !tab[1] || strchr(tab + 1, '\t') || memchr(line, 0, (size_t)len)) {
            driver_diag(d, d->batch, number, 1, DIAG_ERROR, "expected source and object separated by a tab");
            ok = false;
            break;
        }
        *tab = 0;
        if (!driver_add(d, &d->sources, line) || !driver_add(d, &d->objects, tab + 1)) {
            ok = false;
            break;
        }
    }
    if (ferror(f)) ok = driver_error(d, d->batch, "could not read batch");
    free(line);
    fclose(f);
    return ok;
}

typedef struct {
    bool ok, blocked;           /* a blocked file has an error and must not become an object */
    bool waiting;               /* nobody is done with it yet */
    unsigned worker;            /* who took it, counted from 1; 0: nobody */
    size_t diagnostic_file;
    char reason[512];
    char crash[512];            /* what the handler of a worker wrote that died of this file */
} DriverResult;

/* What the processes share. Each takes the next file that nobody has, so one long file holds up no other. Which process
 * a file meets, and what that one did before, must not be seen in the object: tests/link_diff.c --same looks at that. */
typedef struct {
    atomic_size_t next;
    size_t count;
    DriverResult results[];
} DriverShare;

static void driver_emit_one(SemaContext *ctx, size_t file, const char *out, DriverResult *r) {
    crash_file(ctx->files[file].path);
    r->reason[0] = '\0';
    r->ok = sema_one_emit(ctx, file, out, r->reason, sizeof(r->reason)) == SEMA_ONE_WRITTEN;
    r->diagnostic_file = ctx->one_diagnostic_file;
    if (r->ok) r->reason[0] = '\0';
    r->waiting = false;
}

static pid_t driver_worker(SemaContext *ctx, const char *const *outs, DriverShare *share, unsigned worker, int sink) {
    pid_t child = crash_fork_worker();
    if (child) return child;
    if (dup2(sink, STDOUT_FILENO) < 0 || dup2(sink, STDERR_FILENO) < 0) _exit(1);
    if (sink > STDERR_FILENO) close(sink);
    for (size_t i; (i = atomic_fetch_add(&share->next, 1)) < share->count;) {
        DriverResult *r = &share->results[i];
        if (!r->waiting) continue; /* restored from the cache, or held back by an error */
        if (crash_is_orphan()) _exit(1); /* nobody waits for these files, and a new build may write them now */
        r->worker = worker;
        crash_report_to(r->crash, sizeof(r->crash));
        driver_emit_one(ctx, i, outs[i], r);
    }
    _exit(0);
}

/* The file that a dead process was working on is refused and leaves no object. False if it had none. */
static bool driver_lost_file(const char *const *outs, DriverShare *share, unsigned worker, pid_t ended, int status) {
    for (size_t i = 0; i < share->count; ++i) {
        DriverResult *r = &share->results[i];
        if (!r->waiting || r->worker != worker) continue;
        r->waiting = r->ok = false;
        if (strcmp(outs[i], "/dev/null")) {
            unlink(outs[i]);
            out_remove_left(outs[i], ended);
        }
        if (r->crash[0]) snprintf(r->reason, sizeof(r->reason), "%s", r->crash);
        else if (WIFSIGNALED(status))
            snprintf(r->reason, sizeof(r->reason), "the compiler crashed on this file (signal %d)", WTERMSIG(status));
        else snprintf(r->reason, sizeof(r->reason), "the compiler gave up on this file (status %d)", WEXITSTATUS(status));
        return true;
    }
    return false;
}

/* Starts the processes and reaps every one of them, whatever happens to the others. 0 or an error number. A file that
 * kills its process costs only itself: another process goes on. If the system gives fewer processes than asked for, those
 * that there are do the work. */
static int driver_run_workers(SemaContext *ctx, const char *const *outs, DriverShare *share, pid_t *workers,
                              unsigned jobs, int sink) {
    int failure = 0;
    unsigned started = 0;
    for (; started < jobs; ++started) {
        workers[started] = driver_worker(ctx, outs, share, started + 1, sink);
        if (workers[started] >= 0) continue;
        if (!started) return errno;
        break;
    }
    for (unsigned w = 0; w < started; ++w) {
        for (pid_t child = workers[w]; child > 0;) {
            int status = 0;
            if (!crash_wait_worker(child, &status)) {
                if (!failure) failure = errno;
                break;
            }
            if (WIFEXITED(status) && !WEXITSTATUS(status)) break;
            if (!driver_lost_file(outs, share, w + 1, child, status) && !failure) failure = EIO;
            if (failure) break;
            child = driver_worker(ctx, outs, share, w + 1, sink);
            if (child < 0) failure = errno;
        }
    }
    for (size_t i = 0; !failure && i < share->count; ++i)
        if (share->results[i].waiting) failure = EIO; /* taken by a process that died before it said so */
    return failure;
}

/* Call from the single-threaded driver after resolution, with disjoint outputs.
 * Lowering mutates the arena and declaration flags. Fork once per worker to
 * share the resolved input pages and isolate those writes. Only ordered result
 * slots cross the process boundary. The parent owns all reporting. */
static bool driver_temp_output(const Driver *d, const char *path, OutFile *f, const DriverCachedObject *object, BCBytes bytes);

static void driver_early_image_paths(const char *image_out, char *ready_path, size_t cap) {
    snprintf(ready_path, cap, "%s.ready", image_out);
}

static bool driver_publish_early_image(const Driver *d, const SemaContext *ctx) {
    if (!d || !d->image_out || d->image.survey || d->check_twice || ctx->has_errors) return false;
    if (!d->image.data || !d->image.size) return false;
    OutFile img = {0}, rdy = {0};
    char why[1200], ready_path[PATH_MAX];
    driver_early_image_paths(d->image_out, ready_path, sizeof(ready_path));
    BCBytes bytes = {d->image.data, d->image.size};
    if (!driver_temp_output(d, d->image_out, &img, NULL, bytes)) return false;
    if (!out_commit(&img, why, sizeof(why))) {
        out_drop(&img);
        return false;
    }
    static const uint8_t ok_byte = '1';
    BCBytes flag = {&ok_byte, 1};
    if (!driver_temp_output(d, ready_path, &rdy, NULL, flag)) return false;
    if (!out_commit(&rdy, why, sizeof(why))) {
        out_drop(&rdy);
        return false;
    }
    return true;
}

static bool driver_emit_jobs(const Driver *d, SemaContext *ctx, const char *const *outs, size_t count,
                             unsigned jobs, DriverResult *results) {
    if (!ctx || count > ctx->file_count || (count && (!outs || !results)) ||
        count > (SIZE_MAX - sizeof(DriverShare)) / sizeof(*results)) {
        errno = EINVAL;
        return false;
    }
    if (!count) return true;
    size_t pending = 0;
    for (size_t i = 0; i < count; i++) {
        DriverResult *r = &results[i];
        r->waiting = !r->ok && (!r->blocked || ctx->opts.one.mode == SEMA_ONE_SHADOW);
        pending += r->waiting;
        if (!outs[i] || !outs[i][0]) {
            errno = EINVAL;
            return false;
        }
    }
    if (!pending) {
        OneModuleOutput *img = ctx->opts.one.module_image_out;
        if (img && !img->data && !img->why) sema_one_open(ctx);
        return true;
    }
    if (jobs > pending) jobs = (unsigned)pending;
    ctx->opts.one.lazy_bodies = d && !d->typecheck && (d->batch != NULL || ctx->opts.one.split_objects) && jobs > 1 && pending > 1;
    sema_one_open(ctx);
    (void)driver_publish_early_image(d, ctx);
    if (ctx->opts.one.split_objects) sema_one_prepare_partitions(ctx);
    if (jobs < 2) {
        for (size_t i = 0; i < count; ++i)
            if (results[i].waiting) driver_emit_one(ctx, i, outs[i], &results[i]);
        return true;
    }

    size_t bytes = sizeof(DriverShare) + count * sizeof(*results);
    DriverShare *share = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    if (share == MAP_FAILED) return false;
    share->count = count;
    memcpy(share->results, results, count * sizeof(*results));
    pid_t *workers = calloc(jobs, sizeof(*workers));
    int sink = open("/dev/null", O_WRONLY);
    int failure = !workers ? ENOMEM : sink < 0 ? errno : driver_run_workers(ctx, outs, share, workers, jobs, sink);
    if (sink >= 0) close(sink);
    free(workers);
    if (!failure) memcpy(results, share->results, count * sizeof(*results));
    if (munmap(share, bytes) < 0 && !failure) failure = errno;
    if (failure) errno = failure;
    return failure == 0;
}

static void print_usage(FILE *out) {
    fprintf(out,
        "Usage: rapid compile [options] [sources ...]\n"
        "  @file | -filelist <path>  Read options or a list of source paths\n"
        "  -j N | -num-threads N     Most files compiled at once (default 2)\n"
        "  -O | -Osize | -Onone      Select native code optimization\n"
        "  -g | -gnone               Emit or suppress DWARF 5 source locations\n"
        "  -file-prefix-map | -debug-prefix-map | -coverage-prefix-map <old=new>  Paths in records\n"
        "  -file-compilation-dir <dir>  The folder that the records name\n"
        "  -enable-deterministic-check  Compile twice and compare\n"
        "  -target <triple>          arm64 macOS, iOS or tvOS device or simulator\n"
        "  -module-name <name>       Swift module name\n"
        "  -sdk <root>               SDK include and framework root\n"
        "  -Xcc <arg> | -Xfrontend <arg>  Forward an importer or frontend option\n"
        "  -emit-module              Write <Module>.rapidmod\n"
        "  -emit-module-path <path>  Select a native module destination\n"
        "  -emit-module-interface    Write <Module>.swiftinterface\n"
        "  -emit-module-interface-path <path>  Select a textual interface destination\n"
        "  -enable-library-evolution Emit a resilient textual interface\n"
        "  -emit-symbol-graph        Write <Module>.symbols.json\n"
        "  -emit-symbol-graph-dir <dir>  Select a directory for the symbol graph\n"
        "  -emit-symbol-graph-path <path>  Select a symbol graph destination\n"
        "  -emit-object              Emit one arm64 object per source file\n"
        "  -emit-objc-header         Write <Module>-Swift.h\n"
        "  -output-file-map <map.json>  Where the object of each source goes\n"
        "  -working-directory <dir>  Take every relative path as one of this folder\n"
        "  -wmo                      Optimize all inputs together and write one object\n"
        "  -num-threads <n>          Partition whole-module output by source file\n"
        "  -Xfrontend -l<name>       Write a link request into the objects\n"
        "  -typecheck                Resolve the module without object files\n"
        "  --diagnostics-format json Emit one JSON diagnostic per line\n"
        "  -serialize-diagnostics-path <p>  Write the diagnostics as a .dia file\n"
        "  -warnings-as-errors | -no-warnings-as-errors  Select whether a warning is an error\n"
        "  -suppress-warnings        Drop all warnings\n"
        "  --batch <spec.tsv>        Compile <src>\\t<out.o> pairs\n"
        "  -c <src> -o <out.o>       Single-file compile mode\n"
        "  -c <src...>               An object in the current folder for each source\n"
        "  --build-cache-dir <dir>   Reuse compiled objects, native modules and interfaces\n"
        "  --no-build-cache-write    Read existing entries without updating the cache\n"
        "  --build-cache-stats       Report cache hits, misses and writes to stderr\n"
        "  --dump-diag               Emit structured diagnostics to stderr\n"
        "  --emit-rapidmod <path>    Write deterministic native module interface\n"
        "  --import-rapidmod <path>  Import native module interface (repeatable, up to %d)\n"
        "  -emit-objc-header-path <p> Write <Module>-Swift.h at the requested path\n"
        "  --sdk-table <path>        Path to RSWK2 or RSWK1 SDK table (auto-detected)\n"
        "  -D <FLAG>                 Conditional compilation define (repeatable)\n"
        "  -import-objc-header <h>   Import C/ObjC bridging header via clang_import\n"
        "  -import-underlying-module Import underlying C/ObjC module of the same name\n"
        "  --clang-modulemap <m>     Import C/ObjC module.modulemap (repeatable)\n"
        "  -I <dir>                  Native module and C header search path (repeatable)\n"
        "  -F <dir>                  Framework search path (repeatable)\n"
        "  --strict-tc               Run full bidirectional typecheck.c on all files\n"
        "  --one=only|auto           Select the unified compilation path (default)\n"
        "  --one-open=<name>[,...]   Restrict or open capabilities (default: all)\n"
        "  --one-report=<path>       Append its reasons and times, for tools/one_report\n"
        "  --one-verify-each         Verify IR after every optimization pass\n"
        "  --sdk-image <path>        Declarations of the SDK (default: ~/.cache/rapid/sdk-<platform>-format%u.img or sdk/ beside binary)\n"
        "  --module-image <path>     Image of another module of the build\n"
        "  --emit-module-image <path>  Write the image of this module\n"
        "  --survey-module-image <path>  Diagnostic declarations for surveys only. Requires --batch, --one-report\n"
        "                            and /dev/null for every object. No build can import these declarations.\n"
        "  --target <t>              ios-simulator | ios | macos | tvos | tvos-simulator\n"
        "  --minos <ver>             Minimum OS version (e.g. 26.0)\n"
        "  --sdk <ver>               SDK version (e.g. 27.3)\n"
        "  --module-name <M>         Swift module name\n"
        "  -swift-version 4|4.2|5|6  Language mode (default 5)\n"
        "  -enable-upcoming-feature <F> | -enable-experimental-feature <F>  (and -disable-...)\n"
        "  -strict-concurrency=minimal|targeted|complete | -strict-memory-safety | -enable-bare-slash-regex\n"
        "  -default-isolation MainActor|nonisolated\n"
        "  -enable-testing           Enable testable emission\n"
        "  -package-name <P>         Swift package name\n"
        "  --audit <dir>             Emit JSON coverage summary for Swift directory\n"
        "  -parse-as-library         Parse as library (suppress script _main emission)\n",
        MAX_IMPORT_MODS, (unsigned)SDK_IMG_VERSION);
}

typedef struct {
    Driver *driver;
    SemaContext *ctx;
} DriverImports;

static const char *driver_module_name(const RMod *rm) {
    return rmod_str(rm, rm->hdr->mod_name_off);
}

static bool driver_imported(const SemaContext *ctx, const char *name) {
    for (size_t i = 0; i < ctx->import_count; ++i)
        if (!strcmp(name, driver_module_name(ctx->imports[i]))) return true;
    return false;
}

/* A scoped import names a declaration inside the root module. Never use
 * arbitrary path components from a serialized dependency as file names. */
static bool driver_import_root(StrView spelling, char name[256]) {
    size_t first = spelling.len && spelling.ptr[0] == '`' ? 1 : 0;
    size_t i = first;
    for (; i < spelling.len; ++i) {
        unsigned char c = (unsigned char)spelling.ptr[i];
        if (!isalnum(c) && c != '_' && c < 128) break;
    }
    size_t n = i - first;
    if (n == 0 || n >= 256 || (first && (i == spelling.len || spelling.ptr[i++] != '`')))
        return false;
    if (i < spelling.len && spelling.ptr[i] != '.' && !isspace((unsigned char)spelling.ptr[i]))
        return false;
    memcpy(name, spelling.ptr + first, n);
    name[n] = 0;
    return true;
}

/* Each digest extends a fixed-width sequence. Lengths of lists and the
 * order of search paths, files, defines and linker options are significant. */
static void driver_mix(BCDigest *state, const void *data, size_t size) {
    BCDigest pair[] = {*state, bc_sha256(data, size)};
    *state = bc_sha256(pair, sizeof(pair));
}

static void driver_mix_text(BCDigest *state, const char *s) {
    driver_mix(state, s, s ? strlen(s) + 1 : 0);
}

/* Include the linked compiler's build identity without rereading the
 * executable on every process launch. Skip reuse if the linker omitted it. */
static bool driver_mix_build(BCDigest *digest) {
    const struct mach_header_64 *h = (const void *)_dyld_get_image_header(0);
    if (!h || h->magic != MH_MAGIC_64) return false;
    const unsigned char *p = (const unsigned char *)(h + 1);
    for (size_t remaining = h->sizeofcmds; remaining >= sizeof(struct load_command);) {
        const struct load_command *lc = (const void *)p;
        if (lc->cmdsize < sizeof(*lc) || lc->cmdsize > remaining) break;
        if (lc->cmd == LC_UUID && lc->cmdsize == sizeof(struct uuid_command)) {
            driver_mix(digest, p, lc->cmdsize);
            return true;
        }
        remaining -= lc->cmdsize;
        p += lc->cmdsize;
    }
    return false;
}

#define DRIVER_CACHE_LIMIT (UINT64_C(1) << 30)

static bool driver_read_bytes(const char *path, BCBytes *out) {
    struct stat st;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return false;
    bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size >= 0 &&
              (uint64_t)st.st_size <= DRIVER_CACHE_LIMIT;
    size_t size = ok ? (size_t)st.st_size : 0;
    unsigned char *p = ok ? malloc(size + 1) : NULL;
    size_t n = 0;
    while (p && n <= size) {
        ssize_t nr = read(fd, p + n, size + 1 - n);
        if (nr < 0 && errno == EINTR) continue;
        if (nr < 0) { ok = false; break; }
        if (!nr) break;
        n += (size_t)nr;
        if (n == size) break;
    }
    ok = ok && p && n == size;
    close(fd);
    if (!ok) { free(p); return false; }
    p[n] = 0;
    *out = (BCBytes){p, size};
    return true;
}

static bool driver_cache_config(Driver *d, const SemaContext *ctx) {
    const SemaOptions *o = &ctx->opts;
    BCDigest *key = &d->cache.config;
    driver_mix_text(key, "rapidc-object-v2");
    if (!driver_mix_build(key)) return false;
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd))) return false;
    /* All that was said, see driver_keep_words; then what the driver found out by itself. */
    if (d->key_incomplete) return false;
    driver_mix(key, &d->key_words.count, sizeof(d->key_words.count));
    for (size_t i = 0; i < d->key_words.count; ++i) driver_mix_text(key, d->key_words.items[i]);
    const char *strings[] = {cwd, o->module_name, d->sdk_root, o->sdk_table_path, o->one.sdk_image};
    for (size_t i = 0; i < sizeof(strings) / sizeof(*strings); ++i)
        driver_mix_text(key, strings[i]);
    const uint32_t settings[] = {d->platform, o->target, o->minos_ver, o->sdk_ver, o->script_mode, o->one.mode,
        o->language_mode, o->language_mode_minor, d->batch != NULL, ctx->sdk != NULL, ctx->sdk_v2 != NULL,
        o->one.whole_module, o->one.split_objects};
    driver_mix(key, settings, sizeof(settings));
    const StrList *lists[] = {&d->sources, &d->includes, &d->frameworks, &d->imports};
    for (size_t i = 0; i < sizeof(lists) / sizeof(*lists); ++i) {
        const StrList *list = lists[i];
        driver_mix(key, &list->count, sizeof(list->count));
        for (size_t j = 0; j < list->count; ++j) driver_mix_text(key, list->items[j]);
    }
    struct stat image;
    if (o->one.sdk_image && !stat(o->one.sdk_image, &image)) {
        driver_mix(key, &image.st_size, sizeof(image.st_size));
        driver_mix(key, &image.st_mtimespec, sizeof(image.st_mtimespec));
    }
    if (ctx->sdk) driver_mix(key, ctx->sdk->base, ctx->sdk->size);
    if (ctx->sdk_v2) driver_mix(key, ctx->sdk_v2->base, ctx->sdk_v2->size);
    driver_mix(key, &d->module_images.count, sizeof(d->module_images.count));
    for (size_t i = 0; i < d->module_images.count; ++i) {
        const char *path = d->module_images.items[i];
        driver_mix_text(key, path);
        BCBytes img;
        if (!driver_read_bytes(path, &img)) return false;
        driver_mix(key, img.data, img.size);
        free((void *)img.data);
    }
    for (size_t i = 0; i < ctx->import_count; ++i)
        driver_mix(key, ctx->imports[i]->base, ctx->imports[i]->size);
    return true;
}

static bool driver_cache_get(const Driver *d, BCDigest key, BCArtifacts *a) {
    BCResult result = d->cache.store ? bc_get(d->cache.store, key, a) :
                      bc_peek(d->cache_dir, DRIVER_CACHE_LIMIT, key, a);
    return result == BC_OK;
}

/* Search in argument order. Absence leaves ordinary SDK and C imports to
 * semantic analysis. An invalid first match must not fall through silently. */
static bool driver_lookup_import(DriverImports *s, StrView spelling, bool probe) {
    Driver *d = s->driver;
    SemaContext *ctx = s->ctx;
    char name[256], path[PATH_MAX];
    if (!driver_import_root(spelling, name)) return !probe;
    if (driver_imported(ctx, name) || !strcmp(name, ctx->opts.module_name)) return true;
    if (probe && driver_ctx_sdk_has_module(ctx, name)) return true;
    for (size_t i = 0; i < d->module_dirs.count; ++i) {
        const char *dir = d->module_dirs.items[i];
        int n = snprintf(path, sizeof(path), "%s/%s.rapidmod", dir, name);
        if (n < 0 || (size_t)n >= sizeof(path)) {
            if (!probe) driver_error(d, dir, "module search path too long");
            return false;
        }
        struct stat st;
        if (stat(path, &st)) {
            if (errno == ENOENT || errno == ENOTDIR) continue;
            if (!probe) driver_error(d, path, "%s", strerror(errno));
            return false;
        }
        RMod *rm = S_ISREG(st.st_mode) ? rmod_open(path) : NULL;
        if (!rm) {
            if (!probe) driver_error(d, path, "invalid native module '%s'", name);
            return false;
        }
        if (strcmp(name, driver_module_name(rm))) {
            if (!probe) driver_error(d, path, "expected module '%s', found '%s'", name,
                                     driver_module_name(rm));
            rmod_close(rm);
            return false;
        }
        if (probe) {
            if (d->cache_dir) driver_mix_text(&d->cache.config, name);
            rmod_close(rm);
            return true;
        }
        if (ctx->import_count == MAX_IMPORT_MODS || !sl_push(&d->imports, path)) {
            rmod_close(rm);
            return driver_error(d, path, "cannot add imported module '%s'", name);
        }
        ctx->imports[ctx->import_count++] = rm;
        return true;
    }
    return !probe;
}

static bool driver_can_import(void *state, StrView spelling) {
    return driver_lookup_import(state, spelling, true);
}

static bool driver_import_decls(DriverImports *s, const MacroConfig *cfg,
                                AstDecl *const *decls, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const AstDecl *decl = decls[i];
        if (decl->kind == DECL_IMPORT) {
            if (!driver_lookup_import(s, decl->as.import_decl.path, false)) return false;
        } else if (decl->kind == DECL_IF_CONFIG) {
            for (uint32_t k = 0; k < decl->as.if_config.clause_count; ++k) {
                const AstIfConfigClause *cl = &decl->as.if_config.clauses[k];
                bool take = false;
                if (!sv_eq_cstr(cl->directive, "#else") &&
                    (!macro_eval_if_config(cfg, cl->condition, &take) || !take)) continue;
                if (!driver_import_decls(s, cfg, cl->decls, cl->decl_count)) return false;
                break;
            }
        }
    }
    return true;
}

static bool driver_import_file(DriverImports *s, MacroConfig *cfg, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return driver_error(s->driver, path, "%s", strerror(errno));
    struct stat st;
    if (fstat(fileno(f), &st) || st.st_size < 0 || st.st_size > UINT32_MAX) {
        fclose(f);
        return driver_error(s->driver, path, "invalid source size");
    }
    size_t n = (size_t)st.st_size;
    char *src = malloc(n + 1);
    bool ok = src && fread(src, 1, n, f) == n;
    fclose(f);
    if (!ok) {
        free(src);
        return driver_error(s->driver, path, "cannot read source for module imports");
    }
    src[n] = 0;
    if (strstr(src, "import")) {
        Arena arena;
        arena_init(&arena, 16384);
        ParseResult result = {0};
        SourceFile *file = parse_source_file(&arena, src, (uint32_t)n, &result);
        cfg->file_path = path;
        /* The regular frontend reports any parse error with source locations. */
        if (file && result.ok) ok = driver_import_decls(s, cfg, file->decls, file->decl_count);
        arena_free(&arena);
    }
    free(src);
    return ok;
}

static bool driver_check_paths(Driver *d);

static MacroConfig driver_config(const SemaContext *ctx, MacroCanImportFn lookup, void *state) {
    MacroConfig cfg;
    macro_config_init_defaults(&cfg);
    cfg.module_name = ctx->opts.module_name;
    cfg.os = ctx->opts.target_os;
    cfg.arch = ctx->opts.target_arch;
    cfg.target_env = ctx->opts.target_env;
    if (ctx->opts.language_mode == 4) {
        cfg.swift_major = 4;
        cfg.swift_minor = ctx->opts.language_mode_minor == 2 ? 2 : 1;
        cfg.swift_patch = ctx->opts.language_mode_minor == 2 ? 0 : 50;
    } else if (ctx->opts.language_mode == 5) {
        cfg.swift_major = 5;
        cfg.swift_minor = 10;
        cfg.swift_patch = 0;
    } else {
        cfg.swift_major = 6;
        cfg.swift_minor = 4;
        cfg.swift_patch = 4;
    }
    cfg.defines = ctx->opts.defines;
    cfg.define_count = (uint32_t)ctx->opts.define_count;
    cfg.can_import_cb = lookup;
    cfg.can_import_ctx = state;
    return cfg;
}

static bool driver_prepare_imports(Driver *d, SemaContext *ctx, const StrList *sources) {
    size_t explicit_count = d->imports.count;
    if (ctx->import_count != explicit_count)
        return driver_error(d, NULL, "could not load imported module");
    for (size_t i = 0; i < explicit_count; ++i) {
        const char *name = driver_module_name(ctx->imports[i]);
        for (size_t j = 0; j < i; ++j) {
            if (!strcmp(name, driver_module_name(ctx->imports[j])))
                return driver_error(d, d->imports.items[i], "duplicate native module '%s'", name);
        }
    }
    if (!d->module_dirs.count) return true;
    RMod **modules = realloc(ctx->imports, MAX_IMPORT_MODS * sizeof(*modules));
    if (!modules) return driver_error(d, NULL, "cannot allocate module search results");
    ctx->imports = modules;
    DriverImports search = {d, ctx};
    MacroConfig cfg = driver_config(ctx, driver_can_import, &search);
    for (size_t i = 0; i < sources->count; ++i)
        if (!driver_import_file(&search, &cfg, sources->items[i])) return false;
    /* Newly discovered imports join the same work list. Module identity
     * breaks cycles, and explicit paths have precedence over search paths. */
    for (size_t i = 0; i < ctx->import_count; ++i) {
        const RMod *rm = ctx->imports[i];
        for (uint32_t j = 0; j < rm->hdr->nimports; ++j) {
            const char *dep = rmod_str(rm, rm->imports[j]);
            if (!driver_lookup_import(&search, sv_from_cstr(dep), false)) return false;
        }
    }
    ctx->opts.import_rapidmods = d->sema.import_rapidmods = (const char **)d->imports.items;
    ctx->opts.import_count = d->sema.import_count = d->imports.count;
    return d->imports.count == explicit_count || driver_check_paths(d);
}

static int run_audit(const char *dir, Driver *d) {
    const SemaOptions *opts = &d->sema;
    double t0 = now_ms();
    StrList files = {0};
    collect_swift_files(dir, &files);
    if (files.count > 1) qsort(files.items, files.count, sizeof(char *), cmp_str_ptr);

    SemaContext ctx;
    driver_ctx_init(&ctx, opts);
    if (!driver_prepare_imports(d, &ctx, &files)) {
        driver_ctx_free(&ctx);
        sl_free(&files);
        return 1;
    }
    driver_ctx_load_inputs(&ctx, (const char *const *)files.items, files.count, false);
    sema_one_open(&ctx);

    ReasonBucket *buckets = NULL;
    size_t nb = 0, cb = 0;
    ReasonBucket *backends = NULL;
    size_t nbe = 0, cbe = 0;

    for (size_t i = 0; i < ctx.file_count; i++) {
        char reason[256] = {0};
        if (sema_one_emit(&ctx, i, "/dev/null", reason, sizeof(reason)) == SEMA_ONE_WRITTEN) {
            add_reason(&backends, &nbe, &cbe,
                       ctx.files[i].lower_backend ? ctx.files[i].lower_backend : "one");
        } else {
            add_reason(&buckets, &nb, &cb, reason[0] ? reason : ctx.files[i].fallback_reason);
        }
    }

    double elapsed_ms = now_ms() - t0;
    if (nb > 1) qsort(buckets, nb, sizeof(ReasonBucket), cmp_bucket_desc);
    if (nbe > 1) qsort(backends, nbe, sizeof(ReasonBucket), cmp_bucket_desc);

    const char *sdk_fmt = ctx.sdk_is_v2 ? "RSWK2" : (ctx.sdk ? "RSWK1" : "none");
    size_t fallback = ctx.file_count - ctx.lowered_count;
    printf("{\n");
    printf("  \"directory\": "); json_print_escaped(stdout, dir); printf(",\n");
    printf("  \"module_name\": "); json_print_escaped(stdout, ctx.opts.module_name); printf(",\n");
    printf("  \"sdk_format\": "); json_print_escaped(stdout, sdk_fmt); printf(",\n");
    printf("  \"sdk_types_resolved\": %zu,\n", ctx.sdk_types_resolved);
    printf("  \"macro_if_expanded\": %zu,\n", ctx.macro_if_expanded);
    printf("  \"macro_observable_expanded\": %zu,\n", ctx.macro_observable_expanded);
    printf("  \"macro_previews_stripped\": %zu,\n", ctx.macro_previews_stripped);
    printf("  \"rb_desugared_funcs\": %zu,\n", ctx.rb_desugared_funcs);
    printf("  \"tc_checked\": %zu,\n", ctx.tc_checked_count);
    printf("  \"tc_errors\": %zu,\n", ctx.tc_error_count);
    printf("  \"clang_decls_imported\": %zu,\n", ctx.clang_decls_imported);
    printf("  \"total_files\": %zu,\n", ctx.file_count);
    printf("  \"parsed\": %zu,\n", ctx.parsed_count);
    printf("  \"sema_resolved\": %zu,\n", ctx.sema_ok_count);
    printf("  \"natively_compiled\": %zu,\n", ctx.lowered_count);
    printf("  \"fallback_count\": %zu,\n", fallback);
    printf("  \"decls_collected\": %zu,\n", ctx.decl_count);
    printf("  \"funcs_collected\": %zu,\n", ctx.func_count);
    printf("  \"diagnostics_count\": %zu,\n", ctx.diag_count);
    printf("  \"elapsed_ms\": %.2f,\n", elapsed_ms);
    printf("  \"backends_used\": {\n");
    for (size_t i = 0; i < nbe; i++) {
        printf("    ");
        json_print_escaped(stdout, backends[i].key);
        printf(": %u%s\n", backends[i].count, (i + 1 < nbe) ? "," : "");
    }
    printf("  },\n");
    printf("  \"top_fallback_reasons\": [\n");
    size_t limit = nb < 20 ? nb : 20;
    for (size_t i = 0; i < limit; i++) {
        printf("    { \"reason\": ");
        json_print_escaped(stdout, buckets[i].key);
        printf(", \"count\": %u }%s\n", buckets[i].count, (i + 1 < limit) ? "," : "");
    }
    printf("  ]\n");
    printf("}\n");

    if (opts->dump_diag && ctx.diag_count > 0) {
        (void)driver_report(d, &ctx);
    }

    free(backends);
    free(buckets);
    driver_ctx_free(&ctx);
    sl_free(&files);
    return 0;
}

/* An app or a module with a bridging header has no clients, so its interface
 * also has the internal declarations, for the Objective-C code of the same target. */
static bool driver_internal_header(const Driver *d, const SemaContext *ctx) {
    if (d->sema.bridging_header || d->sema.script_mode) return true;
    for (size_t i = 0; i < ctx->file_count; ++i) {
        const SemaFile *f = &ctx->files[i];
        const char *base = strrchr(f->path, '/');
        if (!d->library && !strcmp(base ? base + 1 : f->path, "main.swift")) return true;
        for (uint32_t k = 0; f->ast && k < f->ast->decl_count; ++k) {
            const AstAttrList *attrs = &f->ast->decls[k]->attrs;
            for (uint32_t j = 0; j < attrs->count; ++j) {
                StrView name = attrs->items[j].name;
                if (name.len && name.ptr[0] == '@') name = sv_make(name.ptr + 1, name.len - 1);
                if (sv_eq_cstr(name, "main") || sv_eq_cstr(name, "UIApplicationMain") ||
                    sv_eq_cstr(name, "NSApplicationMain")) return true;
            }
        }
    }
    return false;
}

static bool emit_objc_header_if_requested(const Driver *d, const SemaContext *ctx, const char *out_path) {
    if (!out_path || !*out_path) return true;
    SwiftHeaderEmitOptions ho = {
        .module_name = ctx->opts.module_name ? ctx->opts.module_name : "Main",
        .strict_objc_members = true,
        .sdk = ctx->sdk_v2,
        .public_only = !driver_internal_header(d, ctx),
        .library_evolution = d->library_evolution
    };
    if (ctx->file_count == 1 && ctx->files[0].parsed && ctx->files[0].ast) {
        return swift_header_emit_file(ctx->files[0].ast, &ho, out_path);
    }
    uint32_t total = 0;
    for (size_t i = 0; i < ctx->file_count; i++) {
        if (ctx->files[i].parsed && ctx->files[i].ast) total += ctx->files[i].ast->decl_count;
    }
    SourceFile combined;
    memset(&combined, 0, sizeof(combined));
    if (total > 0) {
        combined.decls = (AstDecl **)malloc((size_t)total * sizeof(AstDecl *));
        if (!combined.decls) return false;
        for (size_t i = 0; i < ctx->file_count; i++) {
            const SourceFile *sf = (ctx->files[i].parsed) ? ctx->files[i].ast : NULL;
            if (!sf) continue;
            for (uint32_t k = 0; k < sf->decl_count; k++) {
                combined.decls[combined.decl_count++] = sf->decls[k];
            }
        }
    }
    bool ok = swift_header_emit_file(&combined, &ho, out_path);
    free(combined.decls);
    return ok;
}

static const char *driver_base(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

typedef struct { const char *path, *base; size_t index; } DriverSource;

static int driver_by_base(const void *a, const void *b) {
    const DriverSource *x = a, *y = b;
    int order = strcmp(x->base, y->base);
    return order ? order : x->index < y->index ? -1 : x->index > y->index;
}

/* The names of private declarations hold the last part of the path, so no two files of a module may share it. The paths
 * go on as the stock driver hands them to its compiler: without `.` and `..`. */
static bool driver_settle_sources(Driver *d) {
    size_t n = d->sources.count;
    DriverSource *all = calloc(n + 1, sizeof(*all));
    if (!all) return driver_error(d, NULL, "cannot allocate source names");
    for (size_t i = 0; i < n; ++i) {
        const char *path = d->sources.items[i];
        all[i] = (DriverSource){path, driver_base(path), i};
    }
    qsort(all, n, sizeof(*all), driver_by_base);
    size_t twice = 0; /* the place behind the pair whose second file comes first on the command line */
    for (size_t i = 1; i < n; ++i)
        if (!strcmp(all[i - 1].base, all[i].base) && (!twice || all[i].index < all[twice].index)) twice = i;
    if (twice) {
        driver_error(d, NULL, "filename \"%s\" used twice: '%s' and '%s'", all[twice].base, all[twice - 1].path,
                     all[twice].path);
        driver_diag(d, NULL, 1, 1, DIAG_NOTE,
                    "filenames are used to distinguish private declarations with the same name");
    }
    free(all);
    Arena arena;
    arena_init(&arena, 4096);
    bool ok = !twice;
    for (size_t i = 0; ok && i < n; ++i) {
        const char *clean = one_path_clean(&arena, NULL, d->sources.items[i]);
        if (!strcmp(clean, d->sources.items[i])) continue;
        char *copy = strdup(clean);
        ok = copy != NULL || driver_error(d, NULL, "cannot allocate a source path");
        if (!copy) break;
        free(d->sources.items[i]);
        d->sources.items[i] = copy;
    }
    arena_free(&arena);
    return ok;
}

/* The file of -emit-module is of our own format. Under any other name a build tool would hand it to a compiler that
 * cannot read it. */
static bool driver_own_module_name(const char *path) {
    size_t n = strlen(path);
    return !strcmp(path, "/dev/null") || (n > 9 && !strcmp(path + n - 9, ".rapidmod"));
}

/* -working-directory: every relative path is one of that folder, and a source is called by its whole path. */
static bool driver_enter(Driver *d) {
    if (!d->folder) return true;
    if (!getcwd(d->start, sizeof(d->start))) return driver_error(d, NULL, "cannot find the current folder: %s", strerror(errno));
    d->folder = one_path_clean(&d->text, d->start, d->folder);
    if (chdir(d->folder)) return driver_error(d, NULL, "cannot use the working directory '%s': %s", d->folder, strerror(errno));
    if (!d->sema.one.paths.compilation_dir) d->sema.one.paths.compilation_dir = d->folder;
    for (size_t i = 0; i < d->sources.count; ++i) {
        char *whole = strdup(one_path_clean(&d->text, d->folder, d->sources.items[i]));
        if (!whole) return driver_error(d, NULL, "cannot allocate argument");
        free(d->sources.items[i]);
        d->sources.items[i] = whole;
    }
    return true;
}

/* Where the map wants the object of a source, or NULL. */
static const char *driver_mapped(Driver *d, const char *source) {
    return d->map.count ? output_map_path(&d->map, one_path_clean(&d->text, d->folder, source), "object") : NULL;
}

static bool driver_read_map(Driver *d) {
    const char *why;
    return !d->map_path || output_map_read(&d->text, d->map_path, d->folder, &d->map, &why) || driver_error(d, NULL, "%s", why);
}

static bool driver_paths(Driver *d) {
    if (!driver_enter(d) || !driver_read_map(d)) return false;
    if ((d->cache_readonly || d->cache_stats) && !d->cache_dir)
        return driver_error(d, NULL, "build cache controls require --build-cache-dir");
    if (d->batch) {
        if (d->sources.count || d->audit || d->out || d->typecheck)
            return driver_error(d, NULL, "--batch requires only source/output pairs from the manifest");
        if (!load_batch_tsv(d)) return false;
    }
    if (d->batch && (d->map_path || d->folder))
        return driver_error(d, NULL, "--batch names every output itself: no '-output-file-map' and no '-working-directory'");
    if (!driver_settle_sources(d)) return false;
    bool metadata = d->emit_interface || d->emit_symbols;
    if (d->audit && (metadata || d->sources.count || d->out || d->header || d->emit_header ||
                     d->module || d->emit_module || d->compile || d->dia || d->image_out))
        return driver_error(d, NULL, "--audit does not take compilation outputs or additional inputs");
    if (!d->audit && !d->sources.count) return driver_error(d, NULL, "no input files");
    for (size_t i = 0; !d->batch && i < d->sources.count; ++i)
        if (!has_swift_ext(d->sources.items[i]))
            return driver_error(d, NULL, "unexpected input file: %s", d->sources.items[i]);
    if (!diag_set_warning_flags(d->log->engine, d->warnings_as_errors, d->ignore_warnings))
        return driver_error(d, NULL, "conflicting options '-warnings-as-errors' and '-suppress-warnings'");
    d->sema.one.warnings_as_errors = d->warnings_as_errors;
    d->sema.one.suppress_warnings = d->ignore_warnings;
    if (d->typecheck && (metadata || d->out || d->compile || d->module || d->emit_module))
        return driver_error(d, NULL, "-typecheck emits only an Objective-C header");
    if (d->imports.count > MAX_IMPORT_MODS)
        return driver_error(d, NULL, "too many imported modules");
    SemaOptions *o = &d->sema;
    if (!o->module_name) {
        o->module_name = "Main";
        if ((metadata || d->emit_module || d->emit_header) && d->sources.count == 1) {
            const char *path = d->sources.items[0];
            const char *base = strrchr(path, '/');
            base = base ? base + 1 : path;
            size_t n = strcspn(base, ".");
            if (n && n < sizeof(d->module_name)) {
                memcpy(d->module_name, base, n);
                d->module_name[n] = 0;
                o->module_name = d->module_name;
            }
        }
    }
    const char *name = o->module_name;
    if (!*name || strlen(name) >= sizeof(d->module_name) || isdigit((unsigned char)*name) ||
        strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != strlen(name))
        return driver_error(d, NULL, "module name \"%s\" is not a valid identifier", name);
    if (!strcmp(name, "Swift")) return driver_error(d, NULL, "module name \"Swift\" is reserved for the standard library");
    if (d->emit_module && !d->compile && !d->batch && d->out) {
        if (d->module && strcmp(d->module, d->out))
            return driver_error(d, NULL, "conflicting module output paths");
        d->module = d->out;
        d->out = NULL;
    }
    if (d->emit_module && !d->module) {
        snprintf(d->module_path, sizeof(d->module_path), "%s.rapidmod", name);
        d->module = d->module_path;
    }
    if (d->emit_module && !driver_own_module_name(d->module))
        return driver_error(d, d->module, "only a '.rapidmod' module can be written: other compilers cannot read it");
    if (metadata && !d->compile && !d->batch && d->out) {
        const char **dest = d->emit_interface ? &d->interface : &d->symbols;
        if (*dest && strcmp(*dest, d->out))
            return driver_error(d, NULL, "conflicting metadata output paths");
        *dest = d->out;
        d->out = NULL;
    }
    /* Without library evolution clients lay out classes and call their methods by what the interface lists, and it
     * lists neither storage nor methods that are not public. */
    if (d->emit_interface && !d->library_evolution)
        return driver_error(d, d->interface, "a module interface needs '-enable-library-evolution'");
    if (d->emit_interface && !d->interface) {
        snprintf(d->interface_path, sizeof(d->interface_path), "%s.swiftinterface", name);
        d->interface = d->interface_path;
    }
    if (d->symbol_dir && d->symbols)
        return driver_error(d, NULL, "conflicting symbol graph destinations");
    if (d->emit_symbols && !d->symbols) {
        const char *dir = d->symbol_dir ? d->symbol_dir : ".";
        int n = snprintf(d->symbol_path, sizeof(d->symbol_path), "%s/%s.symbols.json", dir, name);
        if (n < 0 || (size_t)n >= sizeof(d->symbol_path))
            return driver_error(d, dir, "symbol graph path too long");
        if (d->symbol_dir && mkdir(dir, 0777) != 0 && errno != EEXIST)
            return driver_error(d, dir, "cannot create symbol graph directory: %s", strerror(errno));
        d->symbols = d->symbol_path;
    }
    if (d->emit_header && !d->header) {
        snprintf(d->header_path, sizeof(d->header_path), "%s-Swift.h", name);
        d->header = d->header_path;
    }
    if (!d->batch && !d->typecheck && !d->audit && !d->compile && (d->out || (!d->module && !d->header && !metadata)))
        return driver_error(d, NULL, "a program cannot be linked yet: '-c' writes an object for each file");
    const bool combined = o->one.whole_module && !o->one.split_objects;
    if (d->out && d->sources.count > 1 && !combined)
        return driver_error(d, NULL, "cannot specify -o when generating multiple output files");
    if (!d->batch && !d->typecheck && !d->audit) {
        const char *only = d->sources.count == 1 ? driver_mapped(d, d->sources.items[0]) : NULL;
        if (combined && d->compile) {
            const char *mapped = output_map_path(&d->map, "", "object");
            char object[sizeof(d->module_name) + 2];
            snprintf(object, sizeof(object), "%s.o", name);
            const char *path = d->out ? d->out : mapped ? mapped : object;
            if (!driver_add(d, &d->objects, path)) return false;
        } else if (d->out && !only) {
            if (!driver_add(d, &d->objects, d->out)) return false;
        } else if (d->compile) {
            for (size_t i = 0; i < d->sources.count; ++i) {
                const char *path = d->sources.items[i];
                const char *mapped = driver_mapped(d, path);
                if (mapped) {
                    if (!driver_add(d, &d->objects, mapped)) return false;
                    continue;
                }
                const char *base = strrchr(path, '/');
                base = base ? base + 1 : path;
                const char *end = strrchr(base, '.');
                size_t len = end ? (size_t)(end - base) : strlen(base);
                char obj[PATH_MAX];
                if (!len || len > sizeof(obj) - 3)
                    return driver_error(d, path, "invalid source basename");
                memcpy(obj, base, len);
                memcpy(obj + len, ".o", 3);
                if (!driver_add(d, &d->objects, obj)) return false;
            }
        }
    }
    if (!driver_sdk(d)) return false;
    if (o->one.import_underlying_module && o->bridging_header)
        return driver_error(d, NULL, "using bridging headers with framework targets is unsupported");
    o->import_rapidmods = (const char **)d->imports.items;
    o->import_count = d->imports.count;
    o->defines = (const char **)d->defines.items;
    o->define_count = d->defines.count;
    o->clang_modulemaps = (const char **)d->modulemaps.items;
    o->clang_modulemap_count = d->modulemaps.count;
    o->one.c_args = (const char *const *)d->c_args.items;
    o->one.c_arg_count = d->c_args.count;
    o->include_dirs = (const char **)d->includes.items;
    o->include_dir_count = d->includes.count;
    o->framework_dirs = (const char **)d->frameworks.items;
    o->framework_dir_count = d->frameworks.count;
    OnePaths *paths = &o->one.paths;
    paths->file_maps = (const char *const *)d->file_maps.items;
    paths->file_map_count = (uint32_t)d->file_maps.count;
    paths->debug_maps = (const char *const *)d->debug_maps.items;
    paths->debug_map_count = (uint32_t)d->debug_maps.count;
    paths->coverage_maps = (const char *const *)d->coverage_maps.items;
    paths->coverage_map_count = (uint32_t)d->coverage_maps.count;
    o->script_mode = !d->library && !d->batch && d->sources.count == 1;
    o->one.open_caps = (const char *const *)d->one_open.items;
    o->one.open_cap_count = d->one_open.count;
    o->one.module_images = (const char *const *)d->module_images.items;
    o->one.module_image_count = d->module_images.count;
    o->one.implicit_imports = (const char *const *)d->implicit_imports.items;
    o->one.implicit_import_count = d->implicit_imports.count;
    o->one.module_aliases = (const char *const *)d->module_aliases.items;
    o->one.module_alias_count = d->module_aliases.count;
    o->one.plugins = d->plugins;
    o->one.plugin_count = d->plugin_count;
    o->one.features = (const char *const *)d->features.items;
    o->one.feature_count = d->features.count;
    o->one.sdk_root = d->sdk_root;
    o->one.library = d->library;
    o->one.evolution = d->library_evolution;
    o->one.debug_lines = d->debug;
    o->one.debug_variables = d->debug_variables;
    o->one.optimize = d->optimization == OPT_SIZE ? 2 : d->optimization == OPT_SPEED ? 1 : 0;
    if (d->emit_module || d->module)
        return driver_error(d, d->module, "legacy rapidmod emission has been removed; use '--emit-module-image'");
    if (!o->language_mode) o->language_mode = 5;
    {
        char name[64];
        if (!o->one.sdk_image)
            return driver_error(d, NULL, "no SDK image: run 'rapid sdk init', pass '--sdk-image', or place '%s' in "
                                "~/.cache/rapid/ or sdk/ beside the binary", driver_image_name(d, name));
        /* Only a compilation tells whether the program is right. Without objects to write, it runs for that alone. */
        const bool others = d->typecheck || d->header || d->interface || d->symbols;
        const bool verdict = others && !d->batch && !d->objects.count;
        for (size_t i = 0; verdict && i < d->sources.count; ++i)
            if (!driver_add(d, &d->objects, "/dev/null")) return false;
    }
    if (d->image.survey) {
        if (!d->batch || !o->one.report || d->module || d->header || d->interface || d->symbols || d->compile)
            return driver_error(d, d->image_out, "a survey requires --batch and --one-report without build outputs");
        for (size_t i = 0; i < d->objects.count; ++i)
            if (strcmp(d->objects.items[i], "/dev/null"))
                return driver_error(d, d->objects.items[i], "a survey requires /dev/null for every object");
    }
    if (d->image_out) o->one.module_image_out = &d->image;
    return true;
}

/* Identify hard links by inode. Normalize the parent of new outputs too. */
typedef struct {
    const char *path;
    char *key;
    bool output;
} DriverPath;

static int path_order(const void *a, const void *b) {
    const DriverPath *x = a, *y = b;
    int cmp = strcmp(x->key, y->key);
    if (cmp) return cmp;
    if (x->output != y->output) return x->output ? 1 : -1;
    return strcmp(x->path, y->path);
}

/* Batch outputs usually share a directory. Resolve its identity and
 * case rules once per run of adjacent destinations. */
typedef struct {
    char spelling[PATH_MAX], resolved[PATH_MAX];
    bool fold;
} DriverParent;

static bool driver_path(Driver *d, DriverPath *slot, const char *path, bool output,
                        DriverParent *parent, DriverCachedObject *cached) {
    slot->path = path;
    slot->output = output;
    struct stat st;
    char key[2 * PATH_MAX + 1];
    if (cached) cached->existing = 0;
    if (lstat(path, &st) == 0) {
        bool symlink = S_ISLNK(st.st_mode);
        if (symlink && stat(path, &st))
            return driver_error(d, path, output ? "invalid output link" : "cannot read input file");
        if (!S_ISREG(st.st_mode) || access(path, output ? W_OK : R_OK))
            return driver_error(d, path, output ? "invalid output file" : "cannot read input file");
        if (output && (symlink || st.st_nlink != 1)) d->cache.linked_output = true;
        if (cached) cached->existing = st.st_mode;
        snprintf(key, sizeof(key), "%llu:%llu", (unsigned long long)st.st_dev,
                 (unsigned long long)st.st_ino);
    } else {
        if (!output || errno != ENOENT) return driver_error(d, path, "%s", strerror(errno));
        const char *slash = strrchr(path, '/');
        char dir[PATH_MAX];
        if (!slash) strcpy(dir, ".");
        else {
            size_t len = (size_t)(slash - path) + 1;
            if (len >= sizeof(dir) || !slash[1]) return driver_error(d, path, "invalid output path");
            memcpy(dir, path, len);
            dir[len] = 0;
        }
        if (strcmp(parent->spelling, dir)) {
            if (!realpath(dir, parent->resolved)) return driver_error(d, path, "%s", strerror(errno));
            strcpy(parent->spelling, dir);
#ifdef _PC_CASE_SENSITIVE
            parent->fold = pathconf(parent->resolved, _PC_CASE_SENSITIVE) == 0;
#endif
        }
        int n = snprintf(key, sizeof(key), "%s/%s", parent->resolved, slash ? slash + 1 : path);
        if (n < 0 || (size_t)n >= sizeof(key)) return driver_error(d, path, "output path too long");
        if (parent->fold)
            for (char *p = key; *p; p++) *p = (char)tolower((unsigned char)*p);
    }
    slot->key = strdup(key);
    return slot->key || driver_error(d, path, "cannot allocate path");
}

static bool driver_check_paths(Driver *d) {
    d->dia_ready = false;
    const StrList *lists[] = {&d->sources, &d->imports, &d->modulemaps, &d->arg_files, &d->module_images, &d->objects};
    const size_t nlists = sizeof(lists)/sizeof(*lists);
    const char *other[] = {d->batch, d->sema.bridging_header, d->sema.sdk_table_path,
                           d->image_out ? d->sema.one.sdk_image : NULL,
                           d->module, d->header, d->interface, d->symbols, d->dia, d->image_out,
                           d->image_out ? d->sema.one.report : NULL};
    size_t total = sizeof(other)/sizeof(*other);
    for (size_t i = 0; i < nlists; ++i) total += lists[i]->count;
    if (d->cache_dir && d->objects.count && !d->cache.objects)
        d->cache.objects = calloc(d->objects.count, sizeof(*d->cache.objects));
    DriverParent parent = {0};
    DriverPath *paths = calloc(total, sizeof(*paths));
    if (!paths) return driver_error(d, NULL, "cannot allocate paths");
    size_t n = 0;
    bool ok = true;
    for (size_t i = 0; i < nlists && ok; ++i) {
        for (size_t k = 0; k < lists[i]->count && ok; ++k) {
            const char *path = lists[i]->items[k];
            if (lists[i] == &d->objects && !strcmp(path, "/dev/null")) continue;
            bool object = lists[i] == &d->objects;
            DriverCachedObject *cached = object && d->cache.objects ? &d->cache.objects[k] : NULL;
            ok = driver_path(d, paths + n++, path, object, &parent, cached);
        }
    }
    for (size_t i = 0; i < sizeof(other)/sizeof(*other) && ok; ++i)
        if (other[i] && strcmp(other[i], "/dev/null"))
            ok = driver_path(d, paths + n++, other[i], i >= 4, &parent, NULL);
    if (ok) {
        qsort(paths, n, sizeof(*paths), path_order);
        for (size_t i = 1; i < n; ++i) {
            if (paths[i].output && !strcmp(paths[i-1].key, paths[i].key)) {
                ok = driver_error(d, paths[i].path, paths[i-1].output ?
                                  "duplicate output path" : "output overlaps an input");
                break;
            }
        }
    }
    for (size_t i = 0; i < n; ++i) free(paths[i].key);
    free(paths);
    d->dia_ready = ok;
    return ok;
}

/* The exact snapshot is a proof of a successful, diagnostic-free run.
 * It stores the dependency keys and the original metadata bytes. A changed
 * source still goes through semantic analysis, even for a trivia-only edit. */
static bool driver_snapshot(const Driver *d, const SemaContext *loaded, BCDigest *out) {
    const uint32_t products[] = {d->objects.count != 0, d->module != NULL, d->emit_module,
                                 d->interface != NULL, d->image_out != NULL};
    *out = d->cache.config;
    driver_mix_text(out, "rapidc-snapshot-v1");
    driver_mix(out, products, sizeof(products));
    for (size_t i = 0; i < d->sources.count; ++i) {
        if (loaded) {
            const SemaFile *f = &loaded->files[i];
            if (!f->src || !f->parsed) return false;
            driver_mix(out, f->src, f->src_len);
        } else {
            BCBytes source;
            if (!driver_read_bytes(d->sources.items[i], &source)) return false;
            driver_mix(out, source.data, source.size);
            free((void *)source.data);
        }
    }
    return true;
}

static bool driver_same_digest(BCDigest a, BCDigest b) {
    return memcmp(a.bytes, b.bytes, sizeof(a.bytes)) == 0;
}

static bool driver_cache_fetch(Driver *d, const BCBuildKey *keys) {
    bool complete = true;
    enum { batch = 64 };
    BCLookup requests[batch];
    for (size_t first = 0; first < d->objects.count; first += batch) {
        size_t n = d->objects.count - first;
        if (n > batch) n = batch;
        if (d->cache.store) {
            for (size_t j = 0; j < n; ++j) requests[j].key = keys[first + j].key;
            bc_get_many(d->cache.store, requests, n);
        }
        for (size_t j = 0; j < n; ++j) {
            DriverCachedObject *o = &d->cache.objects[first + j];
            o->build = keys[first + j];
            BCArtifacts *a = &o->blob;
            if (d->cache.store) {
                *a = requests[j].value;
                o->hit = requests[j].status == BC_OK;
            } else o->hit = driver_cache_get(d, o->build.key, a);
            o->hit = o->hit && driver_same_digest(a->dependency_hash, o->build.dependency_hash) &&
                     a->object.size >= sizeof(struct mach_header_64) &&
                     !a->rapidmod.size && !a->swiftinterface.size;
            if (!o->hit) { bc_artifacts_free(a); complete = false; }
        }
    }
    return complete;
}

static bool driver_cache_begin(Driver *d, const SemaContext *ctx) {
    DriverCache *c = &d->cache;
    size_t count = d->objects.count;
    if (!d->cache_dir || c->linked_output || d->check_twice || d->sema.one.report || d->image.survey ||
        (!count && !d->module && !d->interface) ||
        (count && count != d->sources.count && !d->sema.one.whole_module) || d->typecheck || d->sema.bridging_header ||
        d->sema.one.import_underlying_module || d->modulemaps.count || d->header || d->symbols ||
        (d->module && !strcmp(d->module, "/dev/null")) ||
        (d->interface && !strcmp(d->interface, "/dev/null")) ||
        (d->image_out && !strcmp(d->image_out, "/dev/null"))) return false;
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(d->objects.items[i], "/dev/null")) return false;
    if (!driver_cache_config(d, ctx) || !driver_snapshot(d, NULL, &c->snapshot)) return false;
    if (count && !c->objects) return false;
    if (!d->cache_readonly)
        (void)bc_open(d->cache_dir, DRIVER_CACHE_LIMIT, &c->store);
    c->active = true;
    BCArtifacts *a = &c->manifest;
    if (!driver_cache_get(d, c->snapshot, a)) return false;
    if (!driver_same_digest(a->dependency_hash, c->config) ||
        a->object.size != count * sizeof(BCBuildKey) ||
        (a->rapidmod.size != 0) != (d->module != NULL || d->image_out != NULL) ||
        (a->swiftinterface.size != 0) != (d->interface != NULL)) {
        bc_artifacts_free(a);
        return false;
    }
    c->ready = true;
    return driver_cache_fetch(d, a->object.data);
}

/* For a partial rebuild derive the dependency graph from the actual input
 * bytes consumed by the compiler. Avoid saving an inconsistent snapshot
 * if a file changed between import discovery and parsing. */
static bool driver_cache_plan(Driver *d, const SemaContext *ctx) {
    DriverCache *c = &d->cache;
    if (!c->active || ctx->has_errors || ctx->diag_count || ctx->file_count != d->sources.count)
        return false;
    BCDigest actual;
    if (!driver_snapshot(d, ctx, &actual) || !driver_same_digest(actual, c->snapshot)) return false;
    if (c->ready || !d->objects.count) return true;
    if (ctx->opts.one.whole_module) {
        /* An inlined body can change any partition, even across private dependencies. */
        BCBuildKey *keys = calloc(d->objects.count, sizeof(*keys));
        if (!keys) return false;
        for (size_t i = 0; i < d->objects.count; ++i) {
            keys[i].key = keys[i].dependency_hash = actual;
            driver_mix_text(&keys[i].key, "whole-object");
            driver_mix(&keys[i].key, &i, sizeof(i));
        }
        (void)driver_cache_fetch(d, keys);
        free(keys);
        return true;
    }
    size_t n = ctx->file_count;
    BCBytes *sources = calloc(n, sizeof(*sources));
    BCBuildKey *keys = calloc(n, sizeof(*keys));
    bool ok = sources && keys;
    bool exact = d->debug;
    for (size_t i = 0; ok && i < n; ++i) {
        const SemaFile *f = &ctx->files[i];
        sources[i] = (BCBytes){f->src, f->src_len};
        /* A forced try emits its source location on the error path. */
        if (strstr(f->src, "try!") || strstr(f->src, "JSONEncoder") ||
            strstr(f->src, "JSONDecoder") || strstr(f->src, "Result<")) exact = true;
    }
    if (ok) ok = bc_swift_units((const char *const *)d->sources.items, sources, n,
                                 c->config, exact, keys) == BC_OK;
    if (ok) (void)driver_cache_fetch(d, keys);
    free(keys);
    free(sources);
    return ok;
}

static bool driver_cache_matches(const char *path, BCBytes bytes) {
    struct stat st;
    if (lstat(path, &st) || !S_ISREG(st.st_mode) || (uint64_t)st.st_size != bytes.size)
        return false;
    BCBytes current;
    if (!driver_read_bytes(path, &current)) return false;
    bool equal = current.size == bytes.size && !memcmp(current.data, bytes.data, current.size);
    free((void *)current.data);
    return equal;
}

/* The bytes of an output beside its place. What is left of a failed one is removed. */
static bool driver_temp_output(const Driver *d, const char *path, OutFile *f, const DriverCachedObject *object, BCBytes bytes) {
    char why[1200] = "";
    if (!out_open(f, path, why, sizeof(why))) return driver_error(d, path, "%s", why);
    if (object && object->existing && chmod(f->temporary, object->existing & 0777)) {
        int err = errno;
        out_drop(f);
        return driver_error(d, path, "cannot set output permissions: %s", strerror(err));
    }
    if (!bytes.size || out_write(f, bytes.data, bytes.size, why, sizeof(why))) return true;
    out_drop(f);
    return driver_error(d, path, "%s", why);
}

static bool driver_object_paths(Driver *d, DriverResult *results, const char **outs) {
    DriverCache *c = &d->cache;
    for (size_t i = 0; i < d->objects.count; ++i) {
        const char *path = d->objects.items[i];
        DriverCachedObject *o = &c->objects[i];
        results[i].ok = o->hit;
        if (o->hit) ++c->hits;
        else ++c->misses;
        outs[i] = path;
        if (o->hit && o->existing && driver_cache_matches(path, o->blob.object)) continue;
        if (!driver_temp_output(d, path, &o->staged, o, o->blob.object)) return false;
        outs[i] = o->staged.temporary;
    }
    return true;
}

static bool driver_publish_objects(Driver *d, const DriverResult *results) {
    DriverCache *c = &d->cache;
    for (size_t i = 0; i < d->objects.count; ++i) {
        DriverCachedObject *o = &c->objects[i];
        if (!results[i].ok) { c->active = false; continue; }
        if (!o->staged.temporary) continue;
        const char *path = d->objects.items[i];
        BCArtifacts a = {.dependency_hash = o->build.dependency_hash};
        bool save = !o->hit && c->store && driver_read_bytes(o->staged.temporary, &a.object);
        char why[1200];
        bool published = out_commit(&o->staged, why, sizeof(why));
        o->staged = (OutFile){0};
        if (!published) {
            free((void *)a.object.data);
            return driver_error(d, path, "%s", why);
        }
        if (save && a.object.size && bc_put(c->store, o->build.key, &a) == BC_OK) ++c->writes;
        free((void *)a.object.data);
    }
    return true;
}

/* A full hit needs no compiler workers. At most four independent stripes
 * check and restore outputs. No thread forks or touches the store. */
typedef struct {
    const Driver *driver;
    DriverResult *results;
    unsigned first, stride;
    bool ok;
} DriverRestore;

static void *driver_restore_stripe(void *arg) {
    DriverRestore *r = arg;
    const Driver *d = r->driver;
    for (size_t i = r->first; i < d->objects.count; i += r->stride) {
        const char *path = d->objects.items[i];
        const DriverCachedObject *o = &d->cache.objects[i];
        BCBytes bytes = o->blob.object;
        if (!o->existing || !driver_cache_matches(path, bytes)) {
            OutFile out;
            char why[1200];
            if (!driver_temp_output(d, path, &out, o, bytes)) return NULL;
            if (!out_commit(&out, why, sizeof(why))) {
                driver_error(d, path, "%s", why);
                return NULL;
            }
        }
        r->results[i].ok = true;
    }
    r->ok = true;
    return NULL;
}

static bool driver_restore_all(Driver *d, DriverResult *results) {
    unsigned jobs = d->jobs > 4 ? 4 : d->jobs;
    if (d->objects.count < 12 || !jobs) jobs = 1;
    DriverRestore work[4];
    pthread_t threads[3];
    unsigned spawned = 0;
    for (unsigned i = 0; i < jobs; ++i) {
        work[i] = (DriverRestore){d, results, i, jobs, false};
        if (i + 1 < jobs && !pthread_create(&threads[spawned], NULL, driver_restore_stripe, &work[i]))
            ++spawned;
        else driver_restore_stripe(&work[i]);
    }
    for (unsigned i = 0; i < spawned; ++i) pthread_join(threads[i], NULL);
    for (unsigned i = 0; i < jobs; ++i) if (!work[i].ok) return false;
    d->cache.hits += d->objects.count;
    return true;
}

static bool driver_cached_jobs(Driver *d, SemaContext *ctx, DriverResult *results) {
    size_t n = d->objects.count;
    size_t hits = 0;
    while (hits < n && d->cache.objects[hits].hit) ++hits;
    if (hits == n) {
        if (d->image_out && !d->cache.ready && !d->image.data) sema_one_open(ctx);
        return driver_restore_all(d, results);
    }
    const char **outs = calloc(n, sizeof(*outs));
    if (!outs) return driver_error(d, NULL, "cannot allocate object paths");
    size_t misses = d->cache.misses;
    bool ok = driver_object_paths(d, results, outs);
    if (ok && d->cache.misses > misses && !driver_emit_jobs(d, ctx, outs, n, d->jobs, results))
        ok = driver_error(d, NULL, "worker pool failed: %s", strerror(errno));
    if (ok) ok = driver_publish_objects(d, results);
    free(outs);
    return ok;
}

/* `*refused`: how many files have no object. In a batch that alone is no failure. */
static bool driver_emit_objects(Driver *d, SemaContext *ctx, size_t *refused) {
    size_t count = d->objects.count;
    const bool decided = sema_one_decides(&d->sema.one); /* then the findings of the older checker do not count */
    if (count) {
        DriverResult *results = calloc(count, sizeof(*results));
        if (!results) return driver_error(d, NULL, "cannot allocate batch results");
        for (size_t i = 0; !decided && d->batch && ctx->diag_count && i < count; ++i) {
            const SemaFile *f = &ctx->files[i];
            const SemaDiagnostic *diag = f->parsed && f->sema_ok ? driver_first_error(d, ctx, f->path) : NULL;
            if (!diag) continue; /* the frontend already has a reason for the rest */
            results[i].blocked = true;
            snprintf(results[i].reason, sizeof(results[i].reason), "error at line %u: %s",
                     diag->line, diag->message);
        }
        if (d->cache.active) {
            if (!driver_cached_jobs(d, ctx, results)) { free(results); return false; }
        } else if (!driver_emit_jobs(d, ctx, (const char *const *)d->objects.items, count, d->jobs, results)) {
            int saved = errno;
            free(results);
            return driver_error(d, NULL, "worker pool failed: %s", strerror(saved));
        }
        bool ok = true;
        for (size_t i = 0; i < count; ++i) {
            const char *path = d->sources.items[i];
            *refused += !results[i].ok;
            if (results[i].ok) {
                size_t inputs = ctx->opts.one.whole_module && !ctx->opts.one.split_objects ? d->sources.count : 1;
                for (size_t j = 0; !d->json && j < inputs; j++)
                    printf("%s\t%s\n", d->image.survey ? "CHECKED" : "OK", d->sources.items[i + j]);
            } else {
                if (ctx->opts.one.whole_module && !results[i].blocked &&
                    results[i].diagnostic_file < d->sources.count)
                    path = d->sources.items[results[i].diagnostic_file];
                const char *reason = results[i].reason[0] ? results[i].reason : "unsupported";
                bool print = !d->batch || d->json || d->sema.dump_diag;
                if (print || d->dia) {
                    DiagSeverity severity = d->batch ? DIAG_NOTE : DIAG_ERROR;
                    DriverPosition at = driver_position(d, path, 1, 1);
                    if (!d->batch || decided || !driver_first_error(d, ctx, path)) driver_record(d, &at, severity, reason);
                    if (print) driver_print(d, &at, severity, reason);
                }
                if (!d->json) printf("FALLBACK\t%s\t%s\n", path, reason);
                if (!d->batch) ok = false;
            }
        }
        free(results);
        if (!ok) return false;
    }
    return true;
}

/* Evaluate the same configuration as this compilation. Clients importing
 * the interface may have entirely different -D flags and search paths. */
static bool driver_loaded_module(void *ctx, StrView mod) {
    char name[256];
    return driver_import_root(mod, name) && driver_ctx_sdk_has_module(ctx, name);
}

static bool driver_eval_guard(const MacroConfig *cfg, const char *src, uint32_t len, bool *take) {
    /* The parser exposes whole files. Parse the condition without the body
     * so a guard inside an inlinable function uses the same evaluator too. */
    if (len > UINT32_MAX - 10) return false;
    Arena tmp;
    arena_init(&tmp, 4096);
    char *input = arena_alloc(&tmp, (size_t)len + 11, 1);
    bool ok = false;
    if (input) {
        memcpy(input, "#if", 3);
        memcpy(input + 3, src, len);
        memcpy(input + 3 + len, "\n#endif", 8);
        ParseResult result = {0};
        SourceFile *file = parse_source_file(&tmp, input, len + 10, &result);
        if (file && result.ok && file->decl_count == 1 && file->decls[0]->kind == DECL_IF_CONFIG &&
            file->decls[0]->as.if_config.clause_count == 1) {
            const AstExpr *cond = file->decls[0]->as.if_config.clauses[0].condition;
            if (!macro_eval_if_config(cfg, cond, take)) *take = false;
            ok = true;
        }
    }
    arena_free(&tmp);
    return ok;
}

static const char *driver_interface_source(Arena *a, SemaContext *ctx, const SemaFile *f) {
    if (!f->src || !strstr(f->src, "#if")) return f->src;
    char *copy = arena_copy_bytes(a, f->src, f->src_len);
    if (!copy) return NULL;
    MacroConfig cfg = driver_config(ctx, driver_loaded_module, ctx);
    cfg.file_path = f->path;
    typedef struct Branch {
        struct Branch *parent;
        bool outer, taken;
    } Branch;
    Branch *branch = NULL;
    bool active = true;
    Lexer lex;
    lexer_init(&lex, f->src, f->src_len);
    Token tok = lexer_next(&lex);
    while (tok.kind != TOK_EOF) {
        TokKind kind = tok.kind;
        if (kind != TOK_HASH_IF && kind != TOK_HASH_ELSEIF &&
            kind != TOK_HASH_ELSE && kind != TOK_HASH_ENDIF) {
            if (!active) memset(copy + tok.start, ' ', tok.len);
            tok = lexer_next(&lex);
            continue;
        }
        uint32_t start = tok.start, guard = start + tok.len, end = guard;
        tok = lexer_next(&lex);
        while (tok.kind != TOK_EOF && !(tok.flags & TOK_FLAG_AT_BOL)) {
            end = tok.start + tok.len;
            tok = lexer_next(&lex);
        }
        memset(copy + start, ' ', end - start);
        if (kind == TOK_HASH_IF) {
            Branch *next = ARENA_ALLOC(a, Branch);
            if (!next) return NULL;
            *next = (Branch){.parent = branch, .outer = active};
            branch = next;
        }
        if (!branch) return NULL;
        if (kind == TOK_HASH_ENDIF) {
            active = branch->outer;
            branch = branch->parent;
            continue;
        }
        active = branch->outer && !branch->taken;
        if (active && kind != TOK_HASH_ELSE &&
            !driver_eval_guard(&cfg, f->src + guard, end - guard, &active)) return NULL;
        if (active) branch->taken = true;
    }
    return branch ? NULL : copy;
}

static bool driver_render_text(const Driver *d, SemaContext *ctx, bool graph,
                               char **text, size_t *len) {
    size_t n = ctx->file_count;
    bool ok;
    if (graph) {
        SwiftGraphUnit *units = calloc(n, sizeof(*units));
        if (!units) return driver_error(d, NULL, "cannot allocate symbol graph inputs");
        for (size_t i = 0; i < n; ++i) {
            const SemaFile *f = &ctx->files[i];
            /* Use the selected declarations for this target and its defines. */
            units[i] = (SwiftGraphUnit){.path = f->path, .source = f->src,
                                       .length = f->src_len, .file = f->ast};
        }
        uint32_t v = ctx->opts.minos_ver;
        char minimum[32];
        snprintf(minimum, sizeof(minimum), "%u.%u.%u", v >> 16, (v >> 8) & 255, v & 255);
        const char *env = ctx->opts.target_env;
        SwiftGraphOptions opts = {
            .module_name = ctx->opts.module_name,
            .architecture = ctx->opts.target_arch,
            .vendor = d->vendor[0] ? d->vendor : NULL,
            .operating_system = sdk_system_name(d->platform),
            .minimum_version = minimum,
            .target_environment = env && *env ? env : NULL
        };
        SwiftGraphDiagnostic diag = {0};
        ok = swift_symbol_graph_emit(units, n, &opts, text, len, &diag);
        if (!ok) driver_diag(d, diag.unit_index < n ? units[diag.unit_index].path : d->symbols,
                             diag.loc.line, diag.loc.col, DIAG_ERROR, diag.message);
        free(units);
    } else {
        SwiftInterfaceUnit *units = calloc(n, sizeof(*units));
        if (!units) return driver_error(d, NULL, "cannot allocate interface inputs");
        Arena scratch;
        arena_init(&scratch, 8192);
        for (size_t i = 0; i < n; ++i) {
            const SemaFile *f = &ctx->files[i];
            /* Reparse the selected bytes, before semantic rewrites and synthesis. */
            const char *src = driver_interface_source(&scratch, ctx, f);
            if (!src) {
                arena_free(&scratch);
                free(units);
                return driver_error(d, f->path, "cannot select interface declarations");
            }
            units[i] = (SwiftInterfaceUnit){.source = src, .length = f->src_len};
        }
        SwiftInterfaceOptions opts = {
            .module_name = ctx->opts.module_name,
            .target_triple = d->triple,
            .disable_library_evolution = !d->library_evolution,
            .language_mode = ctx->opts.language_mode,
            .language_mode_minor = ctx->opts.language_mode_minor
        };
        SwiftInterfaceDiagnostic diag = {0};
        ok = swift_interface_emit_buf(units, n, &opts, text, len, &diag);
        arena_free(&scratch);
        if (!ok) driver_diag(d, diag.unit_index < n ? ctx->files[diag.unit_index].path : d->interface,
                             diag.loc.line, diag.loc.col, DIAG_ERROR, diag.message);
        free(units);
    }
    return ok;
}

/* Stage module artifacts beside their destinations. A failed serializer or
 * object job must not publish a partial interface or truncate an old one. */
typedef struct {
    const char *path;
    enum { ART_MODULE, ART_HEADER, ART_INTERFACE, ART_GRAPH } kind;
    OutFile file;               /* `temporary` is NULL if there is none */
} DriverArtifact;

static bool driver_stage(const Driver *d, SemaContext *ctx, DriverArtifact *file) {
    const char *path = file->path;
    if (!path) return true;
    BCBytes cached = {0};
    if (d->cache.active && d->cache.ready) {
        if (file->kind == ART_MODULE) cached = d->cache.manifest.rapidmod;
        if (file->kind == ART_INTERFACE) cached = d->cache.manifest.swiftinterface;
        if (cached.size && driver_cache_matches(path, cached)) return true;
    }
    if (!driver_temp_output(d, path, &file->file, NULL, cached)) {
        file->file = (OutFile){0};
        return false;
    }
    const char *out = file->file.temporary;
    if (cached.size) return true;
    if (file->kind == ART_MODULE)
        return driver_error(d, path, "legacy rapidmod emission has been removed; use '--emit-module-image'");
    if (file->kind == ART_HEADER)
        return emit_objc_header_if_requested(d, ctx, out) || driver_error(d, path, "failed writing header");
    char *text = NULL;
    size_t len = 0;
    if (!driver_render_text(d, ctx, file->kind == ART_GRAPH, &text, &len)) return false;
    char why[1200];
    bool ok = out_write(&file->file, text, len, why, sizeof(why)) || driver_error(d, path, "%s", why);
    free(text);
    return ok;
}

/* The manifest is published only after every file has been emitted. Keep
 * metadata and its dependency keys in the same checksummed record. */
static void driver_save_snapshot(Driver *d, BCBytes module, BCBytes interface) {
    DriverCache *c = &d->cache;
    size_t n = d->objects.count;
    BCBuildKey *keys = n ? calloc(n, sizeof(*keys)) : NULL;
    if (n && !keys) return;
    for (size_t i = 0; i < n; ++i) keys[i] = c->objects[i].build;
    BCArtifacts bundle = {.object = {keys, n * sizeof(*keys)}, .rapidmod = module,
                          .swiftinterface = interface, .dependency_hash = c->config};
    if (bc_put(c->store, c->snapshot, &bundle) == BC_OK &&
        (d->module || d->interface || d->image_out)) ++c->writes;
    free(keys);
}

/* An image comes from the general path, including when the older front end could not read a valid program.
 * Keep its bytes private until all other requested outputs and checks have succeeded. */
static bool driver_stage_image(Driver *d, size_t refused) {
    if (!d->image_out) return true;
    if (d->image.survey) d->survey_refused = refused;
    else if (refused) {
        char ready_path[PATH_MAX];
        driver_early_image_paths(d->image_out, ready_path, sizeof(ready_path));
        unlink(ready_path);
        unlink(d->image_out);
        return driver_error(d, d->image_out, "not written: %zu of the files are refused", refused);
    }
    BCBytes bytes = d->cache.active && d->cache.ready && d->cache.manifest.rapidmod.size
                  ? d->cache.manifest.rapidmod
                  : (BCBytes){d->image.data, d->image.size};
    if (!bytes.data || !bytes.size)
        return driver_error(d, d->image_out, "cannot prepare module image: %s",
                            d->image.why ? d->image.why : "the module was not opened");
    if ((!d->check_twice || d->once) && driver_cache_matches(d->image_out, bytes)) return true;
    return driver_temp_output(d, d->image_out, &d->staged_image, NULL, bytes);
}

static bool driver_publish_image(Driver *d) {
    if (!d->staged_image.temporary) return true;
    BCBytes bytes = d->cache.active && d->cache.ready && d->cache.manifest.rapidmod.size
                  ? d->cache.manifest.rapidmod
                  : (BCBytes){d->image.data, d->image.size};
    if (d->check_twice && !d->once && driver_cache_matches(d->image_out, bytes)) return true;
    char why[1200];
    return out_commit(&d->staged_image, why, sizeof(why)) || driver_error(d, d->image_out, "%s", why);
}

static bool driver_outputs(Driver *d, SemaContext *ctx) {
    DriverArtifact files[] = {
        {.path = d->module, .kind = ART_MODULE},
        {.path = d->header, .kind = ART_HEADER},
        {.path = d->interface, .kind = ART_INTERFACE},
        {.path = d->symbols, .kind = ART_GRAPH}
    };
    size_t n = sizeof(files) / sizeof(files[0]);
    const bool decided = sema_one_decides(&d->sema.one);
    if (ctx->has_errors) { /* the older front end writes these files, and what it read is incomplete */
        static const char reason[] = "not written because a source file has errors";
        for (size_t i = 0; !decided && i < n; ++i) /* a batch: the reference compiler has the last word */
            if (files[i].path) driver_diag(d, files[i].path, 1, 1, DIAG_NOTE, reason);
        n = 0;
    }
    bool ok = true;
    for (size_t i = 0; i < n && ok; ++i) ok = driver_stage(d, ctx, &files[i]);
    DriverCache *c = &d->cache;
    if (c->active && (d->module || d->interface || d->image_out)) {
        if (c->ready) ++c->hits;
        else ++c->misses;
    }
    size_t refused = 0;
    if (ok) ok = driver_emit_objects(d, ctx, &refused);
    /* A batch goes on without the refused files. What tells other modules about this one must not: nobody knows whether the
     * program is right. */
    if (ok && decided && (refused || ctx->has_errors)) {
        const SemaDiagnostic *first = driver_first_error(d, ctx, NULL);
        for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
            if (!files[i].path) continue;
            ok = refused ? driver_error(d, files[i].path, "not written: %zu of the files are refused", refused)
                         : driver_error(d, files[i].path, "not written: the front end that writes it reports an error: %s",
                                        first ? first->message : "unknown");
        }
    }
    if (ok) ok = driver_stage_image(d, refused);
    BCBytes module = {0}, interface = {0};
    bool has_img = d->image_out && d->image.data && d->image.size;
    bool save = ok && c->active && c->store && !c->ready &&
                (!d->module || driver_read_bytes(files[0].file.temporary, &module)) &&
                (!d->interface || driver_read_bytes(files[2].file.temporary, &interface)) &&
                (!d->image_out || has_img);
    for (size_t i = 0; i < n; ++i) {
        char why[1200];
        if (!files[i].file.temporary) continue;
        if (!ok) out_drop(&files[i].file);
        else if (!out_commit(&files[i].file, why, sizeof(why))) ok = driver_error(d, files[i].path, "%s", why);
    }
    if (ok && save)
        driver_save_snapshot(d, has_img ? (BCBytes){d->image.data, d->image.size} : module, interface);
    free((void *)module.data);
    free((void *)interface.data);
    return ok;
}

static bool driver_has_warning(const SemaFile *f) {
    return f->parsed && strstr(f->src, "#warning");
}

/* The frontend expands #warning without a report. Expand a second copy of each
 * file that has one, with the operators of the whole module, and keep its warnings. */
static bool driver_collect_warnings(Driver *d, SemaContext *ctx) {
    if (!diag_would_emit(d->log->engine, DIAG_CUSTOM, DIAG_WARNING)) return true;
    size_t first = 0;
    while (first < ctx->file_count && !driver_has_warning(&ctx->files[first])) ++first;
    if (first == ctx->file_count) return true;
    Arena arena;
    arena_init(&arena, 65536);
    StrView *sources = ARENA_ALLOC_N(&arena, StrView, ctx->file_count);
    if (!sources) {
        arena_free(&arena);
        return driver_error(d, NULL, "cannot allocate warnings");
    }
    for (size_t i = 0; i < ctx->file_count; ++i)
        sources[i] = ctx->files[i].src ? sv_make(ctx->files[i].src, ctx->files[i].src_len) : sv_empty();
    const OperatorTable *operators = parse_operator_table(&arena, sources, (uint32_t)ctx->file_count);
    MacroConfig cfg = driver_config(ctx, driver_loaded_module, ctx);
    for (size_t i = first; i < ctx->file_count; ++i) {
        const SemaFile *f = &ctx->files[i];
        if (!driver_has_warning(f)) continue;
        ParseResult parsed = {0};
        SourceFile *file = parse_source_file_with(&arena, f->src, f->src_len, operators, &parsed);
        if (!file || !parsed.ok) continue;
        MacroExpandResult result = {0};
        cfg.file_path = f->path;
        (void)macro_expand_file(&arena, file, &cfg, &result);
        for (uint32_t k = 0; k < result.diag_count; ++k) {
            const MacroDiag *diag = &result.diags[k];
            if (diag->kind == MACRO_DIAG_WARNING && sv_eq_cstr(diag->name, "#warning"))
                driver_ctx_add_diag(ctx, SEMA_DIAG_WARNING, f->path, diag->loc.line, diag->loc.col, "%s",
                                    diag->msg ? diag->msg : "");
        }
    }
    arena_free(&arena);
    return true;
}

/* ---- -enable-deterministic-check ----
 * The same command runs once more in a process of its own, and what both have written has to be equal. A new process has
 * new addresses, so an order that comes from an address shows. */
static bool driver_hash_outputs(const Driver *d, const char *const *paths, size_t count, BCDigest *digests, bool second) {
    for (size_t i = 0; i < count; ++i) {
        BCBytes bytes;
        if (!paths[i] || !strcmp(paths[i], "/dev/null")) continue;
        if (!driver_read_bytes(paths[i], &bytes))
            return driver_error(d, NULL, "output file '%s' is missing from %s compilation for deterministic check", paths[i],
                                second ? "second" : "first");
        digests[i] = bc_sha256(bytes.data, bytes.size);
        free((void *)(uintptr_t)bytes.data);
    }
    return true;
}

static bool driver_run_again(const Driver *d, size_t argc, char **argv) {
    char exe[PATH_MAX];
    uint32_t size = sizeof(exe);
    char **again = calloc((size_t)argc + 2, sizeof(*again)), only_once[] = "--no-deterministic-check";
    if (!again || _NSGetExecutablePath(exe, &size)) {
        free(again);
        return driver_error(d, NULL, "cannot start the second compilation");
    }
    again[0] = argv[0];
    again[1] = only_once;
    /* For an image we replay expanded arguments. Replace exactly the parsed output operand, including one that
     * came from a response file. Neither pass may publish the image before we compare the two sets of bytes. */
    bool redirected = !d->image_out;
    for (size_t i = 1; i < argc; ++i) {
        again[i + 1] = argv[i];
        if (argv[i] == d->image_out) {
            again[i + 1] = (char *)d->staged_image.temporary;
            redirected = true;
        }
    }
    if (!redirected) {
        free(again);
        return driver_error(d, d->image_out, "cannot stage the second module image");
    }
    int status = 0;
    pid_t child = crash_fork_worker(); /* it writes the same files, so it has to end with this process */
    if (!child) {
        if (d->folder && chdir(d->start)) _exit(127);
        int quiet = open("/dev/null", O_WRONLY);
        if (quiet >= 0 && dup2(quiet, STDOUT_FILENO) >= 0 && dup2(quiet, STDERR_FILENO) >= 0) execv(exe, again);
        _exit(127);
    }
    int error = errno;
    free(again);
    if (child < 0) return driver_error(d, NULL, "cannot start the second compilation: %s", strerror(error));
    if (!crash_wait_worker(child, &status) || !WIFEXITED(status) || WEXITSTATUS(status))
        return driver_error(d, NULL, "the second compilation for deterministic check failed");
    return true;
}

static bool driver_check_twice(const Driver *d, size_t argc, char **argv) {
    const char *const others[] = {d->module, d->header, d->interface, d->symbols, d->staged_image.temporary};
    enum { OTHERS = sizeof(others) / sizeof(*others) };
    size_t count = d->objects.count + OTHERS;
    const char **paths = calloc(count, sizeof(*paths));
    BCDigest *digests = calloc(2 * count, sizeof(*digests));
    bool ok = paths && digests;
    if (!ok) driver_error(d, NULL, "cannot allocate the deterministic check");
    for (size_t i = 0; ok && i < d->objects.count; ++i) paths[i] = d->objects.items[i];
    for (size_t i = 0; ok && i < OTHERS; ++i) paths[d->objects.count + i] = others[i];
    ok = ok && driver_hash_outputs(d, paths, count, digests, false) && driver_run_again(d, argc, argv) &&
         driver_hash_outputs(d, paths, count, digests + count, true);
    for (size_t i = 0; paths && digests && ok && i < count; ++i) {
        if (!paths[i] || !strcmp(paths[i], "/dev/null")) continue;
        char hex[2][2 * sizeof(digests->bytes) + 1], message[PATH_MAX + 256];
        for (size_t k = 0; k < sizeof(digests->bytes); ++k) {
            snprintf(hex[0] + 2 * k, 3, "%02X", digests[i].bytes[k]);
            snprintf(hex[1] + 2 * k, 3, "%02X", digests[count + i].bytes[k]);
        }
        const bool same = !strcmp(hex[0], hex[1]);
        const char *path = paths[i] == d->staged_image.temporary ? d->image_out : paths[i];
        if (same) snprintf(message, sizeof(message), "produced matching output file '%s' for deterministic check: hash '%s'",
                           path, hex[0]);
        else snprintf(message, sizeof(message), "output file '%s' is not deterministic: hash value '%s' vs '%s' between two "
                      "compilations", path, hex[0], hex[1]);
        driver_diag(d, NULL, 1, 1, same ? DIAG_REMARK : DIAG_ERROR, message);
        if (!same) ok = false;
    }
    free(paths);
    free(digests);
    return ok;
}

/* Questions are asked without a target too, to learn the one of this Mac. */
static bool driver_answer(Driver *d) {
    AskTarget target = {.triple = d->asked_target, .sdk = d->sdk_root, .min_os = d->asked_target ? d->sema.minos_ver : ask_this_mac()};
    target.system = d->asked_target ? (AskSystem)d->platform : ASK_MACOS;
    if (d->target_info)
        return ask_target_info(&d->text, stdout, &target) ||
               driver_error(d, NULL, "nothing is known of the target '%s'", d->asked_target ? d->asked_target : "of this Mac");
    ask_version(stdout);
    return true;
}

static int driver_run(Driver *d) {
    if (d->help) { print_usage(stdout); return 0; }
    if (d->version || d->target_info) return driver_answer(d) ? 0 : 1;
    if (!driver_paths(d) || !driver_check_paths(d)) return 1;
    crash_report_json(d->json);
    if (d->audit) return run_audit(d->audit, d);
    SemaContext *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        driver_error(d, NULL, "cannot allocate module context");
        return 1;
    }
    driver_ctx_init(ctx, &d->sema);
    if (!driver_prepare_imports(d, ctx, &d->sources)) {
        driver_ctx_free(ctx);
        free(ctx);
        return 1;
    }
    if (driver_cache_begin(d, ctx)) {
        bool restored = driver_outputs(d, ctx);
        driver_ctx_free(ctx);
        free(ctx);
        return restored ? 0 : 1;
    }
    bool need_ast = d->header != NULL || d->symbols != NULL;
    bool ok = driver_ctx_load_inputs(ctx, (const char *const *)d->sources.items, d->sources.count, need_ast);
    d->log->loaded = ctx;
    if (!driver_collect_warnings(d, ctx)) ok = false;
    if (ctx->diag_count && !driver_report(d, ctx)) {
        if (d->batch) ctx->has_errors = true;
        else ok = false;
    }
    if (ok) {
        d->cache.active = driver_cache_plan(d, ctx);
        active_driver = d;
        active_module = ctx;
        ok = driver_outputs(d, ctx);
        active_module = NULL;
        active_driver = NULL;
    } else if (!d->json && !d->batch) {
        const SemaDiagnostic *diag = driver_first_error(d, ctx, NULL);
        if (diag) printf("ERROR\t%s\t%s\n", d->sources.items[0], diag->message);
    }
    d->log->loaded = NULL;
    driver_ctx_free(ctx);
    free(ctx);
    return ok ? 0 : 1;
}

static void driver_warn(void *d, const char *text) { driver_diag(d, NULL, 1, 1, DIAG_WARNING, text); }

typedef struct { int argc; char **argv; } DriverArgs;

static int driver_main(void *given) {
    int argc = ((DriverArgs *)given)->argc;
    char **argv = ((DriverArgs *)given)->argv;
    Driver *d = calloc(1, sizeof(*d));
    if (!d) return 1;
    arena_init(&d->text, 4096);
    d->log = calloc(1, sizeof(*d->log));
    if (d->log) d->log->engine = diag_create(NULL);
    if (!d->log || !d->log->engine) {
        driver_dispose(d);
        return 1;
    }
    StrList args = {0};
    char message[1024];
    int rc = 1;
    if (!driver_expand_args(argc, argv, &args, &d->arg_files, driver_warn, d, message, sizeof(message))) {
        d->json = wants_json((size_t)argc, argv) || wants_json(args.count, args.items);
        driver_error(d, NULL, "%s", message);
    } else if (driver_parse(d, args.count, args.items)) {
        rc = driver_run(d);
        if (!rc && d->check_twice && !d->once && !d->help && !d->version && !d->target_info &&
            !driver_check_twice(d, d->image_out ? args.count : (size_t)argc, d->image_out ? args.items : argv)) rc = 1;
        /* Written for a failed run too, but never over a file that is also an input. */
        if (d->dia_ready && d->dia && (d->log->incomplete || !diag_write_dia(d->log->engine, d->dia))) {
            driver_error(d, d->dia, "cannot write serialized diagnostics");
            rc = 1;
        }
        if (!rc && !driver_publish_image(d)) rc = 1;
        if (!rc && d->survey_refused) {
            driver_error(d, d->image_out, "survey only: %zu of the files are refused", d->survey_refused);
            rc = 1;
        }
        if (d->cache_stats && !rc)
            fprintf(stderr, "build-cache: hits=%zu misses=%zu writes=%zu\n",
                    d->cache.hits, d->cache.misses, d->cache.writes);
    }
    sl_free(&args);
    driver_dispose(d);
    return rc;
}

static _Atomic int g_guard_stop = 0;

typedef struct GuardCfg {
    uint64_t max_bytes;
    uint64_t max_sec;
} GuardCfg;

static void guard_write_err(const char *msg) {
    size_t n = 0;
    while (msg[n]) n++;
    ssize_t unused = write(STDERR_FILENO, msg, n);
    (void)unused;
}

static uint64_t guard_parse_env_u64(const char *name, uint64_t fallback) {
    const char *s = getenv(name);
    if (!s || !s[0]) return fallback;
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 10);
    if (!end || *end != '\0') return fallback;
    return (uint64_t)v;
}

static void *rapidc_resource_guard(void *arg) {
    GuardCfg cfg = *(const GuardCfg *)arg;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    struct timespec nap = {.tv_sec = 0, .tv_nsec = 200000000L};
    while (!atomic_load_explicit(&g_guard_stop, memory_order_relaxed)) {
        nanosleep(&nap, NULL);
        if (atomic_load_explicit(&g_guard_stop, memory_order_relaxed)) break;
        if (cfg.max_sec > 0) {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            if ((uint64_t)(now.tv_sec - t0.tv_sec) >= cfg.max_sec) {
                guard_write_err("rapidc: error: wall-time limit exceeded (set RAPIDC_MAX_SEC to override)\n");
                _exit(124);
            }
        }
#ifdef __APPLE__
        if (cfg.max_bytes > 0) {
            mach_task_basic_info_data_t info;
            mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
            if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                          (task_info_t)&info, &count) == KERN_SUCCESS) {
                if ((uint64_t)info.resident_size > cfg.max_bytes) {
                    guard_write_err("rapidc: error: RSS memory limit exceeded (set RAPIDC_MAX_MEM_MB to override)\n");
                    _exit(2);
                }
            }
        }
#endif
    }
    return NULL;
}

int main(int argc, char **argv) {
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    uint64_t default_mb = 8192u;
#else
    uint64_t default_mb = 2048u;
#endif
    uint64_t max_mb = guard_parse_env_u64("RAPIDC_MAX_MEM_MB", default_mb);
    uint64_t max_sec = guard_parse_env_u64("RAPIDC_MAX_SEC", 300u);
    static GuardCfg gcfg;
    gcfg.max_bytes = (max_mb == 0 || max_mb > (UINT64_MAX / (1024u * 1024u)))
                     ? 0u : max_mb * 1024u * 1024u;
    gcfg.max_sec = max_sec;
    pthread_t guard_thr;
    bool guard_on = false;
    if (gcfg.max_bytes > 0 || gcfg.max_sec > 0) {
        if (pthread_create(&guard_thr, NULL, rapidc_resource_guard, &gcfg) == 0) {
            guard_on = true;
            pthread_detach(guard_thr);
        }
    }
    DriverArgs args = {argc, argv};
    int result = crash_guarded(driver_main, &args);
    if (guard_on) atomic_store_explicit(&g_guard_stop, 1, memory_order_relaxed);
    if (result < 0) fputs("error: cannot start the thread that compiles\n", stderr);
    return result < 0 ? 1 : result;
}
