/*
 * pipe.c: the order of the stages. Opens the module once, takes each file through them, and writes the object or
 * leaves nothing behind. It knows no language rule: each stage does its work behind the header that describes it.
 */
#include "pipe_run.h"
#include "conf_synth.h"
#include "rec_property.h"

#include "availability_macro.h"
#include "ck.h"
#include "dcl_image.h"
#include "crash.h"
#include "expand.h"
#include "gate.h"
#include "ir_opt.h"
#include "ir_opt_inlinable.h"
#include "ir_opt_ipo.h"
#include "ir_pass.h"
#include "ir_region.h"
#include "module_image.h"
#include "mx.h"
#include "own.h"
#include "out_file.h"
#include "parser.h"
#include "race.h"
#include "rec_objc.h"
#include "sym.h"
#include "written.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

bool lw_open_destroys(IrModule *m, IrFunc *f);               /* lw_ownership.c */

static uint64_t micros_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

/* ---- Opening the module ---- */

typedef struct Opening {
    PipeModule *p;
    OneCx *cx;
    uint64_t last;
    bool circle;                /* a type alias names itself: nothing about types can be asked */
} Opening;

/* A step that works on several files at once puts what concerns the others into their records itself. */
static uint32_t file_reasons(const PipeModule *p, uint32_t file) {
    return file == ONE_NO_FILE ? 0 : p->m.files[file].refusals.count;
}

/* Hands what the step refused and noted over to the file it was about, or to all of them. */
static void settle_step(Opening *o, uint32_t file) {
    PipeModule *p = o->p;
    OneCx *cx = o->cx;
    OneRefusals *to = file == ONE_NO_FILE ? &p->everywhere : &p->m.files[file].refusals;
    for (uint32_t i = 0; i < cx->refusals.count; i++) *ONE_PUSH(&p->arena, to) = cx->refusals.items[i];
    cx->refusals.count = 0;
    uint8_t *used = file == ONE_NO_FILE ? p->used_everywhere : p->m.files[file].cap_used;
    for (uint32_t c = 0; c < ONE_CAP_COUNT; c++) used[c] |= cx->cap_used[c];
    memset(cx->cap_used, 0, sizeof(cx->cap_used));
}

typedef bool (*OpenStep)(Opening *o, uint32_t file);

/* Runs a step for one file, or for the module with ONE_NO_FILE. A step that fails always leaves a reason. */
static bool open_step(Opening *o, OneStage stage, OpenStep step, uint32_t file) {
    OneCx *cx = o->cx;
    cx->file = file;
    cx->source = file == ONE_NO_FILE ? NULL : o->p->m.files[file].source;
    uint32_t before = file_reasons(o->p, file);
    crash_file(file == ONE_NO_FILE ? NULL : o->p->m.files[file].path);
    crash_stage(one_stage_name(stage));
    bool ok = step(o, file);
    if (!ok && cx->refusals.count == 0 && file_reasons(o->p, file) == before)
        one_refuse(cx, stage, ONE_WHY_BUG, ONE_CAP_BASE, one_no_loc(), "a step of opening the module failed without a reason");
    settle_step(o, file);
    if (cx->scratch) arena_reset(cx->scratch);
    cx->file = ONE_NO_FILE;
    cx->source = NULL;
    uint64_t now = micros_now();
    cx->micros[stage] += now - o->last;
    o->last = now;
    return ok;
}

static bool open_files(Opening *o, OneStage stage, OpenStep step) {
    bool ok = true;
    for (uint32_t i = 0; i < o->p->m.file_count; i++) ok = open_step(o, stage, step, i) && ok;
    return ok;
}

/* A feature that may change code and that nobody here obeys. */
static bool refuse_unknown_flags(Opening *o, uint32_t file) {
    (void)file;
    const OneOptions *options = o->p->m.options;
    if (!options->unknown_flag_count) return true;
    return one_refuse(o->cx, ONE_PARSE, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, one_no_loc(),
                      "the feature '%s' is not supported yet%s", options->unknown_flags[0],
                      options->unknown_flag_count > 1 ? ", and it is not the only one" : "");
}

/* A level that the emitter does not honour is refused, never taken for -Onone. */
static bool note_level(Opening *o, uint32_t file) {
    (void)file;
    return !o->p->m.options->optimize || one_use(o->cx, ONE_PARSE, ONE_CAP_OPTIMIZE, one_no_loc());
}

/* Later steps see an empty file; pipe_run_source does not start on it. */
static void leave_out(PipeModule *p, uint32_t file) {
    p->m.files[file].source = ONE_NEW(&p->arena, SourceFile);
    p->unread[file] = true;
    p->any_unread = true;
}

void tt_const_cache_init(OneModule *m);                   /* tt_constant.c */
void tt_const_cache_free(OneModule *m);                   /* tt_constant.c */

/* The operators of imported modules, behind the sources of the module itself. An image that cannot be opened is refused by
 * dcl_add_module_images. Keep opened images on the module so they are not mapped and checksummed twice. */
static uint32_t add_operators(PipeModule *p, StrView *to) {
    const OneOptions *options = p->m.options;
    uint32_t count = 0;
    if (options->module_image_count) {
        p->m.opened_images = ONE_NEW_N(&p->arena, ModuleImage *, options->module_image_count);
        p->m.opened_image_count = options->module_image_count;
    }
    for (uint32_t i = 0; i < options->module_image_count; i++) {
        const char *why = NULL;
        ModuleImage *image = module_image_open_for(&p->arena, options->module_images[i], options, &why);
        if (!image) continue;
        p->m.opened_images[i] = image;
        StrView text = module_image_operators(image);
        if (text.len) to[count++] = arena_copy_sv(&p->arena, text);
    }
    return count;
}

static bool parse_all(Opening *o, uint32_t file) {
    (void)file;
    PipeModule *p = o->p;
    uint32_t count = p->m.file_count;
    StrView *sources = ONE_NEW_N(&p->arena, StrView, (size_t)count + p->m.options->module_image_count + 1);
    bool *readable = ONE_NEW_N(&p->arena, bool, count ? count : 1);
    for (uint32_t i = 0; i < count; i++) {
        const OneInput *in = &p->inputs[i];
        readable[i] = in->text && in->length <= UINT32_MAX;
        sources[i] = readable[i] ? sv_make(in->text, (uint32_t)in->length) : sv_make("", 0);
    }
    const bool slash = one_has_6(p->m.options, "BareSlashRegexLiterals");
    const uint32_t texts = count + add_operators(p, sources + count);
    const OperatorTable *operators = parse_operator_table_for(
        &p->arena, sources, texts, !slash, availability_macros(&p->arena, p->m.options->features, p->m.options->feature_count));
    p->m.operators = operators;
    for (uint32_t i = 0; i < count; i++) {
        OneFile *f = &p->m.files[i];
        ParseResult result = {0};
        f->text = sources[i];
        crash_file(f->path);
        crash_stage(one_stage_name(ONE_PARSE));
        if (readable[i]) f->source = (slash ? parse_source_file_with : parse_source_file_5)(&p->arena, sources[i].ptr,
                                                                                            sources[i].len, operators, &result);
        if (f->source && result.ok) continue;
        SrcLoc at = result.first_error.loc;
        o->cx->file = i;
        if (!readable[i])
            one_refuse(o->cx, ONE_PARSE, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_no_loc(), "the file could not be read");
        else
            one_refuse(o->cx, ONE_PARSE, ONE_WHY_SOURCE, ONE_CAP_BASE, at, "syntax error: %s",
                       result.first_error.msg ? result.first_error.msg : "no message");
        settle_step(o, i);
        o->cx->file = ONE_NO_FILE;
        leave_out(p, i);
    }
    return true;
}

static bool choose_branches(Opening *o, uint32_t file) {
    bool ok = one_choose_branches(o->cx, o->p->m.files[file].source);
    if (ok) one_normal_forms(o->cx, o->p->m.files[file].source);
    else leave_out(o->p, file);
    return ok;
}
static bool has_full_import(const SourceFile *source, const char *name) {
    for (uint32_t i = 0; i < source->decl_count; i++) {
        const AstDecl *d = source->decls[i];
        if (d && d->kind == DECL_IMPORT && !d->as.import_decl.import_kind.len &&
            sv_eq_cstr(d->as.import_decl.path, name)) return true;
    }
    return false;
}
static StrView resolve_module_alias(const OneOptions *options, StrView name) {
    for (uint32_t i = 0; i < options->module_alias_count; i++) {
        const char *entry = options->module_aliases[i];
        const char *eq = entry ? strchr(entry, '=') : NULL;
        if (!eq) continue;
        const size_t alen = (size_t)(eq - entry);
        if (name.len == alen && !memcmp(name.ptr, entry, alen))
            return sv_from_cstr(eq + 1);
    }
    return sv_empty();
}

static bool apply_module_aliases(Opening *o, uint32_t file) {
    const OneOptions *options = o->p->m.options;
    if (!options->module_alias_count || o->p->unread[file]) return true;
    SourceFile *source = o->p->m.files[file].source;
    if (!source) return true;
    Arena *arena = &o->p->arena;
    for (uint32_t i = 0; i < source->decl_count; i++) {
        AstDecl *d = source->decls[i];
        if (!d || d->kind != DECL_IMPORT) continue;
        StrView path = d->as.import_decl.path;
        const char *dot = path.len ? memchr(path.ptr, '.', path.len) : NULL;
        StrView root = dot ? sv_make(path.ptr, (uint32_t)(dot - path.ptr)) : path;
        StrView real = resolve_module_alias(options, root);
        if (!real.len) continue;
        if (!dot) {
            d->as.import_decl.path = arena_copy_sv(arena, real);
        } else {
            StrView rest = sv_make(dot, path.len - root.len);
            char *buf = arena_alloc(arena, (size_t)real.len + rest.len + 1u, 1);
            memcpy(buf, real.ptr, real.len);
            memcpy(buf + real.len, rest.ptr, rest.len);
            buf[real.len + rest.len] = '\0';
            d->as.import_decl.path = sv_make(buf, real.len + rest.len);
        }
    }
    return true;
}

static bool add_implicit_imports(Opening *o, uint32_t file) {
    const OneOptions *options = o->p->m.options;
    if (!options->implicit_import_count || o->p->unread[file]) return true;
    SourceFile *source = o->p->m.files[file].source;
    if (!source) return true;
    Arena *arena = &o->p->arena;
    uint32_t add = 0;
    const char **names = ONE_NEW_N(o->cx->scratch, const char *, options->implicit_import_count);
    for (uint32_t i = 0; i < options->implicit_import_count; i++) {
        const char *name = options->implicit_imports[i];
        if (!name || !*name || has_full_import(source, name)) continue;
        bool seen = false;
        for (uint32_t k = 0; k < add; k++) {
            if (!strcmp(names[k], name)) { seen = true; break; }
        }
        if (!seen) names[add++] = name;
    }
    if (!add) return true;
    AstDecl **decls = ONE_NEW_N(arena, AstDecl *, (size_t)add + source->decl_count);
    for (uint32_t i = 0; i < add; i++) {
        AstDecl *d = ONE_NEW(arena, AstDecl);
        d->kind = DECL_IMPORT;
        d->as.import_decl.path = arena_copy_sv(arena, sv_from_cstr(names[i]));
        decls[i] = d;
    }
    if (source->decl_count) memcpy(decls + add, source->decls, source->decl_count * sizeof(*decls));
    source->decls = decls;
    source->decl_count += add;
    return true;
}
static void found_circle(void *ctx, const AstDecl *alias, uint32_t file) {
    Opening *o = ctx;
    const AstIdent *name = &alias->as.alias_decl.name;
    o->cx->file = file;
    one_refuse(o->cx, ONE_DESUGAR, ONE_WHY_SOURCE, ONE_CAP_BASE, name->loc, "%stype alias '%.*s' references itself",
               alias->as.alias_decl.generics.param_count ? "generic " : "", (int)name->name.len, name->name.ptr);
    settle_step(o, file);
    o->cx->file = ONE_NO_FILE;
    o->circle = true;
}

static bool find_alias_circles(Opening *o, uint32_t file) {
    (void)file;
    PipeModule *p = o->p;
    SourceFile **files = ONE_NEW_N(o->cx->scratch, SourceFile *, p->m.file_count ? p->m.file_count : 1);
    for (uint32_t i = 0; i < p->m.file_count; i++) files[i] = p->m.files[i].source;
    (void)conf_alias_circles(o->cx->scratch, files, p->m.file_count, found_circle, o);
    return true;
}
static bool add_headers(Opening *o, uint32_t file) {
    (void)file;
    return dcl_add_headers(o->cx) && dcl_add_underlying_module(o->cx);
}
static bool open_images(Opening *o, uint32_t file) { (void)file; return dcl_open_images(o->cx); }
static bool add_modules(Opening *o, uint32_t file) { (void)file; return dcl_add_module_images(o->cx); }
static bool add_names(Opening *o, uint32_t file) {
    return dcl_add_names(o->cx, o->p->m.files[file].source, file);
}
/* Nothing of the module is missing after such an error, so the other files go on, and this one until its bodies are checked. */
static bool check_marks(Opening *o, uint32_t file) {
    OneFile *f = &o->p->m.files[file];
    if (!o->p->unread[file]) {
        ck_marks(o->cx, f->source);
        ck_local_names(o->cx, f->source);
        ck_places(o->cx, f->source);
    }
    for (uint32_t i = 0; i < o->cx->refusals.count; i++) *ONE_PUSH(&o->p->arena, &f->mistakes) = o->cx->refusals.items[i];
    o->cx->refusals.count = 0;
    return true;
}
static bool expand_decls(Opening *o, uint32_t file) {
    SourceFile *source = o->p->m.files[file].source;
    return one_expand_decls(o->cx, source, file) && one_expand_verify(o->cx, source);
}
static bool add_members(Opening *o, uint32_t file) {
    return dcl_add_members(o->cx, o->p->m.files[file].source, file);
}
static bool check_written(Opening *o, uint32_t file) { return one_check_written(o->cx, o->p->m.files[file].source); }
/* A header can ask what the module imports before its files are entered. Now all of it is there, and from here on the
 * answer stays as it is. */
static bool infer_all(Opening *o, uint32_t file) {
    (void)file;
    (void)dcl_image_scope(o->cx);
    return dcl_infer_all(o->cx) && one_check_derived(o->cx);
}
static bool choose_macros(Opening *o, uint32_t file) { (void)file; return mx_choose(o->cx); }
static bool promise_symbols(Opening *o, uint32_t file) { (void)file; return gate_index(o->cx) != NULL; }

/* A declaration that is missing in one file changes what the same name means in another one: it would find something that
 * it would not have found otherwise, and nobody would notice. So no file is compiled while a part of any is missing.
 * Derived members are no such part: another file reaches them through the requirements that they meet. */
static bool misses_a_part(const OneRefusals *own) {
    for (uint32_t i = 0; i < own->count; i++) {
        if (own->items[i].stage != ONE_DESUGAR || own->items[i].cap != ONE_CAP_DERIVED) return true;
    }
    return false;
}

static void refuse_partial(PipeModule *p, OneCx *cx) {
    uint32_t partial = 0;
    for (uint32_t i = 0; i < p->m.file_count; i++) partial += misses_a_part(&p->m.files[i].refusals);
    for (uint32_t i = 0; i < p->m.file_count; i++) {
        OneRefusals *own = &p->m.files[i].refusals;
        if (partial == misses_a_part(own)) continue;
        one_refuse(cx, ONE_DECLS, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_no_loc(), PIPE_OTHER_FILE);
        *ONE_PUSH(&p->arena, own) = cx->refusals.items[--cx->refusals.count];
    }
}

/* Capture declarations before workers modify them. The driver alone sees all their results and publishes the image.
 * A query made only for an importer is allowed to leave its answer unknown. */
static void prepare_image(Opening *o) {
    OneModuleOutput *out = o->p->m.options->module_image_out;
    if (!out) return;
    OneCx *cx = o->cx;
    uint8_t used[ONE_CAP_COUNT];
    memcpy(used, cx->cap_used, sizeof(used));
    uint32_t before = cx->refusals.count;
    Arena *saved_arena = cx->arena;
    Arena tmp;
    arena_init(&tmp, 64u * 1024u);
    cx->arena = &tmp;
    bool ok = module_image_prepare(cx, out);
    cx->arena = saved_arena;
    if (!ok && out->why) out->why = arena_copy_cstr(saved_arena, out->why);
    arena_free(&tmp);
    cx->refusals.count = before;
    memcpy(cx->cap_used, used, sizeof(used));
}

/* Record the first refusal when opening stops before prepare_image runs. */
static void note_unopened_image(Opening *o, const char *fallback) {
    OneModuleOutput *out = o->p->m.options->module_image_out;
    if (!out || out->data || out->why) return;
    for (uint32_t i = 0; i < o->p->m.file_count; i++) {
        const OneRefusals *r = &o->p->m.files[i].refusals;
        if (r->count && r->items[0].text && *r->items[0].text) {
            out->why = r->items[0].text;
            return;
        }
    }
    if (o->cx->refusals.count && o->cx->refusals.items[0].text && *o->cx->refusals.items[0].text)
        out->why = o->cx->refusals.items[0].text;
    else
        out->why = fallback;
}

static void open_all(Opening *o) {
    bool all = o->p->m.options->shadow;
    if (!open_step(o, ONE_PARSE, refuse_unknown_flags, ONE_NO_FILE) && !all) {
        note_unopened_image(o, "unsupported compiler flag");
        return;
    }
    if (!open_step(o, ONE_PARSE, note_level, ONE_NO_FILE) && !all) {
        note_unopened_image(o, "unsupported optimization or language level");
        return;
    }
    (void)open_step(o, ONE_PARSE, parse_all, ONE_NO_FILE);
    (void)open_files(o, ONE_DESUGAR, choose_branches);
    if (o->p->any_unread && !all) {
        note_unopened_image(o, "one or more files could not be parsed");
        return;
    }
    (void)open_files(o, ONE_DESUGAR, apply_module_aliases);
    (void)open_files(o, ONE_DESUGAR, add_implicit_imports);
    if (!open_step(o, ONE_DESUGAR, find_alias_circles, ONE_NO_FILE) || o->circle) {
        note_unopened_image(o, "type alias cycle");
        return;
    }
    bool ok = open_step(o, ONE_DECLS, open_images, ONE_NO_FILE);       /* the headers name types of the SDK */
    ok = open_step(o, ONE_DECLS, add_headers, ONE_NO_FILE) && ok;
    ok = open_step(o, ONE_DECLS, add_modules, ONE_NO_FILE) && ok;
    if (!ok && !all) {
        note_unopened_image(o, "imported modules or headers could not be opened");
        return;
    }
    (void)open_files(o, ONE_DECLS, add_names);
    (void)open_files(o, ONE_CHECK, check_marks);
    (void)open_files(o, ONE_DESUGAR, expand_decls);
    (void)open_files(o, ONE_DECLS, add_members);
    (void)open_files(o, ONE_DECLS, check_written);
    (void)open_step(o, ONE_DECLS, infer_all, ONE_NO_FILE);
    (void)open_files(o, ONE_DESUGAR, choose_macros);
    (void)open_step(o, ONE_OBJECT, promise_symbols, ONE_NO_FILE);
    prepare_image(o);                  /* it says what is promised */
    if (o->cx->scratch) arena_reset(o->cx->scratch);
    o->p->opened = true;
}

static void read_open_caps(PipeModule *p) {
    enum { OPEN = 1, CLOSED = 0 };
    static const uint8_t state[ONE_CAP_COUNT] = {
#define ONE_CAP(id, name, state) state,
#include "one_caps.def"
#undef ONE_CAP
    };
    const OneOptions *options = p->m.options;
    memcpy(p->cap_open, state, sizeof(state));
    for (uint32_t i = 0; i < options->open_cap_count; i++) {
        bool all = !strcmp(options->open_caps[i], "all");
        for (uint32_t c = 0; c < ONE_CAP_COUNT; c++)
            if (all || !strcmp(options->open_caps[i], one_cap_name((OneCap)c))) p->cap_open[c] = 1;
    }
}

OneModule *pipe_open(const OneOptions *options, const OneInput *files, uint32_t file_count, const char **why) {
    PipeModule *p = calloc(1, sizeof(*p));
    if (!p) {
        if (why) *why = "out of memory";
        return NULL;
    }
    arena_init(&p->arena, 256u * 1024u);
    arena_init(&p->record_arena, 16u * 1024u);
    OneModule *m = &p->m;
    m->arena = &p->arena;
    m->options = options;
    m->file_count = file_count;
    m->files = ONE_NEW_N(m->arena, OneFile, file_count ? file_count : 1);
    OneInput *inputs = ONE_NEW_N(m->arena, OneInput, file_count ? file_count : 1);
    for (uint32_t i = 0; i < file_count; i++) {
        inputs[i] = files[i];
        m->files[i].path = files[i].path;
    }
    p->inputs = inputs;
    p->unread = ONE_NEW_N(m->arena, bool, file_count ? file_count : 1);
    p->keep_going = options->shadow;
    read_open_caps(p);
    m->types = ty_table_new(m->arena);
    m->dcls = dcl_table_new(m->arena);
    tt_const_cache_init(m);

    Arena scratch;
    arena_init(&scratch, 64u * 1024u);
    p->opening = (OneCx){.arena = m->arena, .scratch = &scratch, .options = options, .module = m, .file = ONE_NO_FILE};
    memcpy(p->opening.cap_open, p->cap_open, sizeof(p->cap_open));
    m->opening = &p->opening;
    Opening o = {.p = p, .cx = &p->opening, .last = micros_now()};
    open_all(&o);
    refuse_partial(p, &p->opening);
    m->opening = NULL;
    p->opening.scratch = NULL;
    arena_free(&scratch);
    return m;
}

void pipe_close(OneModule *m) {
    if (!m) return;
    if (pipe_module(m)->prepared) pipe_run_end(pipe_module(m)->prepared);
    tt_const_cache_free(m);
    dcl_close_images(m);
    for (uint32_t i = 0; i < m->opened_image_count; i++) {
        if (m->opened_images[i]) module_image_close(m->opened_images[i]);
    }
    mx_close(m);
    PipeModule *p = pipe_module(m);
    arena_free(&p->record_arena);
    arena_free(&p->arena);
    free(p);
}

/* ---- One file ---- */

/* Ends a step: takes the time, and says whether the next one should start. Behind a refusal a stage may fail because of
 * what is missing since then; only the first failure of a file has to say why. */
static bool step(PipeRun *r, OneStage stage, bool ok) {
    OneCx *cx = &r->cx;
    if (!ok && cx->refusals.count == 0)
        one_refuse(cx, stage, ONE_WHY_BUG, ONE_CAP_BASE, one_no_loc(), "a stage failed without a reason");
    uint64_t now = micros_now();
    cx->micros[stage] += now - r->last_lap;
    r->last_lap = now;
    return r->p->keep_going || cx->refusals.count == 0;
}

static bool is_closed_noted(const OneRefusals *list, OneCap cap) {
    for (uint32_t i = 0; i < list->count; i++)
        if (list->items[i].why == ONE_WHY_CLOSED && list->items[i].cap == cap) return true;
    return false;
}

static void include_source(PipeRun *r, uint32_t file) {
    OneCx *cx = &r->cx;
    PipeModule *p = r->p;
    OneFile *f = &p->m.files[file];
    one_select_file(cx, file);
    for (uint32_t i = 0; i < f->refusals.count; i++) *ONE_PUSH(cx->arena, &cx->refusals) = f->refusals.items[i];
    for (uint32_t i = 0; i < f->mistakes.count; i++) *ONE_PUSH(cx->arena, &cx->refusals) = f->mistakes.items[i];
    for (uint32_t c = 0; c < ONE_CAP_COUNT; c++) cx->cap_used[c] |= f->cap_used[c] | p->used_everywhere[c];
    for (uint32_t c = 0; c < ONE_CAP_COUNT; c++)
        if (cx->cap_used[c] && !cx->cap_open[c] && !is_closed_noted(&cx->refusals, (OneCap)c))
            one_refuse(cx, ONE_DESUGAR, ONE_WHY_CLOSED, (OneCap)c, one_no_loc(), "%s is not open yet",
                       one_cap_name((OneCap)c));
}

void pipe_run_begin(PipeRun *r, PipeModule *p, uint32_t file) {
    memset(r, 0, sizeof(*r));
    r->p = p;
    r->last_lap = micros_now();
    arena_init(&r->arena, 256u * 1024u);
    arena_init(&r->scratch, 64u * 1024u);
    OneCx *cx = &r->cx;
    *cx = (OneCx){.arena = &r->arena, .scratch = &r->scratch, .options = p->m.options, .module = &p->m,
                  .file = file, .source = p->m.files[file].source};
    memcpy(cx->cap_open, p->cap_open, sizeof(cx->cap_open));
    for (uint32_t i = 0; i < p->everywhere.count; i++) *ONE_PUSH(cx->arena, &cx->refusals) = p->everywhere.items[i];
    include_source(r, file);
}

void pipe_run_end(PipeRun *r) {
    if (r->cg) {
        cg_mod_free(r->cg);
        free(r->cg);
    }
    tq_close(&r->cx);
    crash_stage(NULL);                 /* the name of the last function goes with the arena */
    arena_free(&r->scratch);
    arena_free(&r->arena);
}

/* Importing a body also imports its metadata and witness references. Walk
 * the interned graph once, including lowered closure and error signatures.
 * A private helper can travel with its caller, a file's type records cannot. */
typedef struct WmoLinks {
    OneCx *cx;
    IrMap seen;
} WmoLinks;

static bool wmo_seen(WmoLinks *w, const void *p) {
    if (!p || id_map_get(&w->seen, p) != ID_MAP_NONE) return true;
    id_map_put(&w->seen, p, 0);
    return false;
}

static bool wmo_decl(WmoLinks *w, const Dcl *d) {
    if (!d || d->image || d->file == ONE_NO_FILE || wmo_seen(w, d)) return true;
    if (d->access > DCL_FILEPRIVATE && !dcl_is_local(d)) return true;
    if (w->cx->whole_object) return false;
    SymLink link;
    return d->file == w->cx->file || sym_link_data(w->cx, d, NULL, &link);
}

static bool wmo_type(WmoLinks *w, const Ty *t);
static bool wmo_substs(WmoLinks *w, const Substs *s);

static bool wmo_requirements(WmoLinks *w, const GenReq *r, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i)
        if (!wmo_decl(w, r[i].proto) || !wmo_type(w, r[i].subject) || !wmo_type(w, r[i].type)) return false;
    return true;
}

static bool wmo_generics(WmoLinks *w, const GenSig *g) {
    return wmo_seen(w, g) || wmo_requirements(w, g->reqs, g->req_count);
}

static bool wmo_signature(WmoLinks *w, const IrSig *sig) {
    if (wmo_seen(w, sig)) return true;
    if (!wmo_decl(w, sig->witness_proto) || !wmo_generics(w, sig->generics)) return false;
    for (uint32_t i = 0; i < sig->param_count; ++i) if (!wmo_type(w, sig->params[i].ty)) return false;
    for (uint32_t i = 0; i < sig->result_count; ++i) if (!wmo_type(w, sig->results[i].ty)) return false;
    for (uint32_t i = 0; i < sig->yield_count; ++i) if (!wmo_type(w, sig->yields[i].ty)) return false;
    return !sig->error || wmo_type(w, sig->error->ty);
}

static bool wmo_conf(WmoLinks *w, const Conf *c) {
    if (wmo_seen(w, c)) return true;
    if (!wmo_decl(w, c->proto) || !wmo_type(w, c->type) ||
        !wmo_substs(w, c->subs) || !wmo_conf(w, c->base)) return false;
    for (uint32_t i = 0; i < c->elem_count; ++i) if (!wmo_conf(w, c->elems[i])) return false;
    const DclConf *d = c->stated;
    if (!d) return true;
    if (!wmo_decl(w, d->type) || !wmo_decl(w, d->proto) || !wmo_generics(w, d->sig) ||
        !wmo_type(w, d->iso.actor)) return false;
    SymLink link;
    return !d->where || d->where->image || d->where->file == ONE_NO_FILE ||
           d->where->file == w->cx->file || sym_link_data(w->cx, NULL, d, &link);
}

static bool wmo_substs(WmoLinks *w, const Substs *s) {
    if (wmo_seen(w, s)) return true;
    if (!s->sig || !wmo_generics(w, s->sig)) return false;
    for (uint32_t i = 0; i < s->sig->param_count; ++i)
        if (!s->types || !wmo_type(w, s->types[i])) return false;
    for (uint32_t i = 0; i < s->sig->conf_count; ++i)
        if (!s->confs || !wmo_conf(w, s->confs[i])) return false;
    return true;
}

static bool wmo_type(WmoLinks *w, const Ty *t) {
    if (wmo_seen(w, t)) return true;
    switch (t->kind) {
    case TY_NOMINAL:
        if (!wmo_decl(w, t->as.nominal.decl)) return false;
        for (uint32_t i = 0; i < t->as.nominal.arg_count; ++i)
            if (!wmo_type(w, t->as.nominal.args[i])) return false;
        return true;
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; ++i)
            if (!wmo_type(w, t->as.tuple.elems[i].type)) return false;
        return true;
    case TY_FUNC:
        for (uint32_t i = 0; i < t->as.func.param_count; ++i)
            if (!wmo_type(w, t->as.func.params[i].type)) return false;
        return wmo_type(w, t->as.func.result) && wmo_type(w, t->as.func.thrown) &&
               wmo_type(w, t->as.func.global_actor);
    case TY_LFUNC: return wmo_signature(w, t->as.lfunc);
    case TY_EXIST:
        for (uint32_t i = 0; i < t->as.exist.proto_count; ++i)
            if (!wmo_decl(w, t->as.exist.protos[i])) return false;
        return wmo_type(w, t->as.exist.superclass) &&
               wmo_requirements(w, t->as.exist.reqs, t->as.exist.req_count);
    case TY_ASSOC: return wmo_decl(w, t->as.assoc.assoc) && wmo_type(w, t->as.assoc.base);
    case TY_OPAQUE: return wmo_decl(w, t->as.opaque.owner) && wmo_substs(w, t->as.opaque.subs);
    case TY_OPENED: return wmo_type(w, t->as.opened.exist);
    case TY_PACK_ELEMENT: return wmo_type(w, t->as.pack_element.pack);
    case TY_PACK:
        for (uint32_t i = 0; i < t->as.pack.count; ++i)
            if (!wmo_type(w, t->as.pack.elems[i])) return false;
        return true;
    case TY_REF: return wmo_type(w, t->as.ref.type);
    case TY_METATYPE: case TY_EXIST_META: case TY_PACK_EXPANSION: case TY_SELF:
    case TY_ERROR_BOX: case TY_BLOCK_STORAGE: return wmo_type(w, t->as.inner);
    case TY_BUILTIN: case TY_PARAM: case TY_INTEGER: return true;
    case TY_UNKNOWN: case TY_KIND_COUNT: return false;
    }
    return false;
}

static bool wmo_body_visible(WmoLinks *w, const IrFunc *f) {
    if (f->file_bound) return false;
    if (!wmo_signature(w, f->sig) || !wmo_generics(w, f->generics)) return false;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        const IrBlock *bb = f->blocks.items[b];
        for (uint32_t p = 0; p < bb->params.count; ++p)
            if (!wmo_type(w, bb->params.items[p]->ty)) return false;
        for (const IrInst *i = bb->first; i; i = i->next) {
            const IrAttrs *a = &i->at;
            if (i->op != IR_ALLOC_STACK_OP && i->op != IR_DEBUG_VALUE_OP && !wmo_decl(w, a->decl)) return false;
            if (!wmo_type(w, a->ty) || !wmo_type(w, a->ty2) ||
                !wmo_signature(w, a->sig) || !wmo_substs(w, a->subs)) return false;
            for (uint32_t r = 0; r < i->result_count; ++r)
                if (!wmo_type(w, i->results[r]->ty)) return false;
            for (uint32_t c = 0; c < a->conf_count; ++c) if (!wmo_conf(w, a->confs[c])) return false;
            for (uint32_t c = 0; c < a->case_count; ++c) if (!wmo_decl(w, a->cases[c].decl)) return false;
            if (a->global && !wmo_decl(w, a->global->decl)) return false;
            if (a->func && (!wmo_decl(w, a->func->decl) || !wmo_signature(w, a->func->sig))) return false;
            if (a->func2 && (!wmo_decl(w, a->func2->decl) || !wmo_signature(w, a->func2->sig))) return false;
        }
    }
    return true;
}

static uint8_t *state_of(PipeRun *r, const IrFunc *f) {
    while (r->func_state.count <= f->id) *ONE_PUSH(r->cx.arena, &r->func_state) = PIPE_FN_NEW;
    return &r->func_state.items[f->id];
}

static void crash_function(OneStage stage, const IrFunc *f) {
    crash_stage(one_stage_name(stage));
    crash_now.symbol = f->symbol;
    crash_at(f->loc.line, f->loc.col);
}

/* Verify, initialize, verify: after this the function can be optimized and emitted. Functions without a body are looked
 * at again when a request has given them one. */
static bool canon_function(PipeRun *r, IrFunc *f) {
    if (f->is_declaration || *state_of(r, f) != PIPE_FN_NEW) return false;
    *state_of(r, f) = PIPE_FN_LEFT_OUT;
    if (f->refused) return false;
    one_select_file(&r->cx, f->file);
    r->cx.symbol = f->symbol;
    crash_function(ONE_VERIFY, f);
    const bool full_verify = !r->cx.options || r->cx.options->optimize == ONE_LEVEL_NONE ||
                             r->cx.options->debug_variables || r->cx.options->verify_each;
    bool ok = ir_verify_func(r->ir, f);
    if (ok && f->stage == IR_RAW) {
        const bool stays = ir_escape_pass(r->ir, f), apart = ir_access_pass(r->ir, f);     /* each says what is wrong with the program */
        ok = ir_init_pass(r->ir, f) && apart && stays && (!full_verify || ir_verify_func(r->ir, f)) &&
             (r->types_race || ir_region_pass(r->ir, f)) && lw_open_destroys(r->ir, f);
    }
    if (ok && r->cx.whole_object) {
        WmoLinks links = {.cx = &r->cx, .seen.arena = r->cx.scratch};
        f->file_bound = !wmo_body_visible(&links, f);
    }
    r->cx.symbol = NULL;
    arena_reset(r->cx.scratch);
    if (!ok) {
        f->refused = true;
        (void)step(r, ONE_VERIFY, false);
        return false;
    }
    return true;
}

static bool run_opt_stage(PipeRun *r, IrFunc *f, bool (*opt_fn)(IrModule *, IrFunc *)) {
    if (f->refused || f->is_declaration) return false;
    one_select_file(&r->cx, f->file);
    r->cx.symbol = f->symbol;
    crash_function(ONE_VERIFY, f);
    const uint32_t before = r->cx.refusals.count;
    const bool full_verify = !r->cx.options || r->cx.options->optimize == ONE_LEVEL_NONE ||
                             r->cx.options->debug_variables || r->cx.options->verify_each;
    bool ok = opt_fn(r->ir, f) && !f->refused && (!full_verify || ir_verify_func(r->ir, f));
    if (!ok && r->cx.refusals.count == before)
        (void)one_refuse(&r->cx, ONE_VERIFY, ONE_WHY_BUG, ONE_CAP_BASE, f->loc,
                         "an optimization pass refused the function");
    r->cx.symbol = NULL;
    arena_reset(r->cx.scratch);
    if (!ok) {
        f->refused = true;
        (void)step(r, ONE_VERIFY, false);
        return false;
    }
    return true;
}

static void ready_function(PipeRun *r, IrFunc *f) {
    if (f->refused || f->is_declaration || f->inlinable_ext) return;
    *state_of(r, f) = PIPE_FN_READY;
    *ONE_PUSH(r->cx.arena, &r->ready) = f;
}

static void finish_function(PipeRun *r, IrFunc *f) {
    if (canon_function(r, f) && run_opt_stage(r, f, ir_opt_func)) ready_function(r, f);
}

typedef ONE_VEC(IrFunc *) PipeWork;

static void collect_functions(PipeRun *r, Arena *a, PipeWork *work) {
    IrModule *m = r->ir;
    while (m->next_func < m->funcs.count) {
        IrFunc *f = m->funcs.items[m->next_func++];
        if (canon_function(r, f)) *ONE_PUSH(a, work) = f;
    }
}

/* Builders append verified bodies, never run passes. Discover the concrete
 * edges first, then order each wave by strongly connected components. A
 * phase change rebuilds the graph to revisit callers of newly optimized
 * callees. Late emission requests get a fresh worklist of their own. */
static void optimize_batch(PipeRun *r, Arena *a, PipeWork *work) {
    if (!work->count) return;
    enum { MAX_DISCOVERY = 24, MAX_WAVES = 16 };
    IrModule *m = r->ir;
    m->opt_high_level = true;
    uint32_t next = 0;
    for (uint32_t wave = 0; next < work->count && wave < MAX_DISCOVERY; ++wave) {
        const uint32_t end = work->count;
        if (wave && ir_opt_module_mode(&r->cx) && !r->em &&
            ir_opt_inlinable_expand(m, work->items + next, end - next)) {
            /* New references can fill declarations already passed over. */
            for (uint32_t i = 0; i < m->next_func; i++) {
                IrFunc *f = m->funcs.items[i];
                if ((f->inlinable_ext || f->template_helper) && canon_function(r, f))
                    *ONE_PUSH(a, work) = f;
            }
        }
        while (next < end) (void)run_opt_stage(r, work->items[next++], ir_opt_discover);
        collect_functions(r, a, work);
    }
    if (next < work->count) m->specs_closed = true;
    for (uint32_t phase = 0; phase < 2; ++phase) {
        m->opt_high_level = phase == 0;
        if (phase && !r->em) {
            ir_opt_inlinable_prune(m);
            /* Phase 1 leaves concrete layout-type witnesses intact inside
             * deferred stdlib specializations. Resolve them now so callers
             * see ready specs on their first phase-2 visit. */
            for (uint32_t i = 0; i < work->count; ++i) {
                IrFunc *f = work->items[i];
                if (f && f->spec_origin && !f->is_declaration && !f->refused)
                    (void)run_opt_stage(r, f, ir_opt_discover);
            }
        }
        next = 0;
        for (uint32_t wave = 0; next < work->count; ++wave) {
            if (wave == MAX_WAVES) {
                /* Remaining bodies are already canonical and verified. */
                m->specs_closed = true;
                break;
            }
            const uint32_t end = work->count;
            IrFunc **order = ir_opt_order(a, work->items + next, end - next);
            for (uint32_t k = 0; k < end - next; ++k)
                (void)run_opt_stage(r, order[k], phase ? ir_opt_func_phase2 : ir_opt_func_phase1);
            next = end;
            collect_functions(r, a, work);
        }
    }
    if (!r->em) (void)ir_opt_ipo_module(m);
    for (uint32_t i = 0; i < work->count; ++i) {
        IrFunc *f = work->items[i];
        if (ir_opt_module_mode(&r->cx) && !f->inlinable_ext)
            (void)run_opt_stage(r, f, ir_opt_finish_projections);
        ready_function(r, f);
    }
}

/* Something of the file could not be lowered, so nothing will be written. What else is wrong with the program is still said;
 * anything else that is met now may come from what is missing. */
static void look_for_faults(PipeRun *r) {
    OneRefusals *all = &r->cx.refusals;
    const uint32_t before = all->count;
    uint32_t kept = before;
    for (uint32_t i = 0; i < r->ir->funcs.count; i++)
        if (r->ir->funcs.items[i]->refused) r->ir->funcs.items[i]->blocks.count = 0;       /* half a body tells nothing */
    for (uint32_t i = 0; i < r->ir->funcs.count; i++) finish_function(r, r->ir->funcs.items[i]);
    for (uint32_t i = before; i < all->count; i++)
        if (all->items[i].why == ONE_WHY_SOURCE) all->items[kept++] = all->items[i];
    all->count = kept;
}

/* Only what is new since the last round: functions that were added, and those that a request filled. */
static bool finish_new_functions(PipeRun *r) {
    IrModule *m = r->ir;
    if (!r->cx.options || r->cx.options->optimize == ONE_LEVEL_NONE) {
        while (m->next_func < m->funcs.count) finish_function(r, m->funcs.items[m->next_func++]);
        return step(r, ONE_VERIFY, true);
    }
    Arena tmp;
    arena_init(&tmp, 4u * 1024u);
    PipeWork batch = {0};
    collect_functions(r, &tmp, &batch);
    optimize_batch(r, &tmp, &batch);
    arena_free(&tmp);
    return step(r, ONE_VERIFY, true);
}

static bool make_requested_ir(PipeRun *r) {
    crash_stage(one_stage_name(ONE_LOWER));
    return step(r, ONE_LOWER, rq_run_ir(r->ir));
}

static bool emit_ready(PipeRun *r) {
    bool ok = true;
    for (; r->emitted < r->ready.count; r->emitted++) {
        IrFunc *f = r->ready.items[r->emitted];
        one_select_file(&r->cx, f->file);
        r->cx.symbol = f->symbol;
        crash_function(ONE_EMIT, f);
        ok = em_function(r->em, f) && ok;
        r->cx.symbol = NULL;
        arena_reset(r->cx.scratch);
        *state_of(r, f) = PIPE_FN_EMITTED;
    }
    for (; r->next_global < r->ir->globals.count; r->next_global++) {
        IrGlobal *g = r->ir->globals.items[r->next_global];
        if (g->decl) one_select_file(&r->cx, g->decl->file);
        if (!g->is_declaration) ok = em_global(r->em, g) && ok;
    }
    return step(r, ONE_EMIT, ok);
}

static bool all_requests_settled(PipeRun *r) {
    uint32_t count = rq_count(r->cx.requests);
    for (; r->settled < count; r->settled++) {
        const RqItem *item = rq_item(r->cx.requests, r->settled);
        if (item->state == RQ_WAITING || item->state == RQ_RUNNING) return false;
    }
    return true;
}

static bool nothing_forgotten(PipeRun *r) {
    for (uint32_t i = 0; i < r->ir->funcs.count; i++) {
        const IrFunc *f = r->ir->funcs.items[i];
        if (!f->is_declaration && *state_of(r, f) == PIPE_FN_NEW)
            return one_refuse(&r->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, f->loc, "a function got its body too late");
    }
    return true;
}

/* What exists because it is declared, and not because something asks for it. */
static bool emit_declared(PipeRun *r) {
    bool ok = true;
    const uint32_t file = r->cx.file, count = r->cx.whole_object ? r->cx.module->file_count : 1;
    for (uint32_t i = 0; i < count; i++) {
        if (r->cx.whole_object) one_select_file(&r->cx, i);
        ok = rec_objc_protocols(r->em) && ok;
        ok = rec_objc_categories(r->em) && ok;
        ok = rec_properties(r->em) && ok;
    }
    one_select_file(&r->cx, file);
    return step(r, ONE_DATA, ok);
}

static bool all_emitted(const PipeRun *r) {
    return r->emitted == r->ready.count && r->ir->next_func == r->ir->funcs.count && r->next_global == r->ir->globals.count;
}

/* Emitting asks for records and thunks, and these ask for more; what writes a record may also add small functions. Each
 * round does all that is waiting; a round in which nothing happens means that a request can never be met. */
static bool emit_everything(PipeRun *r) {
    r->cg = calloc(1, sizeof(*r->cg));
    if (!r->cg) return step(r, ONE_EMIT, false);
    cg_mod_init(r->cg, r->cx.options->module_name);
    r->em = em_module_new(&r->cx, r->ir, r->cg);
    if (!step(r, ONE_EMIT, r->em != NULL) || !r->em || !emit_declared(r)) return false;
    for (;;) {
        uint32_t items = rq_count(r->cx.requests), settled = r->settled, emitted = r->emitted, globals = r->next_global;
        if (!emit_ready(r)) return false;
        bool more = false;
        crash_stage(one_stage_name(ONE_DATA));
        if (!step(r, ONE_DATA, rq_run_write(r->em, &more))) return false;
        if (all_requests_settled(r) && all_emitted(r)) break;
        if (!make_requested_ir(r) || !finish_new_functions(r)) return false;
        (void)all_requests_settled(r);
        bool moved = items != rq_count(r->cx.requests) || settled != r->settled || emitted != r->emitted ||
                     globals != r->next_global || !all_emitted(r);
        if (moved) continue;
        return step(r, ONE_DATA, one_refuse(&r->cx, ONE_DATA, ONE_WHY_BUG, ONE_CAP_BASE, one_no_loc(),
                                            "a request was neither made nor refused"));
    }
    return step(r, ONE_EMIT, nothing_forgotten(r));
}

typedef struct WmoEntry {
    IrFunc *f;
    IrLinkage orig_linkage;
} WmoEntry;

typedef struct WmoWork {
    IrFunc *f;
    uint32_t depth;
} WmoWork;

typedef struct WmoFileCache {
    uint8_t state; /* 0 = untried, 1 = failed, 2 = loaded */
    OneCx wcx;
    Arena scratch;
    IrModule *mod;
} WmoFileCache;

enum {
    WMO_MAX_DEPTH = 8u,
    WMO_MAX_FILES = 12u,
    WMO_MAX_BODIES = 192u,
    WMO_MAX_ATTEMPTS = 480u,
    WMO_MAX_BLOCKS = 64u,
    WMO_MAX_INSTS = 768u,
};

static void wmo_strip_one(IrFunc *f, IrLinkage orig_linkage) {
    f->blocks.count = 0;
    f->blocks.items = NULL;
    f->blocks.cap = 0;
    f->is_declaration = true;
    f->linkage = orig_linkage;
    f->stage = IR_RAW;
    f->value_count = 0;
    f->block_count = 0;
    f->opened_count = 0;
    f->scopes.count = 0;
    f->scopes.items = NULL;
    f->scopes.cap = 0;
    f->defers.count = 0;
    f->defers.items = NULL;
    f->defers.cap = 0;
    f->race = NULL;
    f->touches = NULL;
}

static void wmo_enqueue(const IrFunc *fn, uint32_t depth, Arena *tmp,
                        uint8_t **memo, uint32_t *memo_cap,
                        WmoWork **wl, uint32_t *wl_count, uint32_t *wl_cap) {
    for (uint32_t b = 0; b < fn->blocks.count; b++) {
        const IrBlock *bb = fn->blocks.items[b];
        for (const IrInst *in = bb->first; in; in = in->next) {
            IrFunc *target = NULL;
            if (in->op == IR_FUNCTION_REF_OP || in->op == IR_APPLY_OP ||
                in->op == IR_BEGIN_APPLY_OP || in->op == IR_TRY_APPLY_OP) {
                target = in->at.func;
                if (!target && in->op != IR_FUNCTION_REF_OP && in->operand_count &&
                    in->operands[0] && in->operands[0]->def &&
                    in->operands[0]->def->op == IR_FUNCTION_REF_OP) {
                    target = in->operands[0]->def->at.func;
                }
            }
            if (!target || !target->is_declaration) continue;
            if (target->id >= *memo_cap) {
                uint32_t old_cap = *memo_cap;
                uint32_t new_cap = old_cap ? old_cap * 2u : 128u;
                while (new_cap <= target->id) new_cap *= 2u;
                uint8_t *nm = ONE_NEW_N(tmp, uint8_t, new_cap);
                if (old_cap) memcpy(nm, *memo, old_cap);
                *memo = nm;
                *memo_cap = new_cap;
            }
            if ((*memo)[target->id] != 0) continue;
            (*memo)[target->id] = 1;
            if (*wl_count == *wl_cap)
                *wl = one_grow(tmp, *wl, *wl_count, wl_cap, sizeof(**wl));
            (*wl)[(*wl_count)++] = (WmoWork){.f = target, .depth = depth};
        }
    }
}

static IrModule *wmo_open_sibling(PipeRun *r, uint32_t file_s, WmoFileCache *fc,
                                  uint32_t *files_loaded) {
    if (fc[file_s].state == 2) return fc[file_s].mod;
    if (fc[file_s].state == 1 || *files_loaded >= WMO_MAX_FILES) return NULL;
    fc[file_s].state = 1;

    WmoFileCache *e = &fc[file_s];
    arena_init(&e->scratch, 32u * 1024u);
    e->wcx = (OneCx){
        .arena = r->cx.arena,
        .scratch = &e->scratch,
        .options = r->cx.options,
        .module = r->cx.module,
        .file = file_s,
        .source = r->p->m.files[file_s].source,
    };
    memcpy(e->wcx.cap_open, r->cx.cap_open, sizeof(e->wcx.cap_open));
    e->wcx.requests = rq_new(&e->wcx);
    IrModule *fm = ir_module_new(&e->wcx);
    const TqApi *tq = tq_check_file(&e->wcx);
    TtFile *tree = tq ? tt_build_file(&e->wcx, tq) : NULL;
    bool ok = tree && fm && lw_file(fm, tree);
    if (ok) (void)rq_run_ir(fm);
    tq_close(&e->wcx);
    if (!ok || !fm) {
        arena_free(&e->scratch);
        return NULL;
    }
    e->state = 2;
    e->mod = fm;
    (*files_loaded)++;
    return fm;
}

static bool wmo_collect_privates(WmoLinks *links, IrModule *m, IrModule *fm, IrFunc *root,
                                 IrFunc **group, uint32_t *group_count, uint32_t max_group,
                                 uint32_t *total_insts, uint32_t *total_blocks) {
    for (uint32_t i = 0; i < *group_count; i++) {
        if (group[i] == root) return true;
    }
    if (*group_count >= max_group) return false;
    if (!root || root->is_declaration || root->refused || !root->blocks.count) return false;
    if (*total_blocks + root->blocks.count > WMO_MAX_BLOCKS || !wmo_body_visible(links, root)) return false;
    *total_blocks += root->blocks.count;
    group[(*group_count)++] = root;

    for (uint32_t b = 0; b < root->blocks.count; b++) {
        for (const IrInst *in = root->blocks.items[b]->first; in; in = in->next) {
            if (++(*total_insts) > WMO_MAX_INSTS) return false;
            /* A key path indexes this file's pattern table, including local
             * accessor functions. It cannot travel with the blocks alone. */
            if (in->at.global || in->op == IR_KEYPATH_OP) return false;
            const IrFunc *refs[2] = {in->at.func, in->at.func2};
            for (uint32_t k = 0; k < 2; k++) {
                const IrFunc *rf = refs[k];
                if (!rf || rf == root) continue;
                const IrFunc *existing = ir_find_func(m, rf->symbol);
                if (existing && existing->sig != rf->sig) return false;
                if (rf->linkage == IR_PRIVATE || rf->linkage == IR_SHARED) {
                    if (existing && !existing->is_declaration && existing->sig == rf->sig)
                        continue;
                    IrFunc *priv_def = ir_find_func(fm, rf->symbol);
                    if (!priv_def || priv_def->is_declaration || priv_def->refused ||
                        !priv_def->blocks.count || priv_def->sig != rf->sig)
                        return false;
                    if (!wmo_collect_privates(links, m, fm, priv_def, group, group_count, max_group,
                                              total_insts, total_blocks))
                        return false;
                }
            }
        }
    }
    return true;
}

static bool wmo_materialize_one(PipeRun *r, IrFunc *cf, TlEntry entry,
                                WmoFileCache *fc, uint32_t *files_loaded,
                                Arena *wmo_arena,
                                WmoEntry **loaded, uint32_t *loaded_count, uint32_t *loaded_cap) {
    IrModule *m = r->ir;
    const Dcl *d = cf->decl;
    const IrLinkage orig_linkage = cf->linkage;

    IrModule *fm = wmo_open_sibling(r, d->file, fc, files_loaded);
    if (!fm) return false;
    IrFunc *tf = ir_find_func(fm, cf->symbol);
    if (!tf || tf->is_declaration || tf->refused || !tf->blocks.count || tf->sig != cf->sig)
        return false;
    if (tf->linkage != IR_PUBLIC && tf->linkage != IR_HIDDEN) return false;

    IrFunc *group[32];
    uint32_t group_count = 0, total_insts = 0, total_blocks = 0;
    const uint32_t before = one_mark(m->cx);
    WmoLinks links = {.cx = m->cx, .seen.arena = &fc[d->file].scratch};
    if (!wmo_collect_privates(&links, m, fm, tf, group, &group_count, 32u, &total_insts, &total_blocks) ||
        !one_clean_since(m->cx, before)) {
        m->cx->refusals.count = before;
        arena_reset(&fc[d->file].scratch);
        return false;
    }

    (void)entry;
    OneCx *wcx = &fc[d->file].wcx;
    const uint32_t mark = one_mark(wcx);
    bool canon_ok = true;
    for (uint32_t gi = 0; gi < group_count && canon_ok; gi++) {
        IrFunc *gf = group[gi];
        wcx->symbol = gf->symbol;
        canon_ok = ir_verify_func(fm, gf);
        if (canon_ok && gf->stage == IR_RAW) {
            const bool stays = ir_escape_pass(fm, gf);
            const bool apart = ir_access_pass(fm, gf);
            canon_ok = ir_init_pass(fm, gf) && apart && stays && ir_verify_func(fm, gf) &&
                       ir_region_pass(fm, gf) && lw_open_destroys(fm, gf);
        }
        wcx->symbol = NULL;
        arena_reset(&fc[d->file].scratch);
    }
    if (!canon_ok || !one_clean_since(wcx, mark)) {
        wcx->refusals.count = mark;
        return false;
    }

    /* Map each function in group[0..group_count-1] to its destination IrFunc in m. */
    IrFunc *dest[32];
    dest[0] = cf;
    for (uint32_t gi = 1; gi < group_count; gi++) {
        IrFunc *gf = group[gi];
        IrFunc *ex = ir_find_func(m, gf->symbol);
        if (ex && !ex->is_declaration) {
            dest[gi] = NULL; /* already transplanted earlier */
            continue;
        }
        dest[gi] = ir_func(m, gf->symbol, gf->linkage == IR_SHARED ? IR_SHARED : IR_PRIVATE,
                           gf->sig, gf->decl);
        if (!dest[gi]) return false;
    }

    for (uint32_t gi = 0; gi < group_count; gi++) {
        IrFunc *gf = group[gi];
        IrFunc *df = dest[gi];
        if (!df) continue;
        for (uint32_t b = 0; b < gf->blocks.count; b++) {
            IrBlock *bb = gf->blocks.items[b];
            bb->func = df;
            for (IrInst *in = bb->first; in; in = in->next) {
                IrFunc **slots[2] = {&in->at.func, &in->at.func2};
                for (uint32_t s = 0; s < 2; s++) {
                    IrFunc *rf = *slots[s];
                    if (!rf) continue;
                    IrFunc *mapped = NULL;
                    for (uint32_t gj = 0; gj < group_count; gj++) {
                        if (rf == group[gj] && dest[gj]) { mapped = dest[gj]; break; }
                    }
                    if (mapped) {
                        *slots[s] = mapped;
                    } else {
                        IrLinkage dl = (rf->linkage == IR_HIDDEN || rf->linkage == IR_PUBLIC)
                                           ? IR_EXTERNAL : rf->linkage;
                        *slots[s] = ir_func(m, rf->symbol, dl, rf->sig, rf->decl);
                    }
                }
            }
        }
        df->generics = gf->generics;
        df->self_from = gf->self_from;
        df->entry = gf->entry;
        df->file = gf->file;
        df->loc = gf->loc;
        df->end = gf->end;
        df->stage = gf->stage;
        df->is_declaration = false;
        df->is_thunk = gf->is_thunk;
        df->is_transparent = gf->is_transparent;
        df->is_autoclosure = gf->is_autoclosure;
        df->refused = false;
        df->linkage = (gi == 0 || gf->linkage == IR_SHARED) ? IR_SHARED : IR_PRIVATE;
        df->blocks = gf->blocks;
        df->value_count = gf->value_count;
        df->block_count = gf->block_count;
        df->opened_count = gf->opened_count;
        df->scopes = gf->scopes;
        df->context = gf->context;
        df->race = gf->race;
        df->touches = gf->touches;
        df->defers = gf->defers;
        if (gi > 0) gf->is_declaration = true; /* consumed into m */
    }

    if (*loaded_count == *loaded_cap)
        *loaded = one_grow(wmo_arena, *loaded, *loaded_count, loaded_cap, sizeof(**loaded));
    (*loaded)[(*loaded_count)++] = (WmoEntry){.f = cf, .orig_linkage = orig_linkage};
    return true;
}

static void wmo_load_siblings(PipeRun *r, Arena *wmo_arena,
                              WmoEntry **loaded, uint32_t *loaded_count, uint32_t *loaded_cap) {
    if (!r->p || r->p->m.file_count <= 1) return;
    if (!r->cx.options || r->cx.options->whole_module ||
        r->cx.options->optimize != ONE_LEVEL_SPEED) return;
    if (!r->cx.requests) return;
    OneCx *cx = &r->cx;
    IrModule *m = r->ir;

    Arena tmp;
    arena_init(&tmp, 16u * 1024u);
    WmoFileCache *fc = ONE_NEW_N(&tmp, WmoFileCache, r->p->m.file_count);
    uint32_t files_loaded = 0;
    uint32_t memo_cap = m->funcs.count > 128u ? m->funcs.count * 2u : 256u;
    uint8_t *memo = ONE_NEW_N(&tmp, uint8_t, memo_cap);
    WmoWork *wl = NULL;
    uint32_t wl_count = 0, wl_cap = 0;

    const uint32_t initial_funcs = m->funcs.count;
    for (uint32_t i = 0; i < initial_funcs; i++) {
        IrFunc *fn = m->funcs.items[i];
        if (!fn || fn->is_declaration || fn->refused || !fn->blocks.count) continue;
        wmo_enqueue(fn, 1u, &tmp, &memo, &memo_cap, &wl, &wl_count, &wl_cap);
    }

    uint32_t attempts = 0;
    for (uint32_t head = 0; head < wl_count; head++) {
        if (*loaded_count >= WMO_MAX_BODIES || attempts >= WMO_MAX_ATTEMPTS) break;
        WmoWork item = wl[head];
        if (item.depth > WMO_MAX_DEPTH) continue;
        IrFunc *cf = item.f;
        if (!cf || !cf->is_declaration || cf->refused || cf->inlinable_ext ||
            !cf->symbol || !cf->decl || !cf->sig) continue;
        if (cf->linkage != IR_EXTERNAL && cf->linkage != IR_EXTERNAL_WEAK) continue;
        if (cf->entry != TL_ENTRY_SELF || cf->is_dynamic_replaceable) continue;
        if (cf->sig->async || cf->sig->coro != IR_CORO_NONE ||
            cf->sig->rep == IR_REP_C || cf->sig->rep == IR_REP_OBJC_METHOD ||
            cf->sig->rep == IR_REP_BLOCK || cf->sig->rep == IR_REP_WITNESS) continue;
        const Dcl *d = cf->decl;
        if (d->image_id || d->file == UINT32_MAX || d->file >= r->p->m.file_count ||
            d->file == cx->file || dcl_reach(cx, d) != DCL_SIBLING) continue;
        if (d->kind != DCL_INIT && d->kind != DCL_FUNC && d->kind != DCL_ACCESSOR) continue;
        if (d->kind == DCL_ACCESSOR && (d->flags & DCL_F_IMPLICIT))
            continue;
        TlEntry entry = TL_ENTRY_SELF;
        if (d->kind == DCL_INIT) {
            const Dcl *owner = dcl_nominal(cx, d);
            if (!owner || (owner->kind != DCL_STRUCT && owner->kind != DCL_ENUM)) continue;
            const char *alloc_sym = sym_func(cx, (TlFuncRef){.decl = d, .entry = TL_ENTRY_ALLOC});
            const char *init_sym = sym_func(cx, (TlFuncRef){.decl = d, .entry = TL_ENTRY_INIT});
            if (alloc_sym && !strcmp(alloc_sym, cf->symbol)) entry = TL_ENTRY_ALLOC;
            else if (init_sym && !strcmp(init_sym, cf->symbol)) entry = TL_ENTRY_INIT;
            else continue;
        } else {
            const char *expected = sym_func(cx, (TlFuncRef){.decl = d, .entry = entry});
            if (!expected || strcmp(expected, cf->symbol) != 0) continue;
        }
        attempts++;
        if (wmo_materialize_one(r, cf, entry, fc, &files_loaded,
                                wmo_arena, loaded, loaded_count, loaded_cap)) {
            if (item.depth < WMO_MAX_DEPTH) {
                wmo_enqueue(cf, item.depth + 1u, &tmp, &memo, &memo_cap, &wl, &wl_count, &wl_cap);
                for (uint32_t fi = initial_funcs; fi < m->funcs.count; fi++) {
                    IrFunc *nf = m->funcs.items[fi];
                    if (nf && !nf->is_declaration &&
                        (nf->linkage == IR_PRIVATE || nf->linkage == IR_SHARED) &&
                        nf->blocks.count)
                        wmo_enqueue(nf, item.depth + 1u, &tmp, &memo, &memo_cap, &wl, &wl_count, &wl_cap);
                }
            }
        }
    }
    for (uint32_t i = 0; i < r->p->m.file_count; i++) {
        if (fc[i].state == 2) arena_free(&fc[i].scratch);
    }
    arena_free(&tmp);
}

bool pipe_run_ir(PipeRun *r, PipeUntil until) {
    if (!make_requested_ir(r)) return false;
    Arena wmo_arena;
    arena_init(&wmo_arena, 4u * 1024u);
    WmoEntry *wmo_loaded = NULL;
    uint32_t wmo_count = 0, wmo_cap = 0;
    if (r->cx.options && r->cx.options->optimize != ONE_LEVEL_NONE) {
        wmo_load_siblings(r, &wmo_arena, &wmo_loaded, &wmo_count, &wmo_cap);
        ir_opt_inlinable_load(r->ir);
    }
    bool ok = finish_new_functions(r);
    /* Opening destroys can request additional client bodies. Finish their
     * dependencies before the graph is shared between object writers. */
    while (ok && until == PIPE_UNTIL_CANONICAL) {
        ok = make_requested_ir(r);
        if (!ok || r->ir->next_func == r->ir->funcs.count) break;
        ok = finish_new_functions(r);
    }
    for (uint32_t i = 0; i < wmo_count; i++)
        wmo_strip_one(wmo_loaded[i].f, wmo_loaded[i].orig_linkage);
    arena_free(&wmo_arena);
    if (!ok) return false;
    if (r->cx.options && r->cx.options->optimize != ONE_LEVEL_NONE)
        ir_opt_inlinable_strip(r->ir);
    return until == PIPE_UNTIL_CANONICAL || emit_everything(r);
}

bool pipe_run_tree(PipeRun *r, PipeUntil until) {
    OneCx *cx = &r->cx;
    crash_stage(one_stage_name(ONE_TREE));
    bool ok = tt_verify_file(cx, r->tree);
    ok = one_scan_caps(cx, r->tree) && ok;
    ok = tt_check_numbers(cx, r->tree) && ok;
    ok = race_declarations(cx, r->tree) && ok;
    ok = race_attributes(cx, r->tree) && ok;
    ok = race_bodies(cx, r->tree) && ok;
    r->types_race = cx->has_race;
    if (!step(r, ONE_TREE, ok)) return false;
    if (until == PIPE_UNTIL_TREE) return true;
    if (!cx->requests) cx->requests = rq_new(cx);
    if (!r->ir) r->ir = ir_module_new(cx);
    crash_stage(one_stage_name(ONE_LOWER));
    if (!step(r, ONE_LOWER, r->ir && lw_file(r->ir, r->tree)) || !r->ir) {
        if (r->ir) look_for_faults(r);
        return false;
    }
    return until == PIPE_UNTIL_RAW || pipe_run_ir(r, until);
}

/* Only the main file has a tree for statements outside of functions. Elsewhere they would be lost without a word. */
static bool no_lost_statement(PipeRun *r) {
    const SourceFile *source = r->cx.source;
    if (r->tree->main || !source) return true;
    for (uint32_t i = 0; i < source->decl_count; i++)
        if (source->decls[i]->kind == DECL_STMT)
            return one_refuse(&r->cx, ONE_TREE, ONE_WHY_SOURCE, ONE_CAP_BASE, source->decls[i]->loc,
                              "statements are not allowed at the top level of this file");
    return true;
}

/* Errors in the source do not end the check: a build reports all of them. Nothing is made of such a tree. */
static bool only_mistakes(const PipeRun *r) {
    for (uint32_t i = 0; i < r->cx.refusals.count; i++)
        if (r->cx.refusals.items[i].why != ONE_WHY_SOURCE) return false;
    return true;
}

static bool check_and_run(PipeRun *r, PipeUntil until) {
    crash_file(r->p->m.files[r->cx.file].path);
    crash_stage(one_stage_name(ONE_CHECK));
    const TqApi *tq = tq_check_file(&r->cx);
    if (tq) own_check_decls(&r->cx);
    if ((!step(r, ONE_CHECK, tq != NULL) && !only_mistakes(r)) || !tq) return false;
    crash_stage(one_stage_name(ONE_TREE));
    r->tree = tt_build_file(&r->cx, tq);
    if (r->tree) own_check_tree(&r->cx, r->tree);
    if (!step(r, ONE_TREE, r->tree && no_lost_statement(r)) || !r->tree) return false;
    if (!step(r, ONE_CHECK, tq_found_no_error(&r->cx))) return false;
    return pipe_run_tree(r, until);
}

static bool run_one_source(PipeRun *r, PipeUntil until) {
    const OneFile *f = &r->p->m.files[r->cx.file];
    if (!r->p->opened || r->p->unread[r->cx.file]) return false;
    if (!r->p->keep_going && r->cx.refusals.count > f->mistakes.count) return false;
    const bool understood = ck_file(&r->cx), ok = check_and_run(r, until);
    if (r->cx.refusals.count || !understood) ck_written(&r->cx);
    return ok;
}

/* Keep file-local bindings, imports and diagnostics while interning definitions and
 * references in one symbol table. No function is optimized until all bodies exist. */
bool pipe_run_source(PipeRun *r, PipeUntil until) {
    OneCx *cx = &r->cx;
    if (!cx->options->whole_module || cx->module->file_count == 1 ||
        until == PIPE_UNTIL_TREE) return run_one_source(r, until);
    const uint32_t primary = cx->file;
    cx->whole_object = true;
    cx->file_scopes = ONE_NEW_N(cx->arena, OneFileScope, cx->module->file_count);
    for (uint32_t i = 0; i < cx->module->file_count; ++i) {
        if (i != primary) include_source(r, i);
        else one_select_file(cx, i);
        r->tree = NULL;
        if (!run_one_source(r, PIPE_UNTIL_RAW) || cx->refusals.count) return false;
        arena_reset(cx->scratch);
    }
    one_select_file(cx, primary);
    bool ok = until == PIPE_UNTIL_RAW || pipe_run_ir(r, until);
    if (ok && !cx->refusals.count) one_select_file(cx, primary);
    return ok;
}

static uint8_t *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t *bytes = NULL;
    long length = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    if (length > 0 && !fseek(f, 0, SEEK_SET)) bytes = malloc((size_t)length);
    if (bytes && fread(bytes, 1, (size_t)length, f) != (size_t)length) {
        free(bytes);
        bytes = NULL;
    }
    fclose(f);
    *size = bytes ? (size_t)length : 0;
    return bytes;
}

static PipeResult io_error(PipeRun *r, const char *why) {
    r->io_why = arena_copy_cstr(r->cx.arena, why);
    return PIPE_IO_ERROR;
}

static void check_builder(PipeRun *r) {
    const char *error = me_error(r->em->me);
    if (error) one_refuse(&r->cx, ONE_OBJECT, ONE_WHY_BUG, ONE_CAP_BASE, one_no_loc(), "object builder: %s", error);
    else if (r->em->me->moved)
        one_refuse(&r->cx, ONE_OBJECT, ONE_WHY_BUG, ONE_CAP_BASE, one_no_loc(), "two parts of the object have the same name: %s",
                   r->em->me->moved);
}

/* The object gets its name only after its bytes, read back, were checked too. A shadow run goes as far as that, with a
 * file of its own, and removes it. */
static PipeResult write_object(PipeRun *r, const char *out_path) {
    const OneOptions *options = r->cx.options;
    char why[1024] = "";
    OutFile out;
    if (!(options->shadow ? out_open_scratch(&out, why, sizeof(why)) : out_open(&out, out_path, why, sizeof(why))))
        return io_error(r, why);
    errno = 0;
    bool ok = me_write_obj_plat(r->em->me, out.temporary, options->platform, options->min_os, options->sdk_version);
    if (!ok) snprintf(why, sizeof(why), "cannot write '%s': %s", out_path, strerror(errno ? errno : EIO));
    check_builder(r);
    size_t size = 0;
    uint8_t *bytes = ok ? read_file(out.temporary, &size) : NULL;
    if (ok && !bytes) snprintf(why, sizeof(why), "cannot read '%s' back: %s", out.temporary, strerror(errno ? errno : EIO));
    ok = bytes != NULL;
    if (ok) (void)step(r, ONE_OBJECT, gate_check_object(&r->cx, r->em, bytes, size));
    free(bytes);
    if (ok && crash_is_orphan()) {
        ok = false;
        snprintf(why, sizeof(why), "the build that wanted '%s' has ended", out_path);
    }
    if (r->cx.refusals.count || !ok || options->shadow) out_drop(&out);
    if (r->cx.refusals.count) return PIPE_REFUSED;
    if (!ok) return io_error(r, why);
    return options->shadow || out_commit(&out, why, sizeof(why)) ? PIPE_WRITTEN : io_error(r, why);
}

/* The checks look at a complete object only: what is missing after a refusal is no mistake of its own. */
PipeResult pipe_run_write(PipeRun *r, const char *out_path) {
    if (r->cx.refusals.count || !r->em) return PIPE_REFUSED;
    const uint32_t file = r->cx.file;
    if (r->cx.whole_object) {
        for (uint32_t i = 0; i < r->cx.module->file_count; ++i) {
            one_select_file(&r->cx, i);
            if (!step(r, ONE_DECLS, dcl_names_hold(&r->cx))) return PIPE_REFUSED;
        }
        one_select_file(&r->cx, file);
    } else if (!step(r, ONE_DECLS, dcl_names_hold(&r->cx))) return PIPE_REFUSED;
    crash_stage(one_stage_name(ONE_OBJECT));
    bool ok = em_finish(r->em) && gate_check(r->em);
    check_builder(r);
    (void)step(r, ONE_OBJECT, ok);
    if (r->cx.refusals.count) return PIPE_REFUSED;
    /* Even if only the image was requested, read back and check the object's bytes. Surveys always discard them. */
    if (r->cx.options->module_image_out && (!out_path || module_image_survey(r->cx.options)))
        return write_object(r, "/dev/null");
    return out_path ? write_object(r, out_path) : PIPE_WRITTEN;
}

void pipe_reasons(const OneRefusals *refusals, char *why, size_t why_size) {
    if (!why || !why_size) return;
    why[0] = '\0';
    size_t used = 0;
    for (uint32_t i = 0; i < refusals->count; i++) {
        const OneRefusal *f = &refusals->items[i];
        char at[32] = "", line[512];
        if (f->loc.line) snprintf(at, sizeof(at), " at %u:%u", f->loc.line, f->loc.col);
        snprintf(line, sizeof(line), "%s%s, %s, %s%s: %s", i ? "; " : "", one_stage_name(f->stage), one_why_name(f->why),
                 one_cap_name(f->cap), at, f->text ? f->text : "");
        char rest[48];
        int rest_size = snprintf(rest, sizeof(rest), "; and %u more", refusals->count - i);
        bool last = i + 1 == refusals->count;
        size_t size = strlen(line);
        if (used + size + (last ? 0 : (size_t)rest_size) + 1 > why_size) {
            snprintf(why + used, why_size - used, "%s", i ? rest : line);
            return;
        }
        memcpy(why + used, line, size + 1);
        used += size;
    }
}

/* Every use of a closed capability is refused where it is met; the report needs each capability once. */
static void record_input(PipeRun *r, PipeResult result, uint32_t file) {
    uint8_t closed[ONE_CAP_COUNT] = {0};
    Arena *arena = &r->p->record_arena;
    PipeRecord *record = ONE_PUSH(arena, &r->p->records);
    record->file = file;
    record->result = result;
    memcpy(record->cap_used, r->cx.cap_used, sizeof(record->cap_used));
    if (file == r->cx.file) memcpy(record->micros, r->cx.micros, sizeof(record->micros));
    for (uint32_t i = 0; i < r->cx.refusals.count; i++) {
        const OneRefusal *f = &r->cx.refusals.items[i];
        if (r->cx.whole_object && f->file < r->cx.module->file_count && f->file != file) continue;
        if (f->why == ONE_WHY_CLOSED && closed[f->cap]) continue;
        closed[f->cap] |= f->why == ONE_WHY_CLOSED;
        OneRefusal *copy = ONE_PUSH(arena, &record->refusals);
        *copy = *f;
        copy->text = copy->text ? arena_copy_cstr(arena, copy->text) : NULL;
        copy->symbol = NULL;
    }
}

void pipe_record(PipeRun *r, PipeResult result) {
    if (r->cx.whole_object) {
        for (uint32_t file = 0; file < r->cx.module->file_count; ++file)
            record_input(r, result, file);
    } else record_input(r, result, r->cx.file);
}

/* Prepare once, before the workers fork. Output paths and the number of
 * workers never affect optimization or the specialization cache. */
void pipe_prepare_partitions(OneModule *m) {
    PipeModule *p = pipe_module(m);
    if (!m->options->whole_module || !m->options->split_objects || m->file_count < 2 || p->prepared)
        return;
    p->prepared = ONE_NEW(&p->arena, PipeRun);
    pipe_run_begin(p->prepared, p, 0);
    p->prepared_ok = pipe_run_source(p->prepared, PIPE_UNTIL_CANONICAL) &&
                     !p->prepared->cx.refusals.count;
}

static void need_helper(Arena *a, PipeWork *work, bool *local, IrFunc *f) {
    if (!f || f->is_declaration || local[f->id]) return;
    if (f->linkage != IR_PRIVATE && f->linkage != IR_SHARED) return;
    local[f->id] = true;
    *ONE_PUSH(a, work) = f;
}

static void need_storage(Arena *a, PipeWork *work, bool *local, bool *storage, const IrGlobal *g) {
    if (g->is_declaration || storage[g->id]) return;
    storage[g->id] = true;
    need_helper(a, work, local, g->addressor);
    need_helper(a, work, local, g->init_once);
    for (uint32_t k = 0; k < g->ref_count; ++k) need_helper(a, work, local, g->refs[k].func);
}

/* Each declared symbol stays with its owner. A private helper reached by an
 * inlined body travels with its use, along with its caches and lookup tables.
 * Include escaping closures and addresses stored in data in this walk. */
static bool *partition_functions(PipeRun *r, IrModule *m, bool *storage) {
    OneCx *cx = &r->cx;
    const GateIndex *gate = gate_index(cx);
    if (!gate) return NULL;
    Arena *a = cx->arena;
    bool *local = ONE_NEW_N(a, bool, m->funcs.count + 1u);
    PipeWork work = {0};
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        IrFunc *f = m->funcs.items[i];
        if (f->is_declaration || f->spec_origin) continue;
        const GateSymbol *s = gate_find(gate, f->symbol);
        uint32_t file = s && s->file != ONE_NO_FILE ? s->file : f->file;
        if (file != cx->file) continue;
        local[i] = true;
        *ONE_PUSH(a, &work) = f;
    }
    for (uint32_t i = 0; i < m->globals.count; ++i) {
        const IrGlobal *g = m->globals.items[i];
        if (!g->per_object && g->file == cx->file) need_storage(a, &work, local, storage, g);
    }
    for (uint32_t k = 0; k < work.count; ++k) {
        const IrFunc *f = work.items[k];
        for (uint32_t b = 0; b < f->blocks.count; ++b) {
            for (const IrInst *in = f->blocks.items[b]->first; in; in = in->next) {
                need_helper(a, &work, local, in->at.func);
                need_helper(a, &work, local, in->at.func2);
                if (in->at.global && in->at.global->per_object)
                    need_storage(a, &work, local, storage, in->at.global);
                if (in->op != IR_KEYPATH_OP || in->at.number >= m->keypaths.count) continue;
                const IrKeyPath *kp = m->keypaths.items[in->at.number];
                for (uint32_t j = 0; j < kp->part_count; ++j) {
                    const IrKeyPathPart *p = &kp->parts[j];
                    need_helper(a, &work, local, p->getter);
                    need_helper(a, &work, local, p->setter);
                    need_helper(a, &work, local, p->equals);
                    need_helper(a, &work, local, p->hash);
                }
            }
        }
    }
    return local;
}

static PipeResult emit_partition(PipeRun *r, PipeRun *source, const char *out_path) {
    OneCx *cx = &r->cx;
    bool *storage = ONE_NEW_N(cx->arena, bool, source->ir->globals.count + 1u);
    bool *local = partition_functions(r, source->ir, storage);
    if (!local) return PIPE_REFUSED;
    IrPartition save;
    r->ir = ir_partition_begin(cx, source->ir, local, storage, &save);
    r->ir->next_func = r->ir->funcs.count;
    for (uint32_t i = 0; i < r->ir->next_func; ++i)
        if (local[i]) ready_function(r, r->ir->funcs.items[i]);
    cx->requests = rq_new(cx);
    /* Definitions requested by source lowering are already in the graph.
     * Rebuild the data queue locally so serials, relocations and new thunks
     * belong only to this object. */
    const Rq *q = source->cx.requests;
    for (uint32_t i = 0; i < rq_count(q); ++i) {
        const RqItem *item = rq_item(q, i);
        if (item->file == cx->file && !rq_makers[item->key.kind].make_ir)
            (void)rq_need(cx, &item->key, item->loc);
    }
    PipeResult result = PIPE_REFUSED;
    if (!cx->refusals.count && emit_everything(r)) result = pipe_run_write(r, out_path);
    ir_partition_end(&save);
    return result;
}

PipeResult pipe_emit_file(OneModule *m, uint32_t file, const char *out_path, char *why, size_t why_size) {
    if (why && why_size) why[0] = '\0';
    if (!m || file >= m->file_count) {
        if (why && why_size) snprintf(why, why_size, "no such file in the module");
        return PIPE_REFUSED;
    }
    pipe_prepare_partitions(m);
    PipeRun r;
    pipe_run_begin(&r, pipe_module(m), file);
    PipeResult result = PIPE_REFUSED;
    if (r.p->prepared) {
        if (r.p->prepared_ok) result = emit_partition(&r, r.p->prepared, out_path);
        else {
            r.cx.refusals = r.p->prepared->cx.refusals;
            r.cx.has_race = r.p->prepared->cx.has_race;
        }
    } else if (pipe_run_source(&r, PIPE_UNTIL_CODE)) result = pipe_run_write(&r, out_path);
    if (result == PIPE_REFUSED && r.cx.has_race) result = PIPE_WRONG;
    PipeModule *p = r.p;
    p->diagnostic_file = file;
    if (m->options->whole_module && r.cx.refusals.count && r.cx.refusals.items[0].file < m->file_count)
        p->diagnostic_file = r.cx.refusals.items[0].file;
    if (result == PIPE_REFUSED || result == PIPE_WRONG) pipe_reasons(&r.cx.refusals, why, why_size);
    else if (result == PIPE_IO_ERROR && why && why_size) snprintf(why, why_size, "%s", r.io_why);
    pipe_record(&r, result);
    pipe_run_end(&r);
    return result;
}
