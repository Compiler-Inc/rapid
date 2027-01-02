/*
 * one.c: memory, texts, refusals and capabilities of the one pipeline (one.h).
 */
#include "dcl.h"
#include "one.h"
#include "parser.h"
#include "rq.h"
#include "ty.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- Memory ---- */

static _Noreturn void out_of_memory(void) {
    fputs("rapidc: out of memory\n", stderr);
    exit(1);
}

void *one_alloc(Arena *arena, size_t size) {
    void *p = arena_alloc_zero(arena, size, _Alignof(max_align_t));
    if (!p) out_of_memory();
    return p;
}

void *one_grow(Arena *arena, void *items, uint32_t count, uint32_t *cap, size_t item_size) {
    if (count < *cap) return items;
    if (*cap > UINT32_MAX / 2u) out_of_memory();
    uint32_t more = *cap ? *cap * 2u : 8u;
    if (item_size > SIZE_MAX / more) out_of_memory();
    size_t new_bytes = item_size * more;
    if (*cap && items && arena->cur) {
        size_t old_bytes = item_size * *cap;
        size_t extra = new_bytes - old_bytes;
        unsigned char *tail = arena->cur->data + arena->cur->used;
        if ((uintptr_t)items + old_bytes == (uintptr_t)tail && extra <= arena->cur->cap - arena->cur->used) {
            memset(tail, 0, extra);
            arena->cur->used += extra;
            arena->total_used += extra;
            *cap = more;
            return items;
        }
    }
    void *grown = one_alloc(arena, new_bytes);
    if (count) memcpy(grown, items, item_size * count);
    *cap = more;
    return grown;
}

/* ---- Options ---- */

void one_select_file(OneCx *cx, uint32_t file) {
    if (!cx->file_scopes || file == cx->file || file >= cx->module->file_count) return;
    if (cx->file < cx->module->file_count)
        cx->file_scopes[cx->file] = (OneFileScope){cx->checks, cx->sendable, cx->named,
                                                  cx->lookup_cache, cx->sibling_trees};
    const OneFileScope *scope = &cx->file_scopes[file];
    cx->file = file;
    cx->source = cx->module->files[file].source;
    cx->checks = scope->checks;
    cx->sendable = scope->sendable;
    cx->named = scope->named;
    cx->lookup_cache = scope->lookup_cache;
    cx->sibling_trees = scope->sibling_trees;
}

static bool is_given(const OneOptions *o, const char *feature) {
    for (uint32_t i = 0; i < o->feature_count; i++) if (!strcmp(o->features[i], feature)) return true;
    return false;
}

bool one_feature(const OneOptions *o, const char *feature) {
    if (is_given(o, feature)) return true;
    static const char *const k_with_strict[] = {"GlobalConcurrency", "IsolatedDefaultValues", "RegionBasedIsolation"};
    for (size_t i = 0; i < sizeof(k_with_strict) / sizeof(k_with_strict[0]); i++)
        if (!strcmp(k_with_strict[i], feature)) return is_given(o, "StrictConcurrency");
    return false;
}

/* ---- Texts ---- */

static char *format(Arena *arena, const char *fmt, va_list args) {
    char stack[256];
    va_list again;
    va_copy(again, args);
    int length = vsnprintf(stack, sizeof(stack), fmt, args);
    if (length < 0) { length = 0; stack[0] = '\0'; }
    char *text = arena_alloc(arena, (size_t)length + 1u, 1);
    if (!text) out_of_memory();
    if ((size_t)length < sizeof(stack)) memcpy(text, stack, (size_t)length + 1u);
    else vsnprintf(text, (size_t)length + 1u, fmt, again);
    va_end(again);
    return text;
}

char *one_printf(Arena *arena, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    char *text = format(arena, fmt, args);
    va_end(args);
    return text;
}

/* Room for `more` characters and the NUL. */
static void text_room(OneText *t, size_t more) {
    size_t need = (size_t)t->count + more + 1u;
    if (need <= t->cap) return;
    size_t cap = t->cap ? t->cap : 256u;
    while (cap < need) cap *= 2u;
    if (cap > UINT32_MAX) out_of_memory();
    if (t->cap && t->items && t->arena->cur) {
        size_t extra = cap - t->cap;
        unsigned char *tail = t->arena->cur->data + t->arena->cur->used;
        if ((uintptr_t)t->items + t->cap == (uintptr_t)tail && extra <= t->arena->cur->cap - t->arena->cur->used) {
            t->arena->cur->used += extra;
            t->arena->total_used += extra;
            t->cap = (uint32_t)cap;
            return;
        }
    }
    char *grown = arena_alloc(t->arena, cap, 1);
    if (!grown) out_of_memory();
    if (t->count) memcpy(grown, t->items, t->count);
    grown[t->count] = '\0';
    t->items = grown;
    t->cap = (uint32_t)cap;
}

void one_text(OneText *t, const char *fmt, ...) {
    va_list args, again;
    va_start(args, fmt);
    va_copy(again, args);
    text_room(t, 0);
    size_t room = t->cap - t->count;
    int length = vsnprintf(t->items + t->count, room, fmt, args);
    if (length >= 0 && (size_t)length >= room) {
        text_room(t, (size_t)length);
        vsnprintf(t->items + t->count, (size_t)length + 1u, fmt, again);
    }
    if (length > 0) t->count += (uint32_t)length;
    va_end(again);
    va_end(args);
}

void one_text_sv(OneText *t, StrView s) {
    text_room(t, s.len);
    if (s.len) memcpy(t->items + t->count, s.ptr, s.len);
    t->count += s.len;
    t->items[t->count] = '\0';
}

/* ---- Names ---- */

static const char *const stage_names[ONE_STAGE_COUNT] = {
    [ONE_PARSE] = "parse", [ONE_DESUGAR] = "desugar", [ONE_DECLS] = "decls", [ONE_CHECK] = "check",
    [ONE_TREE] = "tree", [ONE_LOWER] = "lower", [ONE_VERIFY] = "verify", [ONE_EMIT] = "emit",
    [ONE_DATA] = "data", [ONE_OBJECT] = "object",
};
static const char *const why_names[ONE_WHY_COUNT] = {
    [ONE_WHY_TODO] = "todo", [ONE_WHY_CLOSED] = "closed", [ONE_WHY_UNKNOWN] = "unknown",
    [ONE_WHY_UNSUPPORTED] = "unsupported", [ONE_WHY_SOURCE] = "source", [ONE_WHY_BUG] = "bug",
};
static const char *const cap_names[ONE_CAP_COUNT] = {
#define ONE_CAP(id, name, state) [ONE_CAP_##id] = name,
#include "one_caps.def"
#undef ONE_CAP
};

const char *one_stage_name(OneStage s) { return (uint32_t)s < ONE_STAGE_COUNT ? stage_names[s] : "?"; }
const char *one_why_name(OneWhy w) { return (uint32_t)w < ONE_WHY_COUNT ? why_names[w] : "?"; }
const char *one_cap_name(OneCap c) { return (uint32_t)c < ONE_CAP_COUNT ? cap_names[c] : "?"; }

/* ---- Refusals ---- */

static bool refuse_text(OneCx *cx, const char *place, OneStage stage, OneWhy why, OneCap cap, SrcLoc loc,
                        const char *text) {
    *ONE_PUSH(cx->arena, &cx->refusals) = (OneRefusal){
        .file = cx->file,
        .stage = stage, .why = why, .cap = cap, .loc = loc, .place = place, .text = text, .symbol = cx->symbol,
    };
    return false;
}

bool one_refuse_at(OneCx *cx, const char *place, OneStage stage, OneWhy why, OneCap cap, SrcLoc loc,
                   const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const char *text = format(cx->arena, fmt, args);
    va_end(args);
    return refuse_text(cx, place, stage, why, cap, loc, text);
}

bool one_todo(OneCx *cx, OneStage stage, OneCap cap, SrcLoc loc, const char *handler) {
    return refuse_text(cx, handler, stage, ONE_WHY_TODO, cap, loc,
                       one_printf(cx->arena, "%s is not written yet", handler));
}

bool one_use(OneCx *cx, OneStage stage, OneCap cap, SrcLoc loc) {
    cx->cap_used[cap] = 1;
    if (cx->cap_open[cap]) return true;
    return one_refuse(cx, stage, ONE_WHY_CLOSED, cap, loc, "%s is not open yet", one_cap_name(cap));
}

/* ---- Declarations as text ---- */

/* A statement would be dropped without a word: no stage looks for one here. */
static const AstDecl *first_statement(const SourceFile *file) {
    for (uint32_t i = 0; i < file->decl_count; i++) {
        const AstDecl *d = file->decls[i];
        if (d->kind == DECL_STMT && d->as.stmt_decl.stmt->kind != STMT_DECL) return d;
    }
    return NULL;
}

SourceFile *one_parse_decls(OneCx *cx, StrView text, const char **why) {
    static const char header[] = "// swift-interface-format-version: 1.0\n";       /* one line, taken off again below */
    const uint32_t before = (uint32_t)sizeof(header) - 1u;
    Arena *arena = cx->module->arena;
    if (text.len > UINT32_MAX - before - 1u) {
        *why = "1:1: too long";
        return NULL;
    }
    char *copy = one_alloc(arena, (size_t)before + text.len + 1u);
    memcpy(copy, header, before);
    if (text.len) memcpy(copy + before, text.ptr, text.len);
    ParseResult result = {0};
    SourceFile *file = parse_source_file(arena, copy, before + text.len, &result);
    const AstDecl *statement = file && result.ok ? first_statement(file) : NULL;
    if (file && result.ok && !statement) return file;
    SrcLoc at = statement ? statement->loc : result.first_error.loc;
    const char *reason = statement ? "a statement among declarations" : result.first_error.msg;
    *why = one_printf(cx->arena, "%u:%u: %s", at.line > 1 ? at.line - 1 : 1, at.col ? at.col : 1,
                      reason ? reason : "cannot be read");
    return NULL;
}

/* ---- A context for tests ---- */

typedef struct TestCx {
    OneCx cx;                          /* first, so that one_test_cx_free finds the rest */
    OneModule module;
    OneOptions options;
    OneFile file;
    SourceFile source;
    Arena module_arena, file_arena, scratch;
} TestCx;

OneCx *one_test_cx(const char *module_name) {
    TestCx *t = calloc(1, sizeof(*t));
    if (!t) out_of_memory();
    arena_init(&t->module_arena, 0);
    arena_init(&t->file_arena, 0);
    arena_init(&t->scratch, 0);
    t->options = (OneOptions){
        .module_name = arena_copy_cstr(&t->module_arena, module_name),
        .target = "arm64-apple-ios26.0-simulator",
        .platform = 7,                 /* PLATFORM_IOSSIMULATOR */
        .min_os = 26u << 16,
        .sdk_version = 26u << 16,
        .language_mode = 6,
        .verify_each = true,
    };
    t->file = (OneFile){.path = "test.swift", .source = &t->source};
    t->module = (OneModule){.arena = &t->module_arena, .options = &t->options, .files = &t->file, .file_count = 1};
    t->cx = (OneCx){.arena = &t->file_arena, .scratch = &t->scratch, .options = &t->options, .module = &t->module,
                    .source = &t->source};
    memset(t->cx.cap_open, 1, sizeof(t->cx.cap_open));
    t->module.types = ty_table_new(&t->module_arena);
    t->module.dcls = dcl_table_new(&t->module_arena);
    t->cx.requests = rq_new(&t->cx);
    return &t->cx;
}

void one_test_cx_free(OneCx *cx) {
    TestCx *t = (TestCx *)(void *)cx;
    arena_free(&t->scratch);
    arena_free(&t->file_arena);
    arena_free(&t->module_arena);
    free(t);
}

bool one_is_script_file(const OneModule *module, uint32_t file) {
    if (module->options->parse_as_library || file >= module->file_count) return false;
    if (module->file_count == 1) return true;
    const char *path = module->files[file].path, *slash = path ? strrchr(path, '/') : NULL;
    return path && !strcmp(slash ? slash + 1 : path, "main.swift");
}
