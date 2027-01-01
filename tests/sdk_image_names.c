/* sdk_image_names: does each mangled name of an SDK image fit its declaration?
 * usage: sdk_image_names [--list] <image>
 * A type: the name spells its module, the types around it and itself, and ends with its kind.
 * A member: the name starts with that of its type or of its module, and ends with its kind.
 * A name that an attribute gives is not checked, only counted. Status 1 when one does not fit.
 * Then: each name that is a symbol of a library, or the reason why no library has it. Status 1 when there is none.
 * --list: each name with its module, kind, declaration and a symbol that a library has for it or the reason
 * why there is none, for a comparison with what the stock demangler and the export lists say.
 * Links with sdk/{sdk_image,sdk_image_ast,sdk_build,sdk_demangle}.c and compiler/{arena,ast}.c. */
#include "../sdk/build_resolve.h"
#include "../sdk/sdk_demangle.h"

#include <stdlib.h>
#include <string.h>

typedef enum Result { FITS, BY_ATTRIBUTE, NO_PARENT, NOT_READ, WRONG_MODULE, WRONG_NAME, WRONG_KIND, RESULT_COUNT } Result;
static const char *const result_names[] = { "fit", "given by an attribute", "fit, type around it not known",
                                            "cannot be read", "wrong module", "wrong name", "wrong kind" };

typedef struct Check {
    SdkImage *img;
    Arena arena;
    uint32_t types[RESULT_COUNT], members[RESULT_COUNT];
    bool *named;                 /* per module: some declaration has a name */
    struct { const char *text; uint32_t with_name, without; } reasons[32];
    uint32_t reason_count;
} Check;

static const char *no_param(const void *context, uint32_t depth, uint32_t index) {
    (void)context; (void)depth; (void)index;
    return NULL;
}

static bool ends_with(const char *s, const char *end) {
    size_t n = strlen(s), k = strlen(end);
    return n >= k && !strcmp(s + n - k, end);
}

static bool ends_with_any(const char *s, const char *ends) {
    char end[8];
    for (size_t n; *ends; ends += n + (ends[n] == ' ')) {
        n = strcspn(ends, " ");
        snprintf(end, sizeof(end), "%.*s", (int)n, ends);
        if (ends_with(s, end)) return true;
    }
    return false;
}

/* A type may have moved here from another module, whose name its symbols keep. */
static bool moved_from(Check *c, SdkDeclId id, StrView module) {
    const AstDecl *ast = sdk_ast(c->img, id);
    for (uint32_t i = 0; ast && i < ast->attrs.count; i++) {
        StrView args = ast->attrs.items[i].raw_args;
        const char *q = args.len ? memchr(args.ptr, '"', args.len) : NULL;
        if (!sv_eq_cstr(attr_name(&ast->attrs.items[i]), "_originallyDefinedIn") || !q) continue;
        size_t left = (size_t)(args.ptr + args.len - q) - 1;
        if (left > module.len && !memcmp(q + 1, module.ptr, module.len) && q[1 + module.len] == '"') return true;
    }
    return false;
}

static Result module_fits(Check *c, SdkDeclId id, const SdkDecl *d, StrView module) {
    SdkModule m;
    if (sv_eq_cstr(module, "__C") || sv_eq_cstr(module, "__C_Synthesized"))
        return d->flags & SDK_DECL_FROM_CLANG ? FITS : WRONG_MODULE;
    if (!sdk_module(c->img, d->module, &m)) return WRONG_MODULE;
    if (sv_eq_cstr(module, m.abi_name) || sv_eq_cstr(module, m.name)) return FITS;
    if (!strcmp(m.name, "_Concurrency") && sv_eq_cstr(module, "Swift")) return FITS;   /* built with that name */
    return moved_from(c, id, module) ? FITS : WRONG_MODULE;
}

/* An error struct is named after the C enum with its codes, which is its member `Code`. */
static bool is_error_of(Check *c, const SdkDecl *d, StrView name) {
    SdkDecl m;
    SdkForeign f;
    for (uint32_t i = 0; i < d->members.count; i++) {
        SdkDeclId id = d->members.ids[i];
        if (!sdk_decl(c->img, id, &m) || strcmp(m.name, "Code") != 0 || !sdk_foreign(c->img, id, &f)) continue;
        const char *space = strrchr(f.c_name, ' ');
        if (sv_eq_cstr(name, space ? space + 1 : f.c_name)) return true;
    }
    return false;
}

/* Types of headers are not inside another type in their symbols, and have the name of C there. */
static Result path_fits(Check *c, SdkDeclId id, const AstType *t) {
    SdkDecl d;
    SdkForeign f;
    if (!sdk_decl(c->img, id, &d) || t->kind != TYPE_NAMED) return NOT_READ;
    const AstType *base = t->as.named.base;
    StrView name = t->as.named.name.name;
    if (!base) return NOT_READ;
    const bool top = base->kind == TYPE_NAMED && !base->as.named.base;
    if (top && sv_starts_with_cstr(base->as.named.name.name, "__C")) {
        if (!(d.flags & SDK_DECL_FROM_CLANG)) return WRONG_MODULE;
        if (!sdk_foreign(c->img, id, &f)) return NOT_READ;
        const char *space = strrchr(f.c_name, ' ');
        if (sv_eq_cstr(name, d.name) || sv_eq_cstr(name, space ? space + 1 : f.c_name)) return FITS;
        return sv_eq_cstr(base->as.named.name.name, "__C_Synthesized") && is_error_of(c, &d, name) ? FITS : WRONG_NAME;
    }
    if (!sv_eq_cstr(name, d.name)) return WRONG_NAME;
    if (d.nominal) return top ? WRONG_NAME : path_fits(c, d.nominal, base);
    if (d.parent) return NO_PARENT;
    return top ? module_fits(c, id, &d, base->as.named.name.name) : WRONG_NAME;
}

static const char *letters_of(const SdkDecl *d) {
    const bool foreign = d->flags & SDK_DECL_FROM_CLANG;
    switch (d->kind) {
        case DECL_CLASS: return foreign ? "C a" : "C";
        case DECL_ACTOR: return "C";
        case DECL_STRUCT: return foreign ? "V a" : "V";
        case DECL_ENUM: return foreign ? "V a O" : "O";       /* an enum of C has the letter of a struct */
        case DECL_PROTOCOL: return "P";
        case DECL_TYPEALIAS: return "a";
        case DECL_ASSOCIATEDTYPE: return "Qa";
        case DECL_MACRO: return "fm";
        case DECL_FUNC: return "F FZ";
        case DECL_INIT: return "fC fc";
        case DECL_DEINIT: return "fd fD";
        case DECL_SUBSCRIPT: return "ip ipZ";
        case DECL_VAR: case DECL_LET: return "vp vpZ";
        case DECL_ENUM_CASE: return "F FZ mF";
        default: return "";
    }
}

/* "$sSi": S and one letter, or "Sc" and one more; types and protocols of the standard library. */
static bool is_short(const char *mangled) {
    const char *p = mangled + 2;
    return p[0] == 'S' && (strlen(p) == 2 || (p[1] == 'c' && strlen(p) == 3));
}

static Result check_type(Check *c, SdkDeclId id, const SdkDecl *d, const char *mangled) {
    if (strncmp(mangled, "$s", 2) != 0) return NOT_READ;
    if (!is_short(mangled) && !ends_with_any(mangled, letters_of(d))) return WRONG_KIND;
    size_t n = strlen(mangled);
    char *type = arena_alloc(&c->arena, n + 4, 1);
    const bool protocol = d->kind == DECL_PROTOCOL;       /* read as the type of its values */
    snprintf(type, n + 4, "%.*s%sD", (int)(n - (protocol && !is_short(mangled))), mangled, protocol ? "_p" : "");
    const SdkParamNames params = { .name = no_param };
    const char *why = "";
    const AstType *t = sdk_demangle_type(&c->arena, sv_from_cstr(type), &params, &why);
    if (t && t->kind == TYPE_EXISTENTIAL) t = t->as.unary.inner;
    return t ? path_fits(c, id, t) : NOT_READ;
}

static bool has_symbol_attribute(Check *c, SdkDeclId id) {
    const AstDecl *ast = sdk_ast(c->img, id);
    for (uint32_t i = 0; ast && i < ast->attrs.count; i++) {
        StrView name = attr_name(&ast->attrs.items[i]);
        if (sv_eq_cstr(name, "_silgen_name") || sv_eq_cstr(name, "_cdecl") || sv_eq_cstr(name, "abi")) return true;
    }
    return false;
}

/* "$sS2ayxGycfc" is short for "$sSaSayxGycfc", "$sS2cEycfc" for "$sScEScEycfc". */
static bool starts_with_type(const char *mangled, const char *type) {
    size_t n = strlen(type);
    if (!strncmp(mangled, type, n)) return true;
    size_t digits = is_short(type) ? strspn(mangled + 3, "0123456789") : 0;
    return digits && !strncmp(mangled, "$sS", 3) && !strncmp(mangled + 3 + digits, type + 3, n - 3);
}

/* Is the shortened identifier after "$s" this name? "011_SwiftData_A2UI" is _SwiftData_SwiftUI. */
static bool is_shortened(Check *c, const char *mangled, const char *name) {
    const SdkParamNames params = { .name = no_param };
    const char *why;
    char type[256];
    if (!name) return false;
    for (size_t n = 3; n < 200 && mangled[n]; n++) {      /* as the module of a type X */
        snprintf(type, sizeof(type), "%.*s1XVD", (int)n, mangled);
        const AstType *t = sdk_demangle_type(&c->arena, sv_from_cstr(type), &params, &why);
        if (t && t->kind == TYPE_NAMED && sv_eq_cstr(t->as.named.name.name, "X") && t->as.named.base &&
            t->as.named.base->kind == TYPE_NAMED && sv_eq_cstr(t->as.named.base->as.named.name.name, name)) return true;
    }
    return false;
}

static Result check_member(Check *c, SdkDeclId id, const SdkDecl *d, const char *mangled) {
    if (has_symbol_attribute(c, id)) return BY_ATTRIBUTE;
    if (strncmp(mangled, "$s", 2) != 0) return NOT_READ;
    if (!ends_with_any(mangled, letters_of(d))) return WRONG_KIND;
    const char *of = d->nominal ? sdk_mangled(c->img, d->nominal) : NULL;
    if (of) return starts_with_type(mangled, of) ? FITS : WRONG_NAME;
    if (d->parent) return NO_PARENT;
    SdkModule m;
    if (mangled[2] == '0' && sdk_module(c->img, d->module, &m) && is_shortened(c, mangled, m.abi_name)) return FITS;
    char *end;
    size_t n = strtoul(mangled + 2, &end, 10);
    StrView module = n && strlen(end) > n ? sv_make(end, (uint32_t)n) : sv_from_cstr(mangled[2] == 's' ? "Swift" : "__C");
    return module_fits(c, id, d, module);
}

static bool is_type(AstDeclKind k) {
    return k == DECL_STRUCT || k == DECL_CLASS || k == DECL_ACTOR || k == DECL_ENUM || k == DECL_PROTOCOL;
}

static void check_decl(Check *c, SdkDeclId id) {
    SdkDecl d;
    SdkModule m;
    const char *mangled = sdk_mangled(c->img, id);
    if (!mangled || !sdk_decl(c->img, id, &d)) return;
    const bool type = is_type(d.kind);
    Result r = type ? check_type(c, id, &d, mangled) : check_member(c, id, &d, mangled);
    (type ? c->types : c->members)[r]++;
    const char *of = d.nominal ? sdk_mangled(c->img, d.nominal) : NULL;
    if (r > NO_PARENT)
        printf("%s\t%s\t%s\t%s\t%s\t%s\n", result_names[r], sdk_module(c->img, d.module, &m) ? m.name : "?",
               ast_decl_kind_name(d.kind), d.full_name, mangled, of ? of : "");
    arena_reset(&c->arena);
}

static bool has_attribute(Check *c, SdkDeclId id, const char *name) {
    const AstDecl *ast = sdk_ast(c->img, id);
    for (uint32_t i = 0; ast && i < ast->attrs.count; i++) if (sv_eq_cstr(attr_name(&ast->attrs.items[i]), name)) return true;
    return false;
}

/* Is it, or what it is in, of this kind? */
static bool around(const SdkImage *img, SdkDeclId id, uint32_t flag) {
    SdkDecl d;
    for (; id && sdk_decl(img, id, &d); id = d.parent) if (d.flags & flag) return true;
    return false;
}

/* Why no library exports it. "" when it should be there. */
static const char *reason(Check *c, SdkDeclId id, const SdkDecl *d) {
    SdkDecl n = {0};
    switch (d->kind) {
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE: case DECL_EXTENSION: case DECL_OPERATOR:
        case DECL_PRECEDENCEGROUP: case DECL_MACRO: return ast_decl_kind_name(d->kind);
        default: break;
    }
    if (d->flags & SDK_DECL_FROM_CLANG) return "header";
    if (d->flags & SDK_DECL_CLIENT_EMITTED) return "emitted by users";
    if (!c->named[d->module]) return "in a module that cannot be imported";
    if (has_symbol_attribute(c, id) || has_attribute(c, id, "_extern")) return "a C name";
    if (has_attribute(c, id, "_specialize")) return "specialization";
    if (d->flags & SDK_DECL_PROTOCOL_MEMBER) return "requirement";
    const bool fixed = d->nominal && sdk_decl(c->img, d->nominal, &n) && (n.flags & SDK_DECL_FIXED_LAYOUT);
    if (fixed && (d->kind == DECL_ENUM_CASE || (d->flags & SDK_DECL_STORED))) return "field or case";
    if (has_attribute(c, id, "_marker")) return "marker";
    if (has_attribute(c, id, "objc") || has_attribute(c, id, "NSManaged")) return "message";
    if (d->kind == DECL_ENUM_CASE && d->nominal && has_attribute(c, d->nominal, "objc")) return "message";
    if (d->mods & MOD_OVERRIDE) return "override";
    return around(c->img, id, SDK_DECL_UNAVAILABLE) ? "unavailable" : "";
}

static const char *any_symbol(const SdkImage *img, SdkDeclId id) {
    const char *symbol = NULL;
    for (int k = 0; k < SDK_SYM_KIND_COUNT && !symbol; k++)
        if (k != SDK_SYM_OPAQUE_UNDERLYING) symbol = sdk_symbol(img, id, (SdkSymbolKind)k);
    return symbol;
}

static void find_named_modules(Check *c) {
    SdkDecl d;
    c->named = calloc((size_t)sdk_module_count(c->img) + 1, sizeof(*c->named));
    if (!c->named) { fprintf(stderr, "sdk_image_names: out of memory\n"); exit(2); }
    for (uint32_t i = 1, n = sdk_decl_count(c->img); i <= n; i++)
        if (sdk_mangled(c->img, i) && sdk_decl(c->img, i, &d)) c->named[d.module] = true;
}

static void count_reason(Check *c, const char *text, bool with_name) {
    uint32_t i = 0;
    while (i < c->reason_count && strcmp(c->reasons[i].text, text) != 0) i++;
    if (i == sizeof(c->reasons) / sizeof(c->reasons[0])) { fprintf(stderr, "sdk_image_names: too many reasons\n"); exit(2); }
    if (i == c->reason_count) c->reasons[c->reason_count++].text = text;
    (*(with_name ? &c->reasons[i].with_name : &c->reasons[i].without))++;
}

/* How many have a name, no symbol and no reason. */
static uint32_t explain(Check *c) {
    SdkDecl d;
    SdkModule m;
    uint32_t left = 0;
    for (uint32_t i = 1, n = sdk_decl_count(c->img); i <= n; i++) {
        if (!sdk_decl(c->img, i, &d)) continue;
        const char *mangled = sdk_mangled(c->img, i), *why = any_symbol(c->img, i) ? "in a library" : reason(c, i, &d);
        count_reason(c, *why ? why : "NOT EXPLAINED", mangled != NULL);
        if (*why) continue;
        left += mangled != NULL;
        printf("not explained\t%s\t%s\t%s\t%s\n", sdk_module(c->img, d.module, &m) ? m.name : "?",
               ast_decl_kind_name(d.kind), d.full_name, mangled ? mangled : "");
    }
    for (uint32_t i = 0; i < c->reason_count; i++)
        printf("%s: %u with a name, %u without\n", c->reasons[i].text, c->reasons[i].with_name, c->reasons[i].without);
    return left;
}

static void list(Check *c) {
    SdkDecl d;
    SdkModule m;
    for (uint32_t i = 1, n = sdk_decl_count(c->img); i <= n; i++) {
        if (!sdk_decl(c->img, i, &d)) continue;
        const char *mangled = sdk_mangled(c->img, i), *symbol = any_symbol(c->img, i);
        printf("%s\t%s\t%s\t%s\t%s\t%s\n", sdk_module(c->img, d.module, &m) ? m.name : "?", ast_decl_kind_name(d.kind),
               d.full_name, mangled ? mangled : "", symbol ? symbol : "", symbol ? "" : reason(c, i, &d));
    }
}

static uint32_t report(const char *what, const uint32_t *count) {
    uint32_t wrong = 0;
    for (int r = 0; r < RESULT_COUNT; r++) {
        if (count[r]) printf("%s: %u %s\n", what, count[r], result_names[r]);
        if (r > NO_PARENT) wrong += count[r];
    }
    return wrong;
}

int main(int argc, char **argv) {
    char err[256] = "";
    const bool listing = argc == 3 && !strcmp(argv[1], "--list");
    if (argc != 2 && !listing) { fprintf(stderr, "usage: %s [--list] <image>\n", argv[0]); return 2; }
    Check c = { .img = sdk_image_open(argv[argc - 1], err, sizeof(err)) };
    if (!c.img) { fprintf(stderr, "sdk_image_names: %s\n", err); return 2; }
    arena_init(&c.arena, 1u << 16);
    find_named_modules(&c);
    uint32_t wrong = 0;
    if (listing) {
        list(&c);
    } else {
        for (uint32_t i = 1, n = sdk_decl_count(c.img); i <= n; i++) check_decl(&c, i);
        wrong = report("types", c.types) + report("others", c.members);
        printf("mangled names that do not fit: %u\n", wrong);
        const uint32_t left = explain(&c);
        printf("names that no library has and nothing explains: %u\n", left);
        wrong += left;
    }
    free(c.named);
    arena_free(&c.arena);
    sdk_image_close(c.img);
    if (fflush(stdout) != 0) { perror("output"); return 2; }
    return wrong ? 1 : 0;
}
