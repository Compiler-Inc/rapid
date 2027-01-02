/* dcl_module_image.c: what a module says about itself in its image, and how the modules that import it take that in.
 * See module_image.h. */
#include "dcl_in.h"
#include "expand_internal.h"
#include "gate.h"
#include "module_image.h"
#include "sym.h"
#include "tq.h"

#include <stdlib.h>
#include <string.h>

#define ANSWER_IMPLICIT ((ModuleAnswerKind)4) /* matches module_image_write.c: preserves DCL_F_IMPLICIT on derived inits */

/* ---- Out: what the trees do not say ---- */

typedef ONE_VEC(ModuleAnswer) Answers;

typedef struct Collect {
    OneCx *cx;
    Answers *answers;
    bool actor_by_default;
    bool caller_by_default;
} Collect;

/* As a text that gives the type back, or NULL. */
static const char *type_text(OneCx *cx, const Dcl *d, const Ty *type) {
    const GenSig *in = NULL;
    if (!ty_known(type) || !dcl_sig(cx, d, &in)) return NULL;
    const char *text = ty_str(cx, type), *rest = text, *why = NULL;
    return ty_parse(cx, &rest, in, &why) == type && !*rest ? text : NULL;
}

static void put(Collect *c, ModuleAnswerKind kind, uint32_t number, uint32_t sub, uint32_t index, const char *text) {
    *ONE_PUSH(c->cx->arena, c->answers) = (ModuleAnswer){kind, number, sub, index, text};
}

/* The binding that makes the name number `sub`, and whether it says the whole type: `Set` and `State<_>` do not. */
static uint32_t binding_of(OneCx *cx, const Dcl *d, const AstDecl *ast, uint32_t sub, const AstPattern **pattern, bool *says) {
    uint32_t at = 0;
    *pattern = NULL;
    (void)dcl_name_at(ast, sub, &at, pattern);
    const AstPatternBinding *b = at < ast->as.var_decl.binding_count ? &ast->as.var_decl.bindings[at] : NULL;
    bool left_out = false;
    if (b && b->type && b->init) (void)dcl_resolve_open(cx, b->type, d->parent, &left_out);
    *says = b && b->type && !left_out;
    return at;
}

/* What the checker of an importer may not find by itself, the tree has to say: an initial value can use what is private
 * here, the getter of a computed property that expansion made is left out, and the type of the storage of a lazy one
 * follows from the lazy one. */
static void annotate(OneCx *cx, const Dcl *d, uint32_t at, const AstPattern *pattern, const AstDecl *from, AstDecl *copy) {
    if (at >= from->as.var_decl.binding_count || !pattern || pattern->kind != PAT_IDENT) return;
    AstPatternBinding *b = copy->as.var_decl.bindings;                           /* shared if the body travels */
    if (b == from->as.var_decl.bindings) return;
    if (!b[at].pattern || b[at].pattern->kind != PAT_IDENT) return;
    const Ty *found = dcl_type(cx, d), *wrapped = d->flags & DCL_F_IUO ? ty_wrapped(cx, found) : NULL;
    AstType *type = one_ast_type(cx, wrapped ? wrapped : found, d, from->loc);
    if (type && wrapped) {                       /* still used without `?`; the `!` of `W<_>!` counts only for an Optional */
        AstType *outer = ONE_NEW(cx->arena, AstType);
        *outer = (AstType){.kind = TYPE_IUO, .loc = from->loc, .as.unary.inner = type};
        type = outer;
    }
    if (type) b[at].type = type;
}

/* Importers know what lies behind `some` only if they have the body; else they ask the descriptor at run time. */
static bool hands_out_opaque(const Dcl *d) {
    return (d->flags & (DCL_F_INLINABLE | DCL_F_TRANSPARENT)) && !(d->flags & DCL_F_DYNAMIC);
}

static void collect_opaque(Collect *c, const Dcl *d, uint32_t number) {
    if (d->kind != DCL_FUNC && d->kind != DCL_VAR && d->kind != DCL_SUBSCRIPT) return;
    if (!hands_out_opaque(d)) return;
    for (uint32_t i = 0, n = dcl_opaque_count(c->cx, d); i < n; i++) {
        put(c, MODULE_ANSWER_OPAQUE, number, d->sub, i, type_text(c->cx, d, dcl_opaque_underlying(c->cx, d, i)));
    }
}

/* The isolation follows from options of the module that an importer does not have. */
static void collect_isolation(Collect *c, const Dcl *d, uint32_t number) {
    const bool type = dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_EXTENSION;
    const bool global = d->kind == DCL_VAR && d->parent->kind == DCL_MODULE;            /* it may be one of a script */
    const bool async_code = c->caller_by_default && (d->flags & DCL_F_ASYNC) &&
                            (d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT);
    if (!type && !global && !c->actor_by_default && !async_code) return;
    if (d->kind == DCL_TYPEALIAS || d->kind == DCL_ASSOC || d->kind == DCL_CASE) return;
    const DclIso iso = dcl_isolation(c->cx, d);
    if (!type && !global && !c->actor_by_default && iso.kind != DCL_ISO_CALLER) return;
    if (global && !c->actor_by_default && iso.kind == DCL_ISO_NONE) return;
    const char *actor = iso.kind == DCL_ISO_GLOBAL_ACTOR ? type_text(c->cx, d, iso.actor) : NULL;
    const bool lost = iso.kind == DCL_ISO_GLOBAL_ACTOR && !actor;
    put(c, MODULE_ANSWER_ISOLATION, number, d->sub, (lost ? DCL_ISO_UNKNOWN : iso.kind) | (uint32_t)iso.older << 6 | (uint32_t)iso.maybe << 7 | iso.param << 8, actor);
}

/* Defined in dcl_headers.c. */
bool dcl_header_add_map_hint(OneCx *cx, const char *hint);
uint32_t dcl_header_collect_hints(OneCx *cx, StrView module, const char *const **out);
bool dcl_header_has_swift_symbol(OneCx *cx, const char *symbol);

static void collect_import_hints(Collect *c, const AstDecl *ast, uint32_t number) {
    const char *const *hints = NULL;
    const uint32_t count = dcl_header_collect_hints(c->cx, ast->as.import_decl.path, &hints);
    for (uint32_t i = 0; i < count; i++) put(c, MODULE_ANSWER_OPAQUE, number, 0, i, hints[i]);
}

static void collect(Collect *c, const AstDecl *ast, AstDecl *copy, uint32_t number) {
    if (ast->kind == DECL_IMPORT) {
        collect_import_hints(c, ast, number);
        return;
    }
    for (uint32_t sub = 0, n = dcl_name_count(ast); sub < n; sub++) {
        const Dcl *d = dcl_of_ast(c->cx, ast, sub);
        if (!d) continue;
        const AstPattern *pattern = NULL;
        bool says = true;
        const uint32_t at = d->kind == DCL_VAR ? binding_of(c->cx, d, ast, sub, &pattern, &says) : 0;
        if (!says) {
            put(c, MODULE_ANSWER_TYPE, number, sub, 0, type_text(c->cx, d, dcl_type(c->cx, d)));
            annotate(c->cx, d, at, pattern, ast, copy);
        }
        if (d->kind == DCL_INIT && (d->flags & DCL_F_IMPLICIT)) {
            put(c, ANSWER_IMPLICIT, number, d->sub, 0, NULL);
        }
        collect_opaque(c, d, number);
        collect_isolation(c, d, number);
    }
}

static const char *discriminator_of(OneCx *cx, const ModuleDecls *decls) {
    for (uint32_t i = 0; i < decls->count; i++) {
        const Dcl *d = dcl_of_ast(cx, decls->items[i], 0);
        if (!d || dcl_formal_access(d) > DCL_FILEPRIVATE) continue;
        const char *text = dcl_discriminator(cx, d);
        if (text) return text;
    }
    return NULL;
}

/* A declaration that the module could not take apart may be missing or wrong in the tree. */
static const char *open_reason(const DclFile *file, const OneFile *from) {
    if (file->open) return file->open;
    return from->refusals.count ? "the module was not understood when its image was made" : NULL;
}

static void collect_file(OneCx *cx, const DclFile *file, ModuleImageFile *out) {
    ModuleDecls originals = {0}, copies = {0};
    Answers answers = {0};
    Collect c = {cx, &answers, cx->options->default_main_actor,
                 one_feature(cx->options, "NonisolatedNonsendingByDefault")};
    out->source = module_image_strip(cx, cx->arena, file->source, &originals);
    module_image_decls(cx->arena, out->source, &copies);                  /* the same numbers */
    for (uint32_t i = 0; i < originals.count; i++) collect(&c, originals.items[i], (AstDecl *)(uintptr_t)copies.items[i], i);
    out->discriminator = discriminator_of(cx, &originals);
    out->open = open_reason(file, &cx->module->files[file->index]);
    out->answers = answers.items;
    out->answer_count = answers.count;
}

static const char *features_of(OneCx *cx, const OneOptions *o) {
    const char *all = "";
    for (uint32_t i = 0; i < o->feature_count; i++) all = one_printf(cx->arena, "%s%s%s", all, i ? "," : "", o->features[i]);
    return all;
}

static const OneOptions *options_from(OneCx *cx, const ModuleImageInfo *info) {
    Arena *arena = cx->module->arena;
    ONE_VEC(const char *) features = {0};
    for (const char *p = info->features; *p; p += *p == ',') {
        const size_t n = strcspn(p, ",");
        *ONE_PUSH(arena, &features) = arena_copy_bytes(arena, p, n);
        p += n;
    }
    OneOptions *o = ONE_NEW(arena, OneOptions);
    *o = (OneOptions){.module_name = info->name, .package_name = info->package_name, .target = info->target,
                      .language_mode = info->mode_6 ? 6 : 5, .default_main_actor = info->default_main_actor,
                      .testable = info->testable, .evolution = info->evolution, .import_underlying_module = info->underlying,
                      .features = features.items, .feature_count = features.count};
    return o;
}

/* The feature gives initial values the rules of mode 6. */
static uint32_t mode_of_defaults(const OneOptions *o) {
    return one_has_6(o, "IsolatedDefaultValues") ? 6 : o->language_mode;
}

/* Another module that needs a function of which each client has a copy of its own (PUBLIC_NON_ABI) makes that copy, so
 * only the public ones count. In a test build those with internal access are public too. */
static ModuleSymbols symbols_for_others(OneCx *cx) {
    ModuleSymbols out = {0};
    uint32_t count = 0, kept = 0;
    const GateSymbol *all = cx->module->promised ? gate_symbols(cx->module->promised, &count, &out.all) : NULL;
    const char **names = ONE_NEW_N(cx->arena, const char *, count + 1u);
    uint32_t *since = ONE_NEW_N(cx->arena, uint32_t, count + 1u);
    for (uint32_t i = 0; i < count; i++) {
        if (all[i].linkage != IR_PUBLIC) continue;
        since[kept] = all[i].since;
        names[kept++] = all[i].symbol;
    }
    out.names = names;
    out.since = since;
    out.count = kept;
    return out;
}

static bool collect_image(OneCx *cx, OneModuleOutput *out, const char *path, const char **why) {
    const OneOptions *o = cx->options;
    const DclMod *mod = dcl_rec(dcl_this_module(cx))->mod;
    const ModuleImageInfo info = {
        .name = o->module_name, .abi_name = dcl_module_abi_name(cx, mod->dcl), .package_name = o->package_name,
        .target = o->target, .language_mode = mode_of_defaults(o), .evolution = o->evolution,
        .default_main_actor = o->default_main_actor, .testable = o->testable, .mode_6 = o->language_mode >= 6,
        .features = features_of(cx, o), .underlying = o->import_underlying_module};
    ModuleImageFile *files = ONE_NEW_N(cx->arena, ModuleImageFile, mod->files.count);
    if (mod->files.count != cx->module->file_count) {
        *why = "not every file of the module is entered";
        return false;
    }
    for (uint32_t i = 0; i < mod->files.count; i++) collect_file(cx, mod->files.items[i], &files[i]);
    const ModuleSymbols symbols = symbols_for_others(cx);
    if (out) return module_image_encode(cx->arena, out, &info, files, mod->files.count, &symbols);
    return module_image_save(cx->arena, path, &info, files, mod->files.count, &symbols, why);
}

bool module_image_prepare(OneCx *cx, OneModuleOutput *out) {
    return collect_image(cx, out, NULL, &out->why);
}

bool module_image_write(OneCx *cx, const char *path, const char **why) {
    return collect_image(cx, NULL, path, why);
}

/* ---- In ---- */

typedef struct Loaded {
    ModuleImage *image;
    const char *name;
    bool wanted;
    DclMod *mod;
    ModuleImageFile *files;
    uint32_t file_count;
} Loaded;

typedef struct Load {
    OneCx *cx;
    Loaded *all;                       /* by name */
    uint32_t count;
    ONE_VEC(Loaded *) wanted;          /* in the order in which they are reached */
} Load;

static bool refuse(OneCx *cx, OneWhy why, const char *what) {
    return one_refuse(cx, ONE_DECLS, why, ONE_CAP_BASE, one_no_loc(), "the image of an imported module: %s", what);
}

static int by_name(const void *a, const void *b) {
    return strcmp(((const Loaded *)a)->name, ((const Loaded *)b)->name);
}

/* "arm64-apple-ios-simulator" for "arm64-apple-ios26.0-simulator". */
static bool same_platform(const char *a, const char *b) {
    static const char version[] = "0123456789.";
    /* The digits of the architecture stand in front of the first dash. */
    const size_t arch = strcspn(a, "-");
    if (strncmp(a, b, arch) != 0) return false;
    for (a += arch, b += arch;; a++, b++) {
        a += strspn(a, version);
        b += strspn(b, version);
        if (*a != *b) return false;
        if (!*a) return true;
    }
}

static bool open_all(Load *l) {
    OneCx *cx = l->cx;
    bool ok = true;
    l->all = ONE_NEW_N(cx->arena, Loaded, cx->options->module_image_count);
    for (uint32_t i = 0; i < cx->options->module_image_count; i++) {
        const char *why = NULL;
        ModuleImage *image = i < cx->module->opened_image_count ? cx->module->opened_images[i] : NULL;
        if (!image) image = module_image_open_for(cx->module->arena, cx->options->module_images[i], cx->options, &why);
        if (!image) {
            ok = refuse(cx, ONE_WHY_UNKNOWN, why);
            continue;
        }
        if (i < cx->module->opened_image_count) cx->module->opened_images[i] = image;
        const ModuleImageInfo *info = module_image_info(image);
        if (!same_platform(info->target, cx->options->target)) ok = refuse(cx, ONE_WHY_UNKNOWN, "it is for another platform");
        l->all[l->count++] = (Loaded){.image = image, .name = info->name, .file_count = module_image_file_count(image)};
    }
    if (l->count) qsort(l->all, l->count, sizeof *l->all, by_name);
    for (uint32_t i = 1; i < l->count; i++) {
        if (!strcmp(l->all[i - 1].name, l->all[i].name)) ok = refuse(cx, ONE_WHY_UNKNOWN, "there are two of the same name");
    }
    return ok;
}

static Loaded *find_image(const Load *l, StrView name) {
    uint32_t low = 0, high = l->count;
    while (low < high) {
        const uint32_t middle = low + (high - low) / 2;
        const char *have = l->all[middle].name;
        const int order = strncmp(have, name.ptr, name.len);
        if (order == 0 && !have[name.len]) return &l->all[middle];
        if (order < 0) low = middle + 1;
        else high = middle;
    }
    return NULL;
}

typedef ONE_VEC(StrView) MapNameVec;

/* C modules are entered at once: they know no Swift. */
static void collect_imports(Load *l, const SourceFile *source, MapNameVec *map_names) {
    for (uint32_t i = 0; source && i < source->decl_count; i++) {
        if (source->decls[i]->kind != DECL_IMPORT) continue;
        StrView path = source->decls[i]->as.import_decl.path;
        const char *dot = path.len ? memchr(path.ptr, '.', path.len) : NULL;
        if (dot) path.len = (uint32_t)(dot - path.ptr);
        Loaded *found = find_image(l, path);
        if (!found) {
            if (map_names) *ONE_PUSH(l->cx->arena, map_names) = path;
            continue;
        }
        if (found->wanted) continue;
        found->wanted = true;
        *ONE_PUSH(l->cx->arena, &l->wanted) = found;
    }
}

static bool apply_import_hints(Load *l, const ModuleImageFile *file) {
    bool has_hint = false;
    for (uint32_t i = 0; i < file->answer_count; i++) {
        const ModuleAnswer *a = &file->answers[i];
        if (a->kind == MODULE_ANSWER_OPAQUE && a->text &&
            (a->text[0] == 'M' || a->text[0] == 'I' || a->text[0] == 'F') && a->text[1] == ':') {
            has_hint = true;
            break;
        }
    }
    if (!has_hint) return true;
    ModuleDecls decls = {0};
    module_image_decls(l->cx->arena, file->source, &decls);
    for (uint32_t i = 0; i < file->answer_count; i++) {
        const ModuleAnswer *a = &file->answers[i];
        if (a->kind != MODULE_ANSWER_OPAQUE || a->decl >= decls.count ||
            decls.items[a->decl]->kind != DECL_IMPORT || !a->text) continue;
        if (!dcl_header_add_map_hint(l->cx, a->text)) return false;
    }
    return true;
}

static bool read_files(Load *l, Loaded *m, MapNameVec *map_names) {
    Arena *arena = l->cx->module->arena;
    m->files = ONE_NEW_N(arena, ModuleImageFile, m->file_count);
    for (uint32_t i = 0; i < m->file_count; i++) {
        if (!module_image_file(m->image, arena, i, &m->files[i])) return refuse(l->cx, ONE_WHY_UNKNOWN, "it is damaged");
        if (!apply_import_hints(l, &m->files[i])) return false;
        collect_imports(l, m->files[i].source, map_names);
    }
    return true;
}

/* The module has to be known by name before the first file that imports it is entered. */
static bool make_module(OneCx *cx, Loaded *m) {
    m->mod = dcl_mod_named(cx, arena_copy_sv(cx->module->arena, sv_from_cstr(m->name)), true);
    if (!m->mod->image) return refuse(cx, ONE_WHY_UNKNOWN, "it is that of the module itself");
    if (m->mod->ops || m->mod->files.count) return refuse(cx, ONE_WHY_UNKNOWN, "the SDK has a module of that name");
    m->mod->evolution = module_image_info(m->image)->evolution;
    m->mod->language_mode = module_image_info(m->image)->language_mode;
    m->mod->built_in = module_image_info(m->image)->mode_6 ? 6 : 5;
    m->mod->built_here = true;
    m->mod->options = options_from(cx, module_image_info(m->image));
    m->mod->symbols = m->image;
    m->mod->testable = module_image_info(m->image)->testable;
    const char *package = module_image_info(m->image)->package_name, *ours = cx->options->package_name;
    m->mod->same_package = package && ours && !strcmp(package, ours);
    m->mod->package_name = package;
    m->mod->default_main_actor = module_image_info(m->image)->default_main_actor;
    return !module_image_info(m->image)->underlying || dcl_load_underlying(cx, m->mod);
}

static SourceFile *tree_of(const ModuleImageFile *f) {
    return (SourceFile *)(uintptr_t)f->source;          /* made by module_image_file, for us alone */
}

static bool enter_names(OneCx *cx, const Loaded *m) {
    bool ok = true;
    for (uint32_t i = 0; i < m->file_count; i++) {
        ok &= dcl_add_names(cx, tree_of(&m->files[i]), UINT32_MAX - m->mod->image);
        DclFile *file = m->mod->files.items[m->mod->files.count - 1];
        file->discriminator = m->files[i].discriminator;
        file->open = m->files[i].open;
        /* All Swift files see the underlying module through bridging.
         * Clients reach it through one exported import of that module. */
        if (i == 0 && m->mod->bridging) {
            DclMod *headers = m->mod->bridging;
            *ONE_PUSH(dcl_table(cx)->arena, &file->imports) =
                (DclImport){.mod = headers, .module = headers->name, .exported = true, .access = DCL_PUBLIC};
            file->has_exported = true;
            dcl_table(cx)->import_gen++;
        }
    }
    return ok;
}

static bool enter_members(OneCx *cx, const Loaded *m) {
    bool ok = true;
    for (uint32_t i = 0; i < m->file_count; i++) {
        ok &= dcl_add_members(cx, tree_of(&m->files[i]), UINT32_MAX - m->mod->image);
    }
    return ok;
}

/* ---- The answers that came along ---- */

/* NULL after the reason is noted. */
static const Ty *read_type(OneCx *cx, const Dcl *d, const char *text) {
    const GenSig *in = NULL;
    const char *why = "the module that declares it did not know its type";
    if (text && !dcl_sig(cx, d, &in)) why = "its signature is not known";
    else if (text) {
        const Ty *type = ty_parse(cx, &text, in, &why);
        if (type) return type;
    }
    (void)dcl_unknown(cx, d, "%s", why ? why : "a type of an image cannot be read");
    return NULL;
}

static void take_type(OneCx *cx, const Dcl *d, const char *text) {
    const Ty *type = read_type(cx, d, text);
    DclFacts *facts = dcl_facts_of(cx, d);
    facts->type_answer = type ? type : ty_unknown(cx);
    facts->type.state = DCL_ASK_DONE;
}

/* The checker reads the same tree. A value that is made of what other modules do not see, an internal function, does not tell
 * it the type, so it gets the type written out, where that can be said in words. */
static void write_type(OneCx *cx, const Dcl *d, const AstDecl *ast, uint32_t sub) {
    uint32_t binding = 0;
    const AstPattern *pattern = NULL;
    (void)dcl_name_at(ast, sub, &binding, &pattern);
    if (binding >= ast->as.var_decl.binding_count) return;
    AstPatternBinding *b = &((AstDecl *)(uintptr_t)ast)->as.var_decl.bindings[binding];     /* ours alone: tree_of */
    if (b->type || !b->pattern || b->pattern->kind != PAT_IDENT) return;
    b->type = one_ast_type(cx, dcl_facts_of(cx, d)->type_answer, d, b->pattern->loc);
}

static void take_isolation(OneCx *cx, const Dcl *d, uint32_t packed, const char *text) {
    DclIso iso = {.kind = (DclIsoKind)(packed & 0x3f), .param = packed >> 8, .maybe = packed >> 7 & 1, .older = packed >> 6 & 1};
    if (iso.kind == DCL_ISO_GLOBAL_ACTOR) {
        iso.actor = read_type(cx, d, text);
        if (!iso.actor) iso.kind = DCL_ISO_UNKNOWN;
    }
    DclFacts *facts = dcl_facts_of(cx, d);
    facts->iso_answer = iso;
    facts->iso.state = DCL_ASK_DONE;
}

/* All `some` results of one declaration; returns how many answers that were. */
static uint32_t take_opaque(OneCx *cx, const Dcl *d, const ModuleAnswer *answers, uint32_t left) {
    uint32_t count = 0;
    while (count < left && answers[count].kind == MODULE_ANSWER_OPAQUE && answers[count].decl == answers[0].decl &&
           answers[count].sub == answers[0].sub) {
        count++;
    }
    const Ty **types = ONE_NEW_N(cx->module->arena, const Ty *, count);
    for (uint32_t i = 0; i < count; i++) {
        types[i] = answers[i].text ? read_type(cx, d, answers[i].text) : NULL;
        if (!types[i]) return count;                    /* then it stays behind its descriptor, which is always right */
    }
    (void)dcl_set_opaque(cx, d, types, count);
    return count;
}

static void take_answers(OneCx *cx, const Loaded *m) {
    for (uint32_t f = 0; f < m->file_count; f++) {
        const ModuleImageFile *file = &m->files[f];
        ModuleDecls decls = {0};
        module_image_decls(cx->arena, file->source, &decls);
        for (uint32_t i = 0; i < file->answer_count; i++) {
            const ModuleAnswer *a = &file->answers[i];
            if (a->decl >= decls.count || decls.items[a->decl]->kind == DECL_IMPORT) continue;
            const Dcl *d = dcl_of_ast(cx, decls.items[a->decl], a->sub);
            if (!d) continue;
            if (a->kind == MODULE_ANSWER_TYPE) {
                take_type(cx, d, a->text);
                write_type(cx, d, decls.items[a->decl], a->sub);
            } else if (a->kind == MODULE_ANSWER_ISOLATION) take_isolation(cx, d, a->index, a->text);
            else if (a->kind == ANSWER_IMPLICIT) dcl_rec(d)->d.flags |= DCL_F_IMPLICIT;
            else i += take_opaque(cx, d, a, file->answer_count - i) - 1;
        }
    }
}

bool dcl_add_module_images(OneCx *cx) {
    if (!cx->options->module_image_count) return true;
    Load l = {.cx = cx};
    bool ok = open_all(&l);
    if (!ok) return false;
    MapNameVec map_names = {0};
    for (uint32_t i = 0; i < cx->module->file_count; i++) collect_imports(&l, cx->module->files[i].source, &map_names);
    for (uint32_t i = 0; i < l.wanted.count; i++) ok &= read_files(&l, l.wanted.items[i], &map_names);
    if (!ok) return false;
    dcl_prefetch_map_modules(cx, map_names.items, map_names.count);
    for (uint32_t i = 0; i < map_names.count; i++) ok &= dcl_add_map_module(cx, map_names.items[i]);
    for (uint32_t i = 0; i < l.wanted.count; i++) ok &= make_module(cx, l.wanted.items[i]);
    if (!ok) return false;
    for (uint32_t i = 0; i < l.wanted.count; i++) ok &= enter_names(cx, l.wanted.items[i]);
    for (uint32_t i = 0; i < l.wanted.count; i++) ok &= enter_members(cx, l.wanted.items[i]);
    for (uint32_t i = 0; i < l.wanted.count; i++) take_answers(cx, l.wanted.items[i]);
    return ok;
}

ModuleDefines dcl_module_defines(OneCx *cx, const char *symbol, uint32_t *since) {
    const DclTable *t = dcl_table(cx);
    bool all = true;
    for (uint32_t i = 1; i < t->mods.count; i++) {
        const ModuleImage *image = t->mods.items[i]->symbols;
        if (!image) continue;
        if (module_image_defines(image, symbol, since)) {
            if (t->mods.items[i]->weakly_imported) *since = SYM_MAY_BE_MISSING;
            return MODULE_DEFINES_YES;
        }
        all &= module_image_knows_symbols(image);
    }
    if (dcl_header_has_swift_symbol(cx, symbol)) {
        if (since) *since = 0;
        return MODULE_DEFINES_YES;
    }
    return all ? MODULE_DEFINES_NO : MODULE_DEFINES_UNKNOWN;
}

const ModuleSource *dcl_module_sources_of(OneCx *cx, const Dcl *module, ModuleSource *itself, uint32_t *count) {
    const DclTable *t = dcl_table(cx);
    const DclMod *own = dcl_rec(module)->mod;
    ONE_VEC(ModuleSource) out = {0};
    for (uint32_t i = 1; i < t->mods.count; i++) {
        const DclMod *mod = t->mods.items[i];
        if (!(mod->built_here || mod->over) || !mod->files.count) continue;
        const SourceFile **files = ONE_NEW_N(cx->module->arena, const SourceFile *, mod->files.count);
        for (uint32_t k = 0; k < mod->files.count; k++) files[k] = mod->files.items[k]->source;
        const ModuleSource source = {
            .name = mod == own->bridging ? sv_from_cstr("__ObjC") : mod->name, .package_name = mod->package_name,
            .files = files, .file_count = mod->files.count,
            .default_main_actor = mod->default_main_actor, .language_mode = mod->language_mode, .module = mod->dcl,
            .everywhere = mod == own->bridging, .from_c = mod->over != NULL};
        if (mod == own) *itself = source;
        else *ONE_PUSH(cx->module->arena, &out) = source;
    }
    *count = out.count;
    return out.items;
}

const ModuleSource *dcl_module_sources(OneCx *cx, uint32_t *count) {
    return dcl_module_sources_of(cx, dcl_this_module(cx), NULL, count);
}
