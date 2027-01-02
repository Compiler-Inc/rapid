/* sdk_image.c: reads an SDK image in place. Every offset, count and id that comes from the file
 * is checked where it is used, so opening one looks at the header only. */
#include "sdk_image_ast.h"
#include "sdk_image_format.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#include <sanitizer/asan_interface.h>
#define POISON(p, n) ASAN_POISON_MEMORY_REGION(p, n)
#define UNPOISON(p, n) ASAN_UNPOISON_MEMORY_REGION(p, n)
#endif
#endif
#ifndef POISON
#define POISON(p, n) ((void)(p), (void)(n))
#define UNPOISON(p, n) ((void)(p), (void)(n))
#endif

typedef struct Section { const void *data; uint32_t count; } Section;

/* What follows the file in its last page. */
static size_t tail_size(size_t size) { return (size_t)(-size & ((size_t)getpagesize() - 1)); }

/* Versioned spellings refer to existing declarations. They live only in
 * the reader, leaving the layout, imported type and linkage unchanged. */
typedef struct ImportName {
    struct ImportName *next, *by_id;
    SdkDeclId id, owner;
    SdkModuleId module;
    StrView name;
    bool global;
    const AstDecl *alias;
} ImportName;

typedef struct ImportType {
    const struct ImportType *next;
    SdkDeclId wrapper, raw;
    const AstType *position;
} ImportType;

enum { IMPORT_BUCKETS = 4096 };

struct SdkImage {
    ImportName **names;
    uint8_t *name_bits;
    const ImportType **import_types;
    const uint8_t *map;
    size_t size;
    const SdkImgHeader *header;
    Section sec[SDK_SEC_COUNT];
    SdkNodes nodes;
    SdkDecoder decoder;
    const AstDecl **trees, **bodies;       /* by id, made when first asked for */
    const SdkGenerics **generics;
    const SdkParam **params;
};

/* Stands for a tree whose data is damaged. */
static const AstDecl damaged;
static const SdkGenerics damaged_generics;

static bool refuse(char *err, size_t cap, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static bool refuse(char *err, size_t cap, const char *fmt, ...) {
    if (err && cap) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(err, cap, fmt, ap);
        va_end(ap);
    }
    return false;
}

/* ---- Opening ---- */

static bool check_header(const SdkImage *img, const char *path, char *err, size_t cap) {
    const SdkImgHeader *h = (const SdkImgHeader *)(const void *)img->map;
    if (img->size < 16 || h->magic != SDK_IMG_MAGIC) return refuse(err, cap, "%s is not an SDK image", path);
    if (h->version != SDK_IMG_VERSION)
        return refuse(err, cap, "%s has format version %u, this program reads version %u: build the image again",
                      path, h->version, SDK_IMG_VERSION);
    if (img->size < sizeof(*h) || h->file_size != img->size)
        return refuse(err, cap, "%s is not complete", path);
    if (h->section_count != SDK_SEC_COUNT || h->checksum != sdk_img_checksum(h))
        return refuse(err, cap, "%s is damaged", path);
    return true;
}

static bool is_table(uint32_t k) { return k >= SDK_SEC_H_TOP; }

static bool map_sections(SdkImage *img, const char *path, char *err, size_t cap) {
    img->header = (const SdkImgHeader *)(const void *)img->map;
    for (uint32_t k = 0; k < SDK_SEC_COUNT; k++) {
        const SdkImgSection *s = &img->header->sections[k];
        uint64_t n = s->size / sdk_img_elem_size[k];
        if (s->kind != k || s->elem_size != sdk_img_elem_size[k] || (s->offset & 7) ||
            s->offset < sizeof(SdkImgHeader) || s->offset > img->size || s->size > img->size - s->offset ||
            s->size % s->elem_size || n > UINT32_MAX || (is_table(k) && (n == 0 || (n & (n - 1)))))
            return refuse(err, cap, "%s is damaged (section %u)", path, k);
        img->sec[k] = (Section){ img->map + s->offset, (uint32_t)n };
    }
    const Section *strings = &img->sec[SDK_SEC_STRINGS];
    if (!strings->count || ((const char *)strings->data)[strings->count - 1] != 0 ||
        !img->sec[SDK_SEC_MODULES].count || !img->sec[SDK_SEC_DECLS].count)
        return refuse(err, cap, "%s is damaged (empty tables)", path);
    img->decoder = (SdkDecoder){ &img->nodes, strings->data, strings->count };
    return true;
}

static bool map_file(SdkImage *img, const char *path, char *err, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return refuse(err, cap, "%s: %s", path, strerror(errno));
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        close(fd);
        return refuse(err, cap, "%s is not an SDK image", path);
    }
    img->size = (size_t)st.st_size;
    /* Private: the image stays as it is when the file is cut short or overwritten. A shared mapping is
     * faster by up to a millisecond, but then the first is a crash and the second changes the values. */
    void *p = mmap(NULL, img->size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return refuse(err, cap, "%s cannot be mapped: %s", path, strerror(errno));
    img->map = p;
    POISON(img->map + img->size, tail_size(img->size));
    return true;
}

SdkImage *sdk_image_open(const char *path, char *err, size_t err_cap) {
    SdkImage *img = calloc(1, sizeof(*img));
    if (!img) { refuse(err, err_cap, "out of memory"); return NULL; }
    if (map_file(img, path, err, err_cap) && check_header(img, path, err, err_cap) &&
        map_sections(img, path, err, err_cap)) return img;
    sdk_image_close(img);
    return NULL;
}

void sdk_image_close(SdkImage *img) {
    if (!img) return;
    if (img->map) {
        UNPOISON(img->map + img->size, tail_size(img->size));
        munmap((void *)(uintptr_t)img->map, img->size);
    }
    sdk_nodes_free(&img->nodes);
    free(img->trees);
    free(img->bodies);
    free(img->generics);
    free(img->params);
    free(img);
}

/* ---- Records ---- */

static const char *str(const SdkImage *img, uint32_t offset) {
    return sdk_read_string(img->decoder.strings, img->decoder.strings_size, offset).ptr;
}

static SdkIds ids(const SdkImage *img, SdkImgList l) {
    const Section *s = &img->sec[SDK_SEC_IDS];
    if (l.count == 0 || l.first > s->count || l.count > s->count - l.first) return (SdkIds){ NULL, 0 };
    return (SdkIds){ (const uint32_t *)s->data + l.first, l.count };
}

static const SdkImgModule *module_at(const SdkImage *img, SdkModuleId id) {
    const Section *s = &img->sec[SDK_SEC_MODULES];
    return id == 0 || id >= s->count ? NULL : (const SdkImgModule *)s->data + id;
}

static const SdkImgDecl *decl_at(const SdkImage *img, SdkDeclId id) {
    const Section *s = &img->sec[SDK_SEC_DECLS];
    return id == 0 || id >= s->count ? NULL : (const SdkImgDecl *)s->data + id;
}

static const SdkImgType *type_of(const SdkImage *img, SdkDeclId id) {
    const SdkImgDecl *d = decl_at(img, id);
    const Section *s = &img->sec[SDK_SEC_TYPES];
    return !d || d->type == 0 || d->type > s->count ? NULL : (const SdkImgType *)s->data + (d->type - 1);
}

static SdkDeclId valid_decl(const SdkImage *img, SdkDeclId id) { return decl_at(img, id) ? id : SDK_NONE; }

static bool is_nominal(const SdkImage *img, SdkDeclId id) {
    const SdkImgDecl *d = decl_at(img, id);
    return d && d->kind >= DECL_STRUCT && d->kind <= DECL_PROTOCOL;
}

/* ---- Hash tables ---- */

static inline bool str_eq_at(const char *strings, size_t size, uint32_t offset, StrView key) {
    if (offset == 0 || offset >= size) return false;
    if (key.len < 128u && key.len + 2u <= size - offset) {
        const uint8_t *p = (const uint8_t *)strings + offset;
        return *p == key.len && p[1u + key.len] == 0 && memcmp(p + 1u, key.ptr, key.len) == 0;
    }
    return sv_eq(sdk_read_string(strings, size, offset), key);
}

static const SdkImgSlot *slot_with_string(const SdkImage *img, SdkImgSectionKind k, uint32_t owner, StrView key) {
    const Section *s = &img->sec[k];
    const SdkImgSlot *t = s->data;
    if (key.len == 0) return NULL;
    uint32_t mask = s->count - 1u;
    uint32_t h = sdk_img_hash(owner, key), i = h & mask;
    const char *strings = img->decoder.strings;
    size_t strings_size = img->decoder.strings_size;
    for (uint32_t n = 0; n < s->count && t[i].key; n++, i = (i + 1u) & mask)
        if (t[i].hash == h && t[i].owner == owner && str_eq_at(strings, strings_size, t[i].key, key)) return &t[i];
    return NULL;
}

static SdkIds find_list(const SdkImage *img, SdkImgSectionKind k, uint32_t owner, StrView key) {
    const SdkImgSlot *s = slot_with_string(img, k, owner, key);
    return s ? ids(img, (SdkImgList){ s->first, s->count }) : (SdkIds){ NULL, 0 };
}

static uint32_t find_single(const SdkImage *img, SdkImgSectionKind k, StrView key) {
    const SdkImgSlot *s = slot_with_string(img, k, 0, key);
    return s ? s->first : 0;
}

/* ---- The image and its SDK ---- */

const char *sdk_image_target(const SdkImage *img) { return str(img, img->header->target); }
const char *sdk_image_sdk_build(const SdkImage *img) { return str(img, img->header->sdk_build); }

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t len = 0, cap = 4096;
    char *text = malloc(cap);
    while (text) {
        len += fread(text + len, 1, cap - 1 - len, f);
        if (len < cap - 1) break;
        char *more = realloc(text, cap *= 2);
        if (!more) free(text);
        text = more;
    }
    if (text && ferror(f)) { free(text); text = NULL; }
    if (text) text[len] = 0;
    fclose(f);
    return text;
}

/* The string that follows a key of an XML property list. */
static StrView plist_string(const char *text, const char *key) {
    const char *p = strstr(text, key);
    if (!p) return sv_empty();
    p += strlen(key);
    p += strspn(p, " \t\r\n");
    if (strncmp(p, "<string>", 8) != 0) return sv_empty();
    p += 8;
    return sv_make(p, (uint32_t)strcspn(p, "<"));
}

static bool compare_builds(const SdkImage *img, const char *path, const char *text, char *err, size_t cap) {
    const char *own = sdk_image_sdk_build(img);
    if (strncmp(text, "bplist", 6) == 0)
        return refuse(err, cap, "%s is a binary property list, which cannot be read here; the SDK image is for build %s",
                      path, own);
    StrView build = plist_string(text, "<key>ProductBuildVersion</key>");
    if (build.len == 0)
        return refuse(err, cap, "%s names no ProductBuildVersion; the SDK image is for build %s", path, own);
    if (*own && sv_eq_cstr(build, own)) return true;
    return refuse(err, cap, "the SDK image is for build %s, but the SDK is build %.*s (%s): build the image again",
                  *own ? own : "(unknown)", (int)build.len, build.ptr, path);
}

bool sdk_image_matches(const SdkImage *img, const char *sdk_path, char *err, size_t err_cap) {
    static const char file[] = "/System/Library/CoreServices/SystemVersion.plist";
    size_t n = strlen(sdk_path) + sizeof(file);
    char *path = malloc(n);
    if (!path) return refuse(err, err_cap, "out of memory");
    snprintf(path, n, "%s%s", sdk_path, file);
    char *text = read_file(path);
    bool ok = text ? compare_builds(img, path, text, err, err_cap)
                   : refuse(err, err_cap, "%s cannot be read (%s); the SDK image is for build %s", path,
                            strerror(errno), sdk_image_sdk_build(img));
    free(text);
    free(path);
    return ok;
}

/* ---- Modules ---- */

uint32_t sdk_module_count(const SdkImage *img) { return img->sec[SDK_SEC_MODULES].count - 1; }

SdkModuleId sdk_find_module(const SdkImage *img, StrView name) {
    uint32_t id = find_single(img, SDK_SEC_H_MODULE, name);
    return module_at(img, id) ? id : SDK_NONE;
}

bool sdk_module(const SdkImage *img, SdkModuleId id, SdkModule *out) {
    const SdkImgModule *m = module_at(img, id);
    if (!m) return false;
    *out = (SdkModule){
        .name = str(img, m->name), .abi_name = str(img, m->abi_name), .link_name = str(img, m->link_name),
        .install_name = str(img, m->install_name), .is_framework = m->is_framework != 0, .flags = m->flags,
        .link_count = ids(img, m->links).count / 3,
        .exports = ids(img, m->exports), .decls = ids(img, m->decls),
        .imports = ids(img, m->imports),
    };
    return true;
}

bool sdk_module_link(const SdkImage *img, SdkModuleId id, uint32_t index, SdkLink *out) {
    const SdkImgModule *m = module_at(img, id);
    const SdkIds l = m ? ids(img, m->links) : (SdkIds){ NULL, 0 };
    if (index >= l.count / 3) return false;
    const uint32_t *r = l.ids + 3 * (size_t)index;
    *out = (SdkLink){ str(img, r[0]), r[1], module_at(img, r[2]) ? r[2] : SDK_NONE };
    return true;
}

struct SdkScope {
    uint32_t count;
    bool has[];
};

static bool scope_add(const SdkImage *img, SdkScope *s, SdkModuleId module) {
    const SdkImgModule *m = module_at(img, module);
    if (!m) return false;
    SdkIds reach = ids(img, m->reach);
    s->has[module] = true;
    for (uint32_t i = 0; i < reach.count; i++)
        if (reach.ids[i] < s->count) s->has[reach.ids[i]] = true;
    return true;
}

/* An overlay belongs to a pair of modules and is added when both are visible, however that came
 * about. It can make another pair complete. */
static void scope_add_overlays(const SdkImage *img, SdkScope *s) {
    const Section *sec = &img->sec[SDK_SEC_OVERLAYS];
    const SdkImgOverlay *o = sec->data;
    for (bool again = true; again;) {
        again = false;
        for (uint32_t i = 0; i < sec->count; i++) {
            if (o[i].module >= s->count || o[i].a >= s->count || o[i].b >= s->count) continue;
            if (s->has[o[i].module] || !s->has[o[i].a] || !s->has[o[i].b]) continue;
            again |= scope_add(img, s, o[i].module);
        }
    }
}

uint32_t sdk_overlay_count(const SdkImage *img) { return img->sec[SDK_SEC_OVERLAYS].count; }

bool sdk_overlay(const SdkImage *img, uint32_t index, SdkOverlay *out) {
    const Section *sec = &img->sec[SDK_SEC_OVERLAYS];
    if (index >= sec->count) return false;
    const SdkImgOverlay o = ((const SdkImgOverlay *)sec->data)[index];
    if (!module_at(img, o.module) || !module_at(img, o.a) || !module_at(img, o.b)) return false;
    *out = (SdkOverlay){ .module = o.module, .declares = o.a, .with = o.b };
    return true;
}

SdkScope *sdk_scope_create(SdkImage *img, const SdkModuleId *imports, uint32_t count) {
    static const char *const implicit[] = {
        "Swift", "_Concurrency", "_StringProcessing", "SwiftOnoneSupport", "_SwiftConcurrencyShims",
    };
    uint32_t n = img->sec[SDK_SEC_MODULES].count;
    SdkScope *s = calloc(1, sizeof(*s) + n);
    if (!s) return NULL;
    s->count = n;
    for (size_t i = 0; i < sizeof(implicit) / sizeof(implicit[0]); i++)
        scope_add(img, s, sdk_find_module(img, sv_from_cstr(implicit[i])));
    for (uint32_t i = 0; i < count; i++) scope_add(img, s, imports[i]);
    scope_add_overlays(img, s);
    return s;
}

void sdk_scope_free(SdkScope *scope) { free(scope); }

bool sdk_scope_has(const SdkScope *scope, SdkModuleId module) {
    return module != SDK_NONE && module < scope->count && scope->has[module];
}

/* ---- Declarations ---- */

uint32_t sdk_decl_count(const SdkImage *img) { return img->sec[SDK_SEC_DECLS].count - 1; }

static const ImportName *spelling(const SdkImage *img, SdkDeclId id) {
    if (!img->names || !(img->name_bits[id >> 3] & (uint8_t)(1u << (id & 7u)))) return NULL;
    for (const ImportName *p = img->names[IMPORT_BUCKETS + id % IMPORT_BUCKETS]; p; p = p->by_id)
        if (p->id == id) return p;
    return NULL;
}

bool sdk_decl_brief(const SdkImage *img, SdkDeclId id, AstDeclKind *kind, uint32_t *flags, SdkModuleId *module) {
    const SdkImgDecl *d = decl_at(img, id);
    if (!d || d->kind > DECL_STMT) return false;
    const ImportName *p = spelling(img, id);
    if (kind) *kind = p && p->alias ? DECL_TYPEALIAS : (AstDeclKind)d->kind;
    if (flags) {
        *flags = p && p->global && !p->owner ? d->flags & ~(uint32_t)(SDK_DECL_STATIC | SDK_DECL_EXTENSION_MEMBER) : d->flags;
    }
    if (module) *module = module_at(img, d->module) ? d->module : SDK_NONE;
    return true;
}

bool sdk_decl(const SdkImage *img, SdkDeclId id, SdkDecl *out) {
    const SdkImgDecl *d = decl_at(img, id);
    if (!d || d->kind > DECL_STMT) return false;
    const SdkImgType *t = type_of(img, id);
    *out = (SdkDecl){
        .kind = (AstDeclKind)d->kind, .name = str(img, d->name), .full_name = str(img, d->full_name),
        .module = module_at(img, d->module) ? d->module : SDK_NONE, .parent = valid_decl(img, d->parent),
        .nominal = valid_decl(img, d->nominal), .flags = d->flags, .mods = d->mods,
        .introduced = d->introduced, .deprecated = d->deprecated,
        .back_deployed_before = d->back_deployed_before,
        .members = t ? ids(img, t->members) : (SdkIds){ NULL, 0 },
    };
    const ImportName *p = spelling(img, id);
    if (p && p->alias) {
        out->kind = DECL_TYPEALIAS;
        out->members = (SdkIds){0};
    }
    if (p && p->global) {
        out->nominal = out->parent = p->owner;
        if (!p->owner) {
            out->mods &= ~(uint64_t)MOD_STATIC;
            out->flags &= ~(uint32_t)(SDK_DECL_STATIC | SDK_DECL_EXTENSION_MEMBER);
        }
    }
    return true;
}

typedef struct Span { const uint8_t *data; size_t size; } Span;

/* The bytes of one declaration in TREES or BODIES. `offset` is one more than where they are. */
static Span span_at(const SdkImage *img, SdkImgSectionKind k, uint32_t offset) {
    const Section *s = &img->sec[k];
    if (offset == 0 || offset > s->count) return (Span){ NULL, 0 };
    const uint8_t *p = (const uint8_t *)s->data + (offset - 1), *end = (const uint8_t *)s->data + s->count;
    uint64_t len;
    if (!sdk_read_varint(&p, end, &len) || len > (uint64_t)(end - p)) return (Span){ NULL, 0 };
    return (Span){ p, (size_t)len };
}

static bool ready_nodes(SdkImage *img) { return img->nodes.base || sdk_nodes_init(&img->nodes); }

/* Skip Objective-C type qualifiers and frame/argument byte offsets inside an encoding string. */
static const char *skip_qualifiers(const char *p) {
    while (*p && strchr("rnNoORVA", *p)) p++;
    return p;
}

static const char *skip_digits(const char *p) {
    while (*p >= '0' && *p <= '9') p++;
    return p;
}

static const char *skip_encoding(const char *p) {
    while (*p && strchr("rnNoORVA^", *p)) p++;
    if (*p == '{' || *p == '(' || *p == '[') {
        uint32_t depth = 0;
        for (; *p; p++) {
            if (*p == '{' || *p == '(' || *p == '[') depth++;
            if ((*p == '}' || *p == ')' || *p == ']') && --depth == 0) return p + 1;
        }
        return NULL;
    }
    if (*p == '@') {
        if (p[1] == '?') return p + 2;
        if (p[1] != '"') return p + 1;
        p = strchr(p + 2, '"');
        return p ? p + 1 : NULL;
    }
    if (*p == 'b') return skip_digits(p + 1);
    return *p && strchr("cislqCISLQfdDBv*#:?tT", *p) ? p + 1 : NULL;
}

static bool is_c_func_ptr_encoding(const char *p) {
    p = skip_qualifiers(p);
    return p[0] == '^' && p[1] == '?';
}

static bool wrap_c_func(SdkImage *img, AstType **slot) {
    while (*slot) {
        AstType *t = *slot;
        if (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO) {
            slot = &t->as.unary.inner;
            continue;
        }
        if (t->kind == TYPE_ATTRIBUTED) {
            for (uint32_t i = 0; i < t->as.attributed.attrs.count; i++) {
                if (sv_eq_cstr(t->as.attributed.attrs.items[i].name, "@convention")) return true;
            }
            slot = &t->as.attributed.inner;
            continue;
        }
        if (t->kind != TYPE_FUNC) return true;
        AstType *whole = sdk_nodes_alloc(&img->nodes, sizeof(*whole));
        AstAttr *attr = sdk_nodes_alloc(&img->nodes, sizeof(*attr));
        if (!whole || !attr) return false;
        *attr = (AstAttr){.name = sv_from_cstr("@convention"), .raw_args = sv_from_cstr("(c)"), .has_args = true};
        whole->kind = TYPE_ATTRIBUTED;
        whole->loc = t->loc;
        whole->as.attributed.attrs = (AstAttrList){.items = attr, .count = 1};
        whole->as.attributed.inner = t;
        *slot = whole;
        return true;
    }
    return true;
}

/* Textual headers may drop `@convention(c)` from C function pointer typedefs, parameters and results while keeping `^?` in
 * the type encoding. The name of a block means a function of Swift, as the text has it (measured). */
static bool say_func_convention(SdkImage *img, const SdkForeign *f, AstDecl *d) {
    if (!f->encoding || !*f->encoding) return true;
    const char *ret_enc = f->encoding;
    const char *p = skip_encoding(ret_enc);
    if (!p) return true;
    p = skip_digits(p);
    const uint32_t param_count = d->as.func_decl.param_count;
    const uint32_t self_at = (f->flags & SDK_FOREIGN_SELF_PARAM) ? f->offset : UINT32_MAX;
    const uint32_t expected = param_count + (self_at != UINT32_MAX ? 1u : 0u);
    if (self_at != UINT32_MAX && self_at >= expected) return true;
    const char *scan = p;
    uint32_t encoded = 0;
    while (*scan) {
        scan = skip_encoding(scan);
        if (!scan) return true;
        scan = skip_digits(scan);
        encoded++;
    }
    if (encoded != expected) return true;
    if (d->kind == DECL_FUNC && d->as.func_decl.ret_type && is_c_func_ptr_encoding(ret_enc)) {
        if (!wrap_c_func(img, &d->as.func_decl.ret_type)) return false;
    }
    for (uint32_t c_idx = 0, i = 0; c_idx < encoded; c_idx++) {
        const char *arg_enc = p;
        p = skip_digits(skip_encoding(p));
        if (c_idx == self_at) continue;
        if (i < param_count && d->as.func_decl.params[i].type && is_c_func_ptr_encoding(arg_enc)) {
            if (!wrap_c_func(img, &d->as.func_decl.params[i].type)) return false;
        }
        i++;
    }
    return true;
}

static bool say_convention(SdkImage *img, SdkDeclId id, AstDecl *d) {
    SdkForeign f;
    if (d->kind == DECL_TYPEALIAS) {
        AstType *t = d->as.alias_decl.aliased_type;
        if (!t || !sdk_foreign(img, id, &f) || f.kind != SDK_FOREIGN_TYPEDEF || !f.encoding ||
            !is_c_func_ptr_encoding(f.encoding)) return true;
        return wrap_c_func(img, &d->as.alias_decl.aliased_type);
    }
    if (d->kind == DECL_FUNC || d->kind == DECL_INIT) {
        if (!sdk_foreign(img, id, &f) || f.kind != SDK_FOREIGN_FUNCTION) return true;
        return say_func_convention(img, &f, d);
    }
    return true;
}

static AstDecl *decode(SdkImage *img, SdkDeclId id, bool with_body) {
    const SdkImgDecl *d = decl_at(img, id);
    Span tree = span_at(img, SDK_SEC_TREES, d->tree), body = { NULL, 0 };
    if (with_body) body = span_at(img, SDK_SEC_BODIES, d->body);
    if (!tree.data || (with_body && !body.data)) return NULL;
    if (!ready_nodes(img)) return NULL;
    AstDecl *decl = sdk_ast_decode(&img->decoder, tree.data, tree.size, body.data, body.size, id);
    return decl && say_convention(img, id, decl) ? decl : NULL;
}

static const AstDecl *cached(SdkImage *img, const AstDecl ***cache, SdkDeclId id, bool with_body) {
    if (!*cache) *cache = calloc(img->sec[SDK_SEC_DECLS].count, sizeof(**cache));
    if (!*cache) return NULL;
    const AstDecl **slot = &(*cache)[id];
    if (!*slot) {
        *slot = decode(img, id, with_body);
        if (!*slot) *slot = &damaged;
    }
    return *slot == &damaged ? NULL : *slot;
}

const AstDecl *sdk_ast(SdkImage *img, SdkDeclId id) {
    const ImportName *p = spelling(img, id);
    if (p && p->alias) return p->alias;
    return decl_at(img, id) ? cached(img, &img->trees, id, false) : NULL;
}

const AstDecl *sdk_ast_with_body(SdkImage *img, SdkDeclId id) {
    const SdkImgDecl *d = decl_at(img, id);
    return d && d->body ? cached(img, &img->bodies, id, true) : NULL;
}

SdkDeclId sdk_decl_of_ast(const SdkImage *img, const AstDecl *decl) {
    return valid_decl(img, sdk_nodes_id(&img->nodes, decl));
}

SdkDeclId sdk_type_decl(const SdkImage *img, const AstType *type) {
    SdkDeclId id = valid_decl(img, sdk_nodes_id(&img->nodes, type));
    if (id && img->import_types) {
        for (const ImportType *p = img->import_types[id % IMPORT_BUCKETS]; p; p = p->next)
            if (p->wrapper == id && (!p->position || p->position == type)) return p->raw;
    }
    return id;
}

bool sdk_type_in_image(const SdkImage *img, const AstType *type) {
    return sdk_nodes_own(&img->nodes, type);
}

/* ---- Lookup ---- */

bool sdk_add_import_type(SdkImage *img, SdkDeclId wrapper, const AstType *position, SdkDeclId raw) {
    if (!valid_decl(img, wrapper) || !valid_decl(img, raw) || !ready_nodes(img)) return false;
    if (position && sdk_nodes_id(&img->nodes, position) != wrapper) return false;
    if (!img->import_types) {
        img->import_types = sdk_nodes_alloc(&img->nodes, IMPORT_BUCKETS * sizeof(*img->import_types));
        if (!img->import_types) return false;
    }
    ImportType *p = sdk_nodes_alloc(&img->nodes, sizeof(*p));
    if (!p) return false;
    const uint32_t slot = wrapper % IMPORT_BUCKETS;
    *p = (ImportType){img->import_types[slot], wrapper, raw, position};
    img->import_types[slot] = p;
    return true;
}

bool sdk_add_import_name(SdkImage *img, SdkDeclId id, SdkDeclId owner, StrView name) {
    SdkDecl d;
    if (!name.len || !sdk_decl(img, id, &d) || !ready_nodes(img)) return false;
    if (!img->names) {
        const size_t nbytes = (img->sec[SDK_SEC_DECLS].count + 7u) / 8u;
        img->names = sdk_nodes_alloc(&img->nodes, 2u * IMPORT_BUCKETS * sizeof(*img->names));
        img->name_bits = sdk_nodes_alloc(&img->nodes, nbytes ? nbytes : 1u);
        if (!img->names || !img->name_bits) { img->names = NULL; img->name_bits = NULL; return false; }
    }
    uint32_t slot = sdk_img_hash(owner, name) % IMPORT_BUCKETS;
    ImportName *p = sdk_nodes_alloc(&img->nodes, sizeof(*p) + (size_t)name.len + 1u);
    if (!p) return false;
    char *copy = (char *)(p + 1);
    memcpy(copy, name.ptr, name.len);
    const uint32_t decl = IMPORT_BUCKETS + id % IMPORT_BUCKETS;
    *p = (ImportName){img->names[slot], img->names[decl], id, owner, d.module, sv_make(copy, name.len),
                      d.kind == DECL_VAR || d.kind == DECL_LET, NULL};
    img->names[decl] = p;
    img->names[slot] = p;
    img->name_bits[id >> 3] |= (uint8_t)(1u << (id & 7u));
    return true;
}

static bool expose_constants(SdkImage *img, SdkDeclId owner, SdkIds members) {
    for (uint32_t i = 0; i < members.count; i++) {
        const SdkDeclId id = members.ids[i];
        SdkForeign f;
        if (!sdk_foreign(img, id, &f) || f.kind != SDK_FOREIGN_GLOBAL || !*f.c_name) continue;
        const AstDecl *a = sdk_ast(img, id);
        if (!a || (a->kind != DECL_VAR && a->kind != DECL_LET) || a->as.var_decl.binding_count != 1) continue;
        if (sdk_type_decl(img, a->as.var_decl.bindings[0].type) != owner) continue;
        if (!sdk_add_import_name(img, id, SDK_NONE, sv_from_cstr(f.c_name))) return false;
    }
    return true;
}

/* The stored property of the imported wrapper gives the Swift type, including any
 * bridging. Keep the original declaration id so names in the image still resolve. */
bool sdk_import_unwrapped(SdkImage *img, SdkDeclId id) {
    SdkDecl d;
    SdkForeign f;
    if (!sdk_decl(img, id, &d) || d.kind != DECL_STRUCT ||
        !sdk_foreign(img, id, &f) || f.kind != SDK_FOREIGN_NEWTYPE) return true;
    AstType *raw = NULL;
    for (uint32_t i = 0; i < d.members.count; i++) {
        SdkDecl member;
        if (!sdk_decl(img, d.members.ids[i], &member) || (member.flags & SDK_DECL_STATIC) ||
            (member.kind != DECL_VAR && member.kind != DECL_LET)) continue;
        const AstDecl *a = sdk_ast(img, d.members.ids[i]);
        if (!a || a->as.var_decl.binding_count != 1 || raw) return true;
        raw = a->as.var_decl.bindings[0].type;
    }
    if (!raw || sdk_type_decl(img, raw) == id) return true;
    AstDecl *alias = decode(img, id, false);
    if (!alias || alias->kind != DECL_STRUCT || !sdk_add_import_name(img, id, d.nominal, sv_from_cstr(d.name))) return false;
    const AstIdent name = alias->as.type_decl.name;
    *alias = (AstDecl){.kind = DECL_TYPEALIAS, .mods = alias->mods, .attrs = alias->attrs, .loc = alias->loc};
    alias->as.alias_decl.name = name;
    alias->as.alias_decl.aliased_type = raw;
    img->names[IMPORT_BUCKETS + id % IMPORT_BUCKETS]->alias = alias;
    if (!expose_constants(img, id, d.members)) return false;
    SdkIds ext = sdk_extensions(img, id);
    for (uint32_t i = 0; i < ext.count; i++) {
        SdkDecl e;
        if (sdk_decl(img, ext.ids[i], &e) && !expose_constants(img, id, e.members)) return false;
    }
    return true;
}

/* Never take a spelling from another module or resolve a collision by order. */
static SdkIds import_name(const SdkImage *img, SdkModuleId module, SdkDeclId owner, StrView name) {
    if (!img->names) return (SdkIds){0};
    uint32_t slot = sdk_img_hash(owner, name) % IMPORT_BUCKETS;
    const SdkDeclId *found = NULL;
    for (const ImportName *p = img->names[slot]; p; p = p->next) {
        if (p->owner != owner || (module && module != p->module) || !sv_eq(p->name, name)) continue;
        if (found && *found != p->id) return (SdkIds){0};
        found = &p->id;
    }
    return (SdkIds){found, found ? 1u : 0u};
}

SdkIds sdk_lookup(const SdkImage *img, StrView name) {
    SdkIds ids = find_list(img, SDK_SEC_H_TOP, 0, name);
    return ids.count ? ids : import_name(img, SDK_NONE, SDK_NONE, name);
}

SdkIds sdk_lookup_in(const SdkImage *img, SdkModuleId module, StrView name) {
    SdkIds ids = find_list(img, SDK_SEC_H_MODULE_TOP, module, name);
    return ids.count ? ids : import_name(img, module, SDK_NONE, name);
}

SdkIds sdk_module_reach(const SdkImage *img, SdkModuleId module) {
    const SdkImgModule *m = module_at(img, module);
    return m ? ids(img, m->reach) : (SdkIds){ NULL, 0 };
}

SdkIds sdk_members(const SdkImage *img, SdkDeclId nominal, StrView name) {
    SdkIds ids = find_list(img, SDK_SEC_H_MEMBER, nominal, name);
    /* A moved constant is no longer a member under its newer spelling.
     * The original paths of types are still used by the image's own trees. */
    if (ids.count == 1 && img->names) {
        const ImportName *p = spelling(img, ids.ids[0]);
        if (p && p->global && (p->owner != nominal || !sv_eq(name, p->name))) return (SdkIds){0};
    }
    return ids.count ? ids : import_name(img, SDK_NONE, nominal, name);
}

SdkIds sdk_members_anywhere(const SdkImage *img, StrView name) {
    return find_list(img, SDK_SEC_H_ANY_MEMBER, 0, name);
}

SdkIds sdk_extensions(const SdkImage *img, SdkDeclId nominal) {
    const SdkImgType *t = type_of(img, nominal);
    return t ? ids(img, t->extensions) : (SdkIds){ NULL, 0 };
}

static StrView take_component(StrView *path) {
    const char *dot = memchr(path->ptr, '.', path->len);
    StrView first = dot ? sv_make(path->ptr, (uint32_t)(dot - path->ptr)) : *path;
    uint32_t used = first.len + (dot ? 1 : 0);
    *path = sv_make(path->ptr + used, path->len - used);
    return first;
}

static const SdkImgModeName *mode_name(const SdkImage *img, SdkDeclId id) {
    const SdkImgModeName *all = img->sec[SDK_SEC_MODE_NAMES].data;
    uint32_t count = img->sec[SDK_SEC_MODE_NAMES].count, low = 0, high = count;
    while (low < high) {
        uint32_t at = low + (high - low) / 2;
        if (all[at].decl < id) low = at + 1;
        else high = at;
    }
    return low < count && all[low].decl == id ? &all[low] : NULL;
}

static const char *name_in_mode(const SdkImage *img, SdkDeclId id, uint32_t mode, bool full) {
    const SdkImgDecl *d = decl_at(img, id);
    if (!d) return NULL;
    if (mode < 6 || !(d->flags & SDK_DECL_MODE_NAME)) return str(img, full ? d->full_name : d->name);
    const SdkImgModeName *m = mode_name(img, id);
    return m ? str(img, full ? m->full_name : m->name) : NULL;
}

const char *sdk_name_in_mode(const SdkImage *img, SdkDeclId id, uint32_t mode) { return name_in_mode(img, id, mode, false); }

const char *sdk_full_name_in_mode(const SdkImage *img, SdkDeclId id, uint32_t mode) { return name_in_mode(img, id, mode, true); }

/* Mode 0: any. */
static bool is_named(const SdkImage *img, SdkDeclId id, StrView name, uint32_t mode) {
    const char *s = mode ? sdk_name_in_mode(img, id, mode) : NULL;
    return !mode || (s && sv_eq_cstr(name, s));
}

/* The type that `path` leads to from one of `from`, which were found as `name`. */
static SdkDeclId follow_path(const SdkImage *img, SdkIds from, StrView name, StrView path, uint32_t mode) {
    for (;;) {
        SdkDeclId at = SDK_NONE;
        for (uint32_t i = 0; i < from.count && !at; i++)
            if (is_nominal(img, from.ids[i]) && is_named(img, from.ids[i], name, mode)) at = from.ids[i];
        if (!at || path.len == 0) return at;
        name = take_component(&path);
        from = sdk_members(img, at, name);
    }
}

SdkDeclId sdk_find_nominal(const SdkImage *img, StrView module, StrView path) {
    return sdk_find_nominal_in_mode(img, module, path, 0);
}

SdkDeclId sdk_find_nominal_in_mode(const SdkImage *img, StrView module, StrView path, uint32_t mode) {
    const SdkImgModule *m = module_at(img, sdk_find_module(img, module));
    if (!m || path.len == 0) return SDK_NONE;
    SdkIds reach = ids(img, m->reach);
    StrView first = take_component(&path);
    for (uint32_t i = 0; i < reach.count; i++) {
        SdkDeclId id = follow_path(img, sdk_lookup_in(img, reach.ids[i], first), first, path, mode);
        if (id) return id;
    }
    return SDK_NONE;
}

SdkDeclId sdk_superclass(const SdkImage *img, SdkDeclId cls) {
    const SdkImgType *t = type_of(img, cls);
    return t ? valid_decl(img, t->superclass) : SDK_NONE;
}

SdkIds sdk_superclasses(const SdkImage *img, SdkDeclId cls) {
    const SdkImgType *t = type_of(img, cls);
    return t ? ids(img, t->superclasses) : (SdkIds){ NULL, 0 };
}

SdkIds sdk_all_protocols(const SdkImage *img, SdkDeclId id) {
    const SdkImgType *t = type_of(img, id);
    return t ? ids(img, t->all_protocols) : (SdkIds){ NULL, 0 };
}

SdkIds sdk_attribute_types(const SdkImage *img, SdkDeclId id) {
    const SdkImgType *t = type_of(img, id);
    return t ? ids(img, t->attribute_types) : (SdkIds){ NULL, 0 };
}

SdkDeclId sdk_alias_target(const SdkImage *img, SdkDeclId alias) {
    const SdkImgType *t = type_of(img, alias);
    return t ? valid_decl(img, t->alias_target) : SDK_NONE;
}

SdkIds sdk_operator_functions(const SdkImage *img, StrView name) {
    return find_list(img, SDK_SEC_H_OPERATOR, 0, name);
}

SdkIds sdk_operators(const SdkImage *img) {
    return ids(img, (SdkImgList){ img->header->operators_first, img->header->operators_count });
}

/* ---- Signatures ---- */

static const char *str_or_null(const SdkImage *img, uint32_t at) {
    const char *s = str(img, at);
    return *s ? s : NULL;
}

static SdkParam param(const SdkImage *img, const SdkImgParam *p) {
    return (SdkParam){ .label = str(img, p->label), .nominal = valid_decl(img, p->nominal),
                       .builder = valid_decl(img, p->builder), .flags = p->flags, .optionals = p->optionals,
                       .function_params = p->function_params, .default_symbol = str_or_null(img, p->default_symbol) };
}

static const SdkParam *make_params(SdkImage *img, const SdkImgParam *from, uint32_t count) {
    SdkParam *p = ready_nodes(img) ? sdk_nodes_alloc(&img->nodes, count * sizeof(*p)) : NULL;
    for (uint32_t i = 0; p && i < count; i++) p[i] = param(img, &from[i]);
    return p;
}

bool sdk_signature(SdkImage *img, SdkDeclId id, SdkSignature *out) {
    const SdkImgDecl *d = decl_at(img, id);
    const Section *s = &img->sec[SDK_SEC_PARAMS];
    if (!d || d->signature == 0 || d->signature > s->count || d->param_count > s->count - d->signature) return false;
    const SdkImgParam *from = (const SdkImgParam *)s->data + (d->signature - 1);
    *out = (SdkSignature){ NULL, d->param_count, param(img, from) };
    if (d->param_count == 0) return true;
    if (!img->params) img->params = calloc(img->sec[SDK_SEC_DECLS].count, sizeof(*img->params));
    if (!img->params) return false;
    if (!img->params[id]) img->params[id] = make_params(img, from + 1, d->param_count);
    out->params = img->params[id];
    return out->params != NULL;
}

static const SdkGenerics *decode_generics(SdkImage *img, uint32_t offset) {
    const Section *s = &img->sec[SDK_SEC_GENERICS];
    StrView v = sdk_read_string(s->data, s->count, offset);
    if (v.len == 0 || !ready_nodes(img)) return &damaged_generics;
    SdkGenerics *g = sdk_generics_decode(&img->decoder, (const uint8_t *)v.ptr, v.len);
    if (!g) return &damaged_generics;
    SdkRequirement *r;
    memcpy(&r, &g->requirements, sizeof(r));
    for (uint32_t i = 0; i < g->requirement_count; i++) r[i].decl = valid_decl(img, r[i].decl);
    return g;
}

bool sdk_generics(SdkImage *img, SdkDeclId id, SdkGenerics *out) {
    const SdkImgDecl *d = decl_at(img, id);
    if (!d || d->generics == 0 || (d->flags & SDK_DECL_GENERICS_UNKNOWN)) return false;
    if (!img->generics) img->generics = calloc(img->sec[SDK_SEC_DECLS].count, sizeof(*img->generics));
    if (!img->generics) return false;
    if (!img->generics[id]) img->generics[id] = decode_generics(img, d->generics);
    if (img->generics[id] == &damaged_generics) return false;
    *out = *img->generics[id];
    return true;
}

/* ---- Conformances ---- */

static bool conformance(const SdkImage *img, uint32_t index, SdkConformance *out) {
    const Section *s = &img->sec[SDK_SEC_CONFORMANCES];
    if (index >= s->count) return false;
    const SdkImgConformance *c = (const SdkImgConformance *)s->data + index;
    *out = (SdkConformance){
        .nominal = valid_decl(img, c->nominal), .protocol = valid_decl(img, c->protocol),
        .decl = valid_decl(img, c->decl), .witness_table = str(img, c->witness_table),
        .descriptor = str(img, c->descriptor), .is_conditional = (c->flags & SDK_IMG_CONDITIONAL) != 0,
        .is_implied = (c->flags & SDK_IMG_IMPLIED) != 0, .is_unavailable = (c->flags & SDK_IMG_UNAVAILABLE) != 0,
    };
    return true;
}

uint32_t sdk_conformance_count(const SdkImage *img, SdkDeclId nominal) {
    const SdkImgType *t = type_of(img, nominal);
    uint32_t n = img->sec[SDK_SEC_CONFORMANCES].count;
    if (!t || t->conformances.first > n || t->conformances.count > n - t->conformances.first) return 0;
    return t->conformances.count;
}

bool sdk_conformance_at(const SdkImage *img, SdkDeclId nominal, uint32_t i, SdkConformance *out) {
    if (i >= sdk_conformance_count(img, nominal)) return false;
    return conformance(img, type_of(img, nominal)->conformances.first + i, out);
}

bool sdk_find_conformance(const SdkImage *img, SdkDeclId nominal, SdkDeclId protocol, SdkConformance *out) {
    const Section *s = &img->sec[SDK_SEC_H_CONFORMS];
    const SdkImgSlot *t = s->data;
    if (!nominal || !protocol) return false;
    uint32_t i = sdk_img_hash_ids(nominal, protocol) & (s->count - 1);
    for (uint32_t n = 0; n < s->count && t[i].key; n++, i = (i + 1) & (s->count - 1))
        if (t[i].owner == nominal && t[i].key == protocol) return conformance(img, t[i].first, out);
    return false;
}

SdkIds sdk_conforming_types(const SdkImage *img, SdkDeclId protocol) {
    const SdkImgType *t = type_of(img, protocol);
    return t ? ids(img, t->conforming) : (SdkIds){ NULL, 0 };
}

/* ---- Symbols ---- */

const char *sdk_symbol(const SdkImage *img, SdkDeclId id, SdkSymbolKind kind) {
    const SdkImgDecl *d = decl_at(img, id);
    const Section *s = &img->sec[SDK_SEC_SYMBOLS];
    if (!d || d->symbols.first > s->count || d->symbols.count > s->count - d->symbols.first) return NULL;
    const SdkImgSymbol *y = (const SdkImgSymbol *)s->data + d->symbols.first;
    for (uint32_t i = 0; i < d->symbols.count && i < SDK_SYM_KIND_COUNT; i++) {
        if (y[i].kind != (uint32_t)kind) continue;
        const char *name = str(img, y[i].name);
        return *name ? name : NULL;
    }
    return NULL;
}

const char *sdk_mangled(const SdkImage *img, SdkDeclId id) {
    const SdkImgDecl *d = decl_at(img, id);
    const char *name = d ? str(img, d->mangled) : "";
    return *name ? name : NULL;
}

SdkDeclId sdk_decl_by_mangled(const SdkImage *img, StrView mangled) {
    return valid_decl(img, find_single(img, SDK_SEC_H_MANGLED, mangled));
}

/* ---- Exported symbols ---- */

typedef struct Cursor { const uint8_t *at, *end; } Cursor;

static bool read_varint(Cursor *c, uint32_t *out) {
    uint32_t value = 0;
    for (uint32_t shift = 0; c->at < c->end && shift < 35; shift += 7) {
        const uint8_t byte = *c->at++;
        value |= (uint32_t)(byte & 127) << shift;
        if (!(byte & 128)) { *out = value; return true; }
    }
    return false;
}

/* `same` is how much of the start of `symbol` the name before has. */
static SdkExportAnswer find_in_block(const SdkImage *img, uint32_t block, StrView symbol, uint32_t *place) {
    const Section *names = &img->sec[SDK_SEC_EXPORTS], *blocks = &img->sec[SDK_SEC_EXPORT_BLOCKS];
    if (block >= blocks->count) return SDK_EXPORT_DAMAGED;
    const uint32_t *starts = blocks->data;
    const uint32_t first = starts[block], end = block + 1 < blocks->count ? starts[block + 1] : names->count;
    if (first >= end || end > names->count) return SDK_EXPORT_DAMAGED;
    Cursor c = { (const uint8_t *)names->data + first, (const uint8_t *)names->data + end };
    size_t same = 0;
    for (bool is_first = true; c.at < c.end; is_first = false) {
        uint32_t shared = 0, rest;
        if ((!is_first && !read_varint(&c, &shared)) || !read_varint(&c, &rest) || !read_varint(&c, place) ||
            rest > (size_t)(c.end - c.at)) return SDK_EXPORT_DAMAGED;
        if (shared <= same) {
            for (same = shared; same < symbol.len && same - shared < rest; same++)
                if (c.at[same - shared] != (uint8_t)symbol.ptr[same]) break;
            if (same == symbol.len && same - shared == rest) return SDK_EXPORT_YES;
        }
        c.at += rest;
    }
    return SDK_EXPORT_NO;
}

SdkExportAnswer sdk_export(const SdkImage *img, StrView symbol, SdkExport *out) {
    const Section *s = &img->sec[SDK_SEC_EXPORT_SLOTS], *places = &img->sec[SDK_SEC_PLACES];
    const uint32_t *slots = s->data, hash = sdk_img_hash(0, symbol);
    if (!s->count || (s->count & (s->count - 1))) return SDK_EXPORT_DAMAGED;
    uint32_t i = hash & (s->count - 1);
    for (uint32_t n = 0; slots[i]; n++, i = (i + 1) & (s->count - 1)) {
        if (n == s->count) return SDK_EXPORT_DAMAGED;
        const uint32_t block = (slots[i] & 0xffffu) - 1u;
        uint32_t place;
        if (slots[i] != sdk_img_export_slot(hash, block)) continue;
        const SdkExportAnswer answer = find_in_block(img, block, symbol, &place);
        if (answer == SDK_EXPORT_NO) continue;
        if (answer == SDK_EXPORT_DAMAGED || place >= places->count) return SDK_EXPORT_DAMAGED;
        const SdkImgPlace *p = (const SdkImgPlace *)places->data + place;
        *out = (SdkExport){ ids(img, p->modules), p->introduced, p->is_known != 0 };
        return out->modules.count ? SDK_EXPORT_YES : SDK_EXPORT_DAMAGED;
    }
    return SDK_EXPORT_NO;
}

/* ---- Objective-C and C ---- */

bool sdk_foreign(const SdkImage *img, SdkDeclId id, SdkForeign *out) {
    const SdkImgDecl *d = decl_at(img, id);
    const Section *s = &img->sec[SDK_SEC_FOREIGN];
    if (!d || d->foreign == 0 || d->foreign > s->count) return false;
    const SdkImgForeign *f = (const SdkImgForeign *)s->data + (d->foreign - 1);
    *out = (SdkForeign){
        .kind = (SdkForeignKind)f->kind, .flags = f->flags, .c_name = str(img, f->c_name),
        .selector = str(img, f->selector), .setter = str(img, f->setter), .encoding = str(img, f->encoding),
        .setter_encoding = str(img, f->setter_encoding), .c_type = str(img, f->c_type), .size = f->size,
        .align = f->align, .offset = f->offset, .bits = f->bits, .int_value = f->int_value,
        .float_value = f->float_value, .str_value = str(img, f->str_value), .value_kind = (uint8_t)f->value_kind,
        .error_param = f->error_param, .handler_param = f->handler_param, .c_body = str_or_null(img, f->c_body),
        .c_params = str(img, f->c_params),
    };
    const ImportName *p = spelling(img, id);
    if (p && p->alias) out->kind = SDK_FOREIGN_TYPEDEF;
    return true;
}

SdkDeclId sdk_objc_class(const SdkImage *img, StrView runtime_name) {
    return valid_decl(img, find_single(img, SDK_SEC_H_OBJC_CLASS, runtime_name));
}

SdkIds sdk_by_c_name(const SdkImage *img, StrView c_name) {
    return find_list(img, SDK_SEC_H_C_NAME, 0, c_name);
}

SdkIds sdk_by_selector(const SdkImage *img, StrView selector) {
    return find_list(img, SDK_SEC_H_SELECTOR, 0, selector);
}
