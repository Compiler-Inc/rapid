/* module_image_write.c: a module to its image, and the file itself. See module_image.h. */
#include "module_image.h"

#include "../sdk/sdk_image_ast.h"
#include "../sdk/sdk_image_format.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- Layout: this header, then the sections in the order of its fields. Strings as in sdk_image_ast.h ---- */

#define IMAGE_MAGIC "RCMODULE"
#define SURVEY_MAGIC "RCSURVEY"
/* Revision 8 and earlier could be published before their files passed. Their contents cannot tell us which did.
 * Trees use the SDK encoding, so its version counts too. */
#define IMAGE_VERSION (SDK_IMG_VERSION << 16 | 9u)
/* A tree is only readable with the node kinds it was written with. */
#define IMAGE_SHAPE ((uint32_t)DECL_STMT | (uint32_t)TYPE_ANY << 6 | (uint32_t)STMT_IF_CONFIG << 12 | \
                     (uint32_t)EXPR_TYPE << 18 | (uint32_t)PAT_EXPR << 25)

enum { FLAG_EVOLUTION = 1, FLAG_MAIN_ACTOR = 2, FLAG_TESTABLE = 4, FLAG_ALL_SYMBOLS = 8, FLAG_MODE_6 = 16,
       FLAG_UNDERLYING = 32 };

#define ANSWER_LABEL ((ModuleAnswerKind)0)    /* a subscript's parameter `index` has a label that equals its name */
#define ANSWER_IMPLICIT ((ModuleAnswerKind)4) /* a derived/implicit initializer carried in the image tree */

typedef struct Span { uint64_t at, size; } Span;

typedef struct ImageHeader {
    char magic[8];
    uint32_t version, shape;
    uint64_t size, sum;                /* of everything behind the header */
    uint32_t name, abi_name, package_name, target, features, operators;
    uint32_t flags, language_mode, file_count;
    Span strings, files, trees, bodies, answers;
    Span symbols;                      /* ImageSymbol, in ascending order of the hashes */
} ImageHeader;

typedef struct ImageFile {
    uint32_t discriminator, open;
    uint32_t decl_count, answer_count;
    Span tree, body, answers;          /* inside their sections */
} ImageFile;

typedef struct ImageSymbol {
    uint64_t hash;
    uint32_t since, zero;
} ImageSymbol;

static uint64_t checksum(const uint8_t *p, size_t size) {
    uint64_t h = UINT64_C(0x9E3779B97F4A7C15) ^ size, word;
    for (; size >= 8; p += 8, size -= 8) {
        memcpy(&word, p, 8);
        h = (h ^ word) * UINT64_C(0xFF51AFD7ED558CCD);
        h ^= h >> 32;
    }
    word = 0;
    if (size) memcpy(&word, p, size);
    h = (h ^ word) * UINT64_C(0xC4CEB9FE1A85EC53);
    return h ^ h >> 29;
}

/* `h` is counted with a zero in place of the sum. */
static uint64_t image_sum(ImageHeader h, const uint8_t *data, size_t size) {
    uint8_t bytes[sizeof h];
    h.sum = 0;
    memcpy(bytes, &h, sizeof h);
    return checksum(bytes, sizeof h) ^ checksum(data + sizeof h, size - sizeof h);
}

static uint64_t hash_symbol(const char *symbol) {
    uint64_t h = UINT64_C(0xCBF29CE484222325);
    for (; *symbol; symbol++) h = (h ^ (uint8_t)*symbol) * UINT64_C(0x100000001B3);
    h = (h ^ h >> 33) * UINT64_C(0xFF51AFD7ED558CCD);
    return h ^ h >> 33;
}

/* ---- What is left out ---- */

typedef struct Strip {
    OneCx *cx;
    Arena *arena;
    ModuleDecls *originals;
} Strip;

static bool has_attr(AstAttrList attrs, const char *name) {
    for (uint32_t i = 0; i < attrs.count; i++) {
        if (sv_eq_cstr(attrs.items[i].name, name)) return true;
    }
    return false;
}

/* Importers compile the body themselves. */
static bool body_travels(AstAttrList attrs) {
    return attrs.count && (has_attr(attrs, "@inlinable") || has_attr(attrs, "@_alwaysEmitIntoClient") ||
                           has_attr(attrs, "@_transparent") || has_attr(attrs, "@backDeployed"));
}

static AstAccessor *strip_accessors(Strip *s, const AstAccessor *accs, uint32_t count) {
    AstAccessor *out = ONE_NEW_N(s->arena, AstAccessor, count);
    for (uint32_t i = 0; i < count; i++) {
        out[i] = accs[i];
        if (body_travels(accs[i].attrs)) continue;
        out[i].body = NULL;
        out[i].body_count = 0;
    }
    return out;
}

static void strip_bindings(Strip *s, AstDecl *d) {
    const uint32_t count = d->as.var_decl.binding_count;
    AstPatternBinding *out = ONE_NEW_N(s->arena, AstPatternBinding, count);
    for (uint32_t i = 0; i < count; i++) {
        out[i] = d->as.var_decl.bindings[i];
        if (out[i].accessor_count) out[i].accessors = strip_accessors(s, out[i].accessors, out[i].accessor_count);
    }
    d->as.var_decl.bindings = out;
}

static AstDecl *strip_decl(Strip *s, const AstDecl *decl);

/* The members that the tree has, to find those that were entered later. */
typedef struct Written { const AstDecl **slots; uint32_t cap; } Written;

static const AstDecl **written_slot(const Written *w, const AstDecl *d) {
    uint32_t at = (uint32_t)(((uint64_t)(uintptr_t)d >> 4) * UINT64_C(0x9E3779B97F4A7C15) >> 32) & (w->cap - 1);
    while (w->slots[at] && w->slots[at] != d) at = (at + 1) & (w->cap - 1);
    return &w->slots[at];
}

static void add_entered(Strip *s, const AstDecl *type, ModuleDecls *members) {
    const Dcl *d = dcl_of_ast(s->cx, type, 0);
    DclList list;
    if (!d || !dcl_members(s->cx, d, &list)) return;
    Written w = {.cap = 8};
    while (w.cap < (uint64_t)(members->count + list.count) * 2) w.cap *= 2;
    w.slots = ONE_NEW_N(s->arena, const AstDecl *, w.cap);
    for (uint32_t i = 0; i < members->count; i++) *written_slot(&w, members->items[i]) = members->items[i];
    for (uint32_t i = 0; i < list.count; i++) {
        const AstDecl *a = list.items[i]->ast;
        if (!a || list.items[i]->parent != d || *written_slot(&w, a)) continue;
        *written_slot(&w, a) = a;
        *ONE_PUSH(s->arena, members) = a;
    }
}

static void strip_members(Strip *s, const AstDecl *type, AstDecl *out) {
    ModuleDecls members = {0};
    for (uint32_t i = 0; i < type->as.type_decl.member_count; i++) {
        *ONE_PUSH(s->arena, &members) = type->as.type_decl.members[i];
    }
    if (s->cx) add_entered(s, type, &members);
    out->as.type_decl.members = ONE_NEW_N(s->arena, AstDecl *, members.count);
    out->as.type_decl.member_count = members.count;
    for (uint32_t i = 0; i < members.count; i++) out->as.type_decl.members[i] = strip_decl(s, members.items[i]);
}

static AstDecl *strip_decl(Strip *s, const AstDecl *decl) {
    AstDecl *d = ONE_NEW(s->arena, AstDecl);
    *d = *decl;
    if (s->originals) *ONE_PUSH(s->arena, s->originals) = decl;
    switch (decl->kind) {
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION:
            strip_members(s, decl, d);
            break;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT:
            if (body_travels(decl->attrs)) break;
            d->as.func_decl.body = NULL;
            d->as.func_decl.body_count = 0;
            if (d->as.func_decl.accessor_count) {
                d->as.func_decl.accessors = strip_accessors(s, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
            }
            break;
        case DECL_VAR: case DECL_LET:
            if (!body_travels(decl->attrs)) strip_bindings(s, d);
            break;
        default: break;
    }
    return d;
}

SourceFile *module_image_strip(OneCx *cx, Arena *arena, const SourceFile *source, ModuleDecls *originals) {
    Strip s = {cx, arena, originals};
    SourceFile *out = ONE_NEW(arena, SourceFile);
    out->decls = ONE_NEW_N(arena, AstDecl *, source->decl_count);
    for (uint32_t i = 0; i < source->decl_count; i++) {
        /* Top-level code runs in the module itself, and nobody can name it. */
        if (source->decls[i]->kind != DECL_STMT) out->decls[out->decl_count++] = strip_decl(&s, source->decls[i]);
    }
    return out;
}

static void number(Arena *arena, const AstDecl *d, ModuleDecls *out) {
    *ONE_PUSH(arena, out) = d;
    if (d->kind < DECL_STRUCT || d->kind > DECL_EXTENSION) return;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) number(arena, d->as.type_decl.members[i], out);
}

void module_image_decls(Arena *arena, const SourceFile *source, ModuleDecls *out) {
    for (uint32_t i = 0; i < source->decl_count; i++) number(arena, source->decls[i], out);
}

/* ---- Writing ---- */

typedef struct Slot { uint32_t hash, offset; } Slot;

typedef struct Writer {
    SdkBytes strings, files, answers, symbols;
    Slot *slots;
    uint32_t used, cap;
    SdkEncoder enc;
} Writer;

static void slots_grow(Writer *w) {
    const uint32_t cap = w->cap ? w->cap * 2 : 1024;
    Slot *slots = cap ? calloc(cap, sizeof *slots) : NULL;
    if (!slots) {
        fprintf(stderr, "module image: out of memory\n");
        exit(2);
    }
    for (uint32_t i = 0; i < w->cap; i++) {
        if (!w->slots[i].offset) continue;
        uint32_t at = w->slots[i].hash & (cap - 1);
        while (slots[at].offset) at = (at + 1) & (cap - 1);
        slots[at] = w->slots[i];
    }
    free(w->slots);
    w->slots = slots;
    w->cap = cap;
}

static uint32_t intern(void *ctx, StrView v) {
    Writer *w = ctx;
    if (!v.len) return 0;
    if (w->used * 2 >= w->cap) slots_grow(w);
    const uint32_t hash = sv_hash(v);
    uint32_t at = hash & (w->cap - 1);
    for (; w->slots[at].offset; at = (at + 1) & (w->cap - 1)) {
        if (w->slots[at].hash == hash &&
            sv_eq(sdk_read_string((const char *)w->strings.data, w->strings.len, w->slots[at].offset), v)) {
            return w->slots[at].offset;
        }
    }
    const uint32_t offset = (uint32_t)w->strings.len;      /* module_image_save checks the size at the end */
    sdk_bytes_varint(&w->strings, v.len);
    sdk_bytes_put(&w->strings, v.ptr, v.len);
    sdk_bytes_put(&w->strings, "", 1);
    w->slots[at] = (Slot){hash, offset};
    w->used++;
    return offset;
}

static uint32_t intern_cstr(Writer *w, const char *s) { return s ? intern(w, sv_from_cstr(s)) : 0; }

/* The declarations of a file as the one branch of a `#if`, which the tree coder writes with all their members. */
static bool encode_tree(Writer *w, Arena *arena, const SourceFile *source, const char **why) {
    AstIfConfigClause clause = {.decls = source->decls, .decl_count = source->decl_count};
    AstDecl root = {.kind = DECL_IF_CONFIG};
    root.as.if_config.clauses = &clause;
    root.as.if_config.clause_count = 1;
    const char *reason = NULL;
    bool has_body;
    if (sdk_ast_encode(&w->enc, &root, 0, &has_body, &reason)) return true;
    *why = one_printf(arena, "a syntax tree cannot be stored: %s", reason);
    return false;
}

static void put_answer(Writer *w, const ModuleAnswer *a) {
    sdk_bytes_varint(&w->answers, a->kind);
    sdk_bytes_varint(&w->answers, a->decl);
    sdk_bytes_varint(&w->answers, a->sub);
    sdk_bytes_varint(&w->answers, a->index);
    sdk_bytes_varint(&w->answers, intern_cstr(w, a->text));
}

/* `subscript(i i: Int)` has a label and `subscript(i: Int)` has none. The parser tells them apart by the address of the
 * text, which a string table loses. Returns how many were noted. */
static uint32_t put_labels(Writer *w, const ModuleDecls *decls) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < decls->count; i++) {
        const AstDecl *d = decls->items[i];
        for (uint32_t k = 0; d->kind == DECL_SUBSCRIPT && k < d->as.func_decl.param_count; k++) {
            const AstParam *p = &d->as.func_decl.params[k];
            if (!p->label.len || p->label.ptr == p->name.name.ptr || !sv_eq(p->label, p->name.name)) continue;
            put_answer(w, &(ModuleAnswer){ANSWER_LABEL, i, 0, k, NULL});
            count++;
        }
    }
    return count;
}

static bool put_file(Writer *w, Arena *arena, const ModuleImageFile *f, const char **why) {
    ImageFile r = {.discriminator = intern_cstr(w, f->discriminator), .open = intern_cstr(w, f->open),
                   .answer_count = f->answer_count};
    ModuleDecls decls = {0};
    module_image_decls(arena, f->source, &decls);
    r.decl_count = decls.count;
    r.tree.at = w->enc.tree.len;
    r.body.at = w->enc.body.len;
    r.answers.at = w->answers.len;
    if (!encode_tree(w, arena, f->source, why)) return false;
    for (uint32_t i = 0; i < f->answer_count; i++) put_answer(w, &f->answers[i]);
    r.answer_count += put_labels(w, &decls);
    r.tree.size = w->enc.tree.len - r.tree.at;
    r.body.size = w->enc.body.len - r.body.at;
    r.answers.size = w->answers.len - r.answers.at;
    sdk_bytes_put(&w->files, &r, sizeof r);
    return true;
}

static void operator_text(OneText *out, const AstDecl *d) {
    if (d->kind == DECL_PRECEDENCEGROUP) {
        one_text(out, "precedencegroup ");
        one_text_sv(out, d->as.precedence_decl.name.name);
        one_text(out, " ");
        one_text_sv(out, d->as.precedence_decl.body_raw);
        one_text(out, "\n");
    } else if (d->kind == DECL_OPERATOR) {
        one_text(out, "%s operator ", d->mods & MOD_PREFIX ? "prefix" : d->mods & MOD_POSTFIX ? "postfix" : "infix");
        one_text_sv(out, d->as.operator_decl.op);
        if (d->as.operator_decl.precedence_group.name.len) {
            one_text(out, " : ");
            one_text_sv(out, d->as.operator_decl.precedence_group.name);
        }
        one_text(out, "\n");
    }
}

static uint32_t put_operators(Writer *w, Arena *arena, const ModuleImageFile *files, uint32_t count) {
    OneText text = {.arena = arena};
    for (uint32_t f = 0; f < count; f++) {
        for (uint32_t i = 0; i < files[f].source->decl_count; i++) operator_text(&text, files[f].source->decls[i]);
    }
    return intern(w, sv_make(text.items, text.count));
}

static int by_hash(const void *a, const void *b) {
    const uint64_t x = ((const ImageSymbol *)a)->hash, y = ((const ImageSymbol *)b)->hash;
    return (x > y) - (x < y);
}

static void put_symbols(SdkBytes *out, Arena *arena, const ModuleSymbols *symbols) {
    ImageSymbol *all = ONE_NEW_N(arena, ImageSymbol, symbols->count + 1u);
    for (uint32_t i = 0; i < symbols->count; i++)
        all[i] = (ImageSymbol){hash_symbol(symbols->names[i]), symbols->since ? symbols->since[i] : 0, 0};
    qsort(all, symbols->count, sizeof *all, by_hash);
    sdk_bytes_put(out, all, symbols->count * sizeof *all);
}

static void put_section(SdkBytes *out, const SdkBytes *section, Span *span) {
    static const char zero[8];
    sdk_bytes_put(out, zero, (8 - out->len % 8) % 8);
    *span = (Span){out->len, section->len};
    sdk_bytes_put(out, section->data, section->len);
}

static void join_sections(Writer *w, ImageHeader *h, SdkBytes *out) {
    sdk_bytes_put(out, h, sizeof *h);
    put_section(out, &w->strings, &h->strings);
    put_section(out, &w->files, &h->files);
    put_section(out, &w->enc.tree, &h->trees);
    put_section(out, &w->enc.body, &h->bodies);
    put_section(out, &w->answers, &h->answers);
    put_section(out, &w->symbols, &h->symbols);
    h->size = out->len;
    h->sum = image_sum(*h, out->data, out->len);
    memcpy(out->data, h, sizeof *h);
}

static bool same_as_file(const char *path, const SdkBytes *bytes) {
    int fd = open(path, O_RDONLY);
    struct stat st;
    bool same = false;
    if (fd < 0) return false;
    if (fstat(fd, &st) == 0 && (uint64_t)st.st_size == bytes->len) {
        void *p = mmap(NULL, bytes->len, PROT_READ, MAP_PRIVATE, fd, 0);
        if (p != MAP_FAILED) {
            same = memcmp(p, bytes->data, bytes->len) == 0;
            munmap(p, bytes->len);
        }
    }
    close(fd);
    return same;
}

static bool write_all(int fd, const uint8_t *p, size_t left) {
    while (left) {
        ssize_t n = write(fd, p, left < 1u << 30 ? left : 1u << 30);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        p += n;
        left -= (size_t)n;
    }
    return true;
}

/* Under another name first: an importer never sees half a file. */
static bool replace_file(Arena *arena, const char *path, const SdkBytes *bytes, const char **why) {
    if (same_as_file(path, bytes)) return true;
    const char *part = one_printf(arena, "%s.%ld.part", path, (long)getpid());
    int fd = open(part, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    bool ok = fd >= 0 && write_all(fd, bytes->data, bytes->len);
    if (fd >= 0 && close(fd) != 0) ok = false;
    if (ok && rename(part, path) == 0) return true;
    *why = one_printf(arena, "the module image cannot be written: %s", strerror(errno));
    if (fd >= 0) unlink(part);
    return false;
}

bool module_image_encode(Arena *arena, OneModuleOutput *out, const ModuleImageInfo *info, const ModuleImageFile *files,
                         uint32_t file_count, const ModuleSymbols *symbols) {
    Writer w = {0};
    w.enc.intern = intern;
    w.enc.ctx = &w;
    sdk_bytes_put(&w.strings, "\0\0", 3);                  /* the offsets 0 and 1 are the empty string */
    ImageHeader h = {.version = IMAGE_VERSION, .shape = IMAGE_SHAPE, .file_count = file_count,
                     .language_mode = info->language_mode, .name = intern_cstr(&w, info->name),
                     .abi_name = intern_cstr(&w, info->abi_name), .package_name = intern_cstr(&w, info->package_name),
                     .target = intern_cstr(&w, info->target), .features = intern_cstr(&w, info->features)};
    memcpy(h.magic, out->survey ? SURVEY_MAGIC : IMAGE_MAGIC, sizeof h.magic);
    h.flags = (info->evolution ? FLAG_EVOLUTION : 0u) | (info->default_main_actor ? FLAG_MAIN_ACTOR : 0u) |
              (info->testable ? FLAG_TESTABLE : 0u) | (symbols->all ? FLAG_ALL_SYMBOLS : 0u) | (info->mode_6 ? FLAG_MODE_6 : 0u) |
              (info->underlying ? FLAG_UNDERLYING : 0u);
    put_symbols(&w.symbols, arena, symbols);
    h.operators = put_operators(&w, arena, files, file_count);
    bool ok = true;
    for (uint32_t i = 0; ok && i < file_count; i++) ok = put_file(&w, arena, &files[i], &out->why);
    if (ok && w.strings.len > UINT32_MAX) {
        out->why = "the names of the module need more than 4 GB";
        ok = false;
    }
    if (ok) {
        SdkBytes bytes = {0};
        join_sections(&w, &h, &bytes);
        out->data = bytes.data;
        out->size = bytes.len;
    }
    free(w.strings.data);
    free(w.files.data);
    free(w.answers.data);
    free(w.symbols.data);
    free(w.slots);
    sdk_encoder_free(&w.enc);
    return ok;
}

bool module_image_save(Arena *arena, const char *path, const ModuleImageInfo *info, const ModuleImageFile *files,
                       uint32_t file_count, const ModuleSymbols *symbols, const char **why) {
    OneModuleOutput out = {0};
    if (!module_image_encode(arena, &out, info, files, file_count, symbols)) {
        *why = out.why;
        return false;
    }
    SdkBytes bytes = {.data = out.data, .len = out.size};
    bool ok = replace_file(arena, path, &bytes, why);
    free(out.data);
    return ok;
}

/* ---- Reading ---- */

struct ModuleImage {
    const uint8_t *data;
    size_t size;
    ImageHeader h;
    ModuleImageInfo info;
    SdkNodes nodes;
};

static bool inside(Span s, uint64_t size) { return s.at <= size && s.size <= size - s.at; }

static StrView string_at(const ModuleImage *m, uint32_t offset) {
    return sdk_read_string((const char *)m->data + m->h.strings.at, m->h.strings.size, offset);
}

static const char *text_at(const ModuleImage *m, uint32_t offset) {
    return offset ? string_at(m, offset).ptr : NULL;
}

static bool header_fits(const ModuleImage *m, bool survey, const char **why) {
    const ImageHeader *h = &m->h;
    const bool diagnostic = !memcmp(h->magic, SURVEY_MAGIC, sizeof h->magic);
    if (diagnostic && !survey) {
        *why = "it is a survey only and cannot be imported by a build";
    } else if (!diagnostic && memcmp(h->magic, IMAGE_MAGIC, sizeof h->magic) != 0) {
        *why = "it is not a module image";
    } else if (h->version != IMAGE_VERSION || h->shape != IMAGE_SHAPE) {
        *why = "it was made by another version of the compiler";
    } else if (h->size != m->size || !inside(h->strings, m->size) || !inside(h->files, m->size) ||
               !inside(h->trees, m->size) || !inside(h->bodies, m->size) || !inside(h->answers, m->size) ||
               !inside(h->symbols, m->size) || h->symbols.at % 8 || h->symbols.size % sizeof(ImageSymbol) ||
               h->files.at % 8 || h->files.size != (uint64_t)h->file_count * sizeof(ImageFile)) {
        *why = "it is damaged";
    } else {
        return true;
    }
    return false;
}


static bool map_file(ModuleImage *m, const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    struct stat st;
    bool ok = fstat(fd, &st) == 0;
    if (ok && (uint64_t)st.st_size >= sizeof(ImageHeader)) {
        void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        ok = p != MAP_FAILED;
        if (ok) {
            m->data = p;
            m->size = (size_t)st.st_size;
        }
    }
    close(fd);
    return ok;
}

ModuleImage *module_image_open(Arena *arena, const char *path, const char **why) {
    return module_image_open_for(arena, path, NULL, why);
}

ModuleImage *module_image_open_for(Arena *arena, const char *path, const OneOptions *options, const char **why) {
    ModuleImage *m = ONE_NEW(arena, ModuleImage);
    if (!map_file(m, path)) {
        *why = one_printf(arena, "it cannot be read: %s", strerror(errno));
        return NULL;
    }
    *why = "it is damaged";
    if (m->size) memcpy(&m->h, m->data, sizeof m->h);
    if (!m->size || !header_fits(m, module_image_survey(options), why) || image_sum(m->h, m->data, m->size) != m->h.sum) {
        module_image_close(m);
        return NULL;
    }
    m->info = (ModuleImageInfo){
        .name = string_at(m, m->h.name).ptr, .abi_name = string_at(m, m->h.abi_name).ptr,
        .package_name = text_at(m, m->h.package_name), .target = string_at(m, m->h.target).ptr,
        .features = string_at(m, m->h.features).ptr,
        .language_mode = m->h.language_mode, .evolution = m->h.flags & FLAG_EVOLUTION,
        .default_main_actor = m->h.flags & FLAG_MAIN_ACTOR, .testable = m->h.flags & FLAG_TESTABLE,
        .mode_6 = m->h.flags & FLAG_MODE_6, .underlying = m->h.flags & FLAG_UNDERLYING};
    return m;
}

void module_image_close(ModuleImage *m) {
    if (m->size) munmap((void *)(uintptr_t)m->data, m->size);
    sdk_nodes_free(&m->nodes);
    m->data = NULL;
    m->size = 0;
}

const ModuleImageInfo *module_image_info(const ModuleImage *m) { return &m->info; }
uint32_t module_image_file_count(const ModuleImage *m) { return m->h.file_count; }
bool module_image_knows_symbols(const ModuleImage *m) { return m->h.flags & FLAG_ALL_SYMBOLS; }

bool module_image_defines(const ModuleImage *m, const char *symbol, uint32_t *since) {
    const ImageSymbol *all = (const ImageSymbol *)(const void *)(m->data + m->h.symbols.at);
    const uint64_t want = hash_symbol(symbol);
    size_t low = 0, high = m->h.symbols.size / sizeof *all;
    while (low < high) {
        const size_t middle = low + (high - low) / 2;
        if (all[middle].hash < want) low = middle + 1;
        else high = middle;
    }
    if (low == m->h.symbols.size / sizeof *all || all[low].hash != want) return false;
    *since = all[low].since;
    return true;
}

StrView module_image_operators(const ModuleImage *m) { return string_at(m, m->h.operators); }

static bool restore_label(Arena *arena, const ModuleDecls *decls, uint64_t number, uint64_t index) {
    const AstDecl *d = decls->items[number];
    if (d->kind != DECL_SUBSCRIPT || index >= d->as.func_decl.param_count) return false;
    AstParam *p = &d->as.func_decl.params[index];
    /* The label in front of the name, as in a source text. */
    const uint32_t n = p->label.len;
    char *both = one_printf(arena, "%.*s %.*s", (int)n, p->label.ptr, (int)n, p->label.ptr);
    p->label.ptr = both;
    p->name.name = sv_make(both + n + 1, n);
    return true;
}

static bool read_answers(const ModuleImage *m, Arena *arena, const ImageFile *f, ModuleImageFile *out) {
    const uint8_t *p = m->data + m->h.answers.at + f->answers.at, *end = p + f->answers.size;
    if (f->answer_count > f->answers.size) return false;
    ModuleAnswer *answers = ONE_NEW_N(arena, ModuleAnswer, f->answer_count);
    ModuleDecls decls = {0};
    module_image_decls(arena, out->source, &decls);
    if (decls.count != f->decl_count) return false;
    for (uint32_t i = 0; i < f->answer_count; i++) {
        uint64_t v[5];
        for (uint32_t k = 0; k < 5; k++) {
            if (!sdk_read_varint(&p, end, &v[k]) || v[k] > UINT32_MAX) return false;
        }
        if (v[0] > ANSWER_IMPLICIT || v[1] >= f->decl_count) return false;
        if (v[0] == ANSWER_LABEL) {
            if (!restore_label(arena, &decls, v[1], v[3])) return false;
            continue;
        }
        answers[out->answer_count++] = (ModuleAnswer){(ModuleAnswerKind)v[0], (uint32_t)v[1], (uint32_t)v[2], (uint32_t)v[3],
                                    text_at(m, (uint32_t)v[4])};
    }
    out->answers = answers;
    return p == end;
}

static SourceFile *read_tree(ModuleImage *m, Arena *arena, const ImageFile *f) {
    if (!m->nodes.base && !sdk_nodes_init(&m->nodes)) return NULL;
    SdkDecoder d = {.nodes = &m->nodes, .strings = (const char *)m->data + m->h.strings.at,
                    .strings_size = m->h.strings.size};
    const AstDecl *root = sdk_ast_decode(&d, m->data + m->h.trees.at + f->tree.at, f->tree.size,
                                         m->data + m->h.bodies.at + f->body.at, f->body.size, SDK_NONE);
    if (!root || root->kind != DECL_IF_CONFIG || root->as.if_config.clause_count != 1) return NULL;
    SourceFile *source = ONE_NEW(arena, SourceFile);
    source->decls = root->as.if_config.clauses[0].decls;
    source->decl_count = root->as.if_config.clauses[0].decl_count;
    for (uint32_t i = 0; i < source->decl_count; i++) {
        if (!source->decls[i]) return NULL;
    }
    return source;
}

bool module_image_file(ModuleImage *m, Arena *arena, uint32_t index, ModuleImageFile *out) {
    ImageFile f;
    *out = (ModuleImageFile){0};
    if (index >= m->h.file_count) return false;
    memcpy(&f, m->data + m->h.files.at + index * sizeof f, sizeof f);
    if (!inside(f.tree, m->h.trees.size) || !inside(f.body, m->h.bodies.size) ||
        !inside(f.answers, m->h.answers.size)) return false;
    out->discriminator = text_at(m, f.discriminator);
    out->open = text_at(m, f.open);
    out->source = read_tree(m, arena, &f);
    return out->source && read_answers(m, arena, &f, out);
}
