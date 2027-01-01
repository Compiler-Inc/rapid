/* extract_facts.c: <M>.facts.tsv, what the headers of a module say about each declaration: runtime
 * names, selectors, encodings, layouts, values and calling facts.
 *
 * The module is imported the way the stock compiler imports it (same clang, same arguments, API
 * notes on), then every declaration that belongs to it gives one row, keyed by its USR. Attributes
 * that the C interface of libclang has no function for are read from the printed declaration.
 * What gets no row is counted in <M>.facts.report.tsv. */
#include "sdk_build.h"
#include "facts_clang.h"

#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/reloc.h>
#include <math.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

enum {
    A_OPEN = 1u << 0, A_CLOSED = 1u << 1, A_FLAG_ENUM = 1u << 2, A_ERROR_DOMAIN = 1u << 3,
    A_NEWTYPE = 1u << 4, A_BRIDGE = 1u << 5, A_CF_RETAINED = 1u << 6, A_CF_NOT_RETAINED = 1u << 7,
    A_AUDITED = 1u << 8, A_WEAK = 1u << 9, A_NS_RETAINED = 1u << 10, A_NS_NOT_RETAINED = 1u << 11,
    A_CONSUMES_SELF = 1u << 12, A_DESIGNATED = 1u << 13, A_UNKNOWN_TRANSFER = 1u << 14,
    A_MISSING_INITS = 1u << 15, A_INNER_POINTER = 1u << 20, A_OBJC_MEMBERS = 1u << 22
};

typedef struct Attrs {
    uint32_t set;
    const char *swift_name, *async_name, *runtime_name, *error, *domain,   /* NULL: not written */
               *bridge, *bridge_mutable;   /* the class of the objects that the struct stands for, "id" for any */
    int handler;                 /* swift_async: 1-based parameter, 0 not written, -1 none */
    uint8_t async_error_kind;    /* swift_async_error: 0 none, 1 zero_argument, 2 nonzero_argument */
    int async_error_arg;         /* swift_async_error integer parameter argument */
} Attrs;

typedef struct Top { CXCursor c; unsigned pos; uint32_t owner; } Top;

typedef struct Row {
    SdkForeign f;
    const char *usr, *fields, *noescape_params;
    const char *accessor;        /* of a function: "getter:T.x(self:)" */
    uint32_t attrs, parent;      /* parent: row of the enum of an enumerator, plus 1 */
    bool has_size, has_offset, has_error, has_handler, is_unsigned, defined;
} Row;

typedef struct Facts {
    FactsClang c;
    void *index;
    CXTranslationUnit tu;
    struct FileText { CXFile file; const char *text; size_t size; } texts[2]; /* the last two asked for, newest first */
    Arena arena;
    const char *module;
    Top *tops;
    uint32_t top_count, top_cap;
    Row *rows;
    uint32_t row_count, row_cap;
    SdkMap files, modules, usrs, macros, unnamed;
    SdkMap predefined;           /* macros of the compiler itself: no file has their text */
    SdkMap bridges, mutable_bridges;   /* usr of a struct to the last declaration (tops) with objc_bridge, objc_bridge_mutable */
    bool has_bridges;            /* the two are filled */
    SdkMap root_methods;         /* selectors of the methods of NSObject, the class and the protocol */
    const char **module_names;
    uint32_t module_count, module_cap;
    uint32_t self;               /* the module's number, 0: no header of it was seen */
    uint32_t skipped[600], no_usr;
    FILE *report;
    char *err;
    size_t err_cap;
} Facts;

/* ---- Small helpers ---- */

static void *grow_to(void *p, uint32_t *cap, uint32_t need, size_t size) {
    if (need <= *cap) return p;
    uint32_t n = *cap ? *cap * 2 : 256;
    void *q = n > need / 2 ? realloc(p, (size_t)n * size) : NULL;
    if (!q) { fprintf(stderr, "sdk facts: out of memory\n"); exit(2); }
    *cap = n;
    return q;
}

static const char *take(Facts *f, CXString s) {
    const char *p = f->c.getCString(s);
    const char *copy = p && *p ? arena_copy_cstr(&f->arena, p) : "";
    f->c.disposeString(s);
    return copy;
}

/* The text of a file. The library looks through all loaded files for each answer, and there is a
 * question per attribute: about a header and the one that defines its macros, in turns. */
static const char *contents(Facts *f, CXFile file, size_t *size) {
    if (f->texts[0].file != file) {
        bool second = f->texts[1].file == file;
        struct FileText t = f->texts[1];
        if (!second) {
            t.file = file;
            t.text = f->c.getFileContents(f->tu, file, &t.size);
        }
        f->texts[1] = f->texts[0];
        f->texts[0] = t;
    }
    *size = f->texts[0].size;
    return f->texts[0].text;
}

static bool fail(Facts *f, const char *what, const char *detail) {
    snprintf(f->err, f->err_cap, "%s%s%s", what, *detail ? ": " : "", detail);
    return false;
}

static void report(Facts *f, const char *what, const char *name, const char *why) {
    sdk_tsv_write(f->report, what, false);
    sdk_tsv_write(f->report, name, false);
    sdk_tsv_write(f->report, why, true);
}

static bool has_prefix(const char *s, const char *prefix) { return strncmp(s, prefix, strlen(prefix)) == 0; }

static bool has_suffix(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && strcmp(s + n - m, suffix) == 0;
}

static const char *concat(Facts *f, const char *a, const char *b) {
    size_t n = strlen(a), m = strlen(b);
    char *p = arena_alloc(&f->arena, n + m + 1, 1);
    memcpy(p, a, n);
    memcpy(p + n, b, m + 1);
    return p;
}

/* ---- The library and its arguments ---- */

static bool load_library(Facts *f, const SdkExtract *x) {
    const char *path = concat(f, x->toolchain_bin, "/../lib/libclang.dylib");
    f->c.library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!f->c.library) return fail(f, "cannot load", dlerror());
#define X(result, fn, args) \
    f->c.fn = (result (*) args)dlsym(f->c.library, "clang_" #fn); \
    if (!f->c.fn) return fail(f, "libclang.dylib has no function", "clang_" #fn);
    FACTS_CLANG_FUNCTIONS(X)
#undef X
    return true;
}

static int facts_clang_args(Facts *f, const SdkExtract *x, const char **args) {
    const char *usr = concat(f, x->toolchain_bin, "/..");
    const char *beside = sdk_platform_has(x, f->module) ? sdk_platform_folder(&f->arena, x, 0) : NULL;
    const char *base[] = {
        "-x", "objective-c", "-std=gnu11", "-fblocks", "-fobjc-arc", "-target", x->target, "-isysroot", x->sdk,
        "-resource-dir", concat(f, usr, "/lib/swift/clang"),
        "-isystem", concat(f, x->sdk, "/usr/lib/swift/shims"), "-isystem", concat(f, usr, "/lib/swift"),
        "-fmodules", "-fimplicit-module-maps", concat(f, concat(f, "-fmodules-cache-path=", x->cache), "/facts"),
        "-Xclang", "-fmodule-feature", "-Xclang", "swift",
        "-fapinotes-modules", "-fapinotes-swift-version=5",
        "-iapinotes-modules", concat(f, x->sdk, "/usr/lib/swift/apinotes"),
        "-iapinotes-modules", concat(f, usr, "/lib/swift/apinotes"),
        "-F", beside ? beside : x->sdk,
        "-D__swift__=51000", "-D_ISO646_H_", "-D__ISO646_H", "-DSWIFT_CLASS_EXTRA=",
        "-DSWIFT_SDK_OVERLAY_APPKIT_EPOCH=2", "-DSWIFT_SDK_OVERLAY_FOUNDATION_EPOCH=8",
        "-DSWIFT_SDK_OVERLAY2_SCENEKIT_EPOCH=3", "-DSWIFT_SDK_OVERLAY_GAMEPLAYKIT_EPOCH=1",
        "-DSWIFT_SDK_OVERLAY_SPRITEKIT_EPOCH=1", "-DSWIFT_SDK_OVERLAY_COREIMAGE_EPOCH=2",
        "-DSWIFT_SDK_OVERLAY_DISPATCH_EPOCH=2", "-DSWIFT_SDK_OVERLAY_PTHREAD_EPOCH=1",
        "-DSWIFT_SDK_OVERLAY_COREGRAPHICS_EPOCH=0", "-DSWIFT_SDK_OVERLAY_UIKIT_EPOCH=2",
        "-D__SWIFT_ATTR_SUPPORTS_SENDABLE_DECLS=1", "-D__SWIFT_ATTR_SUPPORTS_SENDING=1",
        "-fexperimental-bounds-safety-attributes", "-ferror-limit=0", "-w",
    };
    int n = (int)(sizeof(base) / sizeof(base[0]));
    memcpy(args, base, sizeof(base));
    return n;
}

static CXTranslationUnit parse(Facts *f, const SdkExtract *x, const char *text, size_t size) {
    const char *args[64];
    int argc = facts_clang_args(f, x, args);
    CXUnsavedFile file = { "/facts.m", text, size };
    CXTranslationUnit tu = NULL;
    int rc = f->c.parseTranslationUnit2(f->index, file.name, args, argc, &file, 1,
                                        CX_DETAILED_PREPROCESSING | CX_KEEP_GOING | CX_VISIT_IMPLICIT_ATTRIBUTES, &tu);
    return rc == 0 ? tu : NULL;
}

static bool has_errors(Facts *f) {
    const char *all = "";
    for (unsigned i = 0, n = f->c.getNumDiagnostics(f->tu); i < n && strlen(all) < 600; i++) {
        CXDiagnostic d = f->c.getDiagnostic(f->tu, i);
        if (f->c.getDiagnosticSeverity(d) >= 3)
            all = concat(f, concat(f, all, *all ? "; " : ""), take(f, f->c.formatDiagnostic(d, 1)));
        f->c.disposeDiagnostic(d);
    }
    if (*all) fail(f, "the module does not compile", all);
    return *all != 0;
}

/* ---- Which module a declaration belongs to ---- */

static uint32_t module_number(Facts *f, const char *name) {
    uint32_t n = 0;
    if (sdk_map_get(&f->modules, sv_from_cstr(name), &n)) return n;
    if (!f->module_count) f->module_count = 1;      /* 0: not known */
    f->module_names = grow_to(f->module_names, &f->module_cap, f->module_count + 1, sizeof(*f->module_names));
    f->module_names[f->module_count] = name;
    sdk_map_put(&f->modules, sv_from_cstr(name), f->module_count);
    return f->module_count++;
}

static uint32_t file_owner(Facts *f, CXFile file) {
    if (!file) return 0;
    uint32_t owner = 0;
    if (sdk_map_get(&f->files, sv_make((const char *)&file, sizeof(file)), &owner)) return owner;
    CXModule m = f->c.getModuleForFile(f->tu, file);
    for (CXModule up = m; up; up = f->c.Module_getParent(up)) m = up;
    if (m) owner = module_number(f, take(f, f->c.Module_getFullName(m)));
    const char *key = arena_copy_bytes(&f->arena, (const char *)&file, sizeof(file));
    sdk_map_put(&f->files, sv_make(key, sizeof(file)), owner);
    return owner;
}

static unsigned position(Facts *f, CXCursor c) { return f->c.getCursorLocation(c).raw & 0x7fffffffu; }

static int collect_top(CXCursor c, CXCursor parent, void *data) {
    (void)parent;
    Facts *f = data;
    if (c.kind > CX_MACRO_DEFINITION) return CX_CONTINUE;    /* expansions, inclusions, imports */
    CXFile file = NULL;
    f->c.getFileLocation(f->c.getCursorLocation(c), &file, NULL, NULL, NULL);
    if (!file) {
        if (c.kind == CX_MACRO_DEFINITION) sdk_map_put(&f->predefined, sv_from_cstr(take(f, f->c.getCursorSpelling(c))), 1);
        return CX_CONTINUE;
    }
    f->tops = grow_to(f->tops, &f->top_cap, f->top_count + 1, sizeof(*f->tops));
    f->tops[f->top_count++] = (Top){ c, position(f, c), file_owner(f, file) };
    return CX_CONTINUE;
}

static int by_position(const void *a, const void *b) {
    const Top *x = a, *y = b;
    return x->pos < y->pos ? -1 : x->pos > y->pos;
}

/* A module map names no module for a textual header. The text of one module is contiguous, so what
 * lies between two declarations of a module is in it too; at a border the module before it wins
 * only when the positions say nothing else, and the case is reported. */
static void place_all(Facts *f) {
    qsort(f->tops, f->top_count, sizeof(*f->tops), by_position);
    uint32_t before = 0;
    for (uint32_t i = 0; i < f->top_count; i++) {
        if (f->tops[i].owner) { before = f->tops[i].owner; continue; }
        uint32_t end = i;
        while (end < f->top_count && !f->tops[end].owner) end++;
        uint32_t after = end < f->top_count ? f->tops[end].owner : 0;
        uint32_t owner = before ? before : after;
        if (before != after && (before == f->self || after == f->self))
            for (uint32_t j = i; j < end; j++) report(f, "border", take(f, f->c.getCursorUSR(f->tops[j].c)), before == f->self ? "taken" : "left");
        for (; i < end; i++) f->tops[i].owner = owner;
        i--;
    }
}

static uint32_t owner_at(const Facts *f, unsigned pos) {
    uint32_t lo = 0, hi = f->top_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (f->tops[mid].pos <= pos) lo = mid + 1; else hi = mid;
    }
    return lo ? f->tops[lo - 1].owner : 0;
}

/* True when the declaration that counts, the definition or else the first one, is elsewhere. */
static bool belongs_elsewhere(Facts *f, CXCursor c) {
    CXCursor d = c;
    if (c.kind == CX_STRUCT || c.kind == CX_UNION || c.kind == CX_ENUM) d = f->c.getCursorDefinition(c);
    if (d.kind == c.kind && f->c.equalCursors(d, c) && c.kind <= CX_ENUM) return false;
    if (f->c.Cursor_isNull(d) || d.kind != c.kind || f->c.equalCursors(d, c)) d = f->c.getCanonicalCursor(c);
    return owner_at(f, position(f, d)) != f->self;
}

/* ---- Attributes ---- */

static const char *attribute_argument(Facts *f, const char *p) {
    if (*p == '(') p++;
    if (*p == '"') p++;
    size_t n = 0;
    int depth = 0;
    for (; p[n] && p[n] != '"' && (depth || p[n] != ')'); n++) depth += (p[n] == '(') - (p[n] == ')');
    char *s = arena_alloc(&f->arena, n + 1, 1);
    memcpy(s, p, n);
    s[n] = 0;
    return s;
}

static void read_attribute(Facts *f, const char *p, Attrs *a) {
    static const struct { const char *name; uint32_t bit; } simple[] = {
        { "flag_enum", A_FLAG_ENUM }, { "ns_error_domain", A_ERROR_DOMAIN },
        { "swift_wrapper", A_NEWTYPE }, { "swift_newtype", A_NEWTYPE },
        { "objc_bridge", A_BRIDGE }, { "objc_bridge_mutable", A_BRIDGE }, { "objc_bridge_related", A_BRIDGE },
        { "cf_returns_retained", A_CF_RETAINED }, { "cf_returns_not_retained", A_CF_NOT_RETAINED },
        { "cf_audited_transfer", A_AUDITED }, { "cf_unknown_transfer", A_UNKNOWN_TRANSFER },
        { "weak", A_WEAK }, { "weak_import", A_WEAK },
        { "ns_returns_retained", A_NS_RETAINED }, { "ns_returns_not_retained", A_NS_NOT_RETAINED },
        { "ns_consumes_self", A_CONSUMES_SELF }, { "objc_designated_initializer", A_DESIGNATED },
        { "objc_returns_inner_pointer", A_INNER_POINTER }, { "swift_objc_members", A_OBJC_MEMBERS },
    };
    size_t n = 0;
    while (isalnum((unsigned char)p[n]) || p[n] == '_') n++;
    StrView name = sv_make(p, (uint32_t)n);
    for (size_t i = 0; i < sizeof(simple) / sizeof(simple[0]); i++)
        if (sv_eq_cstr(name, simple[i].name)) a->set |= simple[i].bit;
    if (sv_eq_cstr(name, "enum_extensibility"))
        a->set |= strcmp(attribute_argument(f, p + n), "closed") == 0 ? A_CLOSED : A_OPEN;
    else if (sv_eq_cstr(name, "swift_name")) a->swift_name = attribute_argument(f, p + n);
    else if (sv_eq_cstr(name, "swift_async_name")) a->async_name = attribute_argument(f, p + n);
    else if (sv_eq_cstr(name, "objc_runtime_name")) a->runtime_name = attribute_argument(f, p + n);
    else if (sv_eq_cstr(name, "objc_bridge")) a->bridge = attribute_argument(f, p + n);
    else if (sv_eq_cstr(name, "objc_bridge_mutable")) a->bridge_mutable = attribute_argument(f, p + n);
    else if (sv_eq_cstr(name, "swift_error")) a->error = attribute_argument(f, p + n);
    else if (sv_eq_cstr(name, "ns_error_domain")) a->domain = attribute_argument(f, p + n);
    else if (sv_eq_cstr(name, "swift_attr") && !strcmp(attribute_argument(f, p + n), "@_hasMissingDesignatedInitializers"))
        a->set |= A_MISSING_INITS;
    else if (sv_eq_cstr(name, "swift_async")) {
        /* Printed as `swift_async("not_swift_private", 2)`, or with "none" alone. */
        const char *end = strchr(p + n, ')'), *comma = strchr(p + n, ',');
        a->handler = comma && end && comma < end ? atoi(comma + 1) : -1;
    } else if (sv_eq_cstr(name, "swift_async_error")) {
        /* Printed as `swift_async_error(zero_argument, 1)` or with quotes around the kind, or `none`. */
        const char *open = p + n;
        if (*open == '(') open++;
        while (*open == ' ' || *open == '"') open++;
        const char *end = strchr(open, ')'), *comma = strchr(open, ',');
        uint8_t kind = 0;
        if (!strncmp(open, "zero_argument", 13)) kind = 1;
        else if (!strncmp(open, "nonzero_argument", 16)) kind = 2;
        else if (!strncmp(open, "none", 4)) kind = 0;
        else kind = 3; /* unrecognized */
        a->async_error_kind = kind;
        a->async_error_arg = (kind == 1 || kind == 2) && comma && end && comma < end ? atoi(comma + 1) : 1;
    }
}

/* The printed declaration has the attributes that API notes add as well as the written ones. */
static void read_printed(Facts *f, CXCursor c, Attrs *a) {
    static const char start[] = "__attribute__((";
    CXPolicy policy = f->c.getCursorPrintingPolicy(c);
    f->c.PrintingPolicy_setProperty(policy, 17, 1);         /* terse: no bodies */
    CXString s = f->c.getCursorPrettyPrinted(c, policy);
    const char *text = f->c.getCString(s);
    for (const char *p = text; p && (p = strstr(p, start)); ) read_attribute(f, p += sizeof(start) - 1, a);
    f->c.disposeString(s);
    f->c.PrintingPolicy_dispose(policy);
}

/* True when the text at an attribute's place turns on the naming rules of Core Foundation. */
static bool is_audit_region(Facts *f, CXCursor attribute) {
    CXFile file = NULL;
    unsigned offset = 0;
    size_t size = 0;
    f->c.getFileLocation(f->c.getCursorLocation(attribute), &file, NULL, NULL, &offset);
    const char *text = file ? contents(f, file, &size) : NULL;
    if (!text || offset >= size) return false;
    size_t n = 0;
    while (offset + n < size && (isalnum((unsigned char)text[offset + n]) || text[offset + n] == '_')) n++;
    StrView word = sv_make(text + offset, (uint32_t)n);
    uint32_t macro = 0;
    if (sv_eq_cstr(word, "arc_cf_code_audited")) return true;
    if (!sdk_map_get(&f->macros, word, &macro)) return false;
    CXSourceRange r = f->c.getCursorExtent(f->tops[macro].c);
    unsigned from = 0, to = 0;
    f->c.getFileLocation(f->c.getRangeStart(r), &file, NULL, NULL, &from);
    f->c.getFileLocation(f->c.getRangeEnd(r), NULL, NULL, NULL, &to);
    text = file ? contents(f, file, &size) : NULL;
    return text && to <= size && from < to && memmem(text + from, to - from, "arc_cf_code_audited", 19) != NULL;
}

typedef struct AttrVisit { Facts *f; Attrs *a; } AttrVisit;

static int visit_attribute(CXCursor c, CXCursor parent, void *data) {
    (void)parent;
    AttrVisit *v = data;
    if (c.kind == 420) v->a->set |= A_NS_RETAINED;
    else if (c.kind == 421) v->a->set |= A_NS_NOT_RETAINED;
    else if (c.kind == 423) v->a->set |= A_CONSUMES_SELF;
    else if (c.kind == 429) v->a->set |= A_INNER_POINTER;
    else if (c.kind == 434) v->a->set |= A_DESIGNATED;
    else if (c.kind == 437) v->a->set |= A_FLAG_ENUM;
    else if (c.kind == 400 && is_audit_region(v->f, c)) v->a->set |= A_AUDITED;
    return CX_CONTINUE;
}

static Attrs attributes(Facts *f, CXCursor c) {
    Attrs a = { 0 };
    AttrVisit v = { f, &a };
    read_printed(f, c, &a);
    if (c.kind == CX_FUNCTION || c.kind == CX_INSTANCE_METHOD || c.kind == CX_CLASS_METHOD || c.kind == CX_ENUM ||
        c.kind == CX_PROPERTY)
        f->c.visitChildren(c, visit_attribute, &v);
    return a;
}

/* ---- Types ---- */

/* Places in files are not part of a type: "struct (unnamed at a.h:3:1)" and "struct T::(anonymous)"
 * are "struct (unnamed)" and "struct T::(unnamed)". */
static const char *type_text(Facts *f, CXType t) {
    static const char *const words[] = { "(unnamed", "(anonymous" };
    char *s = (char *)(uintptr_t)take(f, f->c.getTypeSpelling(f->c.getCanonicalType(t)));
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        for (char *p = s; (p = strstr(p, words[i])); p += 9) {
            char *close = strchr(p, ')');
            if (!close) break;
            memmove(p + 1, "unnamed", 7);
            memmove(p + 8, close, strlen(close) + 1);
        }
    }
    return s;
}

static void set_type(Facts *f, Row *r, CXType t) {
    long long size = f->c.Type_getSizeOf(t), align = f->c.Type_getAlignOf(t);
    r->f.c_type = type_text(f, t);
    r->f.encoding = take(f, f->c.Type_getObjCEncoding(t));
    if (size < 0 || align < 0 || size > UINT32_MAX) return;
    r->f.size = (uint32_t)size;
    r->f.align = (uint32_t)align;
    r->has_size = true;
}

static bool is_unsigned_type(Facts *f, CXType t) {
    int k = f->c.getCanonicalType(t).kind;
    return (k >= CXT_BOOL && k <= CXT_UINT128) || k == CXT_POINTER;
}

/* The declaration's type, its typedefs and so on, by name. */
static bool is_type_named(Facts *f, CXType t, const char *name) {
    for (int i = 0; i < 64; i++) {
        CXCursor d = f->c.getTypeDeclaration(t);
        if (d.kind != CX_TYPEDEF) return false;
        CXString s = f->c.getCursorSpelling(d);
        const char *text = f->c.getCString(s);
        bool same = text && strcmp(text, name) == 0;
        f->c.disposeString(s);
        if (same) return true;
        t = f->c.getTypedefDeclUnderlyingType(d);
    }
    return false;
}

static bool is_bool(Facts *f, CXType t) {
    return f->c.getCanonicalType(t).kind == CXT_BOOL || is_type_named(f, t, "Boolean");
}

static bool is_block(Facts *f, CXType t) { return f->c.getCanonicalType(t).kind == CXT_BLOCK; }

static bool is_object(Facts *f, CXType t) {
    int k = f->c.getCanonicalType(t).kind;
    return k == CXT_OBJECT_POINTER || k == CXT_OBJC_ID || k == CXT_OBJC_CLASS;
}

/* `NSError **` or `CFErrorRef *` that does not point to a weak variable. */
static bool is_error_out(Facts *f, CXType t) {
    CXType p = f->c.getCanonicalType(t);
    if (p.kind != CXT_POINTER) return false;
    CXString s = f->c.getTypeSpelling(p);
    const char *text = f->c.getCString(s);
    bool yes = text && !strstr(text, "__weak") &&
               (has_prefix(text, "NSError *") || has_prefix(text, "struct __CFError *")) && has_suffix(text, "*");
    f->c.disposeString(s);
    return yes && f->c.getPointeeType(f->c.getPointeeType(p)).kind != CXT_INVALID &&
           f->c.getPointeeType(f->c.getPointeeType(f->c.getPointeeType(p))).kind == CXT_INVALID;
}

static bool pointee_is_bridged(Facts *f, CXType t) {
    CXCursor d = f->c.getTypeDeclaration(f->c.getPointeeType(f->c.getCanonicalType(t)));
    if (d.kind != CX_STRUCT) return false;
    Attrs a = { 0 };
    read_printed(f, d, &a);
    read_printed(f, f->c.getCanonicalCursor(d), &a);
    return (a.set & A_BRIDGE) != 0;
}

/* One struct is declared again by each typedef that points to it, with an attribute of its own: the last one counts. */
static void index_bridges(Facts *f) {
    f->has_bridges = true;
    for (uint32_t i = 0; i < f->top_count; i++) {
        if (f->tops[i].c.kind != CX_STRUCT) continue;
        Attrs a = { 0 };
        read_printed(f, f->tops[i].c, &a);
        if (!a.bridge && !a.bridge_mutable) continue;
        StrView usr = sv_from_cstr(take(f, f->c.getCursorUSR(f->tops[i].c)));
        if (a.bridge) sdk_map_put(&f->bridges, usr, i);
        if (a.bridge_mutable) sdk_map_put(&f->mutable_bridges, usr, i);
    }
}

/* The Objective-C class that a pointer to a bridged struct stands for, NULL for none or any. A pointer to a constant
 * has it from objc_bridge, any other one from objc_bridge_mutable and from nothing else. */
static const char *bridged_class(Facts *f, CXType t) {
    CXType to = f->c.getPointeeType(f->c.getCanonicalType(t));
    CXCursor d = f->c.getTypeDeclaration(to);
    if (d.kind != CX_STRUCT) return NULL;
    if (!f->has_bridges) index_bridges(f);
    bool constant = f->c.isConstQualifiedType(to) != 0;
    uint32_t top = 0;
    if (!sdk_map_get(constant ? &f->bridges : &f->mutable_bridges, sv_from_cstr(take(f, f->c.getCursorUSR(d))), &top)) return NULL;
    Attrs a = { 0 };
    read_printed(f, f->tops[top].c, &a);
    const char *name = constant ? a.bridge : a.bridge_mutable;
    return name && strcmp(name, "id") ? name : NULL;
}

/* ---- Rows ---- */

static Row *row(Facts *f, const char *usr, SdkForeignKind kind) {
    uint32_t i = 0;
    if (sdk_map_get(&f->usrs, sv_from_cstr(usr), &i)) return &f->rows[i];
    f->rows = grow_to(f->rows, &f->row_cap, f->row_count + 1, sizeof(*f->rows));
    Row *r = &f->rows[f->row_count];
    memset(r, 0, sizeof(*r));
    r->usr = usr;
    r->f.kind = kind;
    sdk_map_put(&f->usrs, sv_from_cstr(usr), f->row_count++);
    return r;
}

static uint32_t row_number(const Facts *f, const Row *r) { return (uint32_t)(r - f->rows); }

static const char *usr_of(Facts *f, CXCursor c) {
    const char *usr = take(f, f->c.getCursorUSR(c));
    if (!*usr) f->no_usr++;
    return usr;
}

static const char *symbol_of(Facts *f, CXCursor c) {
    const char *s = take(f, f->c.Cursor_getMangling(c));
    if (*s == '\1') s++;
    return *s == '_' ? s + 1 : s;
}

static void set_value(Facts *f, Row *r, CXCursor c) {
    CXEvalResult e = f->c.Cursor_Evaluate(c);
    if (!e) return;
    int k = f->c.EvalResult_getKind(e);
    if (k == CX_EVAL_INT) {
        r->f.value_kind = 1;
        r->is_unsigned = f->c.EvalResult_isUnsignedInt(e) != 0;
        r->f.int_value = r->is_unsigned ? (int64_t)f->c.EvalResult_getAsUnsigned(e) : f->c.EvalResult_getAsLongLong(e);
    } else if (k == CX_EVAL_FLOAT) {
        r->f.value_kind = 2;
        r->f.float_value = f->c.EvalResult_getAsDouble(e);
    } else if (k == CX_EVAL_OBJC_STRING || k == CX_EVAL_STRING || k == CX_EVAL_CF_STRING) {
        const char *s = f->c.EvalResult_getAsStr(e);
        r->f.value_kind = 3;
        r->f.str_value = arena_copy_cstr(&f->arena, s ? s : "");
    }
    f->c.EvalResult_dispose(e);
}

/* The naming rule of Core Foundation: "Create" or "Copy" as a word. */
static bool follows_create_rule(const char *name) {
    for (const char *p = name; (p = strpbrk(p, "Cc")); p++) {
        if (*p == 'c' && p != name && isalpha((unsigned char)p[-1])) continue;
        size_t n = has_prefix(p + 1, "reate") ? 6 : has_prefix(p + 1, "opy") ? 4 : 0;
        if (n && !islower((unsigned char)p[n])) return true;
    }
    return false;
}

static bool returns_cf(Facts *f, CXCursor c) {
    CXType t = f->c.getCursorResultType(c);
    return f->c.getCanonicalType(t).kind == CXT_POINTER && pointee_is_bridged(f, t);
}

static bool is_retained(Facts *f, CXCursor c, const Attrs *a, const char *name) {
    if (a->set & A_NS_RETAINED) return true;
    if ((a->set & A_CF_RETAINED) || (a->set & (A_CF_NOT_RETAINED | A_NS_NOT_RETAINED)))
        return (a->set & A_CF_RETAINED) != 0;
    return c.kind == CX_FUNCTION && (a->set & A_AUDITED) && follows_create_rule(name) && returns_cf(f, c);
}

/* Where the body starts in a printed function: the first brace outside parentheses and strings. */
static const char *body_start(const char *p) {
    int depth = 0;
    for (; *p; p++) {
        if (*p == '"') { for (p++; *p && *p != '"'; p++) if (*p == '\\' && p[1]) p++; if (!*p) return NULL; }
        else if (*p == '(') depth++;
        else if (*p == ')') depth--;
        else if (*p == '{' && depth == 0) return p;
    }
    return NULL;
}

/* clang prints "(__bridge T)x" without the space. Gives the length of the cast up to the type, or 0. */
static size_t glued_bridge(const char *s) {
    static const char *const casts[] = { "(__bridge_retained", "(__bridge_transfer", "(__bridge" };
    for (size_t i = 0; i < 3; i++) {
        size_t n = strlen(casts[i]);
        if (strncmp(s, casts[i], n) == 0) return isalnum((unsigned char)s[n]) || s[n] == '_' ? n : 0;
    }
    return 0;
}

static const char *collapse_space(Facts *f, const char *s) {
    char *out = arena_alloc(&f->arena, strlen(s) * 2 + 1, 1);
    size_t n = 0;
    char quote = 0;
    for (; *s; s++) {
        if (quote && *s == '\\' && s[1]) { out[n++] = *s++; out[n++] = *s; continue; }
        if (quote) quote = *s == quote ? 0 : quote;
        else if (*s == '"' || *s == '\'') quote = *s;
        else if (strncmp(s, "static_assert(", 14) == 0 && (!n || !(isalnum((unsigned char)out[n - 1]) || out[n - 1] == '_'))) {
            memcpy(out + n, "_Static_assert", 14);       /* clang prints the name of another language */
            n += 14;
            s += 12;
            continue;
        } else if (*s == '(' && glued_bridge(s)) {
            size_t k = glued_bridge(s);
            memcpy(out + n, s, k);
            n += k;
            out[n++] = ' ';
            s += k - 1;
            continue;
        } else if (isspace((unsigned char)*s)) { if (n && out[n - 1] != ' ') out[n++] = ' '; continue; }
        out[n++] = *s;
    }
    while (n && out[n - 1] == ' ') n--;
    out[n] = 0;
    return out;
}

/* ---- Bodies ---- */

typedef struct Token { StrView text; char kind; } Token;    /* kind: i identifier, n number, s string, p other */
static size_t token_end(const char *p, size_t n, size_t i, char *kind);

typedef struct Uses {
    Facts *f;
    const char *function;
    SdkMap seen;
    CXCursor block;              /* the compound statement of the function */
    bool has_block, not_printed;
} Uses;

/* What a body names, apart from its own variables: the report lists it for the check of the image. */
static int visit_use(CXCursor c, CXCursor parent, void *data) {
    (void)parent;
    Uses *u = data;
    Facts *f = u->f;
    if (c.kind == 202 && !u->has_block) { u->block = c; u->has_block = true; }
    if (c.kind == 105 || c.kind == 148) u->not_printed = true;
    if (c.kind != 101 && c.kind != 43) return CX_RECURSE;
    CXCursor d = f->c.getCursorReferenced(c);
    bool outside = d.kind == CX_FUNCTION || d.kind == CX_VAR || d.kind == CX_ENUM_CONSTANT || d.kind == CX_TYPEDEF ||
                   d.kind == CX_STRUCT || d.kind == CX_UNION || d.kind == CX_ENUM;
    if (!outside || f->c.getCursorSemanticParent(d).kind == CX_FUNCTION) return CX_RECURSE;
    const char *usr = take(f, f->c.getCursorUSR(d));
    if (!*usr || sdk_map_get(&u->seen, sv_from_cstr(usr), NULL)) return CX_RECURSE;
    sdk_map_put(&u->seen, sv_from_cstr(usr), 1);
    report(f, "body uses", u->function, usr);
    return CX_RECURSE;
}

/* The body as it is written, for what clang does not print: the statements of blocks and the versions of
 * @available. NULL when a macro or a directive is in it, because then the text is not the code. */
static const char *written_body(Facts *f, CXCursor block) {
    CXSourceRange r = f->c.getCursorExtent(block);
    CXFile file = NULL;
    unsigned from = 0, to = 0;
    size_t size = 0, n = 0;
    f->c.getFileLocation(f->c.getRangeStart(r), &file, NULL, NULL, &from);
    f->c.getFileLocation(f->c.getRangeEnd(r), NULL, NULL, NULL, &to);
    const char *p = file ? contents(f, file, &size) : NULL;
    if (!p || to > size || from >= to || p[from] != '{' || p[to - 1] != '}') return NULL;
    char *out = arena_alloc(&f->arena, 2 * (size_t)(to - from) + 1, 1);
    for (size_t i = from; i < to; ) {
        const char *end = NULL;
        if (isspace((unsigned char)p[i])) { if (n && out[n - 1] != ' ') out[n++] = ' '; i++; continue; }
        if (p[i] == '/' && i + 1 < to && (p[i + 1] == '*' || p[i + 1] == '/')) {
            bool line = p[i + 1] == '/';
            end = memmem(p + i + 2, to - i - 2, line ? "\n" : "*/", line ? 1 : 2);
            if (!end) return NULL;
            if (n && out[n - 1] != ' ') out[n++] = ' ';
            i = (size_t)(end - p) + (line ? 1 : 2);
            continue;
        }
        char kind = 0;
        size_t next = token_end(p, to, i, &kind);
        if (p[i] == '#' || p[i] == '\\' || next <= i) return NULL;
        if (kind == 'i' && sdk_map_get(&f->macros, sv_make(p + i, (uint32_t)(next - i)), NULL)) return NULL;
        memcpy(out + n, p + i, next - i);
        n += next - i;
        i = next;
    }
    out[n] = 0;
    return out;
}

/* The body as clang prints its tree: macros are expanded, comments and places are gone. */
static void set_body(Facts *f, CXCursor c, Row *r) {
    CXCursor d = f->c.getCursorDefinition(c);
    if (r->f.c_params) return;           /* seen: a function can be declared more than once */
    CXPolicy policy = f->c.Cursor_isNull(d) ? NULL : f->c.getCursorPrintingPolicy(d);
    const char *text = policy ? take(f, f->c.getCursorPrettyPrinted(d, policy)) : "";
    if (policy) f->c.PrintingPolicy_dispose(policy);
    const char *body = body_start(text);
    if (!body) { report(f, "body", r->usr, "the header has none"); return; }
    Uses u = { .f = f, .function = r->usr };
    f->c.visitChildren(d, visit_use, &u);
    sdk_map_free(&u.seen);
    bool not_printed = u.not_printed || strstr(body, "@available(...)");
    r->f.c_body = !not_printed ? collapse_space(f, body) : u.has_block ? written_body(f, u.block) : NULL;
    if (!r->f.c_body) report(f, "body", r->usr, "a block or @available together with macros: the text is not known");
    const char *names = "";
    int n = f->c.Cursor_getNumArguments(d);
    for (int i = 0; i < n; i++)
        names = concat(f, concat(f, names, i ? "," : ""), take(f, f->c.getCursorSpelling(f->c.Cursor_getArgument(d, (unsigned)i))));
    r->f.c_params = names;
}

/* Where `self` stands among the labels of `T.f(a:self:)`; UINT32_MAX: a static member or an init. */
static uint32_t self_label(const char *name) {
    uint32_t at = 0;
    for (const char *p = strchr(name, '('); p && *++p && *p != ')'; at++) {
        if (has_prefix(p, "self:")) return at;
        p = strchr(p, ':');
    }
    return UINT32_MAX;
}

static bool attr_list_has_noescape(const char *p, const char **end_out) {
    int depth = 2;
    bool found = false, at_item = true;
    while (*p && depth > 0) {
        if (*p == '"' || *p == '\'') {
            char q = *p++;
            while (*p && *p != q) {
                if (*p == '\\' && p[1]) p++;
                p++;
            }
            if (*p == q) p++;
            at_item = false;
            continue;
        }
        if (*p == '(') { depth++; p++; at_item = false; continue; }
        if (*p == ')') { depth--; p++; at_item = false; continue; }
        if (depth == 2 && *p == ',') { at_item = true; p++; continue; }
        if (depth == 2 && at_item && !isspace((unsigned char)*p)) {
            const char *start = p;
            while (isalnum((unsigned char)*p) || *p == '_') p++;
            if (p - start == 8 && memcmp(start, "noescape", 8) == 0) found = true;
            at_item = false;
            continue;
        }
        p++;
    }
    if (depth != 0) return false;
    *end_out = p;
    return found;
}

static bool param_is_noescape(Facts *f, CXCursor param) {
    if (!is_block(f, f->c.getCursorType(param))) return false;
    CXPolicy policy = f->c.getCursorPrintingPolicy(param);
    CXString s = f->c.getCursorPrettyPrinted(param, policy);
    const char *text = f->c.getCString(s), *p = text;
    bool found = false;
    while (p && !found) {
        while (isspace((unsigned char)*p)) p++;
        if (strncmp(p, "__attribute__", 13) != 0) break;
        p += 13;
        while (isspace((unsigned char)*p)) p++;
        if (p[0] != '(' || p[1] != '(') break;
        const char *next = NULL;
        found = attr_list_has_noescape(p + 2, &next);
        if (!next) break;
        p = next;
    }
    f->c.disposeString(s);
    f->c.PrintingPolicy_dispose(policy);
    return found;
}

static bool index_list_has(const char *list, uint32_t target) {
    for (const char *p = list; p && *p;) {
        char *end = NULL;
        unsigned long v = strtoul(p, &end, 10);
        if (end == p) break;
        if (v == target) return true;
        p = *end == ',' ? end + 1 : end;
    }
    return false;
}

static void set_noescape_params(Facts *f, CXCursor c, Row *r, int count) {
    if (count <= 0) return;
    char buf[512];
    size_t len = 0;
    bool any = false;
    for (int i = 0; i < count; i++) {
        CXCursor param = f->c.Cursor_getArgument(c, (unsigned)i);
        if (!param_is_noescape(f, param) && !index_list_has(r->noescape_params, (uint32_t)i)) continue;
        char item[24];
        int n = snprintf(item, sizeof(item), "%s%d", any ? "," : "", i);
        if (n <= 0 || len + (size_t)n >= sizeof(buf)) break;
        memcpy(buf + len, item, (size_t)n);
        len += (size_t)n;
        any = true;
    }
    if (!any) return;
    buf[len] = 0;
    r->noescape_params = arena_copy_bytes(&f->arena, buf, len);
}

static void add_function(Facts *f, CXCursor c, const char *usr) {
    Attrs a = attributes(f, c);
    Row *r = row(f, usr, SDK_FOREIGN_FUNCTION);
    r->f.c_name = symbol_of(f, c);
    r->f.c_type = type_text(f, f->c.getCursorType(c));
    r->f.encoding = take(f, f->c.getDeclObjCTypeEncoding(c));
    if (a.swift_name && (has_prefix(a.swift_name, "getter:") || has_prefix(a.swift_name, "setter:"))) r->accessor = a.swift_name;
    if (a.swift_name && memchr(a.swift_name, '.', strcspn(a.swift_name, "("))) {
        r->f.flags |= SDK_FOREIGN_SELF_PARAM;
        r->f.offset = self_label(a.swift_name);
    }
    if (is_retained(f, c, &a, take(f, f->c.getCursorSpelling(c)))) r->f.flags |= SDK_FOREIGN_RETAINED;
    if (f->c.Cursor_isVariadic(c)) r->f.flags |= SDK_FOREIGN_UNPROTOTYPED_CALL;
    if (a.set & A_WEAK) r->f.flags |= SDK_FOREIGN_WEAK_IMPORT;
    set_noescape_params(f, c, r, f->c.Cursor_getNumArguments(c));
    bool body = f->c.Cursor_isFunctionInlined(c) && !f->c.Cursor_isNull(f->c.getCursorDefinition(c));
    if (f->c.Cursor_getStorageClass(c) == 3 || body) { r->f.flags |= SDK_FOREIGN_INLINE_ONLY; set_body(f, c, r); }
}

static void add_variable(Facts *f, CXCursor c, const char *usr) {
    Attrs a = attributes(f, c);
    Row *r = row(f, usr, SDK_FOREIGN_GLOBAL);
    r->f.c_name = symbol_of(f, c);
    set_type(f, r, f->c.getCursorType(c));
    if (a.set & A_WEAK) r->f.flags |= SDK_FOREIGN_WEAK_IMPORT;
    if (f->c.Cursor_getStorageClass(c) == 3) r->f.flags |= SDK_FOREIGN_INLINE_ONLY;
    set_value(f, r, c);
}

static void add_typedef(Facts *f, CXCursor c, const char *usr) {
    Attrs a = attributes(f, c);
    CXType under = f->c.getTypedefDeclUnderlyingType(c);
    bool direct = f->c.getTypeDeclaration(under).kind != CX_TYPEDEF;
    bool pointer = f->c.getCanonicalType(under).kind == CXT_POINTER;
    SdkForeignKind kind = SDK_FOREIGN_TYPEDEF;
    if (a.set & A_NEWTYPE) kind = SDK_FOREIGN_NEWTYPE;
    else if (direct && pointer && (pointee_is_bridged(f, under) || (a.set & A_BRIDGE))) kind = SDK_FOREIGN_CF_CLASS;
    Row *r = row(f, usr, kind);
    if (kind != SDK_FOREIGN_TYPEDEF) r->f.kind = kind;
    r->f.c_name = take(f, f->c.getCursorSpelling(c));
    const char *class = kind == SDK_FOREIGN_CF_CLASS ? bridged_class(f, under) : NULL;
    if (class) r->f.selector = class;
    set_type(f, r, under);
}

/* ---- Structs, unions and enums ---- */

typedef struct Child { CXCursor c; unsigned offset; uint32_t index; } Child;

typedef struct Record {
    Facts *f;
    const char *usr;
    uint32_t row, index;
    CXType type;
    char *list;                  /* of field keys, with commas */
    size_t len, cap;
    bool is_enum;
    Child *children;
    uint32_t child_count, child_cap;
} Record;

static void add_tag(Facts *f, CXCursor c, const char *usr);
static int visit_reached(CXCursor c, CXCursor parent, void *data);

static void list_add(Record *rec, const char *key) {
    size_t n = strlen(key);
    if (rec->len + n + 2 > rec->cap) {
        rec->cap = (rec->len + n + 2) * 2;
        rec->list = realloc(rec->list, rec->cap);
        if (!rec->list) { fprintf(stderr, "sdk facts: out of memory\n"); exit(2); }
    }
    if (rec->len) rec->list[rec->len++] = ',';
    memcpy(rec->list + rec->len, key, n + 1);
    rec->len += n;
}

static const char *unnamed_field(Record *rec) {
    char tail[32];
    snprintf(tail, sizeof(tail), "@FI@#%u", rec->index);
    return concat(rec->f, rec->usr, tail);
}

typedef struct NamedField { Facts *f; const char *name; } NamedField;

static int find_named_field(CXCursor c, CXCursor parent, void *data) {
    (void)parent;
    NamedField *n = data;
    if (c.kind != CX_FIELD) return n->f->c.Cursor_isAnonymousRecordDecl(c) ? CX_RECURSE : CX_CONTINUE;
    n->name = take(n->f, n->f->c.getCursorSpelling(c));
    return *n->name ? CX_BREAK : CX_CONTINUE;
}

/* `union { ... };` inside a record: libclang has no cursor for the member that holds it. Its place
 * follows from a field that can be named through it. */
static void add_unnamed_member(Record *rec, CXCursor c) {
    Facts *f = rec->f;
    NamedField n = { f, "" };
    CXType inner = f->c.getCursorType(c);
    const char *usr = unnamed_field(rec);
    rec->index++;
    list_add(rec, usr);
    uint32_t at = row_number(f, row(f, usr, SDK_FOREIGN_FIELD));
    f->rows[at].f.c_name = "";
    set_type(f, &f->rows[at], inner);
    f->c.visitChildren(c, find_named_field, &n);
    long long outside = *n.name ? f->c.Type_getOffsetOf(rec->type, n.name) : -1;
    long long inside = *n.name ? f->c.Type_getOffsetOf(inner, n.name) : -1;
    f->rows[at].has_offset = outside >= inside && inside >= 0;
    if (f->rows[at].has_offset) f->rows[at].f.offset = (uint32_t)((outside - inside) / 8);
    else report(f, "field", usr, "offset not known");
    f->c.visitChildren(c, visit_reached, rec);
}

/* A member of an unnamed record is a member of the record around it as well: `<usr of the record>@<name>`. */
static int visit_reached(CXCursor c, CXCursor parent, void *data) {
    (void)parent;
    Record *rec = data;
    Facts *f = rec->f;
    if (c.kind != CX_FIELD) return f->c.Cursor_isAnonymousRecordDecl(c) ? CX_RECURSE : CX_CONTINUE;
    const char *name = take(f, f->c.getCursorSpelling(c));
    if (!*name) return CX_CONTINUE;
    Row *r = row(f, concat(f, concat(f, rec->usr, "@"), name), SDK_FOREIGN_FIELD);
    long long bits = f->c.Type_getOffsetOf(rec->type, name);
    r->f.c_name = name;
    set_type(f, r, f->c.getCursorType(c));
    r->has_offset = bits >= 0;
    if (f->c.Cursor_isBitField(c)) {
        r->f.flags |= SDK_FOREIGN_BITFIELD;
        r->f.bits = (uint32_t)f->c.getFieldDeclBitWidth(c);
        r->f.offset = r->has_offset ? (uint32_t)bits : 0;
    } else if (r->has_offset) {
        r->f.offset = (uint32_t)(bits / 8);
    }
    return CX_CONTINUE;
}

static void add_field(Record *rec, CXCursor c) {
    Facts *f = rec->f;
    const char *name = take(f, f->c.getCursorSpelling(c)), *usr = take(f, f->c.getCursorUSR(c));
    if (!*usr || !*name) { usr = unnamed_field(rec); name = ""; }
    rec->index++;
    list_add(rec, usr);
    Row *r = row(f, usr, SDK_FOREIGN_FIELD);
    r->f.c_name = name;
    set_type(f, r, f->c.getCursorType(c));
    long long bits = f->c.Cursor_getOffsetOfField(c);
    r->has_offset = bits >= 0;
    if (f->c.Cursor_isBitField(c)) {
        r->f.flags |= SDK_FOREIGN_BITFIELD;
        r->f.bits = (uint32_t)f->c.getFieldDeclBitWidth(c);
        r->f.offset = (uint32_t)bits;
    } else {
        r->f.offset = (uint32_t)(bits / 8);
    }
}

static void add_enumerator(Record *rec, CXCursor c) {
    Facts *f = rec->f;
    const char *usr = usr_of(f, c);
    if (!*usr) return;
    Row *r = row(f, usr, SDK_FOREIGN_CONSTANT);
    const Row *e = &f->rows[rec->row];
    r->parent = rec->row + 1;
    r->f.c_name = take(f, f->c.getCursorSpelling(c));
    r->f.c_type = e->f.c_type;
    r->f.encoding = e->f.encoding;
    r->f.size = e->f.size;
    r->f.align = e->f.align;
    r->has_size = e->has_size;
    r->is_unsigned = e->is_unsigned;
    r->f.value_kind = 1;
    r->f.int_value = e->is_unsigned ? (int64_t)f->c.getEnumConstantDeclUnsignedValue(c) : f->c.getEnumConstantDeclValue(c);
}

/* Unnamed records of one record share a USR; the second and later ones get "#2" and so on. */
static void add_nested(Record *rec, CXCursor c) {
    Facts *f = rec->f;
    const char *usr = take(f, f->c.getCursorUSR(c));
    uint32_t seen = 0;
    if (!*usr) { f->no_usr++; return; }
    if (f->c.Cursor_isAnonymous(c) && f->c.isCursorDefinition(c)) {
        sdk_map_get(&f->unnamed, sv_from_cstr(usr), &seen);
        sdk_map_put(&f->unnamed, sv_from_cstr(usr), seen + 1);
        if (seen) {
            char tail[16];
            snprintf(tail, sizeof(tail), "#%u", seen + 1);
            usr = concat(f, usr, tail);
        }
    }
    add_tag(f, c, usr);
    if (f->c.isCursorDefinition(c) && f->c.Cursor_isAnonymousRecordDecl(c)) add_unnamed_member(rec, c);
}

static int visit_record(CXCursor c, CXCursor parent, void *data) {
    (void)parent;
    Record *rec = data;
    Facts *f = rec->f;
    if (rec->is_enum) { if (c.kind == CX_ENUM_CONSTANT) add_enumerator(rec, c); }
    else if (c.kind == CX_FIELD || c.kind == CX_STRUCT || c.kind == CX_UNION || c.kind == CX_ENUM) {
        unsigned offset = 0;
        f->c.getFileLocation(f->c.getCursorLocation(c), NULL, NULL, NULL, &offset);
        rec->children = grow_to(rec->children, &rec->child_cap, rec->child_count + 1, sizeof(*rec->children));
        rec->children[rec->child_count] = (Child){ c, offset, rec->child_count };
        rec->child_count++;
    }
    return CX_CONTINUE;
}

static int by_offset(const void *a, const void *b) {
    const Child *x = a, *y = b;
    if (x->offset != y->offset) return x->offset < y->offset ? -1 : 1;
    return x->index < y->index ? -1 : 1;
}

/* libclang gives nested records before all fields, so the order comes from the text. */
static void add_children(Record *rec) {
    if (rec->child_count) qsort(rec->children, rec->child_count, sizeof(*rec->children), by_offset);
    for (uint32_t i = 0; i < rec->child_count; i++) {
        if (rec->children[i].c.kind == CX_FIELD) add_field(rec, rec->children[i].c);
        else add_nested(rec, rec->children[i].c);
    }
    free(rec->children);
}

/* Some headers name the kind only by the macro that declares the enum. */
static uint32_t enum_macro(Facts *f, CXCursor c) {
    static const struct { const char *name; uint32_t attr; } macros[] = {
        { "OBJC_ENUM", A_OPEN }, { "SWIFT_ENUM", A_OPEN }, { "SWIFT_ENUM_NAMED", A_OPEN }, { "CF_ENUM", A_OPEN },
        { "OBJC_OPTIONS", A_FLAG_ENUM }, { "SWIFT_OPTIONS", A_FLAG_ENUM }, { "CF_OPTIONS", A_FLAG_ENUM },
    };
    CXFile file = NULL;
    unsigned offset = 0;
    size_t size = 0;
    CXSourceLocation at = f->c.getRangeStart(f->c.getCursorExtent(c));
    f->c.getFileLocation(at, &file, NULL, NULL, &offset);
    const char *text = file ? contents(f, file, &size) : NULL;
    for (size_t i = 0; text && i < sizeof(macros) / sizeof(macros[0]); i++) {
        size_t n = strlen(macros[i].name);
        if (offset + n < size && memcmp(text + offset, macros[i].name, n) == 0 && text[offset + n] == '(')
            return macros[i].attr;
    }
    return 0;
}

static void add_tag(Facts *f, CXCursor c, const char *usr) {
    bool is_enum = c.kind == CX_ENUM;
    Attrs a = attributes(f, c);
    Row *r = row(f, usr, is_enum ? SDK_FOREIGN_ENUM : c.kind == CX_UNION ? SDK_FOREIGN_UNION : SDK_FOREIGN_STRUCT);
    r->attrs |= a.set;
    if (a.domain) r->f.str_value = a.domain;
    if (!r->f.c_name) {
        const char *name = take(f, f->c.getCursorSpelling(c));
        r->f.c_name = strchr(name, '(') ? "" : name;
    }
    if (r->defined) return;
    if (is_enum) {
        CXType t = f->c.getEnumDeclIntegerType(c);
        set_type(f, r, t);
        r->is_unsigned = is_unsigned_type(f, t);
        if (!(r->attrs & (A_OPEN | A_CLOSED | A_FLAG_ENUM))) r->attrs |= enum_macro(f, c);
    } else {
        set_type(f, r, f->c.getCursorType(c));
    }
    if (!f->c.isCursorDefinition(c)) return;
    r->defined = true;
    Record rec = { .f = f, .usr = usr, .row = row_number(f, r), .type = f->c.getCursorType(c), .is_enum = is_enum };
    f->c.visitChildren(c, visit_record, &rec);
    add_children(&rec);
    if (rec.list) f->rows[rec.row].fields = arena_copy_cstr(&f->arena, rec.list);
    free(rec.list);
}

/* A pair of functions can be imported as one property: the row of the getter names the setter. */
static void pair_accessors(Facts *f) {
    SdkMap setters = { 0 };
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t i = 0; i < f->row_count; i++) {
            Row *r = &f->rows[i];
            uint32_t at = 0;
            if (!r->accessor || (r->accessor[0] == 's') != (pass == 0)) continue;
            StrView name = sv_make(r->accessor + 7, (uint32_t)strcspn(r->accessor + 7, "("));
            if (pass == 0) sdk_map_put(&setters, name, i);
            else if (sdk_map_get(&setters, name, &at)) {
                const SdkForeign *setter = &f->rows[at].f;
                r->f.setter = setter->c_name;
                r->f.setter_encoding = setter->c_type;
                r->f.bits = setter->offset;
            }
        }
    }
    sdk_map_free(&setters);
}

/* What an enum becomes depends on attributes of any of its declarations. */
static void finish_enums(Facts *f) {
    for (uint32_t i = 0; i < f->row_count; i++) {
        Row *r = &f->rows[i];
        if (r->f.kind != SDK_FOREIGN_ENUM) continue;
        if (r->attrs & A_ERROR_DOMAIN) r->f.kind = SDK_FOREIGN_ERROR_ENUM;
        else if (r->attrs & A_FLAG_ENUM) r->f.kind = SDK_FOREIGN_OPTION_SET;
        if (r->attrs & A_CLOSED) r->f.flags |= SDK_FOREIGN_FROZEN_ENUM;
    }
    for (uint32_t i = 0; i < f->row_count; i++) {
        Row *r = &f->rows[i];
        if (!r->parent) continue;
        const Row *e = &f->rows[r->parent - 1];
        bool named = e->f.c_name && *e->f.c_name;
        bool cases = e->f.kind == SDK_FOREIGN_ERROR_ENUM ||
                     (e->f.kind == SDK_FOREIGN_ENUM && (e->attrs & (A_OPEN | A_CLOSED)));
        if (named && cases) r->f.kind = SDK_FOREIGN_ENUM_CASE;
    }
}

/* ---- Classes, protocols and categories ---- */

typedef struct Method { CXCursor c; unsigned pos; const char *selector; bool is_class; } Method;

typedef struct Container {
    Facts *f;
    Method *methods;
    CXCursor *props;
    uint32_t method_count, method_cap, prop_count, prop_cap;
    SdkMap by_name;              /* "+sel" or "-sel" to method */
    SdkMap prop_places;
    StrView class;               /* of an @interface: the name of the class */
} Container;

static int visit_container(CXCursor c, CXCursor parent, void *data) {
    (void)parent;
    Container *k = data;
    Facts *f = k->f;
    if (c.kind == CX_PROPERTY) {
        k->props = grow_to(k->props, &k->prop_cap, k->prop_count + 1, sizeof(*k->props));
        k->props[k->prop_count++] = c;
    } else if (c.kind == CX_INSTANCE_METHOD || c.kind == CX_CLASS_METHOD) {
        k->methods = grow_to(k->methods, &k->method_cap, k->method_count + 1, sizeof(*k->methods));
        k->methods[k->method_count++] = (Method){ c, position(f, c), take(f, f->c.getCursorSpelling(c)),
                                                  c.kind == CX_CLASS_METHOD };
    } else if (c.kind == CX_STRUCT || c.kind == CX_UNION || c.kind == CX_ENUM) {
        const char *usr = usr_of(f, c);
        if (*usr) add_tag(f, c, usr);
    } else if (c.kind == CX_IVAR) {
        f->skipped[CX_IVAR]++;
    }
    return CX_CONTINUE;
}

static StrView place_key(Facts *f, unsigned pos) {
    return sv_make(arena_copy_bytes(&f->arena, (const char *)&pos, sizeof(pos)), sizeof(pos));
}

static void index_container(Container *k) {
    Facts *f = k->f;
    for (uint32_t i = 0; i < k->method_count; i++) {
        const Method *m = &k->methods[i];
        sdk_map_put(&k->by_name, sv_from_cstr(concat(f, m->is_class ? "+" : "-", m->selector)), i);
    }
    for (uint32_t i = 0; i < k->prop_count; i++)
        sdk_map_put(&k->prop_places, place_key(f, position(f, k->props[i])), i);
}

static const char *accessor_encoding(Container *k, bool is_class, const char *selector) {
    uint32_t i = 0;
    Facts *f = k->f;
    if (!sdk_map_get(&k->by_name, sv_from_cstr(concat(f, is_class ? "+" : "-", selector)), &i)) return "";
    return take(f, f->c.getDeclObjCTypeEncoding(k->methods[i].c));
}

static bool is_pointer(Facts *f, CXType t) { return f->c.getCanonicalType(t).kind == CXT_POINTER; }

/* Whether the object must outlive the call because the result points into it. Said of every C pointer, so that a reader can
 * tell a no from an image that is older than the question. An attribute of a property may stand on its getter only. */
static void set_inner_pointer(Row *r, uint32_t attributes) {
    r->f.flags |= SDK_FOREIGN_POINTER_SEEN;
    if (attributes & A_INNER_POINTER) r->f.flags |= SDK_FOREIGN_INNER_POINTER;
}

static uint32_t getter_attributes(Container *k, CXCursor property, bool is_class, const char *getter) {
    Facts *f = k->f;
    uint32_t i = 0, set = attributes(f, property).set;
    if (sdk_map_get(&k->by_name, sv_from_cstr(concat(f, is_class ? "+" : "-", getter)), &i)) set |= attributes(f, k->methods[i].c).set;
    return set;
}

static void add_property(Container *k, CXCursor c) {
    Facts *f = k->f;
    const char *usr = usr_of(f, c);
    if (!*usr) return;
    unsigned bits = f->c.Cursor_getObjCPropertyAttributes(c, 0);
    bool is_class = (bits & 0x1000) != 0, readonly = (bits & 1) != 0;
    const char *getter = take(f, f->c.Cursor_getObjCPropertyGetterName(c));
    const char *setter = readonly ? "" : take(f, f->c.Cursor_getObjCPropertySetterName(c));
    const char *name = take(f, f->c.getCursorSpelling(c));
    const char *encoding = accessor_encoding(k, is_class, getter);
    const char *setter_encoding = readonly ? "" : accessor_encoding(k, is_class, setter);
    Row *r = row(f, usr, SDK_FOREIGN_OBJC_PROPERTY);
    r->f.c_name = name;
    r->f.selector = getter;
    r->f.encoding = encoding;
    r->f.c_type = type_text(f, f->c.getCursorType(c));
    r->f.str_value = take(f, f->c.getDeclObjCTypeEncoding(c));
    if (!readonly) { r->f.setter = setter; r->f.setter_encoding = setter_encoding; }
    if (f->c.Cursor_isObjCOptional(c)) r->f.flags |= SDK_FOREIGN_OPTIONAL_REQ;
    if (is_pointer(f, f->c.getCursorType(c))) set_inner_pointer(r, getter_attributes(k, c, is_class, getter));
    if (!*encoding || (!readonly && !*setter_encoding)) report(f, "property", usr, "no accessor to take the encoding from");
}

static bool in_init_family(const char *selector) {
    while (*selector == '_') selector++;
    return has_prefix(selector, "init") && !islower((unsigned char)selector[4]);
}

/* Length of the beginning of `name` that repeats the last words of `type`; 0: none. */
static size_t leading_type_name(const char *name, size_t name_len, const char *type, size_t type_len) {
    for (size_t i = 0; i < type_len; i++) {
        bool word = i == 0 || (isupper((unsigned char)type[i]) &&
                    (!isupper((unsigned char)type[i - 1]) || (i + 1 < type_len && islower((unsigned char)type[i + 1]))));
        size_t n = type_len - i;
        if (!word || n > name_len || strncasecmp(type + i, name, n) != 0) continue;
        if (n == name_len || !islower((unsigned char)name[n])) return n;
    }
    return 0;
}

/* `+effectWithA:` of BlurEffect and `-initWithA:` have the same name in Swift. */
static bool is_init_name(StrView type, const char *factory, const char *init) {
    while (*init == '_') init++;
    const size_t n = leading_type_name(factory, strcspn(factory, ":"), type.ptr, type.len);
    return n && !strcmp(factory + n, init + 4);
}

static bool is_factory(Facts *f, CXCursor c, const char *usr, const char *selector, const Attrs *a) {
    if (a->swift_name) return has_prefix(a->swift_name, "init(");
    const char *type = strstr(usr, "objc(cs)"), *end = type ? strchr(type + 8, '(') : NULL;
    if (!end) return false;
    size_t owner = (size_t)(end - type - 8);
    const char *result = take(f, f->c.getTypeSpelling(f->c.getCursorResultType(c)));
    const char *same = type_text(f, f->c.getCursorResultType(c));
    bool returns_owner = strncmp(same, type + 8, owner) == 0 && (same[owner] == ' ' || same[owner] == '<');
    if (!strstr(result, "instancetype") && !returns_owner) return false;
    size_t piece = strcspn(selector, ":");
    size_t n = leading_type_name(selector, piece, type + 8, owner);
    return n && (n == piece || selector[piece] == ':');
}

static uint32_t selector_arguments(const char *selector) {
    uint32_t n = 0;
    for (; *selector; selector++) n += *selector == ':';
    return n;
}

/* Whether a failure can be told from the result, by the attribute or the default rule. */
static bool result_tells_error(Facts *f, CXCursor c, const Attrs *a) {
    CXType t = f->c.getCursorResultType(c);
    int k = f->c.getCanonicalType(t).kind;
    bool optional = (k == CXT_POINTER || k == CXT_BLOCK || is_object(f, t)) && f->c.Type_getNullability(t) != 0;
    if (a->error) {
        if (strcmp(a->error, "none") == 0) return false;
        return strcmp(a->error, "null_result") != 0 || optional;
    }
    return is_bool(f, t) || optional;
}

static void set_error(Facts *f, CXCursor c, Row *r, const Attrs *a, uint32_t count) {
    for (uint32_t i = count; i-- > 0; ) {
        CXType t = f->c.getCursorType(f->c.Cursor_getArgument(c, i));
        if (is_block(f, t)) continue;
        if (!is_error_out(f, t) || !result_tells_error(f, c, a)) return;
        r->f.flags |= SDK_FOREIGN_ERROR_PARAM;
        r->f.error_param = i;
        r->has_error = true;
        if (a->error) {
            if (strcmp(a->error, "nonnull_error") == 0) r->f.flags |= SDK_FOREIGN_ERROR_NONNULL;
            else if (strcmp(a->error, "zero_result") == 0) r->f.flags |= SDK_FOREIGN_ERROR_ZERO;
            else if (strcmp(a->error, "nonzero_result") == 0) r->f.flags |= SDK_FOREIGN_ERROR_NONZERO;
        }
        return;
    }
}

static bool is_handler_name(const char *s) {
    static const char *const names[] = { "completionHandler", "completion", "completionBlock", "reply", "replyTo" };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcmp(s, names[i]) == 0) return true;
        if (has_prefix(s, "with") && toupper((unsigned char)names[i][0]) == s[4] && strcmp(s + 5, names[i] + 1) == 0) return true;
    }
    return false;
}

static bool ends_like_handler(const char *s) {
    static const char *const ends[] = { "WithCompletion", "WithCompletionHandler", "WithCompletionBlock",
                                        "WithBlock", "WithReply", "WithReplyTo" };
    for (size_t i = 0; i < sizeof(ends) / sizeof(ends[0]); i++) if (has_suffix(s, ends[i])) return true;
    return false;
}

/* The last label of "name(a:b:)" or of a selector. */
static const char *last_label(Facts *f, const char *name) {
    const char *end = strrchr(name, ':');
    if (!end) return "";
    const char *start = end;
    while (start > name && start[-1] != ':' && start[-1] != '(') start--;
    return arena_copy_bytes(&f->arena, start, (size_t)(end - start));
}

static bool names_a_handler(Facts *f, CXCursor param, const char *selector, const Attrs *a) {
    const char *label = last_label(f, a->swift_name ? a->swift_name : selector);
    if (a->async_name || is_handler_name(label) || ends_like_handler(label)) return true;
    return is_handler_name(take(f, f->c.getCursorSpelling(param)));
}

static bool is_nserror_ptr(Facts *f, CXType t) {
    CXType c = f->c.getCanonicalType(t);
    if (c.kind != CXT_OBJECT_POINTER) return false;
    CXType pt = f->c.getCanonicalType(f->c.getPointeeType(c));
    if (pt.kind != CXT_INTERFACE) return false;
    const char *s = take(f, f->c.getTypeSpelling(pt));
    return strcmp(s, "NSError") == 0;
}

static bool is_bool_flag_arg(Facts *f, CXType t) {
    CXType c = f->c.getCanonicalType(t);
    return c.kind == CXT_BOOL || c.kind == CXT_SCHAR || c.kind == CXT_CHAR_S ||
           c.kind == CXT_UCHAR || c.kind == CXT_CHAR_U;
}

static void set_handler(Facts *f, CXCursor c, Row *r, const Attrs *a, const char *selector, uint32_t count) {
    if (a->handler < 0 || !count || (r->f.flags & SDK_FOREIGN_FACTORY) || in_init_family(selector)) return;
    uint32_t i = a->handler ? (uint32_t)a->handler - 1 : count - 1;
    if (i >= count) return;
    CXCursor param = f->c.Cursor_getArgument(c, i);
    CXType t = f->c.getCanonicalType(f->c.getCursorType(param));
    if (t.kind != CXT_BLOCK) return;
    if (!a->handler && !names_a_handler(f, param, selector, a)) return;
    bool nonvoid_ret = f->c.getCanonicalType(f->c.getCursorResultType(c)).kind != CXT_VOID;
    if (!a->handler && nonvoid_ret) return;
    if (f->c.getCanonicalType(f->c.getResultType(f->c.getPointeeType(t))).kind != CXT_VOID) return;
    r->f.flags |= SDK_FOREIGN_ASYNC_OF_HANDLER;
    r->f.handler_param = i;
    r->has_handler = true;
    /* Combined NSError** + completionHandler or non-void sync return on async method: refuse cleanly. */
    if (r->has_error || nonvoid_ret) {
        r->f.flags |= SDK_FOREIGN_HANDLER_UNSUPPORTED;
        return;
    }
    CXType fn = f->c.getPointeeType(t);
    int nargs = f->c.getNumArgTypes(fn);
    int err_count = 0, err_idx = -1;
    for (int k = 0; k < nargs; k++) {
        if (is_nserror_ptr(f, f->c.getArgType(fn, (unsigned)k))) {
            err_idx = k;
            err_count++;
        }
    }
    if (err_count == 1) {
        if (err_idx == 0 && nargs >= 2) r->f.flags |= SDK_FOREIGN_HANDLER_ERR_FIRST;
        else if (err_idx != nargs - 1) {
            r->f.flags |= SDK_FOREIGN_HANDLER_UNSUPPORTED;
            return;
        }
    }
    if (a->async_error_kind == 3) {
        r->f.flags |= SDK_FOREIGN_HANDLER_UNSUPPORTED;
        return;
    }
    if (a->async_error_kind == 1 || a->async_error_kind == 2) {
        /* Parameter index in swift_async_error is 1-based; 0 is ignored by Swift's importer. */
        if (a->async_error_arg == 0) return;
        int flag_idx = a->async_error_arg - 1;
        bool ok = nargs >= 2 && err_count == 1 && flag_idx >= 0 && flag_idx < nargs &&
                  flag_idx != err_idx && is_bool_flag_arg(f, f->c.getArgType(fn, (unsigned)flag_idx));
        if (ok) {
            r->f.flags |= SDK_FOREIGN_HANDLER_FLAG_BOOL | SDK_FOREIGN_HANDLER_FLAG_NARG;
            r->f.error_param = (uint32_t)flag_idx;
            if (a->async_error_kind == 2) r->f.flags |= SDK_FOREIGN_HANDLER_FLAG_TRUE;
        } else {
            r->f.flags |= SDK_FOREIGN_HANDLER_UNSUPPORTED;
        }
    }
}

/* An init of the @interface itself takes the place of the inherited one, seen or not. One in a category does not, and
 * neither does one that comes after a factory with its name. */
static bool hides_inherited(const Container *k, uint32_t method) {
    const Method *m = &k->methods[method];
    if (!k->class.len || m->is_class || !in_init_family(m->selector)) return false;
    for (uint32_t i = 0; i < method; i++)
        if (k->methods[i].is_class && is_init_name(k->class, k->methods[i].selector, m->selector)) return false;
    return true;
}

static void add_method(Facts *f, const Method *m, bool hides) {
    CXCursor c = m->c;
    const char *usr = usr_of(f, c);
    if (!*usr) return;
    Attrs a = attributes(f, c);
    int count = f->c.Cursor_getNumArguments(c);
    Row *r = row(f, usr, SDK_FOREIGN_OBJC_METHOD);
    r->f.selector = m->selector;
    r->f.encoding = take(f, f->c.getDeclObjCTypeEncoding(c));
    r->f.c_type = type_text(f, f->c.getCursorResultType(c));
    if (is_retained(f, c, &a, m->selector)) r->f.flags |= SDK_FOREIGN_RETAINED;
    if (is_pointer(f, f->c.getCursorResultType(c))) set_inner_pointer(r, a.set);
    if (a.set & A_CONSUMES_SELF) r->f.flags |= SDK_FOREIGN_CONSUMES_SELF;
    if (a.set & A_DESIGNATED) r->f.flags |= SDK_FOREIGN_DESIGNATED;
    if (hides) r->f.flags |= SDK_FOREIGN_HIDES;
    if (f->c.Cursor_isObjCOptional(c)) r->f.flags |= SDK_FOREIGN_OPTIONAL_REQ;
    if (f->c.Cursor_isVariadic(c)) r->f.flags |= SDK_FOREIGN_UNPROTOTYPED_CALL;
    if (m->is_class && is_factory(f, c, usr, m->selector, &a)) r->f.flags |= SDK_FOREIGN_FACTORY;
    if (count <= 0 || (uint32_t)count != selector_arguments(m->selector)) return;
    set_noescape_params(f, c, r, count);
    set_error(f, c, r, &a, (uint32_t)count);
    set_handler(f, c, r, &a, m->selector, (uint32_t)count);
}

static int visit_superclass(CXCursor c, CXCursor parent, void *data) {
    (void)parent;
    if (c.kind != CX_SUPERCLASS) return CX_CONTINUE;
    *(CXCursor *)data = c;
    return CX_BREAK;
}

static void add_container_row(Facts *f, CXCursor c, const char *usr) {
    Attrs a = attributes(f, c);
    bool is_class = c.kind == CX_INTERFACE;
    Row *r = row(f, usr, is_class ? SDK_FOREIGN_OBJC_CLASS : SDK_FOREIGN_OBJC_PROTOCOL);
    r->f.c_name = a.runtime_name ? a.runtime_name : take(f, f->c.getCursorSpelling(c));
    if (a.set & A_WEAK) r->f.flags |= SDK_FOREIGN_WEAK_IMPORT;
    if (a.set & A_MISSING_INITS) r->f.flags |= SDK_FOREIGN_MISSING_INITS;
    if (a.set & A_OBJC_MEMBERS) r->f.flags |= SDK_FOREIGN_OBJC_MEMBERS;
    CXCursor super = { 0 };
    if (is_class) f->c.visitChildren(c, visit_superclass, &super);
    if (super.kind == CX_SUPERCLASS) r->f.c_type = take(f, f->c.getCursorSpelling(super));   /* its name in C */
}

/* The getter of a property that NSObject has as a method, such as `zone`, is imported as a method. */
static bool is_root_method(Facts *f, const Method *m) {
    return !m->is_class && sdk_map_get(&f->root_methods, sv_from_cstr(m->selector), NULL);
}

static void index_root_methods(Facts *f) {
    for (uint32_t i = 0; i < f->top_count; i++) {
        CXCursor c = f->tops[i].c;
        if (c.kind != CX_INTERFACE && c.kind != CX_PROTOCOL) continue;
        if (strcmp(take(f, f->c.getCursorSpelling(c)), "NSObject") != 0) continue;
        Container k = { .f = f };
        f->c.visitChildren(c, visit_container, &k);
        index_container(&k);
        for (uint32_t j = 0; j < k.method_count; j++)
            if (!k.methods[j].is_class && !sdk_map_get(&k.prop_places, place_key(f, k.methods[j].pos), NULL))
                sdk_map_put(&f->root_methods, sv_from_cstr(k.methods[j].selector), 1);
        sdk_map_free(&k.by_name);
        sdk_map_free(&k.prop_places);
        free(k.methods);
        free(k.props);
    }
}

static void add_container(Facts *f, CXCursor c) {
    const char *usr = c.kind == CX_CATEGORY ? "" : usr_of(f, c);
    if (*usr) add_container_row(f, c, usr);
    else f->skipped[c.kind]++;
    Container k = { .f = f };
    if (c.kind == CX_INTERFACE) k.class = sv_from_cstr(take(f, f->c.getCursorSpelling(c)));
    f->c.visitChildren(c, visit_container, &k);
    index_container(&k);
    for (uint32_t i = 0; i < k.prop_count; i++) add_property(&k, k.props[i]);
    for (uint32_t i = 0; i < k.method_count; i++)
        if (!sdk_map_get(&k.prop_places, place_key(f, k.methods[i].pos), NULL) || is_root_method(f, &k.methods[i]))
            add_method(f, &k.methods[i], hides_inherited(&k, i));
    sdk_map_free(&k.by_name);
    sdk_map_free(&k.prop_places);
    free(k.methods);
    free(k.props);
}

/* ---- Macros ---- */


static size_t token_end(const char *p, size_t n, size_t i, char *kind) {
    static const char *const pairs = "<<>>&&||==!=<=>=";
    size_t start = i;
    unsigned char ch = (unsigned char)p[i];
    if (isalpha(ch) || ch == '_') {
        while (i < n && (isalnum((unsigned char)p[i]) || p[i] == '_')) i++;
        *kind = 'i';
    } else if (isdigit(ch) || (ch == '.' && i + 1 < n && isdigit((unsigned char)p[i + 1]))) {
        while (i < n && (isalnum((unsigned char)p[i]) || p[i] == '_' || p[i] == '.' ||
               ((p[i] == '+' || p[i] == '-') && strchr("eEpP", p[i - 1]) &&
                (strchr("pP", p[i - 1]) || !(p[start] == '0' && (p[start + 1] | 32) == 'x'))))) i++;
        *kind = 'n';
    } else if (ch == '"' || ch == '\'') {
        for (i++; i < n && p[i] != (char)ch; i++) if (p[i] == '\\') i++;
        i = i < n ? i + 1 : n;
        *kind = ch == '"' ? 's' : 'c';
    } else {
        *kind = 'p';
        i++;
        if (i < n) for (const char *q = pairs; *q; q += 2) if (q[0] == p[i - 1] && q[1] == p[i]) { i++; break; }
    }
    return i;
}

/* The tokens of a macro's replacement, at most `max`; -1 when it has more or takes arguments. */
static int macro_tokens(Facts *f, uint32_t top, Token *out, int max) {
    CXCursor c = f->tops[top].c;
    if (f->c.Cursor_isMacroFunctionLike(c) || f->c.Cursor_isMacroBuiltin(c)) return -1;
    CXSourceRange r = f->c.getCursorExtent(c);
    CXFile file = NULL;
    unsigned from = 0, to = 0;
    size_t size = 0;
    f->c.getFileLocation(f->c.getRangeStart(r), &file, NULL, NULL, &from);
    f->c.getFileLocation(f->c.getRangeEnd(r), NULL, NULL, NULL, &to);
    const char *p = file ? contents(f, file, &size) : NULL;
    if (!p || to > size || from >= to) return -1;
    size_t i = from;
    while (i < to && (isalnum((unsigned char)p[i]) || p[i] == '_')) i++;
    int n = 0;
    while (i < to) {
        if (isspace((unsigned char)p[i]) || (p[i] == '\\' && i + 1 < to && (p[i + 1] == '\n' || p[i + 1] == '\r'))) { i++; continue; }
        if (p[i] == '/' && i + 1 < to && p[i + 1] == '*') {
            const char *end = memmem(p + i + 2, to - i - 2, "*/", 2);
            if (!end) break;
            i = (size_t)(end - p) + 2;
            continue;
        }
        if (p[i] == '/' && i + 1 < to && p[i + 1] == '/') break;
        if (n == max) return -1;
        size_t end = token_end(p, to, i, &out[n].kind);
        out[n++].text = sv_make(p + i, (uint32_t)(end - i));
        i = end;
    }
    return n;
}

static bool is_token(const Token *t, const char *text) { return sv_eq_cstr(t->text, text); }

static bool macro_shape(Facts *f, uint32_t top, int depth, StrView *literal);

static bool is_operand(Facts *f, const Token *t, int depth) {
    uint32_t macro = 0;
    if (t->kind != 'i') return t->kind == 'n';
    if (sdk_map_get(&f->macros, t->text, &macro)) return macro_shape(f, macro, depth + 1, NULL);
    return sdk_map_get(&f->predefined, t->text, NULL);
}

static bool is_infix(const Token *t) {
    static const char *const ops[] = { "+", "-", "*", "/", "<<", ">>", "|", "&", "^", "||", "&&", "==", ">", ">=", "<", "<=" };
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) if (is_token(t, ops[i])) return true;
    return false;
}

/* The replacements that the stock importer turns into a constant. The value comes from clang; for a
 * string, `literal` is its text without parentheses, which libclang does not look through. */
static bool macro_shape(Facts *f, uint32_t top, int depth, StrView *literal) {
    Token storage[16], *t = storage;
    int n = depth < 32 ? macro_tokens(f, top, storage, 16) : -1;
    if (n > 2 && is_token(&t[0], "(") && is_token(&t[n - 1], ")")) { t++; n -= 2; }
    if (n > 3 && is_token(&t[0], "(") && t[1].kind == 'i' && is_token(&t[2], ")")) { t += 3; n -= 3; }
    uint32_t next = 0;
    if (n == 1 && t[0].kind == 'i') {
        if (sdk_map_get(&f->macros, t[0].text, &next)) return next != top && macro_shape(f, next, depth + 1, literal);
        return sdk_map_get(&f->predefined, t[0].text, NULL);
    }
    if (n > 0 && literal && (t[0].kind == 's' || is_token(&t[0], "@") || is_token(&t[0], "CFSTR")))
        *literal = sv_make(t[0].text.ptr, (uint32_t)(t[n - 1].text.ptr + t[n - 1].text.len - t[0].text.ptr));
    if (n == 1) return t[0].kind == 'n' || t[0].kind == 's';
    if (n == 2 && t[1].kind == 'n') return is_token(&t[0], "-") || is_token(&t[0], "~");
    if (n == 2) return is_token(&t[0], "@") && t[1].kind == 's';
    if (n == 3) return is_infix(&t[1]) && is_operand(f, &t[0], depth) && is_operand(f, &t[2], depth);
    return n == 4 && is_token(&t[0], "CFSTR") && is_token(&t[1], "(") && t[2].kind == 's' && is_token(&t[3], ")");
}

typedef struct Macros {
    Facts *f;
    uint32_t *tops;              /* by line */
    uint32_t count, cap;
    bool *bad;                   /* line has an error */
    uint32_t taken;
} Macros;

/* Imports of every submodule that has a declaration: names in explicit ones are hidden otherwise.
 * The pragma does not expand macros: `errno` is the name of a submodule and of a macro. */
static uint32_t write_imports(Facts *f, FILE *out, bool log_submodules) {
    SdkMap seen = { 0 };
    CXFile last = NULL;
    uint32_t lines = 1;
    if (has_prefix(f->module, "_Swift")) { fputs("#pragma clang module import SwiftShims\n", out); lines++; }
    fprintf(out, "#pragma clang module import %s\n", f->module);
    for (uint32_t i = 0; i < f->top_count; i++) {
        CXFile file = NULL;
        if (f->tops[i].owner != f->self) continue;
        f->c.getFileLocation(f->c.getCursorLocation(f->tops[i].c), &file, NULL, NULL, NULL);
        if (!file || file == last) continue;
        last = file;
        CXModule m = f->c.getModuleForFile(f->tu, file);
        const char *name = m ? take(f, f->c.Module_getFullName(m)) : f->module;
        if (strcmp(name, f->module) == 0 || sdk_map_get(&seen, sv_from_cstr(name), NULL)) continue;
        sdk_map_put(&seen, sv_from_cstr(name), 1);
        fprintf(out, "#pragma clang module import %s\n", name);
        if (log_submodules) report(f, "submodule", name, "");
        lines++;
    }
    sdk_map_free(&seen);
    return lines;
}

static int visit_macro_variable(CXCursor c, CXCursor parent, void *data) {
    (void)parent;
    Macros *m = data;
    Facts *f = m->f;
    if (c.kind != CX_VAR) return CX_CONTINUE;
    CXString s = f->c.getCursorSpelling(c);
    const char *name = f->c.getCString(s);
    uint32_t i = name && has_prefix(name, "facts_macro_") ? (uint32_t)strtoul(name + 12, NULL, 10) : UINT32_MAX;
    f->c.disposeString(s);
    if (i >= m->count || m->bad[i]) return CX_CONTINUE;
    CXCursor macro = f->tops[m->tops[i]].c;
    Row *r = row(f, take(f, f->c.getCursorUSR(macro)), SDK_FOREIGN_CONSTANT);
    r->f.c_name = take(f, f->c.getCursorSpelling(macro));
    set_type(f, r, f->c.getCursorType(c));
    set_value(f, r, c);
    if (!r->f.value_kind) report(f, "macro", r->f.c_name, "no constant value");
    m->taken++;
    return CX_CONTINUE;
}

static void mark_bad_macros(Macros *m, CXTranslationUnit tu, unsigned first_line) {
    Facts *f = m->f;
    for (unsigned i = 0, n = f->c.getNumDiagnostics(tu); i < n; i++) {
        CXDiagnostic d = f->c.getDiagnostic(tu, i);
        unsigned line = 0;
        if (f->c.getDiagnosticSeverity(d) >= 3) {
            f->c.getFileLocation(f->c.getDiagnosticLocation(d), NULL, &line, NULL, NULL);
            if (line >= first_line && line - first_line < m->count) m->bad[line - first_line] = true;
        }
        f->c.disposeDiagnostic(d);
    }
}

/* A second file imports the module with all its submodules and has one variable for each macro. */
static bool add_macros(Facts *f, const SdkExtract *x) {
    Macros m = { .f = f };
    char *text = NULL;
    size_t size = 0;
    FILE *out = open_memstream(&text, &size);
    if (!out) return fail(f, "out of memory", "");
    unsigned line = write_imports(f, out, true) + 1;
    for (uint32_t i = 0; i < f->top_count; i++) {
        if (f->tops[i].owner != f->self || f->tops[i].c.kind != CX_MACRO_DEFINITION) continue;
        const char *name = take(f, f->c.getCursorSpelling(f->tops[i].c));
        uint32_t last = 0;
        sdk_map_get(&f->macros, sv_from_cstr(name), &last);
        if (last != i || !macro_shape(f, i, 0, NULL)) { f->skipped[CX_MACRO_DEFINITION]++; continue; }
        m.tops = grow_to(m.tops, &m.cap, m.count + 1, sizeof(*m.tops));
        m.tops[m.count++] = i;
    }
    for (uint32_t i = 0; i < m.count; i++) {
        const char *name = take(f, f->c.getCursorSpelling(f->tops[m.tops[i]].c));
        StrView text = sv_from_cstr(name);
        macro_shape(f, m.tops[i], 0, &text);
        fprintf(out, "static __auto_type facts_macro_%u = %.*s; enum { facts_use_%u = sizeof(%s) };\n", i, (int)text.len, text.ptr, i, name);
    }
    fclose(out);
    m.bad = calloc(m.count + 1, sizeof(*m.bad));
    if (!m.bad) { fprintf(stderr, "sdk facts: out of memory\n"); exit(2); }
    CXTranslationUnit tu = m.count ? parse(f, x, text, size) : NULL;
    bool ok = !m.count || tu;
    if (tu) {
        mark_bad_macros(&m, tu, line);
        f->c.visitChildren(f->c.getTranslationUnitCursor(tu), visit_macro_variable, &m);
        f->c.disposeTranslationUnit(tu);
        for (uint32_t i = 0; i < m.count; i++)
            if (m.bad[i]) report(f, "macro", take(f, f->c.getCursorSpelling(f->tops[m.tops[i]].c)), "undefined later, or not an expression");
    }
    free(m.tops);
    free(m.bad);
    free(text);
    return ok || fail(f, "cannot read the macros", "");
}

/* By name; the module's own definition, the last one, wins over those of other modules. */
static void index_macros(Facts *f) {
    for (int own = 0; own < 2; own++)
        for (uint32_t i = 0; i < f->top_count; i++)
            if (f->tops[i].c.kind == CX_MACRO_DEFINITION && (f->tops[i].owner == f->self) == (own == 1))
                sdk_map_put(&f->macros, sv_from_cstr(take(f, f->c.getCursorSpelling(f->tops[i].c))), i);
}

/* ---- Initializer bytes of header-defined static const aggregates ---- */

static bool is_c_ident(const char *s) {
    if (!s || (!isalpha((unsigned char)*s) && *s != '_')) return false;
    for (const char *p = s + 1; *p; p++)
        if (!isalnum((unsigned char)*p) && *p != '_') return false;
    return true;
}

static bool has_overlapping_reloc(const uint8_t *obj, size_t obj_size, const struct section_64 *sec,
                                  uint64_t off, uint64_t len) {
    if (!sec->nreloc) return false;
    uint64_t bytes = (uint64_t)sec->nreloc * sizeof(struct relocation_info);
    if (sec->reloff > obj_size || bytes > obj_size - sec->reloff) return true;
    const struct relocation_info *rels = (const struct relocation_info *)(const void *)(obj + sec->reloff);
    for (uint32_t i = 0; i < sec->nreloc; i++) {
        uint64_t raddr = (uint32_t)rels[i].r_address;
        uint64_t rlen = 1ull << rels[i].r_length;
        if (raddr < off + len && raddr + rlen > off) return true;
    }
    return false;
}

static void read_aggregate_object(Facts *f, const uint8_t *obj, size_t obj_size,
                                  const uint32_t *cands, uint32_t cand_count) {
    if (obj_size < sizeof(struct mach_header_64)) return;
    const struct mach_header_64 *mh = (const struct mach_header_64 *)(const void *)obj;
    if (mh->magic != MH_MAGIC_64 || mh->filetype != MH_OBJECT) return;
    if (mh->sizeofcmds > obj_size - sizeof(*mh)) return;
    const struct section_64 **secs = NULL;
    uint32_t nsecs = 0, sec_cap = 0;
    const struct symtab_command *st = NULL;
    size_t pos = sizeof(*mh), end = sizeof(*mh) + mh->sizeofcmds;
    for (uint32_t i = 0; i < mh->ncmds && pos + sizeof(struct load_command) <= end; i++) {
        const struct load_command *lc = (const struct load_command *)(const void *)(obj + pos);
        if (lc->cmdsize < sizeof(*lc) || lc->cmdsize > end - pos) break;
        if (lc->cmd == LC_SEGMENT_64 && lc->cmdsize >= sizeof(struct segment_command_64)) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)(const void *)lc;
            uint64_t need = sizeof(*seg) + (uint64_t)seg->nsects * sizeof(struct section_64);
            if (need <= lc->cmdsize) {
                const struct section_64 *s = (const struct section_64 *)(const void *)(seg + 1);
                secs = grow_to(secs, &sec_cap, nsecs + seg->nsects, sizeof(*secs));
                for (uint32_t j = 0; j < seg->nsects; j++) secs[nsecs++] = &s[j];
            }
        } else if (lc->cmd == LC_SYMTAB && lc->cmdsize >= sizeof(struct symtab_command)) {
            st = (const struct symtab_command *)(const void *)lc;
        }
        pos += lc->cmdsize;
    }
    if (!st || st->symoff > obj_size || (uint64_t)st->nsyms * sizeof(struct nlist_64) > obj_size - st->symoff ||
        st->stroff > obj_size || st->strsize > obj_size - st->stroff) {
        free(secs);
        return;
    }
    const struct nlist_64 *syms = (const struct nlist_64 *)(const void *)(obj + st->symoff);
    const char *strs = (const char *)(obj + st->stroff);
    static const char prefix[] = "___rf_p_";
    static const char hex[] = "0123456789abcdef";
    for (uint32_t i = 0; i < st->nsyms; i++) {
        const struct nlist_64 *ps = &syms[i];
        if ((ps->n_type & N_TYPE) != N_SECT || ps->n_sect == 0 || ps->n_sect > nsecs) continue;
        if (ps->n_un.n_strx >= st->strsize) continue;
        const char *name = strs + ps->n_un.n_strx;
        size_t max_len = st->strsize - ps->n_un.n_strx;
        if (!memchr(name, 0, max_len) || !has_prefix(name, prefix)) continue;
        char *tail = NULL;
        unsigned long idx = strtoul(name + sizeof(prefix) - 1, &tail, 10);
        if (!tail || *tail != 0 || idx >= cand_count) continue;
        Row *r = &f->rows[cands[idx]];
        const struct section_64 *psec = secs[ps->n_sect - 1];
        if (ps->n_value < psec->addr) continue;
        uint64_t poff = ps->n_value - psec->addr;
        uint64_t rbytes = (uint64_t)psec->nreloc * sizeof(struct relocation_info);
        if (psec->reloff > obj_size || rbytes > obj_size - psec->reloff) continue;
        const struct relocation_info *rels = (const struct relocation_info *)(const void *)(obj + psec->reloff);
        uint32_t target_idx = UINT32_MAX;
        for (uint32_t j = 0; j < psec->nreloc; j++) {
            if ((uint64_t)(uint32_t)rels[j].r_address == poff && rels[j].r_extern == 1 && rels[j].r_length == 3) {
                target_idx = rels[j].r_symbolnum;
                break;
            }
        }
        if (target_idx >= st->nsyms) continue;
        const struct nlist_64 *ts = &syms[target_idx];
        if ((ts->n_type & N_TYPE) != N_SECT || ts->n_sect == 0 || ts->n_sect > nsecs) continue;
        const struct section_64 *tsec = secs[ts->n_sect - 1];
        uint32_t stype = tsec->flags & SECTION_TYPE;
        if (stype == S_ZEROFILL || stype == S_GB_ZEROFILL || ts->n_value < tsec->addr) continue;
        uint64_t toff = ts->n_value - tsec->addr, sz = r->f.size;
        if (toff > tsec->size || sz > tsec->size - toff ||
            tsec->offset > obj_size || toff + sz > obj_size - tsec->offset) continue;
        if (has_overlapping_reloc(obj, obj_size, tsec, toff, sz)) {
            report(f, "constant", r->f.c_name, "initializer contains relocations");
            continue;
        }
        const uint8_t *raw = obj + tsec->offset + toff;
        char *out = arena_alloc(&f->arena, (size_t)sz * 2 + 1, 1);
        for (uint64_t k = 0; k < sz; k++) {
            out[2 * k] = hex[raw[k] >> 4];
            out[2 * k + 1] = hex[raw[k] & 15];
        }
        out[2 * sz] = 0;
        r->f.str_value = out;
        r->f.value_kind = 4;
    }
    free(secs);
}

static void add_aggregates(Facts *f, const SdkExtract *x) {
    uint32_t *cands = NULL, count = 0, cap = 0;
    for (uint32_t i = 0; i < f->row_count; i++) {
        const Row *r = &f->rows[i];
        if (r->f.kind != SDK_FOREIGN_GLOBAL || !(r->f.flags & SDK_FOREIGN_INLINE_ONLY) || r->f.value_kind != 0)
            continue;
        if (!r->has_size || r->f.size == 0 || r->f.size > 4096 || !is_c_ident(r->f.c_name)) continue;
        cands = grow_to(cands, &cap, count + 1, sizeof(*cands));
        cands[count++] = i;
    }
    if (!count) return;
    char dir[] = "/tmp/facts_agg_XXXXXX";
    if (!mkdtemp(dir)) { free(cands); return; }
    const char *src_path = concat(f, dir, "/agg.m");
    const char *obj_path = concat(f, dir, "/agg.o");
    FILE *src = fopen(src_path, "w");
    bool ok = src != NULL;
    if (ok) {
        write_imports(f, src, false);
        for (uint32_t i = 0; i < count; i++)
            fprintf(src, "const void *const __rf_p_%u = &%s;\n", i, f->rows[cands[i]].f.c_name);
        if (fclose(src) != 0) ok = false;
    }
    if (ok) {
        const char *clang = concat(f, x->toolchain_bin, "/clang");
        const char *args[72];
        int argc = 0;
        args[argc++] = clang;
        argc += facts_clang_args(f, x, args + argc);
        args[argc++] = "-c";
        args[argc++] = src_path;
        args[argc++] = "-o";
        args[argc++] = obj_path;
        args[argc] = NULL;
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
        pid_t child = 0;
        int rc = posix_spawnp(&child, clang, &fa, NULL, (char *const *)(uintptr_t)args, environ);
        posix_spawn_file_actions_destroy(&fa);
        int status = 0;
        ok = rc == 0;
        if (ok) {
            while (waitpid(child, &status, 0) < 0)
                if (errno != EINTR) { ok = false; break; }
            ok = ok && WIFEXITED(status) && WEXITSTATUS(status) == 0;
        }
        if (!ok) report(f, "constant", f->module, "clang could not emit object for aggregate constants");
    }
    if (ok) {
        int fd = open(obj_path, O_RDONLY);
        struct stat st;
        if (fd >= 0 && fstat(fd, &st) == 0 && st.st_size > 0) {
            size_t sz = (size_t)st.st_size;
            uint8_t *buf = malloc(sz);
            if (buf) {
                size_t got = 0;
                while (got < sz) {
                    ssize_t n = read(fd, buf + got, sz - got);
                    if (n <= 0) { if (n < 0 && errno == EINTR) continue; break; }
                    got += (size_t)n;
                }
                if (got == sz) read_aggregate_object(f, buf, sz, cands, count);
                free(buf);
            }
        }
        if (fd >= 0) close(fd);
    }
    unlink(src_path);
    unlink(obj_path);
    rmdir(dir);
    free(cands);
}

/* ---- The whole module ---- */

/* `@compatibility_alias New Old;` has no cursor kind of its own: a typedef whose type is the old class. */
static bool add_alias(Facts *f, CXCursor c) {
    static const char word[] = "@compatibility_alias";
    CXSourceRange r = f->c.getCursorExtent(c);
    CXFile file = NULL;
    unsigned from = 0;
    size_t size = 0;
    StrView names[2];
    f->c.getFileLocation(f->c.getRangeStart(r), &file, NULL, NULL, &from);
    const char *p = file ? contents(f, file, &size) : NULL;
    size_t n = sizeof(word) - 1, i = from + n;
    if (c.kind != 1 || !p || i >= size || memcmp(p + from, word, n) != 0) return false;
    for (int k = 0; k < 2; k++) {
        while (i < size && isspace((unsigned char)p[i])) i++;
        size_t start = i;
        while (i < size && (isalnum((unsigned char)p[i]) || p[i] == '_')) i++;
        if (i == start) return false;
        names[k] = sv_make(p + start, (uint32_t)(i - start));
    }
    const char *name = arena_copy_bytes(&f->arena, names[0].ptr, names[0].len);
    Row *row_ = row(f, concat(f, "c:@", name), SDK_FOREIGN_TYPEDEF);
    row_->f.c_name = name;
    row_->f.c_type = arena_copy_bytes(&f->arena, names[1].ptr, names[1].len);
    return true;
}

static void add_top(Facts *f, CXCursor c) {
    if (add_alias(f, c)) return;
    if (c.kind == CX_INTERFACE || c.kind == CX_PROTOCOL || c.kind == CX_CATEGORY) { add_container(f, c); return; }
    bool tag = c.kind == CX_STRUCT || c.kind == CX_UNION || c.kind == CX_ENUM;
    if (!tag && c.kind != CX_TYPEDEF && c.kind != CX_FUNCTION && c.kind != CX_VAR) { f->skipped[c.kind < 600 ? c.kind : 599]++; return; }
    if (belongs_elsewhere(f, c)) return;
    const char *usr = usr_of(f, c);
    if (!*usr) return;
    if (tag) add_tag(f, c, usr);
    else if (c.kind == CX_TYPEDEF) add_typedef(f, c, usr);
    else if (c.kind == CX_FUNCTION) add_function(f, c, usr);
    else add_variable(f, c, usr);
}

static bool collect(Facts *f, const SdkExtract *x) {
    /* The shims for overlays use names of the standard library's shims, which the importer has loaded by then. */
    const char *first = has_prefix(f->module, "_Swift") ? "@import SwiftShims;\n" : "";
    const char *text = concat(f, concat(f, concat(f, first, "@import "), f->module), ";\n");
    f->index = f->c.createIndex(0, 0);
    f->tu = parse(f, x, text, strlen(text));
    if (!f->tu) return fail(f, "cannot parse", "");
    if (has_errors(f)) return false;
    f->self = module_number(f, f->module);
    f->c.visitChildren(f->c.getTranslationUnitCursor(f->tu), collect_top, f);
    place_all(f);
    index_macros(f);
    index_root_methods(f);
    for (uint32_t i = 0; i < f->top_count; i++)
        if (f->tops[i].owner == f->self && f->tops[i].c.kind != CX_MACRO_DEFINITION) add_top(f, f->tops[i].c);
    if (strcmp(f->module, "ObjectiveC") == 0)     /* the headers only say `@class Protocol` */
        row(f, "c:objc(cs)Protocol", SDK_FOREIGN_OBJC_CLASS)->f.c_name = "Protocol";
    if (!add_macros(f, x)) return false;
    add_aggregates(f, x);
    finish_enums(f);
    pair_accessors(f);
    return true;
}

static int by_usr(const void *a, const void *b) { return strcmp(((const Row *)a)->usr, ((const Row *)b)->usr); }

static void number(FILE *o, bool known, uint32_t v) {
    if (known) fprintf(o, "%u", v);
    fputc('\t', o);
}

static void write_row(FILE *o, const Row *r) {
    const SdkForeign *s = &r->f;
    sdk_tsv_write(o, r->usr, false);
    fprintf(o, "%d\t%u\t", (int)s->kind, s->flags);
    const char *text[] = { s->c_name, s->selector, s->setter, s->encoding, s->setter_encoding, s->c_type };
    for (size_t i = 0; i < sizeof(text) / sizeof(text[0]); i++) sdk_tsv_write(o, text[i], false);
    number(o, r->has_size, s->size);
    number(o, r->has_size, s->align);
    const bool names_self = (s->flags & SDK_FOREIGN_SELF_PARAM) != 0;
    number(o, r->has_offset || names_self, s->offset);
    number(o, (s->flags & SDK_FOREIGN_BITFIELD) != 0 || (names_self && s->setter && *s->setter), s->bits);
    if (s->value_kind == 1 && r->is_unsigned) fprintf(o, "%llu", (unsigned long long)s->int_value);
    else if (s->value_kind == 1) fprintf(o, "%lld", (long long)s->int_value);
    fputc('\t', o);
    if (s->value_kind == 2) fprintf(o, "%.17g", s->float_value);
    fputc('\t', o);
    sdk_tsv_write(o, s->value_kind == 3 || s->value_kind == 4 || s->kind == SDK_FOREIGN_OBJC_PROPERTY || s->kind == SDK_FOREIGN_ERROR_ENUM ? s->str_value : "", false);
    number(o, s->value_kind != 0, s->value_kind);
    number(o, r->has_error, s->error_param);
    number(o, r->has_handler, s->handler_param);
    sdk_tsv_write(o, s->c_body, false);
    sdk_tsv_write(o, s->c_params, false);
    sdk_tsv_write(o, r->fields, false);
    sdk_tsv_write(o, r->noescape_params, true);
}

static bool write_rows(Facts *f, const char *path) {
    char tail[32];
    snprintf(tail, sizeof(tail), ".tmp%d", (int)getpid());
    const char *temporary = concat(f, path, tail);
    FILE *o = fopen(temporary, "w");
    if (!o) return fail(f, "cannot write", temporary);
    fputs("#usr\tkind\tflags\tc_name\tselector\tsetter\tencoding\tsetter_encoding\tc_type\tsize\talign\toffset\tbits\t"
          "int_value\tfloat_value\tstr_value\tvalue_kind\terror_param\thandler_param\tc_body\tc_params\tstruct_fields\t"
          "noescape_params\n", o);
    qsort(f->rows, f->row_count, sizeof(*f->rows), by_usr);
    for (uint32_t i = 0; i < f->row_count; i++) write_row(o, &f->rows[i]);
    bool ok = !ferror(o);
    if (fclose(o) != 0) ok = false;
    if (ok && rename(temporary, path) == 0) return true;
    unlink(temporary);
    return fail(f, "cannot write", path);
}

static void report_skipped(Facts *f) {
    static const struct { int kind; const char *why; } known[] = {
        { CX_CATEGORY, "categories: their members have rows" }, { CX_IVAR, "instance variables: Swift does not see them" },
        { CX_MACRO_DEFINITION, "macros that are not constants" }, { 40, "forward declarations" },
        { 41, "forward declarations of protocols" }, { 42, "forward declarations of classes" },
        { 1, "empty declarations, static assertions and class aliases" },
    };
    char count[32], kind[48];
    for (int i = 0; i < 600; i++) {
        if (!f->skipped[i]) continue;
        const char *why = NULL;
        for (size_t j = 0; j < sizeof(known) / sizeof(known[0]); j++) if (known[j].kind == i) why = known[j].why;
        snprintf(count, sizeof(count), "%u", f->skipped[i]);
        snprintf(kind, sizeof(kind), "cursors of kind %d", i);
        report(f, "count", count, why ? why : kind);
    }
    snprintf(count, sizeof(count), "%u", f->no_usr);
    if (f->no_usr) report(f, "count", count, "declarations without USR");
}

static void close_facts(Facts *f) {
    if (f->tu) f->c.disposeTranslationUnit(f->tu);
    if (f->index) f->c.disposeIndex(f->index);
    if (f->report) fclose(f->report);
    SdkMap *maps[] = { &f->files, &f->modules, &f->usrs, &f->macros, &f->unnamed, &f->predefined, &f->root_methods,
                       &f->bridges, &f->mutable_bridges };
    for (size_t i = 0; i < sizeof(maps) / sizeof(maps[0]); i++) sdk_map_free(maps[i]);
    free(f->tops);
    free(f->rows);
    free(f->module_names);
    arena_free(&f->arena);
}

bool sdk_extract_facts(const SdkExtract *x, const char *module, char *err, size_t cap) {
    Facts f = { .module = module, .err = err, .err_cap = cap };
    arena_init(&f.arena, 1u << 20);
    const char *base = concat(&f, concat(&f, x->out, "/"), module);
    const char *report_path = concat(&f, base, ".facts.report.tsv");
    bool ok = load_library(&f, x);
    if (ok && !(f.report = fopen(report_path, "w"))) ok = fail(&f, "cannot write", report_path);
    const char *path = concat(&f, base, ".facts.tsv");
    if (ok) {
        fputs("#what\tname\twhy\n", f.report);
        ok = collect(&f, x) && write_rows(&f, path);
        report_skipped(&f);
        if (!ok) report(&f, "refused", module, err);
    }
    if (!ok) unlink(path);       /* never leave the rows of an earlier run */
    close_facts(&f);
    return ok;
}
