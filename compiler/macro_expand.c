#include "macro_expand.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Growable arena-backed arrays ---- */

typedef struct DiagVec {
    MacroDiag *data;
    uint32_t len;
    uint32_t cap;
} DiagVec;

typedef struct DeclVec {
    AstDecl **data;
    uint32_t len;
    uint32_t cap;
} DeclVec;

typedef struct StmtVec {
    AstStmt **data;
    uint32_t len;
    uint32_t cap;
} StmtVec;

typedef struct StrVec {
    StrView *data;
    uint32_t len;
    uint32_t cap;
} StrVec;

static void diag_vec_push(Arena *a, DiagVec *v, MacroDiag d) {
    if (v->len == v->cap) {
        uint32_t ncap = v->cap ? v->cap * 2u : 16u;
        MacroDiag *nd = ARENA_ALLOC_N(a, MacroDiag, ncap);
        if (v->len) memcpy(nd, v->data, v->len * sizeof(MacroDiag));
        v->data = nd;
        v->cap = ncap;
    }
    v->data[v->len++] = d;
}

static void decl_vec_push(Arena *a, DeclVec *v, AstDecl *d) {
    if (!d) return;
    if (v->len == v->cap) {
        uint32_t ncap = v->cap ? v->cap * 2u : 16u;
        AstDecl **nd = ARENA_ALLOC_N(a, AstDecl *, ncap);
        if (v->len) memcpy(nd, v->data, v->len * sizeof(AstDecl *));
        v->data = nd;
        v->cap = ncap;
    }
    v->data[v->len++] = d;
}

static void stmt_vec_push(Arena *a, StmtVec *v, AstStmt *s) {
    if (!s) return;
    if (v->len == v->cap) {
        uint32_t ncap = v->cap ? v->cap * 2u : 16u;
        AstStmt **nd = ARENA_ALLOC_N(a, AstStmt *, ncap);
        if (v->len) memcpy(nd, v->data, v->len * sizeof(AstStmt *));
        v->data = nd;
        v->cap = ncap;
    }
    v->data[v->len++] = s;
}

static void str_vec_push(Arena *a, StrVec *v, StrView s) {
    if (v->len == v->cap) {
        uint32_t ncap = v->cap ? v->cap * 2u : 8u;
        StrView *nd = ARENA_ALLOC_N(a, StrView, ncap);
        if (v->len) memcpy(nd, v->data, v->len * sizeof(StrView));
        v->data = nd;
        v->cap = ncap;
    }
    v->data[v->len++] = s;
}

/* ---- Expand context ---- */

#define MACRO_MAX_SCOPE_DEPTH 128

typedef struct MacroCtx {
    Arena *arena;
    const MacroConfig *cfg;
    DiagVec diags;
    uint32_t warning_count;
    uint32_t error_count;
    MacroExpandStats stats;
    uint32_t preview_counter;

    /* Derived source identity strings (arena-allocated) */
    StrView file_path;
    StrView file_id;
    StrView file_name;

    /* Enclosing #function name stack */
    StrView fn_stack[MACRO_MAX_SCOPE_DEPTH];
    uint32_t fn_depth;

    /* Lexically enclosing type declarations, outermost first */
    const AstDecl *type_stack[MACRO_MAX_SCOPE_DEPTH];
    uint32_t type_depth;
    bool at_members; /* the declaration to be visited is a member of the innermost one */

    /* Top-level declarations as parsed, and the index of names built from them */
    AstDecl *const *file_decls;
    uint32_t file_decl_count;
    struct NameIndex *names;

    /* Recursion guard */
    uint32_t depth;
    bool too_deep;
} MacroCtx;

static void emit_diag(MacroCtx *ctx, MacroDiagKind kind, SrcLoc loc, StrView name, const char *msg) {
    MacroDiag d;
    d.kind = kind;
    d.loc = loc;
    d.name = name;
    d.msg = arena_copy_cstr(ctx->arena, msg ? msg : "");
    diag_vec_push(ctx->arena, &ctx->diags, d);
    if (kind == MACRO_DIAG_ERROR) ctx->error_count++;
    else ctx->warning_count++;
    if (ctx->cfg && ctx->cfg->on_diag) {
        ctx->cfg->on_diag(ctx->cfg->on_diag_ctx, &d);
    }
}

/* Reports a use that is, or may be, valid but is not expanded faithfully here. */
static void leave_to_compiler(MacroCtx *ctx, SrcLoc loc, StrView name, const char *msg) {
    ctx->stats.unexpanded_uses++;
    emit_diag(ctx, MACRO_DIAG_WARNING, loc, name, msg);
}

/* True if the code at `loc` is nested too deeply to be visited; reported once for each file. */
static bool is_too_deep(MacroCtx *ctx, SrcLoc loc) {
    if (ctx->depth <= 512) return false;
    if (!ctx->too_deep) leave_to_compiler(ctx, loc, sv_empty(), "this code is nested too deeply to be expanded");
    ctx->too_deep = true;
    return true;
}

/* What `compiler(...)` compares with in every language mode, and `swift(...)` in mode 6. */
static const int k_compiler_version[3] = {6, 4, 4};

void macro_config_init_defaults(MacroConfig *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->os = "macOS";
    cfg->arch = "arm64";
    cfg->target_env = NULL;
    cfg->swift_major = k_compiler_version[0];
    cfg->swift_minor = k_compiler_version[1];
    cfg->swift_patch = k_compiler_version[2];
    cfg->emit_observable_helpers = true;
}

/* ---- String helpers ---- */

static StrView sv_from_fmt_u32(Arena *a, uint32_t v) {
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%u", v);
    if (n < 0) n = 0;
    char *p = arena_copy_bytes(a, buf, (size_t)n);
    return sv_make(p, (uint32_t)n);
}

static StrView sv_quote_swift_string(Arena *a, StrView raw) {
    size_t extra = 2; /* opening & closing quotes */
    for (uint32_t i = 0; i < raw.len; i++) {
        char c = raw.ptr[i];
        if (c == '\\' || c == '"' || c == '\n' || c == '\r' || c == '\t') extra++;
    }
    char *buf = (char *)arena_alloc(a, raw.len + extra + 1, 1);
    size_t o = 0;
    buf[o++] = '"';
    for (uint32_t i = 0; i < raw.len; i++) {
        char c = raw.ptr[i];
        switch (c) {
            case '\\': buf[o++] = '\\'; buf[o++] = '\\'; break;
            case '"':  buf[o++] = '\\'; buf[o++] = '"';  break;
            case '\n': buf[o++] = '\\'; buf[o++] = 'n';  break;
            case '\r': buf[o++] = '\\'; buf[o++] = 'r';  break;
            case '\t': buf[o++] = '\\'; buf[o++] = 't';  break;
            default:   buf[o++] = c; break;
        }
    }
    buf[o++] = '"';
    buf[o] = '\0';
    return sv_make(buf, (uint32_t)o);
}

static StrView sv_unquote_swift_string(Arena *a, StrView lit) {
    if (lit.len >= 2 && lit.ptr[0] == '"' && lit.ptr[lit.len - 1] == '"') {
        return arena_copy_sv(a, sv_make(lit.ptr + 1, lit.len - 2));
    }
    return arena_copy_sv(a, lit);
}

static StrView sv_concat2(Arena *a, StrView x, StrView y) {
    char *buf = (char *)arena_alloc(a, (size_t)x.len + y.len + 1, 1);
    if (x.len) memcpy(buf, x.ptr, x.len);
    if (y.len) memcpy(buf + x.len, y.ptr, y.len);
    buf[x.len + y.len] = '\0';
    return sv_make(buf, x.len + y.len);
}

static StrView sv_concat_cstr(Arena *a, const char *prefix, StrView y) {
    return sv_concat2(a, sv_from_cstr(prefix), y);
}

static StrView sv_basename(StrView path) {
    uint32_t start = 0;
    for (uint32_t i = 0; i < path.len; i++) {
        if (path.ptr[i] == '/') start = i + 1;
    }
    return sv_make(path.ptr + start, path.len - start);
}

static StrView attr_bare_name(StrView name) {
    if (name.len > 0 && name.ptr[0] == '@') {
        return sv_make(name.ptr + 1, name.len - 1);
    }
    return name;
}

static bool sv_eq_attr(StrView attr_name, const char *target) {
    StrView bare = attr_bare_name(attr_name);
    return sv_eq_cstr(bare, target);
}

/* Attribute name without '@' and without generic arguments: "@OptionSet<Int>" -> "OptionSet" */
static StrView attr_base_name(StrView name) {
    StrView bare = attr_bare_name(name);
    for (uint32_t i = 0; i < bare.len; i++) {
        if (bare.ptr[i] == '<') {
            bare.len = i;
            break;
        }
    }
    while (bare.len > 0 && isspace((unsigned char)bare.ptr[bare.len - 1])) bare.len--;
    return bare;
}

/* Matches `Name` or `Module.Name`, ignoring generic arguments. */
static bool attr_is_macro(StrView attr_name, const char *module, const char *target) {
    StrView base = attr_base_name(attr_name);
    if (sv_eq_cstr(base, target)) return true;
    uint32_t mlen = (uint32_t)strlen(module);
    if (base.len <= mlen + 1 || memcmp(base.ptr, module, mlen) != 0 || base.ptr[mlen] != '.') return false;
    return sv_eq_cstr(sv_make(base.ptr + mlen + 1, base.len - mlen - 1), target);
}

static bool attr_is_entry(StrView name) {
    return attr_is_macro(name, "SwiftUI", "Entry") || attr_is_macro(name, "SwiftUICore", "Entry");
}

static bool attr_is_option_set(StrView name) {
    return attr_is_macro(name, "Swift", "OptionSet");
}

static bool attr_is_observation_ignored(StrView name) {
    return attr_is_macro(name, "Observation", "ObservationIgnored");
}

/* '@Observable' looks for the bare `@ObservationIgnored` only. With just a module in front of it or arguments in `<>` it
 * adds its accessors all the same, so that the two macros clash. */
static bool attr_is_ignored_bare(StrView name) {
    return sv_eq_attr(name, "ObservationIgnored");
}

static bool attr_is_ignored_by_any_name(StrView name) {
    return attr_is_observation_ignored(name) || sv_eq_cstr(attr_base_name(name), "Observation::ObservationIgnored");
}

static bool attr_is_observation_marker(StrView name) {
    return attr_is_observation_ignored(name) ||
           attr_is_macro(name, "Observation", "ObservationTracked");
}

static bool attr_is_nsmanaged(StrView name) {
    return sv_eq_attr(name, "NSManaged");
}

static bool attr_is_objc(StrView name) {
    return sv_eq_attr(name, "objc");
}

/* `()` or nothing but spaces between the parentheses. */
static bool raw_args_are_empty(StrView args) {
    for (uint32_t i = 0; i < args.len; i++) {
        if (args.ptr[i] != '(' && args.ptr[i] != ')' && !isspace((unsigned char)args.ptr[i])) return false;
    }
    return true;
}

typedef bool (*AttrPredFn)(StrView attr_name);

static const AstAttr *find_attr(AstAttrList attrs, AttrPredFn pred) {
    for (uint32_t i = 0; i < attrs.count; i++) {
        if (pred(attrs.items[i].name)) return &attrs.items[i];
    }
    return NULL;
}

static StrView current_fn_name(const MacroCtx *ctx) {
    if (ctx->fn_depth == 0) return sv_empty();
    return ctx->fn_stack[(ctx->fn_depth < MACRO_MAX_SCOPE_DEPTH ? ctx->fn_depth : MACRO_MAX_SCOPE_DEPTH) - 1];
}

static void push_fn_name(MacroCtx *ctx, StrView name) {
    if (ctx->fn_depth < MACRO_MAX_SCOPE_DEPTH) ctx->fn_stack[ctx->fn_depth] = name;
    ctx->fn_depth++;
}

static void pop_fn_name(MacroCtx *ctx) {
    if (ctx->fn_depth > 0) ctx->fn_depth--;
}

/* True if the function name is an operator: only these characters can start one, and no other name. */
static bool is_operator_name(StrView name) {
    static const uint16_t k_ranges[][2] = {
        { 0x00A1, 0x00A7 }, { 0x00A9, 0x00A9 }, { 0x00AB, 0x00AC }, { 0x00AE, 0x00AE }, { 0x00B0, 0x00B1 },
        { 0x00B6, 0x00B6 }, { 0x00BB, 0x00BB }, { 0x00BF, 0x00BF }, { 0x00D7, 0x00D7 }, { 0x00F7, 0x00F7 },
        { 0x2016, 0x2017 }, { 0x2020, 0x2027 }, { 0x2030, 0x203E }, { 0x2041, 0x2053 }, { 0x2055, 0x205E },
        { 0x2190, 0x23FF }, { 0x2500, 0x2775 }, { 0x2794, 0x2BFF }, { 0x2E00, 0x2E7F }, { 0x3001, 0x3003 },
        { 0x3008, 0x3030 },
    };
    if (name.len == 0) return false;
    const unsigned char *s = (const unsigned char *)name.ptr;
    if (s[0] < 0x80) return s[0] != 0 && strchr("/=-+!*%<>&|^~?.", s[0]) != NULL;
    uint32_t c = 0; /* stays 0 for four bytes, which no operator starts with */
    if ((s[0] & 0xE0) == 0xC0 && name.len >= 2) c = (s[0] & 0x1Fu) << 6 | (s[1] & 0x3Fu);
    if ((s[0] & 0xF0) == 0xE0 && name.len >= 3) c = (s[0] & 0x0Fu) << 12 | (s[1] & 0x3Fu) << 6 | (s[2] & 0x3Fu);
    for (size_t i = 0; i < sizeof(k_ranges) / sizeof(k_ranges[0]); i++) {
        if (c >= k_ranges[i][0] && c <= k_ranges[i][1]) return true;
    }
    return false;
}

/* The argument label that `#function` shows for a parameter. */
static StrView param_label(const AstDecl *d, const AstParam *p) {
    const StrView own = p->name.name;
    StrView label = p->label.len > 0 ? p->label : own;
    if (label.len > 2 && label.ptr[0] == '`') label = sv_make(label.ptr + 1, label.len - 2);
    /* A parameter of a subscript has a label only if two names are written, one of an operator never. */
    const bool one_name = label.ptr == own.ptr;
    const bool is_operator = d->kind == DECL_FUNC && !d->as.func_decl.name.backticked &&
                             is_operator_name(d->as.func_decl.name.name);
    if (label.len == 0 || is_operator || (d->kind == DECL_SUBSCRIPT && one_name)) return sv_from_cstr("_");
    return label;
}

/* `base(a:_:)`, for a function or an enum case that d declares */
static StrView format_signature_name(Arena *a, const AstDecl *d, StrView base, const AstParam *params, uint32_t count) {
    size_t total = (size_t)base.len + 2; /* '(' and ')' */
    for (uint32_t i = 0; i < count; i++) total += (size_t)param_label(d, &params[i]).len + 1; /* ':' */
    char *buf = (char *)arena_alloc(a, total + 1, 1);
    size_t o = 0;
    if (base.len) {
        memcpy(buf + o, base.ptr, base.len);
        o += base.len;
    }
    buf[o++] = '(';
    for (uint32_t i = 0; i < count; i++) {
        const StrView label = param_label(d, &params[i]);
        memcpy(buf + o, label.ptr, label.len);
        o += label.len;
        buf[o++] = ':';
    }
    buf[o++] = ')';
    buf[o] = '\0';
    return sv_make(buf, (uint32_t)o);
}

static StrView format_func_signature_name(Arena *a, const AstDecl *d) {
    StrView base = d->as.func_decl.name.name;
    if (d->kind == DECL_DEINIT) return sv_from_cstr("deinit");
    if (d->kind == DECL_INIT) base = sv_from_cstr("init");
    if (d->kind == DECL_SUBSCRIPT) base = sv_from_cstr("subscript");
    return format_signature_name(a, d, base, d->as.func_decl.params, d->as.func_decl.param_count);
}

/* ---- Known attribute & unsupported macro tables ---- */

static bool is_known_builtin_attr(StrView raw_name) {
    static const char *const k_builtin[] = {
        /* Language / compiler attributes */
        "available", "backDeployed", "discardableResult", "dynamicCallable",
        "dynamicMemberLookup", "escaping", "autoclosure", "convention",
        "frozen", "unknown", "inlinable", "inline", "usableFromInline",
        "warn_unqualified_access", "testable", "propertyWrapper",
        "resultBuilder", "globalActor", "main", "UIApplicationMain",
        "NSApplicationMain", "objc", "objcMembers", "nonobjc", "NSManaged",
        "NSCopying", "IBAction", "IBOutlet", "IBDesignable", "IBInspectable",
        "GKInspectable", "Sendable", "preconcurrency", "nonisolated",
        "MainActor", "derivative", "differentiable", "transpose",
        "noDerivative", "noescape", "rethrows", "exclusivity",
        "section", "used", "export", "unsafe", "lifetime", "abi",
        /* Observation marker */
        "ObservationIgnored", "Observation.ObservationIgnored",
        /* Expanded by this pass (only seen here when left in place) */
        "Entry", "SwiftUI.Entry", "SwiftUICore.Entry",
        /* SwiftUI wrappers and builders that a later stage lowers. Without that a wrapped property would become
         * a plain stored one, so a name belongs here only once its lowering exists. */
        "State", "Binding", "ObservedObject", "StateObject", "Environment",
        "EnvironmentObject", "FocusState", "AppStorage", "ViewBuilder",
        "Bindable", "Namespace", "ScaledMetric",
        /* Common underscore compiler attributes */
        "_exported", "_implementationOnly", "_transparent", "_inlineable",
        "_specialize", "_cdecl", "_silgen_name", "_spi", "_originallyDefinedIn",
        "_disfavoredOverload", "_implicitSelfCapture", "_inheritActorContext",
        "_unavailableFromAsync", "_alwaysEmitIntoClient", "_optimize",
        "_effects", "_semantics", "_alignment", "_fixed_layout", "_frozen",
        "_marker", "_objcRuntimeName", "_dynamicReplacement", "_typeEraser",
        "_nonSendable", "_preInverseGenerics", "_expose",
        "_extern", "_rawLayout", "_moveOnly",
        /* Rarer language and compiler attributes */
        "IBSegueAction", "concurrent", "isolated", "safe", "specialized", "c", "nonexhaustive",
        "reasync", "storageRestrictions", "requires_stored_property_inits", "LLDBDebuggerFunction",
        "implementation", "sensitive", "const", "constInitialized", "diagnose", "warn",
        "retroactive", "unchecked", "_spi_available",
        "_alwaysEmitConformanceMetadata", "_addressableSelf", "_addressableForDependencies",
        "_allowFeatureSuppression", "_assemblyVision", "_backDeploy", "_borrowed",
        "_compilerInitialized", "_const", "_documentation", "_eagerMove", "_noEagerMove",
        "_hasInitialValue", "_hasStorage", "_hasMissingDesignatedInitializers",
        "_inheritsConvenienceInitializers", "_implements", "_lexicalLifetimes", "_lifetime",
        "_noAllocation", "_noExistentials", "_noImplicitCopy", "_noLocks", "_noMetadata",
        "_noObjCBridging", "_noRuntime", "_nonoverride", "_objcImplementation",
        "_objc_non_lazy_realization", "_opaqueReturnTypeOf", "_predatesConcurrency",
        "_projectedValueProperty", "_section", "_used", "_show_in_interface",
        "_specializeExtension", "_staticExclusiveOnly", "_swift_native_objc_runtime_base",
        "_unsafeInheritExecutor", "_unsafeNonescapableResult", "_unsafeSelfDependentResult",
        "_unsafeMainActor", "_unsafeSendable", "_weakLinked", "_nonEphemeral", "_local",
        NULL
    };
    StrView bare = attr_bare_name(raw_name);
    for (size_t i = 0; k_builtin[i]; i++) {
        if (sv_eq_cstr(bare, k_builtin[i])) return true;
    }
    return false;
}

/* Attributes that are valid only on a macro declaration, and those the caller wants to see rejected. */
static bool is_rejected_attr(const MacroConfig *cfg, StrView raw_name) {
    static const char *const k_unsupported[] = {
        "attached", "freestanding", NULL
    };
    StrView bare = attr_bare_name(raw_name);
    for (size_t i = 0; k_unsupported[i]; i++) {
        if (sv_eq_cstr(bare, k_unsupported[i])) return true;
    }
    if (cfg && cfg->unsupported_macros) {
        for (uint32_t i = 0; i < cfg->unsupported_macro_count; i++) {
            const char *m = cfg->unsupported_macros[i];
            if (m && sv_eq_cstr(bare, m)) return true;
        }
    }
    return false;
}

/* Attached macros of the system libraries that are valid but not expanded. */
static bool attr_is_unexpanded_macro(StrView name) {
    static const struct { const char *module, *name; } k_macros[] = {
        { "Swift", "TaskLocal" }, { "_Concurrency", "TaskLocal" }, { "Swift", "DebugDescription" },
        { "SwiftUI", "Animatable" }, { "SwiftUICore", "Animatable" },
        { "SwiftUI", "AnimatableIgnored" }, { "SwiftUICore", "AnimatableIgnored" }, { "SwiftUI", "Previewable" },
        { "SwiftData", "Model" }, { "SwiftData", "ModelActor" }, { "SwiftData", "Attribute" },
        { "SwiftData", "Relationship" }, { "SwiftData", "Transient" }, { "SwiftData", "Query" },
        { "Testing", "Suite" }, { "Testing", "Test" }, { "Testing", "Tag" },
        { "FoundationModels", "Generable" }, { "FoundationModels", "Guide" },
        { "FoundationModels", "SessionPropertyEntry" },
        { "AppIntents", "AppIntent" }, { "AppIntents", "AppEntity" }, { "AppIntents", "AppEnum" },
        { "AppIntents", "AssistantIntent" }, { "AppIntents", "AssistantEntity" }, { "AppIntents", "AssistantEnum" },
        { "AppIntents", "ComputedProperty" }, { "AppIntents", "DeferredProperty" }, { "AppIntents", "UnionValue" },
        { "Distributed", "Resolvable" },
        { "StateReporting", "ReportableMetadata" }, { "StateReporting", "ReportableMetadataKey" },
        { "StateReporting", "ReportableMetadataIgnored" },
    };
    for (size_t i = 0; i < sizeof(k_macros) / sizeof(k_macros[0]); i++) {
        if (attr_is_macro(name, k_macros[i].module, k_macros[i].name)) return true;
    }
    return false;
}

/* ---- #if condition evaluator ---- */

static bool config_has_define(const MacroConfig *cfg, StrView name) {
    if (!cfg) return false;
    for (uint32_t i = 0; i < cfg->define_count; i++) {
        if (cfg->defines[i] && sv_eq_cstr(name, cfg->defines[i])) return true;
    }
    return false;
}

static bool flatten_module_name(const AstExpr *e, char *buf, size_t cap, size_t *out_len) {
    if (!e) return false;
    if (e->kind == EXPR_IDENT) {
        StrView s = e->as.ident.name;
        if (s.len + 1 > cap) return false;
        memcpy(buf, s.ptr, s.len);
        buf[s.len] = '\0';
        *out_len = s.len;
        return true;
    }
    if (e->kind == EXPR_MEMBER) {
        size_t blen = 0;
        if (!flatten_module_name(e->as.member.base, buf, cap, &blen)) return false;
        StrView m = e->as.member.member.name;
        if (blen + 1 + m.len + 1 > cap) return false;
        buf[blen++] = '.';
        memcpy(buf + blen, m.ptr, m.len);
        blen += m.len;
        buf[blen] = '\0';
        *out_len = blen;
        return true;
    }
    return false;
}

static bool config_can_import(const MacroConfig *cfg, const AstExpr *arg) {
    if (!cfg || !arg) return false;
    char buf[256];
    size_t len = 0;
    if (!flatten_module_name(arg, buf, sizeof(buf), &len)) return false;
    StrView mod = sv_make(buf, (uint32_t)len);
    if (cfg->can_import_cb) {
        return cfg->can_import_cb(cfg->can_import_ctx, mod);
    }
    for (uint32_t i = 0; i < cfg->importable_count; i++) {
        if (cfg->importable_modules[i] && sv_eq_cstr(mod, cfg->importable_modules[i])) {
            return true;
        }
    }
    return false;
}

static bool parse_uint_prefix(const char *s, size_t len, int *out_val, size_t *out_consumed) {
    size_t i = 0;
    if (i >= len || !isdigit((unsigned char)s[i])) return false;
    int v = 0;
    while (i < len && isdigit((unsigned char)s[i])) {
        const int digit = s[i] - '0';
        v = v > (INT_MAX - digit) / 10 ? INT_MAX : v * 10 + digit;
        i++;
    }
    *out_val = v;
    *out_consumed = i;
    return true;
}

static bool parse_version_expr(const AstExpr *e, int *maj, int *min, int *pat) {
    *maj = 0; *min = 0; *pat = 0;
    if (!e) return false;
    if (e->kind == EXPR_INT) {
        size_t c = 0;
        return parse_uint_prefix(e->as.lit.ptr, e->as.lit.len, maj, &c);
    }
    if (e->kind == EXPR_FLOAT) {
        size_t c1 = 0;
        if (!parse_uint_prefix(e->as.lit.ptr, e->as.lit.len, maj, &c1)) return false;
        if (c1 < e->as.lit.len && e->as.lit.ptr[c1] == '.') {
            size_t c2 = 0;
            parse_uint_prefix(e->as.lit.ptr + c1 + 1, e->as.lit.len - c1 - 1, min, &c2);
        }
        return true;
    }
    if (e->kind == EXPR_MEMBER) {
        int bmaj = 0, bmin = 0, bpat = 0;
        if (!parse_version_expr(e->as.member.base, &bmaj, &bmin, &bpat)) return false;
        int leaf = 0;
        if (e->as.member.base->kind == EXPR_MEMBER) return false; /* four parts are not compared here */
        size_t c = 0;
        if (!parse_uint_prefix(e->as.member.member.name.ptr, e->as.member.member.name.len, &leaf, &c) ||
            c < e->as.member.member.name.len) {
            return false;
        }
        *maj = bmaj;
        if (e->as.member.base->kind == EXPR_INT) {
            *min = leaf;
        } else {
            *min = bmin;
            *pat = leaf;
        }
        return true;
    }
    return false;
}

static int compare_versions(int amaj, int amin, int apat, int bmaj, int bmin, int bpat) {
    if (amaj != bmaj) return (amaj < bmaj) ? -1 : 1;
    if (amin != bmin) return (amin < bmin) ? -1 : 1;
    if (apat != bpat) return (apat < bpat) ? -1 : 1;
    return 0;
}

static bool eval_version_check(const MacroConfig *cfg, bool of_compiler, const AstExpr *arg, bool *out_result) {
    if (!arg || !out_result) return false;
    StrView op = sv_empty();
    const AstExpr *rhs = NULL;
    if (arg->kind == EXPR_PREFIX) {
        op = arg->as.op_expr.op;
        rhs = arg->as.op_expr.rhs;
    } else {
        return false;
    }
    int rmaj = 0, rmin = 0, rpat = 0;
    if (!parse_version_expr(rhs, &rmaj, &rmin, &rpat)) return false;
    static const int k_mode_5[3] = {5, 10, 0};
    const int configured[3] = {cfg ? cfg->swift_major : 0, cfg ? cfg->swift_minor : 0, cfg ? cfg->swift_patch : 0};
    const int *v = of_compiler || !cfg ? k_compiler_version : cfg->swift_major == 5 ? k_mode_5 : configured;
    int cmp = compare_versions(v[0], v[1], v[2], rmaj, rmin, rpat);
    if (sv_eq_cstr(op, ">=")) *out_result = (cmp >= 0);
    else if (sv_eq_cstr(op, ">")) *out_result = (cmp > 0);
    else if (sv_eq_cstr(op, "<=")) *out_result = (cmp <= 0);
    else if (sv_eq_cstr(op, "<")) *out_result = (cmp < 0);
    else if (sv_eq_cstr(op, "==")) *out_result = (cmp == 0);
    else if (sv_eq_cstr(op, "!=")) *out_result = (cmp != 0);
    else return false;
    return true;
}

static bool is_darwin_os(const char *os) {
    if (!os) return false;
    return strcmp(os, "macOS") == 0 || strcmp(os, "iOS") == 0 ||
           strcmp(os, "watchOS") == 0 || strcmp(os, "tvOS") == 0 ||
           strcmp(os, "visionOS") == 0;
}

static bool is_64bit_arch(const char *arch) {
    if (!arch) return true;
    return strcmp(arch, "arm64") == 0 || strcmp(arch, "x86_64") == 0;
}

static bool eval_if_config_call(const MacroConfig *cfg, const AstExpr *e, bool *out_result) {
    if (!e->as.call.callee || e->as.call.callee->kind != EXPR_IDENT) return false;
    StrView fn = e->as.call.callee->as.ident.name;
    uint32_t argc = e->as.call.arg_count;
    if (argc == 0) return false;
    const AstExpr *a0 = e->as.call.args[0].value;
    if (!a0) return false;

    if (sv_eq_cstr(fn, "os") && argc == 1 && a0->kind == EXPR_IDENT) {
        const char *os = (cfg && cfg->os) ? cfg->os : "macOS";
        StrView want = a0->as.ident.name;
        if (sv_eq_cstr(want, "OSX")) want = sv_from_cstr("macOS");
        *out_result = sv_eq_cstr(want, os) || (is_darwin_os(os) && sv_eq_cstr(want, "anyAppleOS"));
        return true;
    }
    if (sv_eq_cstr(fn, "arch") && argc == 1 && a0->kind == EXPR_IDENT) {
        const char *arch = (cfg && cfg->arch) ? cfg->arch : "arm64";
        *out_result = sv_eq_cstr(a0->as.ident.name, arch);
        return true;
    }
    if (sv_eq_cstr(fn, "targetEnvironment") && argc == 1 && a0->kind == EXPR_IDENT) {
        const char *env = (cfg && cfg->target_env) ? cfg->target_env : "";
        *out_result = (env[0] != '\0') && sv_eq_cstr(a0->as.ident.name, env);
        return true;
    }
    if (sv_eq_cstr(fn, "canImport") && argc == 1) { /* the version of a module is not known */
        *out_result = config_can_import(cfg, a0);
        char buf[256];
        size_t len = 0;
        return *out_result || !cfg || !cfg->import_unknown_cb || !flatten_module_name(a0, buf, sizeof(buf), &len) ||
               !cfg->import_unknown_cb(cfg->can_import_ctx, sv_make(buf, (uint32_t)len));
    }
    if ((sv_eq_cstr(fn, "swift") || sv_eq_cstr(fn, "compiler")) && argc == 1) {
        return eval_version_check(cfg, sv_eq_cstr(fn, "compiler"), a0, out_result);
    }
    if (sv_eq_cstr(fn, "_endian") && argc == 1 && a0->kind == EXPR_IDENT) {
        *out_result = sv_eq_cstr(a0->as.ident.name, "little");
        return true;
    }
    if (sv_eq_cstr(fn, "_pointerBitWidth") && argc == 1 && a0->kind == EXPR_IDENT) {
        const char *arch = (cfg && cfg->arch) ? cfg->arch : "arm64";
        if (is_64bit_arch(arch)) *out_result = sv_eq_cstr(a0->as.ident.name, "_64");
        else *out_result = sv_eq_cstr(a0->as.ident.name, "_32");
        return true;
    }
    if (sv_eq_cstr(fn, "_runtime") && argc == 1 && a0->kind == EXPR_IDENT) {
        const char *os = (cfg && cfg->os) ? cfg->os : "macOS";
        *out_result = sv_eq_cstr(a0->as.ident.name, is_darwin_os(os) ? "_ObjC" : "_Native") ||
                      sv_eq_cstr(a0->as.ident.name, "_multithreaded");
        return true;
    }
    return false; /* hasFeature and hasAttribute depend on the compiler */
}

bool macro_eval_if_config(const MacroConfig *cfg, const AstExpr *cond, bool *out_result) {
    if (!cond || !out_result) return false;
    switch (cond->kind) {
        case EXPR_BOOL:
            *out_result = cond->as.bool_val;
            return true;
        case EXPR_IDENT:
            if (cond->as.ident.name.len > 1 && cond->as.ident.name.ptr[0] == '$') return false; /* a feature of the compiler */
            *out_result = config_has_define(cfg, cond->as.ident.name);
            return true;
        case EXPR_TUPLE:
            if (cond->as.tuple.elem_count == 1 && cond->as.tuple.elems[0].value) {
                return macro_eval_if_config(cfg, cond->as.tuple.elems[0].value, out_result);
            }
            return false;
        case EXPR_PREFIX:
            if (sv_eq_cstr(cond->as.op_expr.op, "!")) {
                bool inner = false;
                if (!macro_eval_if_config(cfg, cond->as.op_expr.rhs, &inner)) return false;
                *out_result = !inner;
                return true;
            }
            return false;
        case EXPR_BINARY: {
            const bool is_and = sv_eq_cstr(cond->as.op_expr.op, "&&");
            if (!is_and && !sv_eq_cstr(cond->as.op_expr.op, "||")) return false;
            /* One side decides alone if it is false for &&, or true for ||. */
            bool lhs = false, rhs = false;
            const bool has_lhs = macro_eval_if_config(cfg, cond->as.op_expr.lhs, &lhs);
            const bool has_rhs = macro_eval_if_config(cfg, cond->as.op_expr.rhs, &rhs);
            if ((has_lhs && lhs != is_and) || (has_rhs && rhs != is_and)) {
                *out_result = !is_and;
                return true;
            }
            *out_result = is_and;
            return has_lhs && has_rhs;
        }
        case EXPR_CALL:
            return eval_if_config_call(cfg, cond, out_result);
        default:
            return false;
    }
}

/* ---- AST builders for synthesized @Observable & #Preview stubs ---- */

static AstIdent make_ident(Arena *a, const char *name, SrcLoc loc) {
    AstIdent id = {0};
    id.name = sv_from_cstr(arena_copy_cstr(a, name));
    id.loc = loc;
    id.backticked = false;
    return id;
}

static AstIdent make_ident_sv(Arena *a, StrView name, SrcLoc loc) {
    AstIdent id = {0};
    id.name = arena_copy_sv(a, name);
    id.loc = loc;
    id.backticked = false;
    return id;
}

static AstType *make_named_type(Arena *a, AstType *base, StrView name,
                                AstType **gargs, uint32_t gcount, SrcLoc loc) {
    AstType *t = ARENA_ALLOC(a, AstType);
    t->kind = TYPE_NAMED;
    t->loc = loc;
    t->as.named.base = base;
    t->as.named.name = make_ident_sv(a, name, loc);
    t->as.named.generic_args = gargs;
    t->as.named.generic_arg_count = gcount;
    return t;
}

static AstExpr *make_ident_expr(Arena *a, StrView name, SrcLoc loc) {
    AstExpr *e = ARENA_ALLOC(a, AstExpr);
    e->kind = EXPR_IDENT;
    e->loc = loc;
    e->as.ident = make_ident_sv(a, name, loc);
    return e;
}

static AstExpr *make_self_expr(Arena *a, SrcLoc loc) {
    AstExpr *e = ARENA_ALLOC(a, AstExpr);
    e->kind = EXPR_SELF;
    e->loc = loc;
    e->as.ident = make_ident(a, "self", loc);
    return e;
}

static AstExpr *make_member_expr(Arena *a, AstExpr *base, StrView member, SrcLoc loc) {
    AstExpr *e = ARENA_ALLOC(a, AstExpr);
    e->kind = EXPR_MEMBER;
    e->loc = loc;
    e->as.member.base = base;
    e->as.member.member = make_ident_sv(a, member, loc);
    return e;
}

static AstExpr *make_call_expr(Arena *a, AstExpr *callee, AstCallArg *args, uint32_t arg_count,
                               AstTrailingClosure *trailers, uint32_t trailer_count, SrcLoc loc) {
    AstExpr *e = ARENA_ALLOC(a, AstExpr);
    e->kind = EXPR_CALL;
    e->loc = loc;
    e->as.call.callee = callee;
    e->as.call.args = args;
    e->as.call.arg_count = arg_count;
    e->as.call.trailers = trailers;
    e->as.call.trailer_count = trailer_count;
    return e;
}

static AstExpr *make_keypath_expr(Arena *a, StrView prop_name, SrcLoc loc) {
    AstExpr *e = ARENA_ALLOC(a, AstExpr);
    e->kind = EXPR_KEYPATH;
    e->loc = loc;
    e->as.keypath.root_type = NULL;
    e->as.keypath.path_raw = sv_concat_cstr(a, ".", prop_name);
    e->as.keypath.comps = ARENA_ALLOC(a, AstKeyPathComp);
    e->as.keypath.comps[0] = (AstKeyPathComp){.kind = KEYPATH_MEMBER, .loc = loc, .name = {.name = prop_name, .loc = loc}};
    e->as.keypath.comp_count = 1;
    return e;
}

static AstExpr *make_assign_expr(Arena *a, AstExpr *lhs, AstExpr *rhs, SrcLoc loc) {
    AstExpr *e = ARENA_ALLOC(a, AstExpr);
    e->kind = EXPR_ASSIGN;
    e->loc = loc;
    e->as.op_expr.op = sv_from_cstr("=");
    e->as.op_expr.lhs = lhs;
    e->as.op_expr.rhs = rhs;
    return e;
}

static AstStmt *make_expr_stmt(Arena *a, AstExpr *expr, SrcLoc loc) {
    AstStmt *s = ARENA_ALLOC(a, AstStmt);
    s->kind = STMT_EXPR;
    s->loc = loc;
    s->as.expr = expr;
    return s;
}

static AstStmt *make_return_stmt(Arena *a, AstExpr *expr, SrcLoc loc) {
    AstStmt *s = ARENA_ALLOC(a, AstStmt);
    s->kind = STMT_RETURN;
    s->loc = loc;
    s->as.expr = expr;
    return s;
}

static AstExpr *make_int_expr(Arena *a, uint32_t value, SrcLoc loc) {
    AstExpr *e = ARENA_ALLOC(a, AstExpr);
    e->kind = EXPR_INT;
    e->loc = loc;
    e->as.lit = sv_from_fmt_u32(a, value);
    return e;
}

static AstType *make_unary_type(Arena *a, AstTypeKind kind, AstType *inner, SrcLoc loc) {
    AstType *t = ARENA_ALLOC(a, AstType);
    t->kind = kind;
    t->loc = loc;
    t->as.unary.inner = inner;
    return t;
}

/* var/let with a single identifier binding */
static AstDecl *make_binding_decl(Arena *a, AstDeclKind kind, AstIdent name, AstType *type,
                                  AstExpr *init, uint64_t mods, SrcLoc loc) {
    AstPattern *pat = ARENA_ALLOC(a, AstPattern);
    pat->kind = PAT_IDENT;
    pat->loc = loc;
    pat->as.ident = name;
    AstPatternBinding *b = ARENA_ALLOC(a, AstPatternBinding);
    b->pattern = pat;
    b->type = type;
    b->init = init;
    AstDecl *d = ARENA_ALLOC(a, AstDecl);
    d->kind = kind;
    d->loc = loc;
    d->mods = mods;
    d->as.var_decl.bindings = b;
    d->as.var_decl.binding_count = 1;
    return d;
}

static AstAccessor make_accessor(Arena *a, const char *kind, AstStmt *s0, AstStmt *s1) {
    AstAccessor acc;
    memset(&acc, 0, sizeof(acc));
    acc.kind = sv_from_cstr(kind);
    acc.has_body = true;
    acc.body = ARENA_ALLOC_N(a, AstStmt *, 2);
    acc.body[acc.body_count++] = s0;
    if (s1) acc.body[acc.body_count++] = s1;
    return acc;
}

static void set_accessors(Arena *a, AstPatternBinding *b, const AstAccessor *accs, uint32_t count) {
    b->accessors = ARENA_ALLOC_N(a, AstAccessor, count);
    memcpy(b->accessors, accs, count * sizeof(AstAccessor));
    b->accessor_count = count;
    b->has_accessor_block = true;
}

static AstAttrList make_single_attr(Arena *a, const char *name, SrcLoc loc) {
    AstAttr *item = ARENA_ALLOC(a, AstAttr);
    item->name = sv_from_cstr(arena_copy_cstr(a, name));
    item->raw_args = sv_empty();
    item->has_args = false;
    item->loc = loc;
    AstAttrList list;
    list.items = item;
    list.count = 1;
    return list;
}

static AstAttrList strip_attr_by_name(Arena *a, AstAttrList attrs, const char *target) {
    if (attrs.count == 0) return attrs;
    AstAttr *out = ARENA_ALLOC_N(a, AstAttr, attrs.count);
    uint32_t n = 0;
    for (uint32_t i = 0; i < attrs.count; i++) {
        if (sv_eq_attr(attrs.items[i].name, target)) continue;
        out[n++] = attrs.items[i];
    }
    AstAttrList res;
    res.items = n ? out : NULL;
    res.count = n;
    return res;
}

static AstAttrList strip_attr_if(Arena *a, AstAttrList attrs, AttrPredFn pred) {
    AstAttrList res = { NULL, 0 };
    if (attrs.count == 0) return res;
    AstAttr *out = ARENA_ALLOC_N(a, AstAttr, attrs.count);
    for (uint32_t i = 0; i < attrs.count; i++) {
        if (!pred(attrs.items[i].name)) out[res.count++] = attrs.items[i];
    }
    if (res.count > 0) res.items = out;
    return res;
}

static AstAttrList append_attr(Arena *a, AstAttrList attrs, AstAttr extra) {
    AstAttrList res;
    res.items = ARENA_ALLOC_N(a, AstAttr, (size_t)attrs.count + 1);
    if (attrs.count) memcpy(res.items, attrs.items, attrs.count * sizeof(AstAttr));
    res.items[attrs.count] = extra;
    res.count = attrs.count + 1;
    return res;
}

static bool has_attr_qualified(AstAttrList attrs, const char *a_name, const char *b_name) {
    for (uint32_t i = 0; i < attrs.count; i++) {
        if (sv_eq_attr(attrs.items[i].name, a_name) || sv_eq_attr(attrs.items[i].name, b_name)) {
            return true;
        }
    }
    return false;
}

/* Every accessor other than an observer (get, set, _read, _modify, borrow, mutate, unsafeAddress, ...) makes
 * the property computed. */
static bool is_binding_computed(const AstPatternBinding *b) {
    if (!b->has_accessor_block) return false;
    if (b->accessor_count == 0) return true; /* `var x: Void {}` has an empty getter */
    for (uint32_t i = 0; i < b->accessor_count; i++) {
        const StrView k = b->accessors[i].kind;
        if (!sv_eq_cstr(k, "willSet") && !sv_eq_cstr(k, "didSet")) return true;
    }
    return false;
}

/* ---- Read-only walk over declarations, statements and expressions ---- */

#define WALK_MAX_DEPTH 512u

typedef struct AstWalk AstWalk;
struct AstWalk {
    const MacroConfig *cfg;
    void (*on_decl)(AstWalk *w, const AstDecl *d); /* replaces the walk into d */
    void (*on_name)(AstWalk *w, StrView name);     /* an unqualified name, or any word of unparsed text */
    uint32_t depth;
    bool too_deep;  /* something was not visited */
    bool has_gap;   /* contains an expression of which the parser keeps only a part */
};

static void walk_type(AstWalk *w, const AstType *t);
static void walk_expr(AstWalk *w, const AstExpr *e);
static void walk_stmts(AstWalk *w, AstStmt *const *stmts, uint32_t count);
static void walk_decl(AstWalk *w, const AstDecl *d);

static bool walk_enter(AstWalk *w) {
    if (w->depth >= WALK_MAX_DEPTH) {
        w->too_deep = true;
        return false;
    }
    w->depth++;
    return true;
}

/* The clause that expansion selects, or NULL. Reports nothing: expansion does. */
static const AstIfConfigClause *taken_clause(const MacroConfig *cfg, const AstIfConfigClause *clauses, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        bool take = false;
        if (sv_eq_cstr(clauses[i].directive, "#else")) return &clauses[i];
        if (macro_eval_if_config(cfg, clauses[i].condition, &take) && take) return &clauses[i];
    }
    return NULL;
}

static void walk_name(AstWalk *w, StrView name) {
    if (w->on_name) w->on_name(w, name);
}

static void walk_text(AstWalk *w, StrView s) {
    if (!w->on_name) return;
    for (uint32_t i = 0; i < s.len;) {
        uint32_t start = i;
        while (i < s.len && (isalnum((unsigned char)s.ptr[i]) || s.ptr[i] == '_')) i++;
        if (i > start) w->on_name(w, sv_make(s.ptr + start, i - start));
        else i++;
    }
}

static void walk_attrs(AstWalk *w, AstAttrList attrs) {
    for (uint32_t i = 0; i < attrs.count; i++) {
        walk_text(w, attrs.items[i].name);
        walk_text(w, attrs.items[i].raw_args);
    }
}

static void walk_types(AstWalk *w, AstType *const *types, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) walk_type(w, types[i]);
}

static void walk_type(AstWalk *w, const AstType *t) {
    if (!t || !w->on_name || !walk_enter(w)) return; /* types contain no declarations */
    switch (t->kind) {
        case TYPE_NAMED:
            if (t->as.named.base) walk_type(w, t->as.named.base);
            else walk_name(w, t->as.named.name.name);
            walk_types(w, t->as.named.generic_args, t->as.named.generic_arg_count);
            break;
        case TYPE_SELF:
            walk_name(w, sv_from_cstr("Self"));
            break;
        case TYPE_OPTIONAL:
        case TYPE_IUO:
        case TYPE_ARRAY:
        case TYPE_OPAQUE:
        case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED:
        case TYPE_PACK_EXPANSION:
        case TYPE_PACK_ELEMENT:
            walk_type(w, t->as.unary.inner);
            break;
        case TYPE_DICT:
            walk_type(w, t->as.dict.key);
            walk_type(w, t->as.dict.value);
            break;
        case TYPE_INLINE_ARRAY:
            walk_type(w, t->as.inline_array.elem_type);
            break;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) walk_type(w, t->as.tuple.elems[i].type);
            break;
        case TYPE_FUNC:
            walk_types(w, t->as.func.params, t->as.func.param_count);
            walk_type(w, t->as.func.throws_type);
            walk_type(w, t->as.func.ret_type);
            break;
        case TYPE_COMPOSITION:
            walk_types(w, t->as.comp.types, t->as.comp.type_count);
            break;
        case TYPE_ATTRIBUTED:
            walk_attrs(w, t->as.attributed.attrs);
            walk_type(w, t->as.attributed.inner);
            break;
        case TYPE_METATYPE:
            walk_type(w, t->as.metatype.base);
            break;
        default:
            break;
    }
    w->depth--;
}

static void walk_pattern(AstWalk *w, const AstPattern *p) {
    if (!p || !walk_enter(w)) return;
    switch (p->kind) {
        case PAT_VALUE_BINDING:
            walk_pattern(w, p->as.binding.inner);
            break;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) walk_pattern(w, p->as.tuple.elems[i].pat);
            break;
        case PAT_ENUM_CASE:
            walk_type(w, p->as.enum_case.type);
            walk_pattern(w, p->as.enum_case.sub_pat);
            break;
        case PAT_OPTIONAL:
            walk_pattern(w, p->as.optional.inner);
            break;
        case PAT_IS:
            walk_pattern(w, p->as.is_pat.sub);
            walk_type(w, p->as.is_pat.type);
            break;
        case PAT_EXPR:
            walk_expr(w, p->as.expr_pat.expr);
            break;
        default:
            break;
    }
    w->depth--;
}

static void walk_args(AstWalk *w, const AstCallArg *args, uint32_t count,
                      const AstTrailingClosure *trailers, uint32_t trailer_count) {
    for (uint32_t i = 0; i < count; i++) walk_expr(w, args[i].value);
    for (uint32_t i = 0; i < trailer_count; i++) walk_expr(w, trailers[i].closure);
}

static void walk_conds(AstWalk *w, const AstCondition *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        walk_pattern(w, conds[i].pattern);
        walk_type(w, conds[i].type);
        walk_expr(w, conds[i].expr);
    }
}

static void walk_cases(AstWalk *w, const AstSwitchCase *cases, uint32_t count) {
    if (!walk_enter(w)) return;
    for (uint32_t i = 0; i < count; i++) {
        const AstSwitchCase *sc = &cases[i];
        if (sc->directive) continue;
        if (sc->if_config_count > 0) {
            const AstIfConfigClause *cl = taken_clause(w->cfg, sc->if_config, sc->if_config_count);
            if (cl && cl->case_count == 0 && cl->stmt_count > 0) w->has_gap = true; /* it did not parse */
            if (cl) walk_cases(w, cl->cases, cl->case_count);
            continue;
        }
        for (uint32_t j = 0; j < sc->pattern_count; j++) {
            walk_pattern(w, sc->patterns[j]);
            walk_expr(w, sc->where_clauses[j]);
        }
        walk_stmts(w, sc->stmts, sc->stmt_count);
    }
    w->depth--;
}

static void walk_stmt(AstWalk *w, const AstStmt *s) {
    if (!s || !walk_enter(w)) return;
    switch (s->kind) {
        case STMT_DECL:
            walk_decl(w, s->as.decl);
            break;
        case STMT_EXPR:
        case STMT_RETURN:
        case STMT_THROW:
            walk_expr(w, s->as.expr);
            break;
        case STMT_DEFER:
            walk_stmts(w, s->as.block.body, s->as.block.body_count);
            break;
        case STMT_IF:
        case STMT_GUARD:
            walk_conds(w, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
            walk_stmts(w, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
            walk_stmt(w, s->as.if_stmt.else_if);
            walk_stmts(w, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
            break;
        case STMT_SWITCH:
            walk_expr(w, s->as.switch_stmt.subject);
            walk_cases(w, s->as.switch_stmt.cases, s->as.switch_stmt.case_count);
            break;
        case STMT_FOR_IN:
            walk_pattern(w, s->as.for_in.pattern);
            walk_type(w, s->as.for_in.type);
            walk_expr(w, s->as.for_in.sequence);
            walk_expr(w, s->as.for_in.where_expr);
            walk_stmts(w, s->as.for_in.body, s->as.for_in.body_count);
            break;
        case STMT_WHILE:
            walk_conds(w, s->as.while_stmt.conds, s->as.while_stmt.cond_count);
            walk_stmts(w, s->as.while_stmt.body, s->as.while_stmt.body_count);
            break;
        case STMT_REPEAT_WHILE:
            walk_stmts(w, s->as.repeat_while.body, s->as.repeat_while.body_count);
            walk_expr(w, s->as.repeat_while.cond);
            break;
        case STMT_DO:
            walk_type(w, s->as.do_stmt.throws_type);
            walk_stmts(w, s->as.do_stmt.body, s->as.do_stmt.body_count);
            for (uint32_t i = 0; i < s->as.do_stmt.catch_count; i++) {
                const AstCatchClause *cc = &s->as.do_stmt.catches[i];
                for (uint32_t j = 0; j < cc->pattern_count; j++) {
                    walk_pattern(w, cc->patterns[j]);
                    walk_expr(w, cc->where_clauses[j]);
                }
                walk_stmts(w, cc->body, cc->body_count);
            }
            break;
        case STMT_LABELED:
            walk_stmt(w, s->as.labeled.stmt);
            break;
        case STMT_IF_CONFIG: {
            const AstIfConfigClause *cl =
                taken_clause(w->cfg, s->as.if_config.clauses, s->as.if_config.clause_count);
            if (cl) walk_stmts(w, cl->stmts, cl->stmt_count);
            break;
        }
        default:
            break;
    }
    w->depth--;
}

static void walk_stmts(AstWalk *w, AstStmt *const *stmts, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) walk_stmt(w, stmts[i]);
}

static void walk_expr(AstWalk *w, const AstExpr *e) {
    if (!e || !walk_enter(w)) return;
    switch (e->kind) {
        case EXPR_IDENT:
            walk_name(w, e->as.ident.name);
            break;
        case EXPR_STRING_INTERP:
            for (uint32_t i = 0; i < e->as.interp.part_count; i++) walk_expr(w, e->as.interp.parts[i]);
            break;
        case EXPR_MEMBER:
        case EXPR_OPTIONAL_CHAIN:
            walk_expr(w, e->as.member.base);
            break;
        case EXPR_FORCE_UNWRAP:
        case EXPR_AWAIT:
        case EXPR_UNSAFE:
        case EXPR_CONSUME:
        case EXPR_COPY:
        case EXPR_EACH:
        case EXPR_REPEAT:
        case EXPR_INOUT:
            walk_expr(w, e->as.unary.inner);
            break;
        case EXPR_TRY:
            walk_expr(w, e->as.try_expr.expr);
            break;
        case EXPR_CALL:
        case EXPR_SUBSCRIPT:
            walk_expr(w, e->as.call.callee);
            walk_args(w, e->as.call.args, e->as.call.arg_count, e->as.call.trailers, e->as.call.trailer_count);
            break;
        case EXPR_SPECIALIZE:
            walk_expr(w, e->as.specialize.base);
            walk_types(w, e->as.specialize.type_args, e->as.specialize.type_arg_count);
            break;
        case EXPR_PREFIX:
        case EXPR_POSTFIX:
        case EXPR_BINARY:
        case EXPR_ASSIGN:
            walk_expr(w, e->as.op_expr.lhs);
            walk_expr(w, e->as.op_expr.rhs);
            break;
        case EXPR_TERNARY:
            walk_expr(w, e->as.ternary.cond);
            walk_expr(w, e->as.ternary.then_expr);
            walk_expr(w, e->as.ternary.else_expr);
            break;
        case EXPR_CAST:
            walk_expr(w, e->as.cast.expr);
            walk_type(w, e->as.cast.type);
            break;
        case EXPR_CLOSURE:
            for (uint32_t i = 0; i < e->as.closure.capture_count; i++) {
                walk_name(w, e->as.closure.captures[i].name.name);
                walk_expr(w, e->as.closure.captures[i].init);
            }
            for (uint32_t i = 0; i < e->as.closure.param_count; i++) walk_type(w, e->as.closure.params[i].type);
            walk_type(w, e->as.closure.throws_type);
            walk_type(w, e->as.closure.ret_type);
            walk_stmts(w, e->as.closure.body, e->as.closure.body_count);
            break;
        case EXPR_TUPLE:
            walk_args(w, e->as.tuple.elems, e->as.tuple.elem_count, NULL, 0);
            break;
        case EXPR_ARRAY:
            for (uint32_t i = 0; i < e->as.array.elem_count; i++) walk_expr(w, e->as.array.elems[i]);
            break;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
                walk_expr(w, e->as.dict.elems[i].key);
                walk_expr(w, e->as.dict.elems[i].value);
            }
            break;
        case EXPR_KEYPATH:
            walk_type(w, e->as.keypath.root_type);
            walk_text(w, e->as.keypath.path_raw);
            break;
        case EXPR_POUND_EXPR: /* previews are stripped */
            if (!sv_eq_cstr(e->as.pound.name, "#Preview")) {
                walk_args(w, e->as.pound.args, e->as.pound.arg_count, e->as.pound.trailers, e->as.pound.trailer_count);
            }
            break;
        case EXPR_IF:
        case EXPR_SWITCH:
        case EXPR_DO:
            walk_stmt(w, e->as.stmt_expr.stmt);
            break;
        case EXPR_TYPE:
            walk_type(w, e->as.type_expr.type);
            break;
        case EXPR_IF_CONFIG: { /* the innermost expression of a chain is an EXPR_ERROR, so this also sets has_gap */
            const AstIfConfigClause *cl =
                taken_clause(w->cfg, e->as.if_config.clauses, e->as.if_config.clause_count);
            if (!e->as.if_config.base || (cl && !cl->chain)) w->has_gap = true;
            walk_expr(w, e->as.if_config.base);
            if (cl) walk_expr(w, cl->chain);
            break;
        }
        case EXPR_ERROR:
            w->has_gap = true;
            break;
        default:
            break;
    }
    w->depth--;
}

static void walk_accessors(AstWalk *w, const AstAccessor *accs, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) walk_stmts(w, accs[i].body, accs[i].body_count);
}

static void walk_params(AstWalk *w, const AstParam *params, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        walk_type(w, params[i].type);
        walk_expr(w, params[i].default_val);
    }
}

static void walk_decls(AstWalk *w, AstDecl *const *decls, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) walk_decl(w, decls[i]);
}

static void walk_decl_children(AstWalk *w, const AstDecl *d) {
    walk_attrs(w, d->attrs);
    switch (d->kind) {
        case DECL_STRUCT:
        case DECL_CLASS:
        case DECL_ACTOR:
        case DECL_ENUM:
        case DECL_PROTOCOL:
        case DECL_EXTENSION:
            walk_type(w, d->as.type_decl.ext_type);
            walk_types(w, d->as.type_decl.inherits, d->as.type_decl.inherit_count);
            for (uint32_t i = 0; i < d->as.type_decl.generics.param_count; i++) {
                walk_type(w, d->as.type_decl.generics.params[i].constraint);
            }
            walk_decls(w, d->as.type_decl.members, d->as.type_decl.member_count);
            break;
        case DECL_ENUM_CASE:
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++) {
                walk_params(w, d->as.enum_case.elems[i].assoc_params, d->as.enum_case.elems[i].assoc_count);
                walk_expr(w, d->as.enum_case.elems[i].raw_value);
            }
            break;
        case DECL_FUNC:
        case DECL_INIT:
        case DECL_DEINIT:
        case DECL_SUBSCRIPT:
            walk_params(w, d->as.func_decl.params, d->as.func_decl.param_count);
            walk_type(w, d->as.func_decl.throws_type);
            walk_type(w, d->as.func_decl.ret_type);
            walk_stmts(w, d->as.func_decl.body, d->as.func_decl.body_count);
            walk_accessors(w, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
            break;
        case DECL_VAR:
        case DECL_LET:
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
                const AstPatternBinding *b = &d->as.var_decl.bindings[i];
                walk_pattern(w, b->pattern);
                walk_type(w, b->type);
                walk_expr(w, b->init);
                walk_accessors(w, b->accessors, b->accessor_count);
            }
            break;
        case DECL_TYPEALIAS:
        case DECL_ASSOCIATEDTYPE:
            walk_type(w, d->as.alias_decl.aliased_type);
            break;
        case DECL_POUND_EXPR:
            walk_expr(w, d->as.pound_decl.expr);
            break;
        case DECL_STMT:
            walk_stmt(w, d->as.stmt_decl.stmt);
            break;
        default:
            break;
    }
}

static void walk_decl(AstWalk *w, const AstDecl *d) {
    if (!d || !walk_enter(w)) return;
    if (d->kind == DECL_IF_CONFIG) {
        const AstIfConfigClause *cl = taken_clause(w->cfg, d->as.if_config.clauses, d->as.if_config.clause_count);
        if (cl) walk_decls(w, cl->decls, cl->decl_count);
    } else if (w->on_decl) {
        w->on_decl(w, d);
    } else {
        walk_decl_children(w, d);
    }
    w->depth--;
}

/* ---- Name resolution within the file ----
 *
 * An index of what this file declares, built on first use. Other files cannot be seen, so a
 * name that is not found is assumed to be declared elsewhere. A name whose meaning depends on
 * rules not modeled here (inherited members, several candidates, local declarations) is
 * reported as unsure rather than guessed. */

typedef enum NameKind {
    KIND_TYPE,      /* nominal type or typealias */
    KIND_EXTENSION, /* named after the last component of the extended type */
    KIND_MACRO,     /* never hides a type */
    KIND_VALUE,     /* a function or variable whose name is not one of a type */
    KIND_OTHER,     /* anything else that can hide a type, or that callers look for */
} NameKind;

typedef struct NameEntry {
    StrView name;
    const AstDecl *decl;            /* NULL for generic parameters */
    const struct NameEntry *parent; /* enclosing type or extension, NULL at file level */
    NameKind kind;
    bool local;                     /* declared inside a function, accessor or closure */
    struct NameEntry *next;         /* in the same bucket */
    struct NameEntry *next_extension;
} NameEntry;

#define NAME_BUCKETS 256u

/* Names under which initializers are indexed. */
#define INIT_NO_ARGS "init()"
#define INIT_RAW_VALUE "init(rawValue:)"

typedef struct NameIndex {
    bool built;
    bool incomplete; /* code nested too deeply was not visited */
    bool never_conforms; /* an extension makes Never conform to something else */
    NameEntry *buckets[NAME_BUCKETS];
    NameEntry *extensions;
    uint32_t nesting; /* of resolve_nominal; an alias may be qualified by itself */
} NameIndex;

typedef struct IndexWalk {
    AstWalk walk; /* first, so that the callback can get back to this struct */
    Arena *arena;
    NameIndex *ix;
    const NameEntry *parent;
    bool local;
    uint32_t type_count;
} IndexWalk;

/* Scope of a declaration the index does not contain: nothing can be resolved from it. */
static const NameEntry k_unindexed = { .kind = KIND_OTHER, .local = true };

typedef enum NameResult {
    NAME_NONE,   /* not declared in this file */
    NAME_TYPE,
    NAME_UNSURE, /* declared here, but not certainly the type that is meant */
} NameResult;

typedef enum Tri { TRI_NO, TRI_YES, TRI_UNSURE } Tri;

static Tri tri_or(Tri x, Tri y) {
    if (x == TRI_YES || y == TRI_YES) return TRI_YES;
    return x == TRI_UNSURE || y == TRI_UNSURE ? TRI_UNSURE : TRI_NO;
}

static bool sv_is_type_like(StrView s) {
    return s.len > 0 && isupper((unsigned char)s.ptr[0]);
}

static bool decl_is_type(const AstDecl *d) {
    return d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ACTOR ||
           d->kind == DECL_ENUM || d->kind == DECL_PROTOCOL;
}

static const AstType *strip_type_attrs(const AstType *t) {
    while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner; /* @unchecked Sendable */
    return t;
}

static StrView type_last_name(const AstType *t) {
    t = strip_type_attrs(t);
    if (!t) return sv_empty();
    switch (t->kind) {
        case TYPE_NAMED:    return t->as.named.name.name;
        case TYPE_ARRAY:    return sv_from_cstr("Array");
        case TYPE_DICT:     return sv_from_cstr("Dictionary");
        case TYPE_OPTIONAL: return sv_from_cstr("Optional");
        default:            return sv_empty();
    }
}

/* Library functions that never return; the index records whether the file declares its own. */
static const char *const k_never[] = { "fatalError", "preconditionFailure" };

/* Names of functions and variables that can hide a type or a function in k_never. */
static bool value_name_matters(StrView name) {
    return sv_is_type_like(name) || sv_eq_cstr(name, k_never[0]) || sv_eq_cstr(name, k_never[1]);
}

static NameEntry *index_add(IndexWalk *iw, StrView name, const AstDecl *d, NameKind kind) {
    NameEntry *e = ARENA_ALLOC(iw->arena, NameEntry);
    e->name = name;
    e->decl = d;
    e->parent = iw->parent;
    e->kind = kind;
    e->local = iw->local;
    NameEntry **bucket = &iw->ix->buckets[sv_hash(name) % NAME_BUCKETS];
    e->next = *bucket;
    *bucket = e;
    if (kind == KIND_EXTENSION) {
        e->next_extension = iw->ix->extensions;
        iw->ix->extensions = e;
    }
    if (kind == KIND_TYPE) iw->type_count++;
    return e;
}

/* True for Never and the protocols it conforms to. */
static bool is_never_or_its_protocol(StrView name) {
    static const char *const k_names[] = {
        "Never", "Equatable", "Hashable", "Comparable", "Error", "Identifiable", "Encodable", "Decodable", "Sendable",
    };
    for (size_t i = 0; i < sizeof(k_names) / sizeof(k_names[0]); i++) {
        if (sv_eq_cstr(name, k_names[i])) return true;
    }
    return false;
}

static void index_generics(IndexWalk *iw, const AstGenericClause *g) {
    for (uint32_t i = 0; i < g->param_count; i++) index_add(iw, g->params[i].name.name, NULL, KIND_OTHER);
}

static bool params_all_optional(const AstDecl *f) {
    for (uint32_t i = 0; i < f->as.func_decl.param_count; i++) {
        if (!f->as.func_decl.params[i].default_val && !f->as.func_decl.params[i].is_variadic) return false;
    }
    return true;
}

static bool init_is_raw_value(const AstDecl *f) {
    if (f->as.func_decl.param_count != 1) return false;
    const AstParam *p = &f->as.func_decl.params[0];
    return sv_eq_cstr(p->label.len > 0 ? p->label : p->name.name, "rawValue");
}

static void index_decl(AstWalk *w, const AstDecl *d) {
    IndexWalk *iw = (IndexWalk *)w;
    const NameEntry *parent = iw->parent;
    const bool local = iw->local;
    switch (d->kind) {
        case DECL_STRUCT:
        case DECL_CLASS:
        case DECL_ACTOR:
        case DECL_ENUM:
        case DECL_PROTOCOL:
            iw->parent = index_add(iw, d->as.type_decl.name.name, d, KIND_TYPE);
            /* the primary associated types in `protocol P<T>` are not generic parameters */
            if (d->kind != DECL_PROTOCOL) index_generics(iw, &d->as.type_decl.generics);
            walk_decls(w, d->as.type_decl.members, d->as.type_decl.member_count);
            iw->parent = parent;
            return;
        case DECL_EXTENSION:
            iw->parent = index_add(iw, type_last_name(d->as.type_decl.ext_type), d, KIND_EXTENSION);
            iw->ix->never_conforms |= sv_eq_cstr(iw->parent->name, "Never") && d->as.type_decl.inherit_count > 0;
            walk_decls(w, d->as.type_decl.members, d->as.type_decl.member_count);
            iw->parent = parent;
            return;
        case DECL_TYPEALIAS:
            index_add(iw, d->as.alias_decl.name.name, d, KIND_TYPE);
            return;
        case DECL_ASSOCIATEDTYPE:
            index_add(iw, d->as.alias_decl.name.name, d, KIND_OTHER);
            return;
        case DECL_MACRO:
            index_add(iw, d->as.macro_decl.name.name, d, KIND_MACRO);
            return;
        case DECL_FUNC: {
            StrView name = d->as.func_decl.name.name;
            index_add(iw, name, d, value_name_matters(name) ? KIND_OTHER : KIND_VALUE);
            break;
        }
        case DECL_INIT:
            if (params_all_optional(d)) index_add(iw, sv_from_cstr(INIT_NO_ARGS), d, KIND_OTHER);
            if (init_is_raw_value(d)) index_add(iw, sv_from_cstr(INIT_RAW_VALUE), d, KIND_OTHER);
            break;
        case DECL_VAR:
        case DECL_LET:
            for (uint32_t i = 0; !local && i < d->as.var_decl.binding_count; i++) {
                const AstPattern *p = d->as.var_decl.bindings[i].pattern;
                if (!p || p->kind != PAT_IDENT) continue;
                StrView name = p->as.ident.name;
                const bool is_static = (d->mods & (MOD_STATIC | MOD_CLASS)) != 0;
                const bool matters = value_name_matters(name) || (!is_static && sv_eq_cstr(name, "rawValue"));
                index_add(iw, name, d, matters ? KIND_OTHER : KIND_VALUE);
            }
            break;
        default:
            break;
    }
    const uint32_t types_before = iw->type_count;
    iw->local = true;
    walk_decl_children(w, d);
    /* A function's generic parameters matter only to types declared in it. */
    if (iw->type_count > types_before &&
        (d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT)) {
        index_generics(iw, &d->as.func_decl.generics);
    }
    iw->local = local;
}

static const NameIndex *name_index(const MacroCtx *ctx) {
    NameIndex *ix = ctx->names;
    if (!ix->built) {
        ix->built = true;
        IndexWalk iw;
        memset(&iw, 0, sizeof(iw));
        iw.walk.cfg = ctx->cfg;
        iw.walk.on_decl = index_decl;
        iw.arena = ctx->arena;
        iw.ix = ix;
        walk_decls(&iw.walk, ctx->file_decls, ctx->file_decl_count);
        ix->incomplete = iw.walk.too_deep;
    }
    return ix;
}

/* The entry called `name` that follows e, or the first one if e is NULL. */
static const NameEntry *next_named(const NameIndex *ix, StrView name, const NameEntry *e) {
    e = e ? e->next : ix->buckets[sv_hash(name) % NAME_BUCKETS];
    while (e && !sv_eq(e->name, name)) e = e->next;
    return e;
}

/* As next_named, for what can hide a type. */
static const NameEntry *next_candidate(const NameIndex *ix, StrView name, const NameEntry *e) {
    do e = next_named(ix, name, e);
    while (e && (e->kind == KIND_EXTENSION || e->kind == KIND_MACRO || e->kind == KIND_VALUE));
    return e;
}

static bool file_declares_macro(const MacroCtx *ctx, StrView name) {
    const NameIndex *ix = name_index(ctx);
    for (const NameEntry *e = next_named(ix, name, NULL); e; e = next_named(ix, name, e)) {
        if (e->kind == KIND_MACRO) return true;
    }
    return false;
}

/* The entry of a type or extension; NULL, the file scope, for NULL. */
static const NameEntry *entry_of(const MacroCtx *ctx, const AstDecl *d) {
    if (!d) return NULL;
    const NameIndex *ix = name_index(ctx);
    StrView name = d->kind == DECL_EXTENSION ? type_last_name(d->as.type_decl.ext_type) : d->as.type_decl.name.name;
    for (const NameEntry *e = next_named(ix, name, NULL); e; e = next_named(ix, name, e)) {
        if (e->decl == d) return e;
    }
    return &k_unindexed;
}

static const NameEntry *current_scope(const MacroCtx *ctx) {
    return entry_of(ctx, ctx->type_depth > 0 ? ctx->type_stack[ctx->type_depth - 1] : NULL);
}

/* The scope in which e is declared; its inheritance clause is looked up there. */
static const NameEntry *scope_around(const NameEntry *e) {
    return e == &k_unindexed ? e : e->parent;
}

/* True if this file declares a function or a non-local variable called `name`, one of k_never, anywhere. */
static bool file_declares_func(const MacroCtx *ctx, const char *name) {
    const NameIndex *ix = name_index(ctx);
    return ix->incomplete || next_candidate(ix, sv_from_cstr(name), NULL);
}

static bool is_typealias_name(const NameIndex *ix, StrView name) {
    for (const NameEntry *e = next_candidate(ix, name, NULL); e; e = next_candidate(ix, name, e)) {
        if (e->decl && e->decl->kind == DECL_TYPEALIAS) return true;
    }
    return false;
}

static bool is_library_protocol(StrView name) {
    static const char *const k_protocols[] = {
        "Sendable", "Equatable", "Hashable", "Comparable", "Identifiable", "Codable", "Encodable",
        "Decodable", "Error", "CustomStringConvertible", "CustomDebugStringConvertible",
        "ObservableObject", "AnyObject", "Observable",
    };
    for (size_t i = 0; i < sizeof(k_protocols) / sizeof(k_protocols[0]); i++) {
        if (sv_eq_cstr(name, k_protocols[i])) return true;
    }
    return false;
}

/* Classes of the library that are often inherited from. None is observable. */
static bool is_library_class(StrView name) {
    static const char *const k_classes[] = {
        "NSObject", "NSManagedObject", "NSResponder", "NSView", "NSViewController", "NSWindowController",
        "UIResponder", "UIView", "UIViewController", "XCTestCase",
    };
    for (size_t i = 0; i < sizeof(k_classes) / sizeof(k_classes[0]); i++) {
        if (sv_eq_cstr(name, k_classes[i])) return true;
    }
    return false;
}

/* `Name` as the qualifier in `Name.T`: a library, or a module this file imports. */
static bool is_module_name(const MacroCtx *ctx, const AstType *t) {
    static const char *const k_modules[] = {
        "Swift", "Observation", "SwiftUI", "SwiftUICore", "Foundation", "Combine", "CoreGraphics",
    };
    if (t->kind != TYPE_NAMED || t->as.named.base || t->as.named.generic_arg_count > 0) return false;
    StrView name = t->as.named.name.name;
    for (size_t i = 0; i < sizeof(k_modules) / sizeof(k_modules[0]); i++) {
        if (sv_eq_cstr(name, k_modules[i])) return true;
    }
    for (uint32_t i = 0; i < ctx->file_decl_count; i++) {
        const AstDecl *d = ctx->file_decls[i];
        if (!d || d->kind != DECL_IMPORT) continue;
        StrView path = d->as.import_decl.path;
        if (path.len >= name.len && memcmp(path.ptr, name.ptr, name.len) == 0 &&
            (path.len == name.len || path.ptr[name.len] == '.')) {
            return true;
        }
    }
    return false;
}

/* True if nothing nested in a type of this file becomes visible through these inherited types: they are
 * library protocols or raw types. */
static bool inherits_only_library(const MacroCtx *ctx, AstType *const *types, uint32_t count) {
    static const char *const k_others[] = {
        "View", "ViewModifier", "App", "Scene", "PreviewProvider", "CaseIterable", "RawRepresentable", "OptionSet",
        "LocalizedError", "String", "Character", "Int", "Int8", "Int16", "Int32", "Int64",
        "UInt", "UInt8", "UInt16", "UInt32", "UInt64", "Double", "Float",
    };
    const NameIndex *ix = name_index(ctx);
    for (uint32_t i = 0; i < count; i++) {
        const AstType *t = strip_type_attrs(types[i]);
        if (t && t->kind == TYPE_SUPPRESSED) continue;
        if (t && t->kind == TYPE_COMPOSITION) {
            if (!inherits_only_library(ctx, t->as.comp.types, t->as.comp.type_count)) return false;
            continue;
        }
        if (!t || t->kind != TYPE_NAMED || (t->as.named.base && !is_module_name(ctx, t->as.named.base))) return false;
        StrView name = t->as.named.name.name;
        bool known = is_library_protocol(name);
        for (size_t k = 0; !known && k < sizeof(k_others) / sizeof(k_others[0]); k++) {
            known = sv_eq_cstr(name, k_others[k]);
        }
        if (!known || (!t->as.named.base && next_candidate(ix, name, NULL))) return false;
    }
    return true;
}

/* True if the type that `level` declares or extends may have members from types that cannot be listed. */
static bool may_inherit_members(const MacroCtx *ctx, const NameEntry *level) {
    static const char *const k_final_types[] = {
        "EnvironmentValues", "Transaction", "ContainerValues", "FocusedValues",
    };
    const NameIndex *ix = name_index(ctx);
    if (is_typealias_name(ix, level->name)) return true;
    bool declared = false;
    for (const NameEntry *e = next_named(ix, level->name, NULL); e; e = next_named(ix, level->name, e)) {
        if (!e->decl || (e->kind != KIND_EXTENSION && !decl_is_type(e->decl))) continue;
        declared |= e->kind == KIND_TYPE;
        const AstDecl *d = e->decl;
        if (!inherits_only_library(ctx, d->as.type_decl.inherits, d->as.type_decl.inherit_count)) return true;
    }
    for (size_t i = 0; !declared && i < sizeof(k_final_types) / sizeof(k_final_types[0]); i++) {
        declared = sv_eq_cstr(level->name, k_final_types[i]);
    }
    return !declared;
}

/* True if `owner` may be the type that `level` declares or extends, or one that encloses it. */
static bool may_be_same_type(const NameIndex *ix, const NameEntry *owner, const NameEntry *level) {
    if (sv_eq(owner->name, level->name)) return true;
    if (owner->kind == KIND_EXTENSION && is_typealias_name(ix, owner->name)) return true;
    if (level->kind != KIND_EXTENSION) return false;
    const AstType *t = strip_type_attrs(level->decl->as.type_decl.ext_type);
    while (t && t->kind == TYPE_NAMED) {
        if (sv_eq(t->as.named.name.name, owner->name)) return true;
        t = t->as.named.base;
    }
    return false;
}

/* True if a `name` that is not declared directly in `level` may be visible as one of its members. */
static bool may_see_through(const MacroCtx *ctx, const NameEntry *level, StrView name) {
    const NameIndex *ix = name_index(ctx);
    const bool open = may_inherit_members(ctx, level);
    for (const NameEntry *c = next_candidate(ix, name, NULL); c; c = next_candidate(ix, name, c)) {
        if (!c->parent) continue;
        bool encloses = false; /* the search gets there anyway */
        for (const NameEntry *s = level; s && !encloses; s = s->parent) encloses = s == c->parent;
        if (!encloses && ((open && c->decl) || may_be_same_type(ix, c->parent, level))) return true;
    }
    return false;
}

/* Looks up an unqualified type name from `scope` outwards. *out is set for NAME_TYPE only. */
static NameResult lookup_name(const MacroCtx *ctx, const NameEntry *scope, StrView name, const NameEntry **out) {
    *out = NULL;
    const NameIndex *ix = name_index(ctx);
    if (ix->incomplete || scope == &k_unindexed) return NAME_UNSURE;
    const NameEntry *first = next_candidate(ix, name, NULL);
    if (!first) return NAME_NONE;
    for (const NameEntry *c = first; c; c = next_candidate(ix, name, c)) {
        if (c->local) return NAME_UNSURE;
    }
    for (const NameEntry *level = scope;; level = level->parent) {
        const NameEntry *found = NULL;
        for (const NameEntry *c = first; c; c = next_candidate(ix, name, c)) {
            if (c->parent != level) continue;
            if (found) return NAME_UNSURE;
            found = c;
        }
        if (found) {
            if (found->kind != KIND_TYPE) return NAME_UNSURE;
            *out = found;
            return NAME_TYPE;
        }
        if (!level) return NAME_NONE;
        if (may_see_through(ctx, level, name)) return NAME_UNSURE;
    }
}

static bool is_declared_here(const MacroCtx *ctx, const NameEntry *scope, const char *name) {
    const NameEntry *e;
    return lookup_name(ctx, scope, sv_from_cstr(name), &e) != NAME_NONE;
}

static NameResult resolve_nominal(const MacroCtx *ctx, const NameEntry *scope, const AstType *t, const NameEntry **out);

/* Resolves a possibly qualified type name. The result may be a typealias. */
static NameResult resolve_type(const MacroCtx *ctx, const NameEntry *scope, const AstType *t, const NameEntry **out) {
    *out = NULL;
    t = strip_type_attrs(t);
    if (!t || t->kind != TYPE_NAMED) return NAME_UNSURE;
    StrView name = t->as.named.name.name;
    const AstType *base = t->as.named.base;
    if (!base) return lookup_name(ctx, scope, name, out);

    const NameIndex *ix = name_index(ctx);
    if (ix->incomplete) return NAME_UNSURE;
    if (!next_candidate(ix, name, NULL)) return NAME_NONE;
    const NameEntry *owner;
    const NameResult r = resolve_nominal(ctx, scope, base, &owner);
    if (r == NAME_UNSURE) return NAME_UNSURE;
    const bool is_module = r == NAME_NONE && is_module_name(ctx, base);
    const NameEntry *found = NULL;
    for (const NameEntry *c = next_candidate(ix, name, NULL); c; c = next_candidate(ix, name, c)) {
        if (owner) {
            if (c->parent != owner) continue;
            if (found || c->local) return NAME_UNSURE;
            found = c;
        } else if (!c->local && (c->parent ? sv_eq(c->parent->name, type_last_name(base)) : !is_module)) {
            return NAME_UNSURE; /* the qualifier may be the name of this module, or a type extended here */
        }
    }
    if (!found) return owner && may_see_through(ctx, owner, name) ? NAME_UNSURE : NAME_NONE;
    if (found->kind != KIND_TYPE) return NAME_UNSURE;
    *out = found;
    return NAME_TYPE;
}

/* As resolve_type, following typealiases. An alias of a type from elsewhere gives NAME_UNSURE. */
static NameResult resolve_nominal(const MacroCtx *ctx, const NameEntry *scope, const AstType *t,
                                  const NameEntry **out) {
    *out = NULL;
    if (ctx->names->nesting >= 16) return NAME_UNSURE;
    ctx->names->nesting++;
    NameResult r = resolve_type(ctx, scope, t, out);
    for (uint32_t i = 0; r == NAME_TYPE && (*out)->decl->kind == DECL_TYPEALIAS; i++) {
        const NameEntry *alias = *out;
        r = i < 16 ? resolve_type(ctx, alias->parent, alias->decl->as.alias_decl.aliased_type, out) : NAME_UNSURE;
        if (r == NAME_NONE) r = NAME_UNSURE;
        if (r != NAME_TYPE) *out = NULL;
    }
    ctx->names->nesting--;
    return r;
}

/* Follows typealiases declared in this file. */
static const AstType *strip_typealiases(const MacroCtx *ctx, const NameEntry *scope, const AstType *t) {
    const NameEntry *e;
    for (uint32_t i = 0; i < 16 && resolve_type(ctx, scope, t, &e) == NAME_TYPE; i++) {
        if (e->decl->kind != DECL_TYPEALIAS) break;
        t = e->decl->as.alias_decl.aliased_type;
        scope = e->parent;
    }
    return t;
}

/* True if the type contains, or an extension adds, a declaration with the type's own name. */
static bool nests_own_name(const MacroCtx *ctx, const NameEntry *type) {
    const NameIndex *ix = name_index(ctx);
    for (const NameEntry *c = next_candidate(ix, type->name, NULL); c; c = next_candidate(ix, type->name, c)) {
        const NameEntry *in = c->parent;
        if (in && (in == type || (in->kind == KIND_EXTENSION && sv_eq(in->name, type->name)))) return true;
    }
    return false;
}

/* ---- Conformance to a library protocol ---- */

typedef struct ConformQuery {
    const MacroCtx *ctx;
    const char *module;
    const char *protocol;
    uint32_t budget; /* declarations left to visit; the graph may have many paths */
} ConformQuery;

typedef struct OpenEntry { /* declarations being visited, to stop at a cycle */
    const struct OpenEntry *outer;
    const NameEntry *entry;
} OpenEntry;

static bool attr_is_observable(StrView name) {
    return sv_eq_attr(name, "Observable") || sv_eq_attr(name, "Observation.Observable");
}

static Tri entry_conforms(ConformQuery *q, const NameEntry *e, const OpenEntry *outer);

/* Does inheriting from t, written in `scope`, give the conformance? */
static Tri type_conforms(ConformQuery *q, const NameEntry *scope, const AstType *t, const OpenEntry *outer) {
    t = strip_type_attrs(t);
    if (!t || t->kind == TYPE_SUPPRESSED) return TRI_NO;
    if (t->kind == TYPE_COMPOSITION) {
        Tri any = TRI_NO;
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
            any = tri_or(any, type_conforms(q, scope, t->as.comp.types[i], outer));
        }
        return any;
    }
    const NameEntry *e;
    switch (resolve_type(q->ctx, scope, t, &e)) {
        case NAME_TYPE:   return entry_conforms(q, e, outer);
        case NAME_UNSURE: return TRI_UNSURE;
        default:          break;
    }
    const AstType *base = t->as.named.base;
    const bool right_module = !base || (is_module_name(q->ctx, base) && sv_eq_cstr(type_last_name(base), q->module));
    const bool is_protocol = right_module && t->as.named.generic_arg_count == 0 &&
                             sv_eq_cstr(t->as.named.name.name, q->protocol);
    return is_protocol ? TRI_YES : TRI_NO; /* a type from another file: see the header */
}

static Tri any_conforms(ConformQuery *q, const NameEntry *scope, const AstDecl *d, const OpenEntry *outer) {
    Tri any = TRI_NO;
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count && any != TRI_YES; i++) {
        any = tri_or(any, type_conforms(q, scope, d->as.type_decl.inherits[i], outer));
    }
    return any;
}

/* Does the declared type conform by its own clauses, those of extensions here, or what it inherits from? */
static Tri entry_conforms(ConformQuery *q, const NameEntry *e, const OpenEntry *outer) {
    for (const OpenEntry *o = outer; o; o = o->outer) {
        if (o->entry == e) return TRI_NO;
    }
    if (q->budget == 0) return TRI_UNSURE;
    q->budget--;
    const OpenEntry self = { outer, e };
    const NameEntry *scope = scope_around(e);
    const AstDecl *d = e->decl;
    if (d->kind == DECL_TYPEALIAS) return type_conforms(q, scope, d->as.alias_decl.aliased_type, &self);
    if (strcmp(q->protocol, "Observable") == 0 && d->kind == DECL_CLASS && find_attr(d->attrs, attr_is_observable)) {
        return TRI_YES; /* not expanded yet */
    }

    Tri result = any_conforms(q, scope, d, &self);
    if (d->kind == DECL_PROTOCOL) { /* protocol P where Self: Q */
        for (uint32_t i = 0; i < d->as.type_decl.where_clause.req_count && result != TRI_YES; i++) {
            const AstGenericReq *req = &d->as.type_decl.where_clause.reqs[i];
            if (req->kind != REQ_CONFORM || !req->lhs || req->lhs->kind != TYPE_SELF) continue;
            result = tri_or(result, type_conforms(q, scope, req->rhs, &self));
        }
        return result;
    }
    const NameIndex *ix = name_index(q->ctx);
    for (const NameEntry *x = ix->extensions; x && result != TRI_YES; x = x->next_extension) {
        if (x->decl->as.type_decl.inherit_count == 0) continue;
        if (!sv_eq(x->name, e->name) && !is_typealias_name(ix, x->name)) continue;
        const NameEntry *target;
        const NameResult r = resolve_nominal(q->ctx, NULL, x->decl->as.type_decl.ext_type, &target);
        if (r == NAME_NONE || (r == NAME_TYPE && target != e)) continue;
        const bool conditional = x->decl->as.type_decl.where_clause.req_count > 0;
        Tri added = any_conforms(q, NULL, x->decl, &self);
        if (added == TRI_YES && (r != NAME_TYPE || conditional)) added = TRI_UNSURE;
        result = tri_or(result, added);
    }
    return result;
}

static Tri conforms_to(const MacroCtx *ctx, const NameEntry *e, const char *module, const char *protocol) {
    if (e == &k_unindexed) return TRI_UNSURE;
    ConformQuery q = { ctx, module, protocol, 512 };
    return entry_conforms(&q, e, NULL);
}

/* Is t, the first type in a class's inheritance clause, a class? */
static Tri type_is_class(const MacroCtx *ctx, const NameEntry *scope, const AstType *t, uint32_t depth) {
    t = strip_type_attrs(t);
    if (!t || depth > 16) return TRI_UNSURE;
    if (t->kind == TYPE_SUPPRESSED) return TRI_NO;
    if (t->kind == TYPE_COMPOSITION) {
        Tri any = TRI_NO;
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
            any = tri_or(any, type_is_class(ctx, scope, t->as.comp.types[i], depth + 1));
        }
        return any;
    }
    const NameEntry *e;
    const NameResult r = resolve_type(ctx, scope, t, &e);
    if (r == NAME_TYPE) {
        const AstDecl *d = e->decl;
        if (d->kind == DECL_TYPEALIAS) return type_is_class(ctx, e->parent, d->as.alias_decl.aliased_type, depth + 1);
        return d->kind == DECL_CLASS ? TRI_YES : d->kind == DECL_PROTOCOL ? TRI_NO : TRI_UNSURE;
    }
    if (r != NAME_NONE || (t->as.named.base && !is_module_name(ctx, t->as.named.base))) return TRI_UNSURE;
    if (is_library_class(t->as.named.name.name)) return TRI_YES;
    return is_library_protocol(t->as.named.name.name) ? TRI_NO : TRI_UNSURE;
}

/* Has the class a superclass? Only the first inherited type can be one. */
static Tri has_superclass(const MacroCtx *ctx, const AstDecl *cls) {
    if (cls->as.type_decl.inherit_count == 0) return TRI_NO;
    return type_is_class(ctx, scope_around(entry_of(ctx, cls)), cls->as.type_decl.inherits[0], 0);
}

/* True if the class may have a superclass in another file that is observable. Only the first inherited
 * type can be a class. */
static bool may_inherit_observable(const MacroCtx *ctx, const NameEntry *scope, const AstType *t, uint32_t depth) {
    t = strip_type_attrs(t);
    if (!t) return true;
    if (t->kind == TYPE_SUPPRESSED || depth > 64) return false; /* a class that inherits from itself */
    if (t->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
            if (may_inherit_observable(ctx, scope, t->as.comp.types[i], depth + 1)) return true;
        }
        return false;
    }
    const NameEntry *e;
    const NameResult r = resolve_type(ctx, scope, t, &e);
    if (r == NAME_TYPE) {
        const AstDecl *d = e->decl;
        if (d->kind == DECL_TYPEALIAS) {
            return may_inherit_observable(ctx, e->parent, d->as.alias_decl.aliased_type, depth + 1);
        }
        return d->kind == DECL_CLASS && d->as.type_decl.inherit_count > 0 &&
               may_inherit_observable(ctx, scope_around(e), d->as.type_decl.inherits[0], depth + 1);
    }
    if (r != NAME_NONE || (t->as.named.base && !is_module_name(ctx, t->as.named.base))) return true;
    return !is_library_protocol(t->as.named.name.name) && !is_library_class(t->as.named.name.name);
}

static bool file_imports_swiftui(const MacroCtx *ctx) {
    for (uint32_t i = 0; i < ctx->file_decl_count; i++) {
        const AstDecl *d = ctx->file_decls[i];
        if (!d || d->kind != DECL_IMPORT) continue;
        StrView path = d->as.import_decl.path;
        if (path.len >= 7 && memcmp(path.ptr, "SwiftUI", 7) == 0) return true;
    }
    return false;
}

/* True if a variable of the type written as t has a value without being assigned: a tuple without
 * elements always, an optional if it starts out as nil (`optionals`), a tuple if all its elements do.
 * `Void` by name is one of the former unless it names something else; `voids` tells how to count it.
 * `Optional<Int>` does not start out as nil. */
static bool type_has_default(const AstType *t, bool optionals, bool voids) {
    t = strip_type_attrs(t);
    if (!t) return false;
    if (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO) return optionals;
    if (t->kind == TYPE_NAMED) return voids && sv_eq_cstr(t->as.named.name.name, "Void");
    if (t->kind != TYPE_TUPLE) return false;
    for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
        if (!type_has_default(t->as.tuple.elems[i].type, optionals, voids)) return false;
    }
    return true;
}

static bool binding_has_default(const AstDecl *m, const AstPatternBinding *b) {
    if (b->init || (m->mods & MOD_LAZY)) return true;
    return m->kind == DECL_VAR && type_has_default(b->type, true, false);
}

/* True if an extension here gives the type called `name` an initializer that `T()` could call. */
static bool extension_adds_plain_init(const MacroCtx *ctx, StrView name) {
    const NameIndex *ix = name_index(ctx);
    StrView init = sv_from_cstr(INIT_NO_ARGS);
    for (const NameEntry *e = next_named(ix, init, NULL); e; e = next_named(ix, init, e)) {
        const NameEntry *x = e->parent;
        if (x && x->kind == KIND_EXTENSION && (sv_eq(x->name, name) || is_typealias_name(ix, x->name))) return true;
    }
    return false;
}

/* True only if `T()` certainly calls a non-failable initializer of the declared type. */
static bool type_has_plain_init(const MacroCtx *ctx, const AstDecl *d) {
    if (d->kind != DECL_STRUCT && d->kind != DECL_CLASS && d->kind != DECL_ACTOR) return false;
    if (extension_adds_plain_init(ctx, d->as.type_decl.name.name)) return false;
    bool any_init = false, plain = false, exact = false, defaults = d->kind != DECL_CLASS || has_superclass(ctx, d) == TRI_NO;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (!m) continue;
        if (m->kind == DECL_IF_CONFIG) return false;
        if (m->kind == DECL_INIT) {
            any_init = true;
            const bool no_args = params_all_optional(m);
            if (no_args && m->as.func_decl.failable.len > 0) return false;
            plain |= no_args;
            exact |= m->as.func_decl.param_count == 0;
        } else if ((m->kind == DECL_VAR || m->kind == DECL_LET) && !(m->mods & (MOD_STATIC | MOD_CLASS))) {
            for (uint32_t j = 0; j < m->as.var_decl.binding_count; j++) {
                const AstPatternBinding *b = &m->as.var_decl.bindings[j];
                defaults &= is_binding_computed(b) || binding_has_default(m, b);
            }
        }
    }
    /* An inherited init() may be failable, and wins over one that is called with defaults. */
    if (d->kind == DECL_CLASS && has_superclass(ctx, d) != TRI_NO) return exact;
    if (any_init ? plain : defaults) return true;
    /* every option set inherits init(); its own initializers do not hide it */
    return d->kind == DECL_STRUCT && conforms_to(ctx, entry_of(ctx, d), "Swift", "OptionSet") == TRI_YES;
}

/* ---- Conservative type inference for unannotated initializers ----
 * Computed properties need a type annotation, stored ones do not. Only initializers whose type
 * is certain from syntax alone are inferred; anything else returns NULL. */

static bool types_equal(const AstType *x, const AstType *y) {
    if (!x || !y || x->kind != y->kind) return false;
    switch (x->kind) {
        case TYPE_NAMED:
            if (!sv_eq(x->as.named.name.name, y->as.named.name.name)) return false;
            if (x->as.named.generic_arg_count != y->as.named.generic_arg_count) return false;
            for (uint32_t i = 0; i < x->as.named.generic_arg_count; i++) {
                if (!types_equal(x->as.named.generic_args[i], y->as.named.generic_args[i])) return false;
            }
            if (!x->as.named.base && !y->as.named.base) return true;
            return types_equal(x->as.named.base, y->as.named.base);
        case TYPE_ARRAY:
        case TYPE_OPTIONAL:
            return types_equal(x->as.unary.inner, y->as.unary.inner);
        case TYPE_DICT:
            return types_equal(x->as.dict.key, y->as.dict.key) &&
                   types_equal(x->as.dict.value, y->as.dict.value);
        default:
            return false;
    }
}

/* Reinterpret an expression in type position: `Foo`, `A.B`, `Set<Int>`, `[Int]`, `[K: V]` */
static AstType *expr_as_type(Arena *a, const AstExpr *e) {
    if (!e) return NULL;
    switch (e->kind) {
        case EXPR_TYPE:
            return e->as.type_expr.type;
        case EXPR_IDENT:
            if (!sv_is_type_like(e->as.ident.name)) return NULL;
            return make_named_type(a, NULL, e->as.ident.name, NULL, 0, e->loc);
        case EXPR_MEMBER: {
            if (!sv_is_type_like(e->as.member.member.name)) return NULL;
            AstType *base = expr_as_type(a, e->as.member.base);
            return base ? make_named_type(a, base, e->as.member.member.name, NULL, 0, e->loc) : NULL;
        }
        case EXPR_SPECIALIZE: {
            AstType *base = expr_as_type(a, e->as.specialize.base);
            if (!base || base->kind != TYPE_NAMED || base->as.named.generic_arg_count > 0) return NULL;
            return make_named_type(a, base->as.named.base, base->as.named.name.name,
                                   e->as.specialize.type_args, e->as.specialize.type_arg_count, e->loc);
        }
        case EXPR_ARRAY: {
            if (e->as.array.elem_count != 1) return NULL;
            AstType *elem = expr_as_type(a, e->as.array.elems[0]);
            return elem ? make_unary_type(a, TYPE_ARRAY, elem, e->loc) : NULL;
        }
        case EXPR_DICT: {
            if (e->as.dict.elem_count != 1) return NULL;
            AstType *key = expr_as_type(a, e->as.dict.elems[0].key);
            AstType *value = expr_as_type(a, e->as.dict.elems[0].value);
            if (!key || !value) return NULL;
            AstType *t = ARENA_ALLOC(a, AstType);
            t->kind = TYPE_DICT;
            t->loc = e->loc;
            t->as.dict.key = key;
            t->as.dict.value = value;
            return t;
        }
        default:
            return NULL;
    }
}

/* Non-generic library types whose zero-argument initializer cannot fail. */
static bool is_plain_library_type(StrView name) {
    static const char *const k_plain[] = {
        "Int", "Int8", "Int16", "Int32", "Int64", "UInt", "UInt8", "UInt16", "UInt32", "UInt64",
        "Double", "Float", "Bool", "String", "CGFloat", "CGPoint", "CGSize", "CGRect", "Date", "UUID", "Data",
    };
    for (size_t i = 0; i < sizeof(k_plain) / sizeof(k_plain[0]); i++) {
        if (sv_eq_cstr(name, k_plain[i])) return true;
    }
    return false;
}

/* True if the file imports more than modules that ordinary model code uses. */
static bool file_imports_frameworks(const MacroCtx *ctx) {
    for (uint32_t i = 0; i < ctx->file_decl_count; i++) {
        const AstDecl *d = ctx->file_decls[i];
        if (!d || d->kind != DECL_IMPORT) continue;
        const StrView path = d->as.import_decl.path;
        if (!sv_eq_cstr(path, "Observation") && !sv_eq_cstr(path, "Foundation") && !sv_eq_cstr(path, "Swift")) return true;
    }
    return false;
}

static bool is_generic_library_type(const MacroCtx *ctx, StrView name) {
    static const char *const k_generic[] = {
        "Set", "Array", "Dictionary", "Optional", "Range", "ClosedRange", "PartialRangeFrom", "PartialRangeThrough",
        "PartialRangeUpTo", "ContiguousArray", "ArraySlice", "Slice", "KeyValuePairs", "CollectionOfOne",
        "EmptyCollection", "ReversedCollection", "Repeated", "Zip2Sequence", "LazySequence", "AnySequence",
        "AnyCollection", "AnyIterator", "Result", "KeyPath", "PartialKeyPath", "WritableKeyPath",
        "ReferenceWritableKeyPath", "Unmanaged", "UnsafePointer", "UnsafeMutablePointer", "UnsafeBufferPointer",
        "UnsafeMutableBufferPointer", "ManagedBuffer", "InlineArray", "Span", "SIMD2", "SIMD3", "SIMD4", "SIMD8",
        "Task", "AsyncStream", "AsyncThrowingStream", "CheckedContinuation", "UnsafeContinuation", "Measurement",
    };
    static const char *const k_framework[] = {
        "Binding", "State", "Published", "PassthroughSubject", "CurrentValueSubject", "AnyPublisher",
    };
    for (size_t i = 0; i < sizeof(k_generic) / sizeof(k_generic[0]); i++) {
        if (sv_eq_cstr(name, k_generic[i])) return true;
    }
    for (size_t i = 0; i < sizeof(k_framework) / sizeof(k_framework[0]); i++) {
        if (sv_eq_cstr(name, k_framework[i])) return file_imports_frameworks(ctx);
    }
    return false;
}

/* `library` tells whether to expect generic types of the library, see computed_type. */
static bool type_may_be_unbound(const MacroCtx *ctx, const NameEntry *scope, const AstType *t, bool library,
                                uint32_t depth);

static bool types_may_be_unbound(const MacroCtx *ctx, const NameEntry *scope, AstType *const *types, uint32_t count,
                                 bool library, uint32_t depth) {
    for (uint32_t i = 0; i < count; i++) {
        if (type_may_be_unbound(ctx, scope, types[i], library, depth)) return true;
    }
    return false;
}

/* True if s is the declaration of the type e or an extension of it. */
static bool scope_is_of_type(const MacroCtx *ctx, const NameEntry *s, const NameEntry *e) {
    if (s == e) return true;
    const NameEntry *target;
    return s->kind == KIND_EXTENSION &&
           resolve_nominal(ctx, NULL, s->decl->as.type_decl.ext_type, &target) == NAME_TYPE && target == e;
}

/* Does the declaration need generic arguments when it is named without any in `scope`? */
static bool entry_is_unbound(const MacroCtx *ctx, const NameEntry *scope, const NameEntry *e, bool qualified,
                             bool library, uint32_t depth) {
    if (e->kind != KIND_TYPE || e->decl->kind == DECL_PROTOCOL) return false;
    if (e->decl->kind == DECL_TYPEALIAS) {
        return e->decl->as.alias_decl.generics.param_count > 0 ||
               type_may_be_unbound(ctx, e->parent, e->decl->as.alias_decl.aliased_type, library, depth);
    }
    if (e->decl->as.type_decl.generics.param_count == 0) return false;
    for (const NameEntry *s = scope; s && !qualified; s = s->parent) { /* in its own body `Box` means `Box<T>` */
        if (scope_is_of_type(ctx, s, e)) return false;
    }
    return true;
}

/* True if t may contain a placeholder or a generic type without its arguments, as in `var s: Set = [1]`.
 * A stored property can have such an annotation, a computed one cannot; nor can it share an opaque type
 * with its storage. Names from other files are taken to be complete. */
static bool type_may_be_unbound(const MacroCtx *ctx, const NameEntry *scope, const AstType *t, bool library,
                                uint32_t depth) {
    if (!t || depth > 64) return true;
    depth++;
    switch (t->kind) {
        case TYPE_NAMED: {
            StrView name = t->as.named.name.name;
            const AstType *base = t->as.named.base;
            if (sv_eq_cstr(name, "_") && !t->as.named.name.backticked) return true;
            if (base && type_may_be_unbound(ctx, scope, base, library, depth)) return true;
            if (t->as.named.generic_arg_count > 0) {
                return types_may_be_unbound(ctx, scope, t->as.named.generic_args, t->as.named.generic_arg_count, library, depth);
            }
            const NameEntry *e;
            const NameResult r = resolve_type(ctx, scope, t, &e);
            if (r == NAME_TYPE) return entry_is_unbound(ctx, scope, e, base != NULL, library, depth);
            if (library && is_generic_library_type(ctx, name) && (!base || is_module_name(ctx, base))) return true;
            if (r == NAME_NONE) return false;
            const NameIndex *ix = name_index(ctx);
            if (ix->incomplete) return true;
            for (e = next_candidate(ix, name, NULL); e; e = next_candidate(ix, name, e)) {
                if (entry_is_unbound(ctx, scope, e, base != NULL, library, depth)) return true;
            }
            return false;
        }
        case TYPE_OPTIONAL:
        case TYPE_IUO:
        case TYPE_ARRAY:
        case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED:
        case TYPE_PACK_EXPANSION:
        case TYPE_PACK_ELEMENT:
            return type_may_be_unbound(ctx, scope, t->as.unary.inner, library, depth);
        case TYPE_DICT:
            return type_may_be_unbound(ctx, scope, t->as.dict.key, library, depth) ||
                   type_may_be_unbound(ctx, scope, t->as.dict.value, library, depth);
        case TYPE_INLINE_ARRAY:
            return type_may_be_unbound(ctx, scope, t->as.inline_array.elem_type, library, depth);
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
                if (type_may_be_unbound(ctx, scope, t->as.tuple.elems[i].type, library, depth)) return true;
            }
            return false;
        case TYPE_FUNC:
            return types_may_be_unbound(ctx, scope, t->as.func.params, t->as.func.param_count, library, depth) ||
                   (t->as.func.throws_type && type_may_be_unbound(ctx, scope, t->as.func.throws_type, library, depth)) ||
                   type_may_be_unbound(ctx, scope, t->as.func.ret_type, library, depth);
        case TYPE_COMPOSITION:
            return types_may_be_unbound(ctx, scope, t->as.comp.types, t->as.comp.type_count, library, depth);
        case TYPE_ATTRIBUTED:
            return type_may_be_unbound(ctx, scope, t->as.attributed.inner, library, depth);
        case TYPE_METATYPE:
            return type_may_be_unbound(ctx, scope, t->as.metatype.base, library, depth);
        case TYPE_SELF:
        case TYPE_ANY:
            return false;
        default:
            return true;
    }
}

static AstType *infer_init_type(const MacroCtx *ctx, const NameEntry *scope, const AstExpr *e);

/* True if t certainly is a type to which an expression of type Never, or of another enum without cases,
 * cannot be converted. */
static bool type_is_inhabited(const MacroCtx *ctx, const NameEntry *scope, const AstType *t) {
    t = strip_type_attrs(t);
    while (t && (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO)) t = strip_type_attrs(t->as.unary.inner);
    if (!t) return false;
    if (t->kind == TYPE_ARRAY || t->kind == TYPE_DICT) return true;
    if (t->kind == TYPE_TUPLE) {
        for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
            if (!type_is_inhabited(ctx, scope, t->as.tuple.elems[i].type)) return false;
        }
        return t->as.tuple.elem_count > 0;
    }
    if (t->kind != TYPE_NAMED) return false;
    const NameEntry *e;
    const NameResult r = resolve_type(ctx, scope, t, &e);
    if (r == NAME_TYPE) return e->decl->kind == DECL_STRUCT || e->decl->kind == DECL_CLASS || e->decl->kind == DECL_ACTOR;
    return r == NAME_NONE && !t->as.named.base && is_plain_library_type(t->as.named.name.name);
}

/* May the call have been written for the function f? By the number of arguments only. */
static bool call_fits(const AstExpr *call, const AstDecl *f) {
    const uint32_t given = call->as.call.arg_count + call->as.call.trailer_count;
    uint32_t required = 0;
    for (uint32_t i = 0; i < f->as.func_decl.param_count; i++) {
        const AstParam *p = &f->as.func_decl.params[i];
        if (p->is_variadic) return true;
        required += !p->default_val;
    }
    return given >= required && given <= f->as.func_decl.param_count;
}

/* Has the function or variable called `name` that e declares a value, or does it at least return? TRI_NO
 * for a tuple of which some part may have none. */
static Tri entry_has_value(const MacroCtx *ctx, const NameEntry *e, StrView name) {
    const AstDecl *d = e->decl;
    const AstType *type = NULL;
    if (d->kind == DECL_FUNC) {
        type = d->as.func_decl.ret_type;
        for (uint32_t i = 0; i < d->as.func_decl.generics.param_count; i++) { /* `T` in f<T>() -> T */
            if (sv_eq(d->as.func_decl.generics.params[i].name.name, type_last_name(type))) return TRI_UNSURE;
        }
        if (!type || (type_has_default(type, false, true) && !is_declared_here(ctx, e->parent, "Void"))) return TRI_YES;
    } else {
        for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
            const AstPatternBinding *b = &d->as.var_decl.bindings[i];
            if (!b->pattern || b->pattern->kind != PAT_IDENT || !sv_eq(b->pattern->as.ident.name, name)) continue;
            type = b->type ? b->type : infer_init_type(ctx, e->parent, b->init);
        }
    }
    if (type_is_inhabited(ctx, e->parent, type)) return TRI_YES;
    return type && type->kind == TYPE_TUPLE ? TRI_NO : TRI_UNSURE;
}

/* True if the unqualified name may mean e in `scope`: e is at file level, in an enclosing type, or local. */
static bool value_is_visible(const NameEntry *scope, const NameEntry *e) {
    if (e->kind == KIND_EXTENSION || e->kind == KIND_MACRO) return false;
    if (!e->parent || e->local) return true;
    for (const NameEntry *s = scope; s; s = s->parent) {
        if (sv_eq(s->name, e->parent->name)) return true;
    }
    return false;
}

/* True if the values that an unqualified name can mean in `scope` are known: local variables, which a type
 * declared in a function can use, are not indexed. */
static bool values_are_known(const NameIndex *ix, const NameEntry *scope) {
    for (const NameEntry *s = scope; s; s = s->parent) {
        if (s->local) return false;
    }
    return !ix->incomplete;
}

/* True if the file declares nothing that the unqualified name can mean in the current type. */
static bool name_is_foreign(const MacroCtx *ctx, StrView name) {
    const NameIndex *ix = name_index(ctx);
    const NameEntry *scope = current_scope(ctx);
    if (!values_are_known(ix, scope)) return false;
    for (const NameEntry *e = next_named(ix, name, NULL); e; e = next_named(ix, name, e)) {
        if (value_is_visible(scope, e)) return false;
    }
    return true;
}

/* As entry_has_value, for all that `name` can mean in the current type: the function that `call` calls, or
 * a variable if call is NULL. `member`: of any type in this file. TRI_UNSURE if this file does not declare it. */
static Tri name_has_value(const MacroCtx *ctx, StrView name, const AstExpr *call, bool member) {
    const NameIndex *ix = name_index(ctx);
    const NameEntry *scope = current_scope(ctx);
    if (!values_are_known(ix, scope)) return TRI_UNSURE;
    bool any = false;
    for (const NameEntry *e = next_named(ix, name, NULL); e; e = next_named(ix, name, e)) {
        if (member ? !e->parent || e->kind == KIND_EXTENSION : !value_is_visible(scope, e)) continue;
        if (e->kind != KIND_VALUE || e->local || (e->decl->kind == DECL_FUNC) != (call != NULL)) return TRI_UNSURE;
        if (call && !call_fits(call, e->decl)) continue;
        const Tri has = entry_has_value(ctx, e, name);
        if (has != TRI_YES) return has;
        any = true;
    }
    return any ? TRI_YES : TRI_UNSURE;
}

/* True only if t certainly is a complete type. Unlike an annotation, the type of a cast is not
 * otherwise known to be usable for the property, so unknown names are refused. */
static bool type_is_complete(const MacroCtx *ctx, const NameEntry *scope, const AstType *t) {
    if (!t) return false;
    switch (t->kind) {
        case TYPE_OPTIONAL:
        case TYPE_IUO:
        case TYPE_ARRAY:
            return type_is_complete(ctx, scope, t->as.unary.inner);
        case TYPE_DICT:
            return type_is_complete(ctx, scope, t->as.dict.key) && type_is_complete(ctx, scope, t->as.dict.value);
        case TYPE_NAMED: {
            if (type_may_be_unbound(ctx, scope, t, true, 0)) return false;
            const uint32_t arg_count = t->as.named.generic_arg_count;
            for (uint32_t i = 0; i < arg_count; i++) {
                if (!type_is_complete(ctx, scope, t->as.named.generic_args[i])) return false;
            }
            const NameEntry *e;
            const NameResult r = resolve_type(ctx, scope, t, &e);
            if (r == NAME_TYPE) {
                return e->decl->kind == DECL_PROTOCOL ||
                       (decl_is_type(e->decl) && e->decl->as.type_decl.generics.param_count == arg_count);
            }
            if (r == NAME_UNSURE || t->as.named.base) return false;
            return arg_count > 0 || is_plain_library_type(t->as.named.name.name);
        }
        default:
            return false;
    }
}

/* The type of `T()`, or NULL unless it is certainly T: the callee may be a function or an enum
 * case, and a failable initializer yields `T?`. */
static AstType *infer_call_type(const MacroCtx *ctx, const NameEntry *scope, const AstExpr *e) {
    if (e->as.call.arg_count > 0 || e->as.call.trailer_count > 0) return NULL;
    AstType *t = expr_as_type(ctx->arena, e->as.call.callee);
    if (!t || type_may_be_unbound(ctx, scope, t, true, 0)) return NULL;
    if (t->kind == TYPE_ARRAY || t->kind == TYPE_DICT) return t;
    if (t->kind != TYPE_NAMED) return NULL;
    const NameEntry *entry;
    const NameResult r = resolve_type(ctx, scope, t, &entry);
    if (r == NAME_TYPE) {
        const AstDecl *d = entry->decl;
        if (!decl_is_type(d) || d->as.type_decl.generics.param_count != t->as.named.generic_arg_count) return NULL;
        return type_has_plain_init(ctx, d) ? t : NULL;
    }
    StrView name = t->as.named.name.name;
    if (r == NAME_UNSURE || t->as.named.base || extension_adds_plain_init(ctx, name)) return NULL;
    if (t->as.named.generic_arg_count == 0) return is_plain_library_type(name) ? t : NULL;
    return sv_eq_cstr(name, "Set") || sv_eq_cstr(name, "Array") || sv_eq_cstr(name, "Dictionary") ? t : NULL;
}

/* The default type of a literal, unless this file declares that name or changes the default. */
static AstType *literal_type(const MacroCtx *ctx, const NameEntry *scope, const char *name, const char *alias,
                             SrcLoc loc) {
    if (is_declared_here(ctx, scope, name) || is_declared_here(ctx, scope, alias)) return NULL;
    return make_named_type(ctx->arena, NULL, sv_from_cstr(name), NULL, 0, loc);
}

/* The type of `Tab.home`: Tab, if that is an enum declared here with such a case in its body. */
static AstType *infer_case_type(const MacroCtx *ctx, const NameEntry *scope, const AstExpr *e) {
    AstType *t = expr_as_type(ctx->arena, e->as.member.base);
    const NameEntry *entry;
    if (!t || t->kind != TYPE_NAMED || t->as.named.generic_arg_count > 0 ||
        type_may_be_unbound(ctx, scope, t, true, 0) || resolve_type(ctx, scope, t, &entry) != NAME_TYPE) {
        return NULL;
    }
    const AstDecl *d = entry->decl;
    if (d->kind != DECL_ENUM || d->as.type_decl.generics.param_count > 0) return NULL;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (!m || m->kind != DECL_ENUM_CASE) continue;
        for (uint32_t j = 0; j < m->as.enum_case.elem_count; j++) {
            const AstEnumCaseElem *el = &m->as.enum_case.elems[j];
            if (!el->has_assoc_params && sv_eq(el->name.name, e->as.member.member.name)) return t;
        }
    }
    return NULL;
}

static AstType *infer_init_type(const MacroCtx *ctx, const NameEntry *scope, const AstExpr *e) {
    if (!e) return NULL;
    Arena *a = ctx->arena;
    switch (e->kind) {
        case EXPR_INT:           return literal_type(ctx, scope, "Int", "IntegerLiteralType", e->loc);
        case EXPR_FLOAT:         return literal_type(ctx, scope, "Double", "FloatLiteralType", e->loc);
        case EXPR_BOOL:          return literal_type(ctx, scope, "Bool", "BooleanLiteralType", e->loc);
        case EXPR_STRING:
        case EXPR_STRING_INTERP: return literal_type(ctx, scope, "String", "StringLiteralType", e->loc);
        case EXPR_PREFIX: {
            const AstExpr *rhs = e->as.op_expr.rhs;
            if (!rhs || (rhs->kind != EXPR_INT && rhs->kind != EXPR_FLOAT)) return NULL;
            if (!sv_eq_cstr(e->as.op_expr.op, "-") && !sv_eq_cstr(e->as.op_expr.op, "+")) return NULL;
            return infer_init_type(ctx, scope, rhs);
        }
        case EXPR_TUPLE:
            if (e->as.tuple.elem_count != 1 || e->as.tuple.elems[0].label.len > 0) return NULL;
            return infer_init_type(ctx, scope, e->as.tuple.elems[0].value);
        case EXPR_ARRAY: {
            if (e->as.array.elem_count == 0) return NULL;
            AstType *elem = infer_init_type(ctx, scope, e->as.array.elems[0]);
            for (uint32_t i = 1; elem && i < e->as.array.elem_count; i++) {
                if (!types_equal(elem, infer_init_type(ctx, scope, e->as.array.elems[i]))) return NULL;
            }
            return elem ? make_unary_type(a, TYPE_ARRAY, elem, e->loc) : NULL;
        }
        case EXPR_DICT: {
            if (e->as.dict.elem_count == 0) return NULL;
            AstType *key = infer_init_type(ctx, scope, e->as.dict.elems[0].key);
            AstType *value = infer_init_type(ctx, scope, e->as.dict.elems[0].value);
            if (!key || !value) return NULL;
            for (uint32_t i = 1; i < e->as.dict.elem_count; i++) {
                if (!types_equal(key, infer_init_type(ctx, scope, e->as.dict.elems[i].key))) return NULL;
                if (!types_equal(value, infer_init_type(ctx, scope, e->as.dict.elems[i].value))) return NULL;
            }
            AstType *t = ARENA_ALLOC(a, AstType);
            t->kind = TYPE_DICT;
            t->loc = e->loc;
            t->as.dict.key = key;
            t->as.dict.value = value;
            return t;
        }
        case EXPR_CAST:
            if (!sv_eq_cstr(e->as.cast.op, "as") && !sv_eq_cstr(e->as.cast.op, "as!")) return NULL;
            return type_is_complete(ctx, scope, e->as.cast.type) ? e->as.cast.type : NULL;
        case EXPR_CALL:
            return infer_call_type(ctx, scope, e);
        case EXPR_MEMBER:
            return infer_case_type(ctx, scope, e);
        default:
            return NULL;
    }
}

static void type_into_value(const MacroCtx *ctx, const AstDecl *owner, AstPatternBinding *b) {
    if (ctx->cfg && ctx->cfg->type_into_value) ctx->cfg->type_into_value(ctx->cfg->type_ctx, owner, b);
}

/* The type for a computed property that replaces b: the annotation, else the inferred type or NULL.
 * *certain is false if a property cannot be given that type. Where later stages find types, one that is not written is left
 * to them: NULL is certain then. A written one is whole after type_into_value, only an opaque type is not that of another
 * property as well. */
static AstType *computed_type(const MacroCtx *ctx, const NameEntry *scope, const AstPatternBinding *b, bool *certain) {
    const bool infers = ctx->cfg && ctx->cfg->infers_types && b->init;
    if (infers && !b->type) {
        *certain = true;
        return NULL;
    }
    AstType *t = b->type ? b->type : infer_init_type(ctx, scope, b->init);
    /* An empty literal says nothing about generic arguments: with `var s: Task? = nil`, Task is a type
     * of the project, not the generic one. */
    const AstExpr *e = b->init;
    const bool empty = e && (e->kind == EXPR_NIL || (e->kind == EXPR_ARRAY && e->as.array.elem_count == 0) ||
                             (e->kind == EXPR_DICT && e->as.dict.elem_count == 0));
    *certain = t && !(b->type && e && type_may_be_unbound(ctx, scope, t, !empty, 0));
    if (*certain || !infers) return t;
    *certain = true;
    return ctx->cfg->type_into_value && t->kind != TYPE_OPAQUE ? t : NULL;
}

/* By syntax alone; within expansion conforms_to resolves the name. */
static bool type_is_observable(const AstType *t) {
    if (!t || t->kind != TYPE_NAMED || t->as.named.generic_arg_count > 0) return false;
    if (sv_eq_cstr(t->as.named.name.name, "Observable")) {
        if (!t->as.named.base) return true;
        if (t->as.named.base->kind == TYPE_NAMED &&
            sv_eq_cstr(t->as.named.base->as.named.name.name, "Observation")) {
            return true;
        }
    }
    return false;
}

static AstDecl *make_preview_stub_decl(Arena *a, uint32_t idx, SrcLoc loc) {
    char name[64];
    snprintf(name, sizeof(name), "__rapidc_preview_%u", idx);
    AstDecl *d = ARENA_ALLOC(a, AstDecl);
    d->kind = DECL_FUNC;
    d->loc = loc;
    d->mods = MOD_PRIVATE;
    d->as.func_decl.name = make_ident(a, name, loc);
    d->as.func_decl.ret_type = make_named_type(a, NULL, sv_from_cstr("Void"), NULL, 0, loc);
    d->as.func_decl.has_body = true;
    d->as.func_decl.body = NULL;
    d->as.func_decl.body_count = 0;
    return d;
}

/* ---- Forward declarations for mutual recursion ---- */

static void expand_decl_list(MacroCtx *ctx, AstDecl ***io_decls, uint32_t *io_count);
static void expand_stmt_list(MacroCtx *ctx, AstStmt ***io_stmts, uint32_t *io_count);
static AstExpr *expand_expr(MacroCtx *ctx, AstExpr *e);
static void expand_stmt(MacroCtx *ctx, AstStmt *s);
static void expand_decl(MacroCtx *ctx, AstDecl *d);
static bool resolve_member_branch(MacroCtx *ctx, AstExpr *e);
static void resolve_switch_cases(MacroCtx *ctx, AstStmt *s);

/* ---- Attribute diagnostics ---- */

static bool attr_makes_attribute(StrView name) {
    return sv_eq_attr(name, "propertyWrapper") || sv_eq_attr(name, "resultBuilder") || sv_eq_attr(name, "globalActor");
}

static bool text_has_pound(StrView s, uint32_t *i, bool nested, uint32_t depth);

/* Skips the string literal at *i, with `hashes` '#' before its quote. True if an interpolation in it contains a
 * `#name`, or if it does not end. */
static bool skip_string_literal(StrView s, uint32_t *i, uint32_t hashes, uint32_t depth) {
    const uint32_t quotes = *i + 2 < s.len && s.ptr[*i + 1] == '"' && s.ptr[*i + 2] == '"' ? 3 : 1;
    *i += quotes;
    while (*i < s.len) {
        const char c = s.ptr[*i];
        uint32_t end = *i, marks = 0;
        if (c == '"') {
            while (end < s.len && end - *i < quotes && s.ptr[end] == '"') end++;
            if (end - *i < quotes) {
                *i = end;
                continue;
            }
        } else if (c == '\\') {
            end++;
        } else {
            (*i)++;
            continue;
        }
        while (end < s.len && marks < hashes && s.ptr[end] == '#') {
            end++;
            marks++;
        }
        if (marks < hashes) { /* a quote or backslash of the text */
            (*i)++;
            continue;
        }
        *i = end;
        if (c == '"') return false;
        if (end < s.len && s.ptr[end] == '(') {
            (*i)++;
            if (text_has_pound(s, i, true, depth + 1)) return true;
        } else {
            (*i)++;
        }
    }
    return true;
}

/* Skips the comment at *i; true if it does not end. */
static bool skip_comment(StrView s, uint32_t *i) {
    const bool block = s.ptr[*i + 1] == '*';
    uint32_t level = 1;
    for (*i += 2; *i < s.len; (*i)++) {
        if (!block) {
            if (s.ptr[*i] == '\n') return false;
            continue;
        }
        if (*i + 1 >= s.len) break;
        const char c = s.ptr[*i], next = s.ptr[*i + 1];
        if (c == '/' && next == '*') level++;
        else if (c == '*' && next == '/') level--;
        else continue;
        (*i)++;
        if (level == 0) {
            (*i)++;
            return false;
        }
    }
    return block;
}

/* Is there a `#name` in s from *i on, or, if nested, up to the parenthesis that closes an interpolation? Text
 * that cannot be followed counts as one. */
static bool text_has_pound(StrView s, uint32_t *i, bool nested, uint32_t depth) {
    if (depth > 32) return true;
    uint32_t parens = 0;
    while (*i < s.len) {
        const char c = s.ptr[*i];
        const char next = *i + 1 < s.len ? s.ptr[*i + 1] : '\0';
        if (c == '"') {
            if (skip_string_literal(s, i, 0, depth)) return true;
        } else if (c == '#') {
            uint32_t hashes = 0;
            for (; *i < s.len && s.ptr[*i] == '#'; (*i)++) hashes++;
            if (*i < s.len && s.ptr[*i] == '"') {
                if (skip_string_literal(s, i, hashes, depth)) return true;
            } else if (*i < s.len && (isalpha((unsigned char)s.ptr[*i]) || s.ptr[*i] == '_')) {
                return true;
            }
        } else if (c == '/' && (next == '/' || next == '*')) {
            if (skip_comment(s, i)) return true;
        } else {
            if (nested && c == ')' && parens-- == 0) {
                (*i)++;
                return false;
            }
            if (c == '(') parens++;
            (*i)++;
        }
    }
    return nested;
}

/* The parser keeps key paths and the arguments of attributes as text. Is there a `#name` in it, which would
 * need expansion? */
static bool text_has_pound_name(StrView s) {
    uint32_t i = 0;
    return text_has_pound(s, &i, false, 0);
}

static void check_attr_args(MacroCtx *ctx, const AstAttr *attr) {
    if (!text_has_pound_name(attr->raw_args)) return;
    leave_to_compiler(ctx, attr->loc, attr->name, "a '#' expression in the arguments of an attribute is not expanded");
}

/* An attribute that is neither expanded nor known to be harmless is a macro, or declared elsewhere: a property
 * wrapper, result builder or global actor. Dropping any of these changes what the program does.
 * d is the declaration that carries the attribute, or NULL for a parameter or type. */
static void check_attr(MacroCtx *ctx, const AstDecl *d, const AstAttr *attr) {
    const StrView name = attr->name;
    const SrcLoc loc = attr->loc;
    const bool rejected = is_rejected_attr(ctx->cfg, name);
    if (!rejected && is_known_builtin_attr(name)) {
        check_attr_args(ctx, attr);
        return;
    }
    if (d && d->kind == DECL_MACRO && (sv_eq_attr(name, "attached") || sv_eq_attr(name, "freestanding"))) {
        leave_to_compiler(ctx, loc, name, "macros declared in the project are not expanded");
        return;
    }
    /* The project's own property wrapper is ordinary code, its own macro is not. */
    const NameEntry *own;
    const NameResult r = lookup_name(ctx, current_scope(ctx), attr_base_name(name), &own);
    if (r == NAME_TYPE && find_attr(own->decl->attrs, attr_makes_attribute)) {
        check_attr_args(ctx, attr);
        return;
    }
    if (r != NAME_NONE || file_declares_macro(ctx, attr_base_name(name))) {
        leave_to_compiler(ctx, loc, name, "this attribute, declared in the same file, is not expanded");
        return;
    }
    if (rejected) {
        ctx->stats.unsupported_macros++;
        emit_diag(ctx, MACRO_DIAG_ERROR, loc, name, "unsupported attached macro");
        return;
    }
    if (attr_is_unexpanded_macro(name)) {
        ctx->stats.unsupported_macros++;
        leave_to_compiler(ctx, loc, name, "this macro is not expanded");
        return;
    }
    if (ctx->cfg && ctx->cfg->flag_unknown_attrs_as_error) {
        ctx->stats.unsupported_macros++;
        emit_diag(ctx, MACRO_DIAG_ERROR, loc, name, "unsupported attribute/macro");
        return;
    }
    leave_to_compiler(ctx, loc, name,
                      "unknown attribute: a macro, property wrapper, result builder or global actor declared elsewhere");
}

/* Does the file declare, anywhere, a macro or an attribute called Observable? Another type of this name does
 * not hide the library's macro. */
static bool file_redeclares_observable(const MacroCtx *ctx, AstAttrList attrs) {
    const StrView name = sv_from_cstr("Observable");
    if (file_declares_macro(ctx, name)) return true;
    if (!has_attr_qualified(attrs, "Observable", "Observable")) return false;
    const NameIndex *ix = name_index(ctx);
    for (const NameEntry *e = next_candidate(ix, name, NULL); e; e = next_candidate(ix, name, e)) {
        if (e->kind == KIND_TYPE && e->decl && find_attr(e->decl->attrs, attr_makes_attribute)) return true;
    }
    return false;
}

static bool decl_is_observed(const AstDecl *m);

static bool attr_is_observation_tracked(StrView name) {
    return attr_is_macro(name, "Observation", "ObservationTracked");
}

/* owner is the type whose member d is, or NULL. */
static void check_decl_attrs(MacroCtx *ctx, const AstDecl *d, const AstDecl *owner, bool skip_observable,
                             bool skip_option_set) {
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        const StrView name = d->attrs.items[i].name;
        if (skip_observable &&
            (sv_eq_attr(name, "Observable") || sv_eq_attr(name, "Observation.Observable"))) {
            continue;
        }
        if (skip_option_set && attr_is_option_set(name)) continue;
        if (attr_is_observation_tracked(name) && owner && owner->kind == DECL_CLASS &&
            find_attr(owner->attrs, attr_is_observable) && decl_is_observed(d)) {
            continue; /* what '@Observable' does anyway */
        }
        check_attr(ctx, d, &d->attrs.items[i]);
    }
}

static void check_type(MacroCtx *ctx, const AstType *t);

static void check_accessor_attrs(MacroCtx *ctx, const AstDecl *d, const AstAccessor *accessors, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        check_type(ctx, accessors[i].throws_type);
        for (uint32_t k = 0; k < accessors[i].attrs.count; k++) check_attr(ctx, d, &accessors[i].attrs.items[k]);
    }
}

static void check_attrs(MacroCtx *ctx, AstAttrList attrs) {
    for (uint32_t i = 0; i < attrs.count; i++) check_attr(ctx, NULL, &attrs.items[i]);
}

/* The attributes inside a type: `@SomeActor () -> Void`. */
static void check_type(MacroCtx *ctx, const AstType *t) {
    if (!t || is_too_deep(ctx, t->loc)) return;
    ctx->depth++;
    switch (t->kind) {
        case TYPE_NAMED:
            check_type(ctx, t->as.named.base);
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) check_type(ctx, t->as.named.generic_args[i]);
            break;
        case TYPE_OPTIONAL:
        case TYPE_IUO:
        case TYPE_ARRAY:
        case TYPE_OPAQUE:
        case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED:
        case TYPE_PACK_EXPANSION:
        case TYPE_PACK_ELEMENT:
            check_type(ctx, t->as.unary.inner);
            break;
        case TYPE_DICT:
            check_type(ctx, t->as.dict.key);
            check_type(ctx, t->as.dict.value);
            break;
        case TYPE_INLINE_ARRAY:
            check_type(ctx, t->as.inline_array.elem_type);
            break;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) check_type(ctx, t->as.tuple.elems[i].type);
            break;
        case TYPE_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; i++) check_type(ctx, t->as.func.params[i]);
            check_type(ctx, t->as.func.throws_type);
            check_type(ctx, t->as.func.ret_type);
            break;
        case TYPE_COMPOSITION:
            for (uint32_t i = 0; i < t->as.comp.type_count; i++) check_type(ctx, t->as.comp.types[i]);
            break;
        case TYPE_ATTRIBUTED:
            check_attrs(ctx, t->as.attributed.attrs);
            check_type(ctx, t->as.attributed.inner);
            break;
        case TYPE_METATYPE:
            check_type(ctx, t->as.metatype.base);
            break;
        default:
            break;
    }
    ctx->depth--;
}

/* ---- Local names ---- */

static bool name_in_vec(const StrVec *v, StrView name) {
    for (uint32_t i = 0; i < v->len; i++) {
        if (sv_eq(v->data[i], name)) return true;
    }
    return false;
}

/* Inside a let/var binding the parser represents names as expressions: `let (a, .x(b))`. */
static void collect_bound_expr_names(Arena *a, StrVec *names, const AstExpr *e) {
    if (!e) return;
    switch (e->kind) {
        case EXPR_IDENT:
            str_vec_push(a, names, e->as.ident.name);
            break;
        case EXPR_TUPLE:
            for (uint32_t i = 0; i < e->as.tuple.elem_count; i++) {
                collect_bound_expr_names(a, names, e->as.tuple.elems[i].value);
            }
            break;
        case EXPR_CALL: /* the callee names the enum case */
            for (uint32_t i = 0; i < e->as.call.arg_count; i++) {
                collect_bound_expr_names(a, names, e->as.call.args[i].value);
            }
            break;
        case EXPR_OPTIONAL_CHAIN: /* `let x?` */
            collect_bound_expr_names(a, names, e->as.member.base);
            break;
        case EXPR_CAST: /* `let x as T` */
            collect_bound_expr_names(a, names, e->as.cast.expr);
            break;
        default:
            break;
    }
}

/* Collect the names a pattern introduces. Outside a let/var binding (`in_binding` false) a bare
 * identifier is an expression to match against, not a new name. */
static void collect_pattern_names(Arena *a, StrVec *names, const AstPattern *p, bool in_binding) {
    if (!p) return;
    switch (p->kind) {
        case PAT_IDENT:
            if (in_binding) str_vec_push(a, names, p->as.ident.name);
            break;
        case PAT_VALUE_BINDING:
            collect_pattern_names(a, names, p->as.binding.inner, true);
            break;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) {
                collect_pattern_names(a, names, p->as.tuple.elems[i].pat, in_binding);
            }
            break;
        case PAT_ENUM_CASE:
            collect_pattern_names(a, names, p->as.enum_case.sub_pat, in_binding);
            break;
        case PAT_OPTIONAL:
            collect_pattern_names(a, names, p->as.optional.inner, in_binding);
            break;
        case PAT_IS:
            collect_pattern_names(a, names, p->as.is_pat.sub, in_binding);
            break;
        case PAT_EXPR:
            if (in_binding) collect_bound_expr_names(a, names, p->as.expr_pat.expr);
            break;
        default:
            break;
    }
}

/* ---- Initializers of @Observable classes ----
 *
 * While an instance is not fully initialized, assigning to an observed property must initialize
 * its backing storage. From the moment it is, the same assignment is an ordinary one: it goes
 * through the setter, which notifies observers and runs willSet / didSet. The code below tracks
 * which stored properties are assigned on every path to a point (definite initialization) and
 * redirects only the assignments made before that moment.
 *
 * The compiler ignores paths that cannot be taken, and syntax alone does not always show whether
 * one can: a call may return Never, a `try` may cover nothing that throws. So each state holds two
 * bounds: what is assigned even if every doubtful path exists, and what may be assigned if some of
 * them do not. An assignment is decided only if both bounds give the same answer. */

#define INIT_STATE_WORDS 4u
#define INIT_MAX_TRACKED (INIT_STATE_WORDS * 64u)
#define INIT_MAX_LEVEL 62u

typedef struct StoredProp {
    StrView name;
    StrView backing;  /* empty when the property is not observed */
    StrView storage;  /* `_x`, where a wrapper of an unobserved property would keep it, or empty */
    bool needs_init;  /* an initializer has to assign it */
    bool inhabited;   /* its type has values, so assigning to it returns */
    bool maybe;       /* ... or possibly not: a wrapper may supply a default, Void has one */
    uint32_t bit;     /* index into InitState.lo and .hi, valid if needs_init */
} StoredProp;

typedef struct InitState {
    uint64_t lo[INIT_STATE_WORDS]; /* assigned on every path that may exist */
    uint64_t hi[INIT_STATE_WORDS]; /* nothing else can be assigned on all paths that do exist */
    uint64_t dead;           /* bit n: something that may never return ran at nesting level n */
    bool live;               /* this point can be reached */
    bool super_lo, super_hi; /* super.init has returned; bounds as above */
} InitState;

/* A statement that `break`, `continue` or `fallthrough` can leave. */
typedef struct InitExit {
    struct InitExit *outer;
    StrView label;
    uint32_t base;    /* level outside the statement */
    bool is_loop;
    bool is_switch;
    bool is_repeat;   /* `continue` reaches the condition, hence the statement after the loop */
    InitState left;   /* join of the states at `break` */
    InitState next;   /* ... at `continue` in a repeat loop, or `fallthrough` in a switch */
} InitExit;

typedef struct ExprVec {
    AstExpr **data;
    uint32_t len;
    uint32_t cap;
} ExprVec;

typedef enum SuperKind { SUPER_NONE, SUPER_CLASS, SUPER_UNKNOWN } SuperKind;

typedef struct InitFlow {
    MacroCtx *ctx;
    const StoredProp *props;
    uint32_t prop_count;
    SuperKind super_kind;
    bool saw_super_init;
    StrVec shadowed;     /* local names in scope */
    StrVec typed;        /* those, past ones too, whose type shows that a value assigned to them exists */
    ExprVec targets;     /* assignment targets that initialize backing storage */
    InitExit *exits;
    StrView label;       /* of the statement about to be visited */
    uint32_t level;      /* number of enclosing constructs whose paths are joined at their end */
    uint32_t catch_base; /* level outside the construct that catches errors here */
    InitState thrown;    /* join of the states at which an error can be thrown to it */
    bool covered;        /* inside the operand of a `try` */
    InitState st;
    bool in_defer;
    bool doubtful;       /* some assignment could not be decided */
    SrcLoc doubt_loc;
} InitFlow;

typedef enum Completeness { INIT_INCOMPLETE, INIT_COMPLETE, INIT_UNDECIDED } Completeness;

static void flow_stmts(InitFlow *f, AstStmt *const *stmts, uint32_t count);
static void flow_stmt(InitFlow *f, const AstStmt *s);
static void flow_expr(InitFlow *f, const AstExpr *e);
static void flow_operand(InitFlow *f, const AstExpr *e);
static bool op_is_standard(StrView op);

static void expr_vec_push(Arena *a, ExprVec *v, AstExpr *e) {
    if (v->len == v->cap) {
        uint32_t ncap = v->cap ? v->cap * 2u : 8u;
        AstExpr **nd = ARENA_ALLOC_N(a, AstExpr *, ncap);
        if (v->len) memcpy(nd, v->data, v->len * sizeof(AstExpr *));
        v->data = nd;
        v->cap = ncap;
    }
    v->data[v->len++] = e;
}

static void flow_doubt(InitFlow *f, SrcLoc loc) {
    if (!f->doubtful) f->doubt_loc = loc;
    f->doubtful = true;
}

/* ---- States and joins ---- */

static uint64_t level_bit(uint32_t level) {
    return 1ull << (level < 63u ? level : 63u);
}

/* Starts a construct whose paths are joined at its end. Returns the level outside it. */
static uint32_t flow_enter(InitFlow *f, SrcLoc loc) {
    if (f->level >= INIT_MAX_LEVEL) flow_doubt(f, loc);
    return f->level++;
}

/* If the end of the construct may be unreachable, so may everything after it be. */
static void flow_leave(InitFlow *f, uint32_t base) {
    const uint64_t inner = ~(level_bit(base + 1u) - 1u);
    if (f->st.dead & inner) f->st.dead = (f->st.dead & ~inner) | level_bit(base);
    f->level = base;
}

/* State where two paths of a construct meet. */
static InitState join_states(InitState x, InitState y, uint32_t base) {
    const uint64_t inner = ~(level_bit(base + 1u) - 1u);
    if (!x.live || !y.live) {
        InitState only = x.live ? x : y;
        if (only.dead & inner) only.dead = (only.dead & ~inner) | level_bit(base + 1u);
        return only;
    }
    const bool x_maybe = (x.dead & inner) != 0, y_maybe = (y.dead & inner) != 0;
    InitState r = x;
    for (uint32_t i = 0; i < INIT_STATE_WORDS; i++) {
        r.lo[i] = x.lo[i] & y.lo[i];
        if (x_maybe && y_maybe) r.hi[i] = x.hi[i] | y.hi[i];
        else if (x_maybe) r.hi[i] = y.hi[i];
        else if (!y_maybe) r.hi[i] = x.hi[i] & y.hi[i];
    }
    r.super_lo = x.super_lo && y.super_lo;
    if (x_maybe && y_maybe) r.super_hi = x.super_hi || y.super_hi;
    else if (x_maybe) r.super_hi = y.super_hi;
    else if (!y_maybe) r.super_hi = x.super_hi && y.super_hi;
    r.dead = (x.dead | y.dead) & ~inner;
    if (x_maybe && y_maybe) r.dead |= level_bit(base + 1u);
    return r;
}

/* The path to `st` may not exist, seen from a construct entered at level `base`. */
static InitState maybe_state(InitState st, uint32_t base) {
    st.dead |= level_bit(base + 1u);
    return st;
}

/* An error may leave the current point; `certain` is false if perhaps nothing here throws. */
static void flow_throw(InitFlow *f, bool certain) {
    const InitState s = certain ? f->st : maybe_state(f->st, f->catch_base);
    f->thrown = join_states(f->thrown, s, f->catch_base);
}

static Completeness bound_completeness(const InitFlow *f, const uint64_t *assigned, bool super_done) {
    if (f->super_kind == SUPER_CLASS) return super_done ? INIT_COMPLETE : INIT_INCOMPLETE;
    Completeness c = f->super_kind == SUPER_UNKNOWN ? INIT_UNDECIDED : INIT_COMPLETE;
    for (uint32_t i = 0; i < f->prop_count; i++) {
        const StoredProp *p = &f->props[i];
        if (!p->needs_init || (assigned[p->bit / 64u] >> (p->bit % 64u) & 1u)) continue;
        if (!p->maybe) return INIT_INCOMPLETE;
        c = INIT_UNDECIDED;
    }
    return c;
}

static Completeness flow_completeness(const InitFlow *f) {
    if (bound_completeness(f, f->st.hi, f->st.super_hi) == INIT_INCOMPLETE) return INIT_INCOMPLETE;
    const Completeness c = bound_completeness(f, f->st.lo, f->st.super_lo);
    return c == INIT_COMPLETE ? INIT_COMPLETE : INIT_UNDECIDED;
}

/* ---- Assignments ---- */

/* The property a name in the class stands for: its own one, else that of the storage it names. */
static const StoredProp *find_prop(const InitFlow *f, StrView name) {
    const StoredProp *stored = NULL;
    for (uint32_t i = 0; i < f->prop_count; i++) {
        const StoredProp *p = &f->props[i];
        if (sv_eq(p->name, name)) return p;
        if ((p->backing.len > 0 && sv_eq(p->backing, name)) || (p->storage.len > 0 && sv_eq(p->storage, name))) {
            stored = p;
        }
    }
    return stored;
}

static void flow_assign_name(InitFlow *f, AstExpr *target, StrView name) {
    const StoredProp *p = find_prop(f, name);
    if (!p) return;
    const bool direct = sv_eq(p->name, name);
    const uint64_t bit = p->needs_init ? 1ull << (p->bit % 64u) : 0;
    const uint32_t word = p->bit / 64u;
    /* What a defer initializes is not known to the code between it and the end of the scope. */
    if (f->st.live && f->in_defer && (f->st.lo[word] & bit) != bit) flow_doubt(f, target->loc);
    if (direct && p->backing.len > 0) {
        /* The backing storage can be assigned at any time, so it is also right in dead code. */
        const Completeness c = f->st.live ? flow_completeness(f) : INIT_INCOMPLETE;
        if (c == INIT_UNDECIDED || (c == INIT_INCOMPLETE && f->st.live && f->in_defer)) {
            flow_doubt(f, target->loc);
        } else if (c == INIT_INCOMPLETE) {
            expr_vec_push(f->ctx->arena, &f->targets, target);
        }
    }
    f->st.lo[word] |= bit;
    f->st.hi[word] |= bit;
}

/* Looks through parentheses. */
static const AstExpr *strip_parens(const AstExpr *e) {
    while (e && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 && e->as.tuple.elems[0].label.len == 0) {
        e = e->as.tuple.elems[0].value;
    }
    return e;
}

/* `self`, `(self)` or `self.self` */
static bool expr_is_self(const AstExpr *e) {
    for (;;) {
        e = strip_parens(e);
        if (!e || e->kind != EXPR_MEMBER || !sv_eq_cstr(e->as.member.member.name, "self")) break;
        e = e->as.member.base;
    }
    return e && e->kind == EXPR_SELF;
}

/* `t.0 = 1` initializes a part of a tuple. Which parts are missing is not tracked. */
static void flow_assign_part(InitFlow *f, const AstExpr *lhs) {
    const AstExpr *e = lhs;
    while (e->kind == EXPR_MEMBER && !expr_is_self(e->as.member.base)) {
        e = strip_parens(e->as.member.base);
        if (!e) return;
    }
    if (e->kind != EXPR_MEMBER && (e->kind != EXPR_IDENT || name_in_vec(&f->shadowed, e->as.ident.name))) return;
    const StoredProp *p = find_prop(f, e->kind == EXPR_MEMBER ? e->as.member.member.name : e->as.ident.name);
    if (p && p->needs_init) f->st.hi[p->bit / 64u] |= 1ull << (p->bit % 64u);
}

static void flow_assign_target(InitFlow *f, AstExpr *lhs) {
    if (!lhs) return;
    switch (lhs->kind) {
        case EXPR_MEMBER:
            if (expr_is_self(lhs->as.member.base)) flow_assign_name(f, lhs, lhs->as.member.member.name);
            else flow_assign_part(f, lhs);
            break;
        case EXPR_IDENT:
            if (!name_in_vec(&f->shadowed, lhs->as.ident.name)) flow_assign_name(f, lhs, lhs->as.ident.name);
            break;
        case EXPR_TUPLE:
            for (uint32_t i = 0; i < lhs->as.tuple.elem_count; i++) {
                flow_assign_target(f, lhs->as.tuple.elems[i].value);
            }
            break;
        case EXPR_TRY:
            flow_assign_target(f, lhs->as.try_expr.expr);
            break;
        case EXPR_AWAIT:
        case EXPR_UNSAFE:
            flow_assign_target(f, lhs->as.unary.inner);
            break;
        default:
            break;
    }
}

/* True if e is part of an optional chain that can stop before reaching e's last component. */
static bool in_optional_chain(const AstExpr *e) {
    while (e) {
        switch (e->kind) {
            case EXPR_OPTIONAL_CHAIN: return true;
            case EXPR_MEMBER: e = e->as.member.base; break;
            case EXPR_CALL:
            case EXPR_SUBSCRIPT: e = e->as.call.callee; break;
            case EXPR_FORCE_UNWRAP: e = e->as.unary.inner; break;
            case EXPR_SPECIALIZE: e = e->as.specialize.base; break;
            case EXPR_POSTFIX: e = e->as.op_expr.lhs; break;
            default: return false;
        }
    }
    return false;
}

/* The operand of a `try`. `try?` and `try!` handle its errors themselves. */
typedef struct TryScope {
    bool handles, joins;
    bool covered;
    uint32_t base, catch_base;
    InitState thrown;
} TryScope;

static void flow_try_begin(InitFlow *f, TryScope *t, const AstExpr *try_expr) {
    const StrView q = try_expr->as.try_expr.qualifier;
    t->joins = sv_eq_cstr(q, "?");
    t->handles = q.len > 0;
    t->covered = f->covered;
    t->base = 0;
    t->catch_base = f->catch_base;
    t->thrown = f->thrown;
    if (t->handles) {
        t->base = flow_enter(f, try_expr->loc);
        f->catch_base = t->base;
        memset(&f->thrown, 0, sizeof(f->thrown));
    }
    f->covered = true;
    flow_throw(f, false);
}

static void flow_try_end(InitFlow *f, const TryScope *t) {
    f->covered = t->covered;
    if (!t->handles) return;
    if (t->joins) f->st = join_states(f->st, f->thrown, t->base);
    f->thrown = t->thrown;
    f->catch_base = t->catch_base;
    flow_leave(f, t->base);
}

/* True if the local variable that `name` means here is one of f->typed. Names point into the source, so
 * the same text at another address is another variable. */
static bool local_is_typed(const InitFlow *f, StrView name) {
    uint32_t i = f->shadowed.len;
    while (i > 0 && !sv_eq(f->shadowed.data[i - 1], name)) i--;
    for (uint32_t k = 0; i > 0 && k < f->typed.len; k++) {
        if (f->typed.data[k].ptr == f->shadowed.data[i - 1].ptr) return true;
    }
    return false;
}

/* True if lhs is a variable whose type shows that the value assigned to it exists. */
static bool target_is_inhabited(const InitFlow *f, const AstExpr *lhs) {
    lhs = strip_parens(lhs);
    if (!lhs) return false;
    StrView name;
    if (lhs->kind == EXPR_MEMBER && expr_is_self(lhs->as.member.base)) {
        name = lhs->as.member.member.name;
    } else if (lhs->kind == EXPR_IDENT) {
        name = lhs->as.ident.name;
        if (name_in_vec(&f->shadowed, name)) return local_is_typed(f, name);
    } else {
        return false;
    }
    const StoredProp *p = find_prop(f, name);
    return p ? p->inhabited : name_has_value(f->ctx, name, NULL, false) == TRI_YES;
}

static void flow_assign(InitFlow *f, const AstExpr *e) {
    /* `try self.x = f()` parses as `(try self.x) = f()`, but the try covers all of it */
    const AstExpr *cover = NULL;
    AstExpr *lhs = e->as.op_expr.lhs;
    while (lhs && (lhs->kind == EXPR_TRY || lhs->kind == EXPR_AWAIT || lhs->kind == EXPR_UNSAFE)) {
        if (lhs->kind == EXPR_TRY && !cover) cover = lhs;
        lhs = lhs->kind == EXPR_TRY ? lhs->as.try_expr.expr : lhs->as.unary.inner;
    }
    TryScope t;
    if (cover) flow_try_begin(f, &t, cover);
    flow_expr(f, lhs); /* bases and subscript arguments */

    const bool may_skip = in_optional_chain(lhs); /* then the right side does not run */
    const InitState before = f->st;
    const uint32_t base = may_skip ? flow_enter(f, e->loc) : 0;
    const bool plain = sv_eq_cstr(e->as.op_expr.op, "=");
    /* the operands of `+=` have ordinary types, like those of `+` */
    if (plain ? target_is_inhabited(f, lhs) : op_is_standard(e->as.op_expr.op)) flow_expr(f, e->as.op_expr.rhs);
    else flow_operand(f, e->as.op_expr.rhs);
    if (f->covered) flow_throw(f, false); /* an error thrown so far prevents the assignment */
    /* `x += 1` reads x first, which is only allowed once self is complete */
    if (plain) flow_assign_target(f, lhs);
    if (may_skip) {
        f->st = join_states(f->st, before, base);
        flow_leave(f, base);
    }
    if (cover) flow_try_end(f, &t);
}

/* ---- Expressions ---- */

/* True for `fatalError(...)` and `preconditionFailure(...)` unless the name may mean another function. */
static bool callee_never_returns(const InitFlow *f, const AstExpr *callee) {
    if (!callee) return false;
    const AstExpr *base = callee->kind == EXPR_MEMBER ? callee->as.member.base : NULL;
    const bool qualified = base && base->kind == EXPR_IDENT && sv_eq_cstr(base->as.ident.name, "Swift") &&
                           !name_in_vec(&f->shadowed, base->as.ident.name) &&
                           !is_declared_here(f->ctx, current_scope(f->ctx), "Swift");
    if (callee->kind != EXPR_IDENT && !qualified) return false;
    const StrView name = qualified ? callee->as.member.member.name : callee->as.ident.name;
    for (size_t i = 0; i < sizeof(k_never) / sizeof(k_never[0]); i++) {
        if (!sv_eq_cstr(name, k_never[i])) continue;
        return qualified || (!name_in_vec(&f->shadowed, name) && !file_declares_func(f->ctx, k_never[i]));
    }
    return false;
}

static bool callee_is_super_init(const AstExpr *callee) {
    return callee && callee->kind == EXPR_MEMBER && callee->as.member.base &&
           callee->as.member.base->kind == EXPR_SUPER && sv_eq_cstr(callee->as.member.member.name, "init");
}

static bool op_is_standard(StrView op) {
    static const char *const k_ops[] = {
        "+", "-", "*", "/", "%", "&+", "&-", "&*", "&<<", "&>>", "<<", ">>", "&", "|", "^", "~", "!",
        "&&", "||", "??", "==", "!=", "===", "!==", "<", "<=", ">", ">=", "~=", "...", "..<",
        "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>=",
    };
    for (size_t i = 0; i < sizeof(k_ops) / sizeof(k_ops[0]); i++) {
        if (sv_eq_cstr(op, k_ops[i])) return true;
    }
    return false;
}

/* True if the call certainly has a value or returns: its function is one of the library or declared here,
 * or it makes a value of a type that has some. */
static bool call_returns(const InitFlow *f, const AstExpr *call) {
    static const char *const k_library[] = {
        "abs", "min", "max", "print", "debugPrint", "assert", "assertionFailure", "precondition",
    };
    const AstExpr *callee = strip_parens(call->as.call.callee);
    if (callee && callee->kind == EXPR_MEMBER && expr_is_self(callee->as.member.base)) {
        return name_has_value(f->ctx, callee->as.member.member.name, call, false) == TRI_YES;
    }
    const AstExpr *root = callee;
    while (root && (root->kind == EXPR_MEMBER || root->kind == EXPR_SPECIALIZE)) {
        root = root->kind == EXPR_MEMBER ? root->as.member.base : root->as.specialize.base;
    }
    if (root && root->kind == EXPR_IDENT && name_in_vec(&f->shadowed, root->as.ident.name)) return false;
    if (callee && callee->kind == EXPR_IDENT) {
        const StrView name = callee->as.ident.name;
        for (size_t i = 0; i < sizeof(k_library) / sizeof(k_library[0]); i++) {
            if (sv_eq_cstr(name, k_library[i]) && name_is_foreign(f->ctx, name)) return true;
        }
        if (name_has_value(f->ctx, name, call, false) == TRI_YES) return true;
    }
    return type_is_inhabited(f->ctx, current_scope(f->ctx), expr_as_type(f->ctx->arena, callee));
}

/* True if the member certainly is a value: a common one of the library, or all of this name here are. */
static bool member_has_value(const InitFlow *f, StrView name) {
    static const char *const k_library[] = { "count", "isEmpty", "description", "hashValue", "localizedDescription" };
    if (next_named(name_index(f->ctx), name, NULL)) return name_has_value(f->ctx, name, NULL, true) == TRI_YES;
    for (size_t i = 0; i < sizeof(k_library) / sizeof(k_library[0]); i++) {
        if (sv_eq_cstr(name, k_library[i])) return true;
    }
    return false;
}

/* True if evaluating e, as a statement of its own, may never return: its type may be Never. */
static bool may_not_return(const InitFlow *f, const AstExpr *e) {
    for (;;) {
        e = strip_parens(e);
        if (!e) return false;
        switch (e->kind) {
            case EXPR_CALL:
                return !callee_is_super_init(e->as.call.callee) && !call_returns(f, e);
            case EXPR_MEMBER: /* a computed property; a stored one has a value */
                if (expr_is_self(e->as.member.base)) {
                    return !find_prop(f, e->as.member.member.name) &&
                           name_has_value(f->ctx, e->as.member.member.name, NULL, false) != TRI_YES;
                }
                return !member_has_value(f, e->as.member.member.name);
            case EXPR_SUBSCRIPT:
            case EXPR_POUND_EXPR:
                return true;
            case EXPR_IDENT: /* likewise; a local variable was judged where it is declared */
                return !name_in_vec(&f->shadowed, e->as.ident.name) && !find_prop(f, e->as.ident.name) &&
                       name_has_value(f->ctx, e->as.ident.name, NULL, false) != TRI_YES;
            case EXPR_TERNARY:
                if (may_not_return(f, e->as.ternary.then_expr)) return true;
                e = e->as.ternary.else_expr;
                break;
            case EXPR_ASSIGN: { /* `_ = f()` */
                const AstExpr *lhs = e->as.op_expr.lhs;
                while (lhs && (lhs->kind == EXPR_TRY || lhs->kind == EXPR_AWAIT || lhs->kind == EXPR_UNSAFE)) {
                    lhs = lhs->kind == EXPR_TRY ? lhs->as.try_expr.expr : lhs->as.unary.inner;
                }
                lhs = strip_parens(lhs);
                if (!lhs || lhs->kind != EXPR_WILDCARD) return false;
                e = e->as.op_expr.rhs;
                break;
            }
            case EXPR_TRY: e = e->as.try_expr.expr; break;
            case EXPR_CAST: e = e->as.cast.expr; break;
            case EXPR_BINARY:
            case EXPR_PREFIX:
            case EXPR_POSTFIX: return !op_is_standard(e->as.op_expr.op);
            case EXPR_AWAIT:
            case EXPR_UNSAFE:
            case EXPR_CONSUME:
            case EXPR_COPY:
            case EXPR_FORCE_UNWRAP: e = e->as.unary.inner; break;
            default: return false;
        }
    }
}

typedef enum Truth { TRUTH_OPEN, TRUTH_TRUE, TRUTH_FALSE, TRUTH_MAYBE_FIXED } Truth;

/* Expressions made of literals only. */
static bool expr_is_constant(const AstExpr *e) {
    for (;;) {
        e = strip_parens(e);
        if (!e) return false;
        switch (e->kind) {
            case EXPR_BOOL:
            case EXPR_INT:
            case EXPR_FLOAT:
            case EXPR_STRING:
            case EXPR_NIL: return true;
            case EXPR_PREFIX: e = e->as.op_expr.rhs; break;
            case EXPR_CAST: e = e->as.cast.expr; break;
            case EXPR_BINARY:
                if (!expr_is_constant(e->as.op_expr.rhs)) return false;
                e = e->as.op_expr.lhs;
                break;
            default: return false;
        }
    }
}

/* The compiler drops the impossible side of a condition that is a literal. Whether it does so for
 * other constant conditions is left open. */
static Truth expr_truth(const AstExpr *e) {
    e = strip_parens(e);
    if (e && e->kind == EXPR_BOOL) return e->as.bool_val ? TRUTH_TRUE : TRUTH_FALSE;
    return expr_is_constant(e) ? TRUTH_MAYBE_FIXED : TRUTH_OPEN;
}

/* Splits the current state by a condition: f->st where it holds, the result where it fails. */
static InitState flow_split(InitFlow *f, Truth truth, uint32_t base) {
    InitState fails = f->st;
    if (truth == TRUTH_TRUE) fails.live = false;
    if (truth == TRUTH_FALSE) f->st.live = false;
    if (truth == TRUTH_MAYBE_FIXED) {
        fails = maybe_state(fails, base);
        f->st = maybe_state(f->st, base);
    }
    return fails;
}

/* An operand whose type the context may leave open, so that it can be Never. */
static void flow_operand(InitFlow *f, const AstExpr *e) {
    flow_expr(f, e);
    if (may_not_return(f, e)) f->st.dead |= level_bit(f->level);
}

/* True if this file may add a member called `name` to Never. */
static bool never_has_member(const NameIndex *ix, StrView name) {
    if (ix->incomplete) return true;
    for (const NameEntry *e = next_named(ix, name, NULL); e; e = next_named(ix, name, e)) {
        if (e->kind == KIND_EXTENSION || !e->parent || e->parent->kind != KIND_EXTENSION) continue;
        if (ix->never_conforms || is_never_or_its_protocol(e->parent->name)) return true;
    }
    return false;
}

/* True if the base of `base.name` may be Never, which has few members, or a tuple with a part that is.
 * For most names the base is an ordinary value. */
static bool base_may_be_never(const InitFlow *f, const AstExpr *member) {
    const StrView name = member->as.member.member.name;
    if ((name.len > 0 && isdigit((unsigned char)name.ptr[0])) || sv_eq_cstr(name, "hashValue") ||
        sv_eq_cstr(name, "localizedDescription") || never_has_member(name_index(f->ctx), name)) {
        return true;
    }
    const AstExpr *base = strip_parens(member->as.member.base);
    while (base && (base->kind == EXPR_TRY || base->kind == EXPR_AWAIT || base->kind == EXPR_UNSAFE)) {
        base = strip_parens(base->kind == EXPR_TRY ? base->as.try_expr.expr : base->as.unary.inner);
    }
    const AstExpr *call = base && base->kind == EXPR_CALL ? base : NULL;
    const AstExpr *named = call ? strip_parens(call->as.call.callee) : base;
    if (named && named->kind == EXPR_IDENT && !name_in_vec(&f->shadowed, named->as.ident.name)) {
        return name_has_value(f->ctx, named->as.ident.name, call, false) == TRI_NO;
    }
    return named && named->kind == EXPR_MEMBER &&
           name_has_value(f->ctx, named->as.member.member.name, call, true) == TRI_NO;
}

/* Never can be compared with itself. True for a comparison of two calls that may not return. */
static bool compares_never(const InitFlow *f, const AstExpr *e) {
    static const char *const k_ops[] = { "==", "!=", "<", "<=", ">", ">=", "...", "..<" };
    const AstExpr *lhs = strip_parens(e->as.op_expr.lhs), *rhs = strip_parens(e->as.op_expr.rhs);
    if (!lhs || !rhs || lhs->kind != EXPR_CALL || rhs->kind != EXPR_CALL) return false;
    bool compares = false;
    for (size_t i = 0; i < sizeof(k_ops) / sizeof(k_ops[0]); i++) compares |= sv_eq_cstr(e->as.op_expr.op, k_ops[i]);
    return compares && may_not_return(f, lhs) && may_not_return(f, rhs);
}

/* What runs before a construct branches is not a doubt about one of its paths. */
static void flow_hoist(InitFlow *f, uint32_t base) {
    const uint64_t inner = ~(level_bit(base + 1u) - 1u);
    if (f->st.dead & inner) f->st.dead = (f->st.dead & ~inner) | level_bit(base);
}

static void flow_call(InitFlow *f, const AstExpr *e) {
    const AstExpr *callee = e->as.call.callee;
    flow_expr(f, callee);
    const bool may_skip = in_optional_chain(callee); /* then the arguments are not evaluated */
    const InitState before = f->st;
    const uint32_t base = may_skip ? flow_enter(f, e->loc) : 0;
    for (uint32_t i = 0; i < e->as.call.arg_count; i++) flow_operand(f, e->as.call.args[i].value);
    if (may_skip) {
        f->st = join_states(f->st, before, base);
        flow_leave(f, base);
    }
    if (callee_is_super_init(callee)) {
        f->saw_super_init = true;
        f->st.super_lo = f->st.super_hi = true;
    } else if (e->kind == EXPR_CALL && callee_never_returns(f, callee)) {
        f->st.live = false;
    }
}

/* Follows evaluation order. Closures are deliberately not entered: self is fully initialized by
 * the time one can use it, so assignments inside go through the setter. */
static void flow_expr(InitFlow *f, const AstExpr *e) {
    if (!e) return;
    if (f->ctx->depth > 256) {
        flow_doubt(f, e->loc);
        return;
    }
    f->ctx->depth++;
    switch (e->kind) {
        case EXPR_ASSIGN:
            flow_assign(f, e);
            break;
        case EXPR_TRY: {
            TryScope t;
            flow_try_begin(f, &t, e);
            flow_expr(f, e->as.try_expr.expr);
            const AstExpr *inner = strip_parens(e->as.try_expr.expr);
            /* an assignment has recorded the last state in which it can fail */
            if (!inner || inner->kind != EXPR_ASSIGN) flow_throw(f, false);
            flow_try_end(f, &t);
            break;
        }
        case EXPR_CALL:
        case EXPR_SUBSCRIPT:
            flow_call(f, e);
            break;
        case EXPR_BINARY: {
            const StrView op = e->as.op_expr.op;
            /* the operands of a standard operator have ordinary types */
            const bool standard = op_is_standard(op) && !compares_never(f, e);
            if (standard) flow_expr(f, e->as.op_expr.lhs);
            else flow_operand(f, e->as.op_expr.lhs);
            if (!sv_eq_cstr(op, "&&") && !sv_eq_cstr(op, "||") && !sv_eq_cstr(op, "??")) {
                if (standard) flow_expr(f, e->as.op_expr.rhs);
                else flow_operand(f, e->as.op_expr.rhs);
                break;
            }
            const InitState before = f->st;
            const uint32_t base = flow_enter(f, e->loc);
            flow_expr(f, e->as.op_expr.rhs);
            f->st = join_states(f->st, before, base);
            flow_leave(f, base);
            break;
        }
        case EXPR_PREFIX:
        case EXPR_POSTFIX: {
            const AstExpr *operand = e->kind == EXPR_PREFIX ? e->as.op_expr.rhs : e->as.op_expr.lhs;
            if (op_is_standard(e->as.op_expr.op)) flow_expr(f, operand);
            else flow_operand(f, operand);
            break;
        }
        case EXPR_TERNARY: {
            const uint32_t base = flow_enter(f, e->loc);
            flow_expr(f, e->as.ternary.cond);
            flow_hoist(f, base);
            const InitState fails = flow_split(f, expr_truth(e->as.ternary.cond), base);
            flow_expr(f, e->as.ternary.then_expr);
            const InitState then_end = f->st;
            f->st = fails;
            flow_expr(f, e->as.ternary.else_expr);
            f->st = join_states(f->st, then_end, base);
            flow_leave(f, base);
            break;
        }
        case EXPR_MEMBER:
            if (base_may_be_never(f, e)) flow_operand(f, e->as.member.base);
            else flow_expr(f, e->as.member.base);
            break;
        case EXPR_SPECIALIZE:
            flow_expr(f, e->as.specialize.base);
            break;
        case EXPR_OPTIONAL_CHAIN:
        case EXPR_AWAIT:
        case EXPR_UNSAFE:
        case EXPR_FORCE_UNWRAP:
        case EXPR_CONSUME:
        case EXPR_COPY:
        case EXPR_EACH:
        case EXPR_REPEAT:
        case EXPR_INOUT:
            flow_expr(f, e->as.unary.inner);
            break;
        case EXPR_CAST:
            flow_operand(f, e->as.cast.expr);
            break;
        case EXPR_TUPLE:
            for (uint32_t i = 0; i < e->as.tuple.elem_count; i++) flow_operand(f, e->as.tuple.elems[i].value);
            break;
        case EXPR_ARRAY:
            for (uint32_t i = 0; i < e->as.array.elem_count; i++) flow_operand(f, e->as.array.elems[i]);
            break;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
                flow_operand(f, e->as.dict.elems[i].key);
                flow_operand(f, e->as.dict.elems[i].value);
            }
            break;
        case EXPR_STRING_INTERP:
            for (uint32_t i = 0; i < e->as.interp.part_count; i++) flow_operand(f, e->as.interp.parts[i]);
            break;
        case EXPR_POUND_EXPR:
            for (uint32_t i = 0; i < e->as.pound.arg_count; i++) flow_expr(f, e->as.pound.args[i].value);
            break;
        case EXPR_CLOSURE: /* only the capture list is evaluated here */
            for (uint32_t i = 0; i < e->as.closure.capture_count; i++) {
                flow_operand(f, e->as.closure.captures[i].init);
            }
            break;
        case EXPR_IF:
        case EXPR_SWITCH:
        case EXPR_DO:
            flow_stmt(f, e->as.stmt_expr.stmt);
            break;
        case EXPR_IF_CONFIG: /* the branches are not resolved */
            flow_doubt(f, e->loc);
            break;
        default:
            break;
    }
    f->ctx->depth--;
}

/* ---- Patterns and conditions ---- */

/* Visits the expressions a pattern compares against. */
static void flow_pattern(InitFlow *f, const AstPattern *p) {
    if (!p) return;
    switch (p->kind) {
        case PAT_VALUE_BINDING: flow_pattern(f, p->as.binding.inner); break;
        case PAT_OPTIONAL: flow_pattern(f, p->as.optional.inner); break;
        case PAT_ENUM_CASE: flow_pattern(f, p->as.enum_case.sub_pat); break;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) flow_pattern(f, p->as.tuple.elems[i].pat);
            break;
        case PAT_EXPR: flow_expr(f, p->as.expr_pat.expr); break;
        default: break;
    }
}

/* Inside a let/var binding the parser represents names and tuples as expressions. */
static bool bound_expr_always_matches(const AstExpr *e) {
    if (!e || e->kind == EXPR_IDENT || e->kind == EXPR_WILDCARD) return e != NULL;
    if (e->kind != EXPR_TUPLE) return false;
    for (uint32_t i = 0; i < e->as.tuple.elem_count; i++) {
        if (!bound_expr_always_matches(e->as.tuple.elems[i].value)) return false;
    }
    return true;
}

/* `_`, a name inside let/var, or a tuple of these. Elsewhere a name is a value to compare with. */
static bool pattern_always_matches(const AstPattern *p, bool in_binding) {
    while (p && p->kind == PAT_VALUE_BINDING) {
        in_binding = true;
        p = p->as.binding.inner;
    }
    if (!p) return false;
    if (p->kind == PAT_WILDCARD) return true;
    if (p->kind == PAT_IDENT) return in_binding;
    if (p->kind == PAT_EXPR) {
        const AstExpr *e = p->as.expr_pat.expr;
        return e && (e->kind == EXPR_WILDCARD || (in_binding && bound_expr_always_matches(e)));
    }
    if (p->kind != PAT_TUPLE) return false;
    for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) {
        if (!pattern_always_matches(p->as.tuple.elems[i].pat, in_binding)) return false;
    }
    return true;
}

/* Also true for a type test, which matches always if it names the type of the value. */
static bool pattern_may_always_match(const AstPattern *p) {
    if (pattern_always_matches(p, false)) return true;
    while (p && p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
    return p && (p->kind == PAT_IS ||
                 (p->kind == PAT_EXPR && p->as.expr_pat.expr && p->as.expr_pat.expr->kind == EXPR_CAST));
}

/* A number, string, range or name to compare with, `x` or `x?`: no list of such patterns covers every value.
 * Inside let/var a name matches everything instead. */
static bool expr_is_compared(const AstExpr *e, bool in_binding) {
    e = strip_parens(e);
    if (!e) return false;
    switch (e->kind) {
        case EXPR_INT:
        case EXPR_FLOAT:
        case EXPR_STRING:
        case EXPR_STRING_INTERP:
        case EXPR_BINARY:
        case EXPR_PREFIX:
        case EXPR_POSTFIX: return true;
        case EXPR_IDENT: return !in_binding;
        case EXPR_OPTIONAL_CHAIN: return expr_is_compared(e->as.member.base, in_binding);
        case EXPR_TUPLE:
            for (uint32_t i = 0; i < e->as.tuple.elem_count; i++) {
                if (expr_is_compared(e->as.tuple.elems[i].value, in_binding)) return true;
            }
            return false;
        default: return false;
    }
}

/* True if some part of the pattern is compared like that. It adds nothing to a complete list of cases. */
static bool pattern_covers_nothing(const AstPattern *p, bool in_binding) {
    while (p && p->kind == PAT_VALUE_BINDING) {
        in_binding = true;
        p = p->as.binding.inner;
    }
    if (!p) return false;
    if (p->kind == PAT_EXPR) return expr_is_compared(p->as.expr_pat.expr, in_binding);
    if (p->kind == PAT_ENUM_CASE) return pattern_covers_nothing(p->as.enum_case.sub_pat, in_binding);
    if (p->kind == PAT_OPTIONAL) return pattern_covers_nothing(p->as.optional.inner, in_binding);
    for (uint32_t i = 0; p->kind == PAT_TUPLE && i < p->as.tuple.elem_count; i++) {
        if (pattern_covers_nothing(p->as.tuple.elems[i].pat, in_binding)) return true;
    }
    return false;
}

/* True if the pattern certainly can fail. An enum case may be the only one of its type. */
static bool pattern_can_fail(const AstPattern *p, bool in_binding) {
    if (pattern_covers_nothing(p, in_binding)) return true;
    while (p && p->kind == PAT_VALUE_BINDING) {
        in_binding = true;
        p = p->as.binding.inner;
    }
    if (!p) return false;
    if (p->kind == PAT_OPTIONAL) return true;
    if (p->kind == PAT_EXPR) {
        const AstExpr *e = p->as.expr_pat.expr;
        return e && (e->kind == EXPR_OPTIONAL_CHAIN || e->kind == EXPR_BOOL || e->kind == EXPR_NIL);
    }
    for (uint32_t i = 0; p->kind == PAT_TUPLE && i < p->as.tuple.elem_count; i++) {
        if (pattern_can_fail(p->as.tuple.elems[i].pat, in_binding)) return true;
    }
    return false;
}

static void flow_bind_conds(InitFlow *f, const AstCondition *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        collect_pattern_names(f->ctx->arena, &f->shadowed, conds[i].pattern, conds[i].kind == COND_BINDING);
    }
}

/* Leaves the state in which all conditions hold in f->st; returns the one in which one fails. */
static InitState flow_conds(InitFlow *f, const AstCondition *conds, uint32_t count, uint32_t base) {
    InitState fails;
    memset(&fails, 0, sizeof(fails));
    for (uint32_t i = 0; i < count; i++) {
        const AstCondition *c = &conds[i];
        flow_expr(f, c->expr);
        if (i == 0) flow_hoist(f, base);
        Truth truth = TRUTH_OPEN;
        if (c->kind == COND_EXPR) truth = expr_truth(c->expr);
        /* may be known from the deployment target */
        if (c->kind == COND_AVAILABILITY) truth = TRUTH_MAYBE_FIXED;
        if (c->kind == COND_CASE) flow_pattern(f, c->pattern);
        InitState fail = flow_split(f, truth, base);
        if (c->kind == COND_CASE && !pattern_can_fail(c->pattern, false)) fail = maybe_state(fail, base);
        fails = join_states(fails, fail, base);
        flow_bind_conds(f, c, 1);
    }
    return fails;
}

/* ---- Statements ---- */

static void flow_push_exit(InitFlow *f, InitExit *x, AstStmtKind kind, StrView label, uint32_t base) {
    memset(x, 0, sizeof(*x));
    x->label = label;
    x->base = base;
    x->is_switch = kind == STMT_SWITCH;
    x->is_repeat = kind == STMT_REPEAT_WHILE;
    x->is_loop = x->is_repeat || kind == STMT_WHILE || kind == STMT_FOR_IN;
    x->outer = f->exits;
    f->exits = x;
}

static void flow_jump(InitFlow *f, const AstStmt *s) {
    const StrView label = s->kind == STMT_FALLTHROUGH ? sv_empty() : s->as.label.name;
    InitExit *x = f->exits;
    while (x && (label.len > 0 ? !sv_eq(x->label, label)
                               : !((x->is_loop && s->kind != STMT_FALLTHROUGH) ||
                                   (x->is_switch && s->kind != STMT_CONTINUE)))) {
        x = x->outer;
    }
    if (x && s->kind == STMT_BREAK) x->left = join_states(x->left, f->st, x->base);
    else if (x && (s->kind == STMT_FALLTHROUGH || x->is_repeat)) x->next = join_states(x->next, f->st, x->base);
    f->st.live = false;
}

static bool catch_is_exhaustive(const AstCatchClause *cc) {
    if (cc->pattern_count == 0) return true;
    for (uint32_t i = 0; i < cc->pattern_count; i++) {
        if (cc->where_clauses && cc->where_clauses[i]) continue;
        if (pattern_always_matches(cc->patterns[i], false)) return true;
    }
    return false;
}

static void flow_do(InitFlow *f, const AstStmt *s) {
    if (s->as.do_stmt.catch_count == 0) {
        flow_stmts(f, s->as.do_stmt.body, s->as.do_stmt.body_count);
        return;
    }
    const uint32_t scope = f->shadowed.len;
    const uint32_t base = flow_enter(f, s->loc);
    const uint32_t outer_base = f->catch_base;
    const InitState outer_thrown = f->thrown;
    f->catch_base = base;
    memset(&f->thrown, 0, sizeof(f->thrown));
    flow_stmts(f, s->as.do_stmt.body, s->as.do_stmt.body_count);
    InitState after = f->st;
    const InitState caught = f->thrown;
    f->thrown = outer_thrown;
    f->catch_base = outer_base;

    bool exhaustive = false;
    for (uint32_t c = 0; c < s->as.do_stmt.catch_count; c++) {
        const AstCatchClause *cc = &s->as.do_stmt.catches[c];
        f->st = caught; /* not live if nothing in the body throws */
        for (uint32_t j = 0; j < cc->pattern_count; j++) {
            flow_pattern(f, cc->patterns[j]);
            collect_pattern_names(f->ctx->arena, &f->shadowed, cc->patterns[j], false);
            if (cc->where_clauses) flow_expr(f, cc->where_clauses[j]);
        }
        if (cc->pattern_count == 0) str_vec_push(f->ctx->arena, &f->shadowed, sv_from_cstr("error"));
        /* the clauses before may already cover the type that is thrown */
        if (c > 0) f->st = maybe_state(f->st, base);
        flow_stmts(f, cc->body, cc->body_count);
        after = join_states(after, f->st, base);
        exhaustive |= catch_is_exhaustive(cc);
        f->shadowed.len = scope;
    }
    /* clauses that name each case of a thrown enum are exhaustive too */
    if (!exhaustive) {
        f->thrown = join_states(f->thrown, maybe_state(caught, f->catch_base), f->catch_base);
    }
    f->st = after;
    flow_leave(f, base);
}

static const AstPattern *strip_binding(const AstPattern *p) {
    while (p && p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
    return p;
}

/* The case a pattern names; `x?` and nil are cases of Optional. Empty if there is none. */
static StrView pattern_case(const AstPattern *p) {
    if (p->kind == PAT_ENUM_CASE) return p->as.enum_case.case_name.name;
    if (p->kind == PAT_OPTIONAL) return sv_from_cstr("some");
    const AstExpr *e = p->kind == PAT_EXPR ? strip_parens(p->as.expr_pat.expr) : NULL;
    if (!e) return sv_empty();
    if (e->kind == EXPR_NIL) return sv_from_cstr("none");
    if (e->kind == EXPR_OPTIONAL_CHAIN) return sv_from_cstr("some");
    if (e->kind == EXPR_BOOL) return sv_from_cstr(e->as.bool_val ? "true" : "false");
    return e->kind == EXPR_MEMBER ? e->as.member.member.name : sv_empty();
}

/* If p is `x?` or `.some(x)`, sets *out to the pattern x. */
static bool optional_payload(const AstPattern *p, AstPattern *out) {
    const AstPattern *inner = NULL;
    if (p->kind == PAT_OPTIONAL) inner = p->as.optional.inner;
    if (p->kind == PAT_ENUM_CASE && sv_eq_cstr(p->as.enum_case.case_name.name, "some")) {
        inner = p->as.enum_case.sub_pat;
        if (inner && inner->kind == PAT_TUPLE) inner = inner->as.tuple.elem_count == 1 ? inner->as.tuple.elems[0].pat : NULL;
    }
    if (inner) *out = *inner;
    if (inner || p->kind != PAT_EXPR) return inner != NULL;
    const AstExpr *e = strip_parens(p->as.expr_pat.expr);
    if (!e || e->kind != EXPR_OPTIONAL_CHAIN) return false;
    *out = *p;
    out->as.expr_pat.expr = e->as.member.base;
    return true;
}

/* True if no value matches both patterns. */
static bool patterns_disjoint(const AstPattern *p, const AstPattern *q) {
    p = strip_binding(p);
    q = strip_binding(q);
    if (!p || !q) return false;
    if (p->kind == PAT_TUPLE && q->kind == PAT_TUPLE && p->as.tuple.elem_count == q->as.tuple.elem_count) {
        for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) {
            if (patterns_disjoint(p->as.tuple.elems[i].pat, q->as.tuple.elems[i].pat)) return true;
        }
        return false;
    }
    AstPattern in_p, in_q;
    if (optional_payload(p, &in_p) && optional_payload(q, &in_q)) return patterns_disjoint(&in_p, &in_q);
    const StrView a = pattern_case(p), b = pattern_case(q);
    if (a.len == 0 || b.len == 0) return false;
    if (!sv_eq(a, b)) { /* `.x` also matches an optional, as `.some(.x)` */
        return sv_eq_cstr(a, "none") || sv_eq_cstr(b, "none") || (!sv_eq_cstr(a, "some") && !sv_eq_cstr(b, "some"));
    }
    return p->kind == PAT_ENUM_CASE && q->kind == PAT_ENUM_CASE &&
           patterns_disjoint(p->as.enum_case.sub_pat, q->as.enum_case.sub_pat);
}

/* True if a value that is compared with, like the one p matches, is not matched by the case q: q is nil, or
 * a constant like `.zero`. */
static bool constant_misses(const AstPattern *p, const AstPattern *q) {
    p = strip_binding(p);
    q = strip_binding(q);
    if (!p || !q || p->kind != PAT_EXPR || !expr_is_compared(p->as.expr_pat.expr, false)) return false;
    const AstExpr *e = strip_parens(p->as.expr_pat.expr);
    if (e->kind == EXPR_IDENT || e->kind == EXPR_OPTIONAL_CHAIN) return false; /* may name a case, or hold one */
    if (q->kind == PAT_EXPR) e = strip_parens(q->as.expr_pat.expr);
    const bool bare = q->kind == PAT_ENUM_CASE ? !q->as.enum_case.sub_pat
                                               : q->kind == PAT_EXPR && e && (e->kind == EXPR_NIL || e->kind == EXPR_MEMBER);
    return bare && !sv_eq_cstr(pattern_case(q), "some");
}

/* True if q certainly leaves some value that p matches, or any value if p is NULL: p matches everything,
 * or every value of an optional, and q does not. */
static bool case_leaves(const AstPattern *p, const AstPattern *q) {
    const bool any = !p;
    bool p_binds = false, q_binds = false;
    AstPattern in_p, in_q;
    for (;;) {
        for (; p && p->kind == PAT_VALUE_BINDING; p = p->as.binding.inner) p_binds = true;
        for (; q && q->kind == PAT_VALUE_BINDING; q = q->as.binding.inner) q_binds = true;
        AstPattern next_p, next_q;
        if (!p || !q || !optional_payload(p, &next_p) || !optional_payload(q, &next_q)) break;
        in_p = next_p;
        in_q = next_q;
        p = &in_p;
        q = &in_q;
    }
    return (any || pattern_always_matches(p, p_binds)) && pattern_can_fail(q, q_binds);
}

/* True if the cases before the c-th certainly leave some value that p matches, or any value if p is NULL.
 * What p compares with does not count: they leave another value of its form. */
static bool cases_leave(const AstStmt *s, uint32_t c, const AstPattern *p) {
    const AstPattern *only = NULL;
    for (uint32_t d = 0; d < c; d++) {
        const AstSwitchCase *before = &s->as.switch_stmt.cases[d];
        for (uint32_t k = 0; k < before->pattern_count; k++) {
            const AstPattern *q = before->patterns[k];
            if ((before->where_clauses && before->where_clauses[k]) || pattern_covers_nothing(q, false)) continue;
            if (p && (patterns_disjoint(p, q) || constant_misses(p, q))) continue;
            if (only) return false; /* two may cover the rest together */
            only = q;
        }
        if (before->if_config_count > 0) return false;
    }
    return !only || case_leaves(p, only);
}

/* True if the cases before the c-th show that the value is optional and leave nil or some other value. */
static bool cases_leave_optional(const AstStmt *s, uint32_t c) {
    bool optional = false;
    for (uint32_t d = 0; d < c; d++) {
        const AstSwitchCase *before = &s->as.switch_stmt.cases[d];
        for (uint32_t k = 0; k < before->pattern_count; k++) {
            const AstPattern *p = strip_binding(before->patterns[k]);
            const AstExpr *e = p && p->kind == PAT_EXPR ? strip_parens(p->as.expr_pat.expr) : NULL;
            optional |= p && (p->kind == PAT_OPTIONAL || (e && (e->kind == EXPR_NIL || e->kind == EXPR_OPTIONAL_CHAIN)));
        }
    }
    if (!optional) return false;
    AstExpr nil_expr;
    AstPattern nil, rest, some;
    memset(&nil_expr, 0, sizeof(nil_expr));
    memset(&nil, 0, sizeof(nil));
    memset(&rest, 0, sizeof(rest));
    memset(&some, 0, sizeof(some));
    nil_expr.kind = EXPR_NIL;
    nil.kind = PAT_EXPR;
    nil.as.expr_pat.expr = &nil_expr;
    rest.kind = PAT_WILDCARD;
    some.kind = PAT_OPTIONAL;
    some.as.optional.inner = &rest;
    return cases_leave(s, c, &nil) || cases_leave(s, c, &some);
}

/* True if the cases before the c-th may together leave nothing for it to match. */
static bool case_may_be_redundant(const AstStmt *s, uint32_t c) {
    const AstSwitchCase *sc = &s->as.switch_stmt.cases[c];
    if (!sc->is_default) {
        for (uint32_t j = 0; j < sc->pattern_count; j++) {
            if (cases_leave(s, c, sc->patterns[j])) return false;
        }
        return sc->pattern_count > 0;
    }
    if (cases_leave(s, c, NULL) || cases_leave_optional(s, c)) return false;
    /* A case that is compared with shows a form of value that no list of cases covers. */
    for (uint32_t d = 0; d < c; d++) {
        const AstSwitchCase *before = &s->as.switch_stmt.cases[d];
        for (uint32_t k = 0; k < before->pattern_count; k++) {
            const AstPattern *p = before->patterns[k];
            if (pattern_covers_nothing(p, false) && cases_leave(s, c, p)) return false;
        }
    }
    return true;
}

static void flow_switch(InitFlow *f, const AstStmt *s, StrView label) {
    const uint32_t scope = f->shadowed.len;
    const uint32_t base = flow_enter(f, s->loc);
    flow_expr(f, s->as.switch_stmt.subject);
    flow_hoist(f, base);
    const InitState before = f->st;
    InitState after = before;
    after.live = false; /* only a value of an uninhabited type can be switched over without cases */
    InitExit x;
    flow_push_exit(f, &x, STMT_SWITCH, label, base);
    const bool fixed = expr_truth(s->as.switch_stmt.subject) != TRUTH_OPEN;
    bool covers = false;  /* some case may match every value */
    for (uint32_t c = 0; c < s->as.switch_stmt.case_count; c++) {
        const AstSwitchCase *sc = &s->as.switch_stmt.cases[c];
        if (sc->directive) continue; /* a #warning, not a case */
        f->st = before;
        /* The compiler drops a case, or a default, that the ones before leave nothing to match. */
        if (fixed || covers || case_may_be_redundant(s, c)) {
            f->st = maybe_state(f->st, base);
        }
        for (uint32_t j = 0; j < sc->pattern_count; j++) {
            const AstPattern *p = sc->patterns[j];
            flow_pattern(f, p);
            collect_pattern_names(f->ctx->arena, &f->shadowed, p, false);
            const AstExpr *where = sc->where_clauses ? sc->where_clauses[j] : NULL;
            flow_expr(f, where);
            covers |= !where && pattern_may_always_match(p);
        }
        if (sc->if_config_count > 0) flow_doubt(f, sc->loc); /* cases under #if are not resolved */
        f->st = join_states(f->st, x.next, base);
        x.next.live = false;
        flow_stmts(f, sc->stmts, sc->stmt_count);
        after = join_states(after, f->st, base);
        f->shadowed.len = scope;
    }
    f->exits = x.outer;
    f->st = join_states(after, x.left, base);
    flow_leave(f, base);
}

/* Names bound by the statement stay in f->shadowed only where they are visible after it. */
static void flow_stmt(InitFlow *f, const AstStmt *s) {
    if (!s) return;
    Arena *a = f->ctx->arena;
    const uint32_t scope = f->shadowed.len;
    const StrView label = f->label;
    f->label = sv_empty();
    switch (s->kind) {
        case STMT_EXPR:
            flow_expr(f, s->as.expr);
            if (may_not_return(f, s->as.expr)) f->st.dead |= level_bit(f->level);
            break;
        case STMT_DECL: {
            const AstDecl *d = s->as.decl;
            if (d && d->kind == DECL_FUNC) str_vec_push(a, &f->shadowed, d->as.func_decl.name.name);
            if (!d || (d->kind != DECL_VAR && d->kind != DECL_LET)) break;
            for (uint32_t j = 0; j < d->as.var_decl.binding_count; j++) {
                const AstPatternBinding *b = &d->as.var_decl.bindings[j];
                flow_expr(f, b->init);
                if (may_not_return(f, b->init) && !type_is_inhabited(f->ctx, current_scope(f->ctx), b->type)) {
                    f->st.dead |= level_bit(f->level);
                }
                collect_pattern_names(a, &f->shadowed, b->pattern, true);
                if (!b->pattern || b->pattern->kind != PAT_IDENT) continue;
                const NameEntry *here = current_scope(f->ctx);
                if (type_is_inhabited(f->ctx, here, b->type ? b->type : infer_init_type(f->ctx, here, b->init))) {
                    str_vec_push(a, &f->typed, b->pattern->as.ident.name);
                }
            }
            break;
        }
        case STMT_RETURN:
            flow_expr(f, s->as.expr);
            f->st.live = false;
            break;
        case STMT_THROW:
            flow_expr(f, s->as.expr);
            flow_throw(f, true);
            f->st.live = false;
            break;
        case STMT_BREAK:
        case STMT_CONTINUE:
        case STMT_FALLTHROUGH:
            flow_jump(f, s);
            break;
        case STMT_IF: {
            const uint32_t base = flow_enter(f, s->loc);
            const InitState fails = flow_conds(f, s->as.if_stmt.conds, s->as.if_stmt.cond_count, base);
            flow_stmts(f, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
            const InitState then_end = f->st;
            f->shadowed.len = scope; /* bindings are not visible in else */
            f->st = fails;
            flow_stmt(f, s->as.if_stmt.else_if);
            flow_stmts(f, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
            f->st = join_states(f->st, then_end, base);
            flow_leave(f, base);
            break;
        }
        case STMT_GUARD: {
            const uint32_t base = flow_enter(f, s->loc);
            const InitState fails = flow_conds(f, s->as.if_stmt.conds, s->as.if_stmt.cond_count, base);
            const InitState holds = f->st;
            f->shadowed.len = scope;
            f->st = fails;
            flow_stmts(f, s->as.if_stmt.else_body, s->as.if_stmt.else_count); /* never falls out */
            f->st = holds;
            flow_bind_conds(f, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
            flow_leave(f, base);
            break;
        }
        case STMT_SWITCH:
            flow_switch(f, s, label);
            break;
        case STMT_FOR_IN: {
            const uint32_t base = flow_enter(f, s->loc);
            flow_expr(f, s->as.for_in.sequence);
            if (s->as.for_in.is_try) flow_throw(f, false);
            const InitState before = f->st;
            InitExit x;
            flow_push_exit(f, &x, s->kind, label, base);
            flow_pattern(f, s->as.for_in.pattern);
            collect_pattern_names(a, &f->shadowed, s->as.for_in.pattern, !s->as.for_in.is_case);
            flow_expr(f, s->as.for_in.where_expr);
            flow_stmts(f, s->as.for_in.body, s->as.for_in.body_count);
            f->exits = x.outer;
            f->shadowed.len = scope;
            f->st = before; /* the body may not run at all */
            flow_leave(f, base);
            break;
        }
        case STMT_WHILE: {
            const uint32_t base = flow_enter(f, s->loc);
            const InitState fails = flow_conds(f, s->as.while_stmt.conds, s->as.while_stmt.cond_count, base);
            InitExit x;
            flow_push_exit(f, &x, s->kind, label, base);
            flow_stmts(f, s->as.while_stmt.body, s->as.while_stmt.body_count);
            f->exits = x.outer;
            f->shadowed.len = scope;
            f->st = join_states(fails, x.left, base);
            flow_leave(f, base);
            break;
        }
        case STMT_REPEAT_WHILE: {
            const uint32_t base = flow_enter(f, s->loc);
            InitExit x;
            flow_push_exit(f, &x, s->kind, label, base);
            flow_stmts(f, s->as.repeat_while.body, s->as.repeat_while.body_count);
            f->exits = x.outer;
            f->st = join_states(f->st, x.next, base);
            flow_expr(f, s->as.repeat_while.cond);
            const InitState fails = flow_split(f, expr_truth(s->as.repeat_while.cond), base);
            f->st = join_states(fails, x.left, base);
            flow_leave(f, base);
            break;
        }
        case STMT_DO:
            flow_do(f, s);
            break;
        case STMT_DEFER: {
            /* Runs when the scope is left. If self is already complete here it is so then too;
             * otherwise an assignment inside is reported as doubtful. */
            const InitState before = f->st;
            const bool nested = f->in_defer;
            f->in_defer = true;
            flow_stmts(f, s->as.block.body, s->as.block.body_count);
            f->in_defer = nested;
            const bool returns = f->st.live && f->st.dead == before.dead;
            f->st = before;
            if (!returns) f->st.dead |= level_bit(f->level);
            break;
        }
        case STMT_LABELED: {
            const AstStmt *inner = s->as.labeled.stmt;
            const StrView name = s->as.labeled.label.name;
            if (inner && (inner->kind == STMT_SWITCH || inner->kind == STMT_FOR_IN ||
                          inner->kind == STMT_WHILE || inner->kind == STMT_REPEAT_WHILE)) {
                f->label = name;
                flow_stmt(f, inner);
                break;
            }
            const uint32_t base = flow_enter(f, s->loc);
            InitExit x;
            flow_push_exit(f, &x, STMT_LABELED, name, base);
            flow_stmt(f, inner);
            f->exits = x.outer;
            f->st = join_states(f->st, x.left, base);
            flow_leave(f, base);
            break;
        }
        default:
            break;
    }
}

static void flow_stmts(InitFlow *f, AstStmt *const *stmts, uint32_t count) {
    const uint32_t scope = f->shadowed.len;
    if (f->ctx->depth > 256) {
        if (count > 0 && stmts[0]) flow_doubt(f, stmts[0]->loc);
        return;
    }
    f->ctx->depth++;
    for (uint32_t i = 0; i < count; i++) flow_stmt(f, stmts[i]);
    f->ctx->depth--;
    f->shadowed.len = scope;
}

static void flow_init(InitFlow *f, const AstDecl *init) {
    f->shadowed.len = 0;
    f->typed.len = 0;
    f->targets.len = 0;
    f->exits = NULL;
    f->label = sv_empty();
    f->level = 0;
    f->catch_base = 0;
    f->covered = false;
    f->in_defer = false;
    f->doubtful = false;
    memset(&f->thrown, 0, sizeof(f->thrown));
    memset(&f->st, 0, sizeof(f->st));
    f->st.live = true;
    for (uint32_t p = 0; p < init->as.func_decl.param_count; p++) {
        str_vec_push(f->ctx->arena, &f->shadowed, init->as.func_decl.params[p].name.name);
    }
    flow_stmts(f, init->as.func_decl.body, init->as.func_decl.body_count);
}

/* Returns false, and the place, if an assignment cannot be classified; init is then unchanged. */
static bool rewrite_init(MacroCtx *ctx, AstDecl *init, const StoredProp *props, uint32_t prop_count,
                         SuperKind super_kind, SrcLoc *doubt_loc) {
    InitFlow f;
    memset(&f, 0, sizeof(f));
    f.ctx = ctx;
    f.props = props;
    f.prop_count = prop_count;
    f.super_kind = super_kind;
    flow_init(&f, init);
    if (f.saw_super_init && super_kind != SUPER_CLASS) {
        f.super_kind = SUPER_CLASS;
        flow_init(&f, init);
    }
    if (f.doubtful) {
        *doubt_loc = f.doubt_loc;
        return false;
    }
    for (uint32_t i = 0; i < f.targets.len; i++) {
        AstExpr *t = f.targets.data[i];
        if (t->kind == EXPR_IDENT) { /* a local variable may have the name of the backing storage */
            const AstIdent id = t->as.ident;
            t->kind = EXPR_MEMBER;
            t->as.member.base = make_self_expr(ctx->arena, t->loc);
            t->as.member.member = id;
        }
        AstIdent *id = &t->as.member.member;
        for (uint32_t p = 0; p < prop_count; p++) {
            if (props[p].backing.len == 0 || !sv_eq(props[p].name, id->name)) continue;
            id->name = props[p].backing;
            id->backticked = false;
            break;
        }
    }
    return true;
}

/* ---- @Observable class expansion ---- */

static AstDecl *make_observable_registrar_decl(Arena *a, SrcLoc loc) {
    AstExpr *callee = make_member_expr(a, make_ident_expr(a, sv_from_cstr("Observation"), loc),
                                       sv_from_cstr("ObservationRegistrar"), loc);
    AstDecl *d = make_binding_decl(a, DECL_LET, make_ident(a, "_$observationRegistrar", loc), NULL,
                                   make_call_expr(a, callee, NULL, 0, NULL, 0, loc), MOD_PRIVATE, loc);
    d->attrs = make_single_attr(a, "@ObservationIgnored", loc);
    return d;
}

static AstType *make_class_self_type(Arena *a, const AstDecl *cls) {
    uint32_t gp = cls->as.type_decl.generics.param_count;
    AstType **gargs = NULL;
    if (gp > 0) {
        gargs = ARENA_ALLOC_N(a, AstType *, gp);
        for (uint32_t i = 0; i < gp; i++) {
            const AstGenericParam *p = &cls->as.type_decl.generics.params[i];
            gargs[i] = make_named_type(a, NULL, p->name.name, NULL, 0, cls->loc);
            if (p->is_pack) { /* repeat each T */
                gargs[i] = make_unary_type(a, TYPE_PACK_ELEMENT, gargs[i], cls->loc);
                gargs[i] = make_unary_type(a, TYPE_PACK_EXPANSION, gargs[i], cls->loc);
            }
        }
    }
    return make_named_type(a, NULL, cls->as.type_decl.name.name, gargs, gp, cls->loc);
}

/* Generic parameters of the helpers. The names must not capture one of the class's own. */
#define HELPER_MEMBER "__Member"
#define HELPER_RESULT "__MutationResult"

static AstDecl *make_observable_access_helper(Arena *a, const AstDecl *cls) {
    SrcLoc loc = cls->loc;
    AstDecl *d = ARENA_ALLOC(a, AstDecl);
    d->kind = DECL_FUNC;
    d->loc = loc;
    d->mods = MOD_INTERNAL | MOD_NONISOLATED;
    d->as.func_decl.name = make_ident(a, "access", loc);

    AstGenericParam *gp = ARENA_ALLOC(a, AstGenericParam);
    gp->name = make_ident(a, HELPER_MEMBER, loc);
    d->as.func_decl.generics.params = gp;
    d->as.func_decl.generics.param_count = 1;

    AstType **kp_args = ARENA_ALLOC_N(a, AstType *, 2);
    kp_args[0] = make_class_self_type(a, cls);
    kp_args[1] = make_named_type(a, NULL, sv_from_cstr(HELPER_MEMBER), NULL, 0, loc);
    AstType *kp_type = make_named_type(a, NULL, sv_from_cstr("KeyPath"), kp_args, 2, loc);

    AstParam *p = ARENA_ALLOC(a, AstParam);
    p->label = sv_from_cstr("keyPath");
    p->name = make_ident(a, "keyPath", loc);
    p->type = kp_type;
    d->as.func_decl.params = p;
    d->as.func_decl.param_count = 1;
    d->as.func_decl.has_body = true;

    AstExpr *reg = make_ident_expr(a, sv_from_cstr("_$observationRegistrar"), loc);
    AstExpr *callee = make_member_expr(a, reg, sv_from_cstr("access"), loc);
    AstCallArg *args = ARENA_ALLOC_N(a, AstCallArg, 2);
    args[0].label = sv_empty();
    args[0].value = make_self_expr(a, loc);
    args[0].loc = loc;
    args[1].label = sv_from_cstr("keyPath");
    args[1].value = make_ident_expr(a, sv_from_cstr("keyPath"), loc);
    args[1].loc = loc;

    AstStmt **body = ARENA_ALLOC_N(a, AstStmt *, 1);
    body[0] = make_expr_stmt(a, make_call_expr(a, callee, args, 2, NULL, 0, loc), loc);
    d->as.func_decl.body = body;
    d->as.func_decl.body_count = 1;
    return d;
}

static AstDecl *make_observable_with_mutation_helper(Arena *a, const AstDecl *cls) {
    SrcLoc loc = cls->loc;
    AstDecl *d = ARENA_ALLOC(a, AstDecl);
    d->kind = DECL_FUNC;
    d->loc = loc;
    d->mods = MOD_INTERNAL | MOD_NONISOLATED | MOD_RETHROWS;
    d->as.func_decl.name = make_ident(a, "withMutation", loc);

    AstGenericParam *gps = ARENA_ALLOC_N(a, AstGenericParam, 2);
    gps[0].name = make_ident(a, HELPER_MEMBER, loc);
    gps[1].name = make_ident(a, HELPER_RESULT, loc);
    d->as.func_decl.generics.params = gps;
    d->as.func_decl.generics.param_count = 2;

    AstType **kp_args = ARENA_ALLOC_N(a, AstType *, 2);
    kp_args[0] = make_class_self_type(a, cls);
    kp_args[1] = make_named_type(a, NULL, sv_from_cstr(HELPER_MEMBER), NULL, 0, loc);
    AstType *kp_type = make_named_type(a, NULL, sv_from_cstr("KeyPath"), kp_args, 2, loc);

    AstType *mut_fn_type = ARENA_ALLOC(a, AstType);
    mut_fn_type->kind = TYPE_FUNC;
    mut_fn_type->loc = loc;
    mut_fn_type->as.func.params = NULL;
    mut_fn_type->as.func.param_count = 0;
    mut_fn_type->as.func.is_throws = true;
    mut_fn_type->as.func.ret_type = make_named_type(a, NULL, sv_from_cstr(HELPER_RESULT), NULL, 0, loc);

    AstParam *ps = ARENA_ALLOC_N(a, AstParam, 2);
    ps[0].label = sv_from_cstr("keyPath");
    ps[0].name = make_ident(a, "keyPath", loc);
    ps[0].type = kp_type;
    ps[1].label = sv_from_cstr("_");
    ps[1].name = make_ident(a, "mutation", loc);
    ps[1].type = mut_fn_type;
    d->as.func_decl.params = ps;
    d->as.func_decl.param_count = 2;
    d->as.func_decl.ret_type = make_named_type(a, NULL, sv_from_cstr(HELPER_RESULT), NULL, 0, loc);
    d->as.func_decl.has_body = true;

    AstExpr *reg = make_ident_expr(a, sv_from_cstr("_$observationRegistrar"), loc);
    AstExpr *callee = make_member_expr(a, reg, sv_from_cstr("withMutation"), loc);
    AstCallArg *args = ARENA_ALLOC_N(a, AstCallArg, 3);
    args[0].label = sv_from_cstr("of");
    args[0].value = make_self_expr(a, loc);
    args[0].loc = loc;
    args[1].label = sv_from_cstr("keyPath");
    args[1].value = make_ident_expr(a, sv_from_cstr("keyPath"), loc);
    args[1].loc = loc;
    args[2].label = sv_empty();
    args[2].value = make_ident_expr(a, sv_from_cstr("mutation"), loc);
    args[2].loc = loc;

    AstExpr *try_expr = ARENA_ALLOC(a, AstExpr);
    try_expr->kind = EXPR_TRY;
    try_expr->loc = loc;
    try_expr->as.try_expr.qualifier = sv_empty();
    try_expr->as.try_expr.expr = make_call_expr(a, callee, args, 3, NULL, 0, loc);

    AstStmt **body = ARENA_ALLOC_N(a, AstStmt *, 1);
    body[0] = make_return_stmt(a, try_expr, loc);
    d->as.func_decl.body = body;
    d->as.func_decl.body_count = 1;
    return d;
}

/* private nonisolated func shouldNotifyObservers<__Member: C>(_ lhs: __Member, _ rhs: __Member) -> Bool {
 *     return lhs <op> rhs
 * }
 * Without a constraint C and an operator it returns true. A setter calls the best overload for its type. */
static AstDecl *make_observable_should_notify(Arena *a, AstType *constraint, const char *op, SrcLoc loc) {
    AstDecl *d = ARENA_ALLOC(a, AstDecl);
    d->kind = DECL_FUNC;
    d->loc = loc;
    d->mods = MOD_PRIVATE | MOD_NONISOLATED;
    d->as.func_decl.name = make_ident(a, "shouldNotifyObservers", loc);
    AstGenericParam *gp = ARENA_ALLOC(a, AstGenericParam);
    gp->name = make_ident(a, HELPER_MEMBER, loc);
    gp->constraint = constraint;
    d->as.func_decl.generics.params = gp;
    d->as.func_decl.generics.param_count = 1;
    AstParam *ps = ARENA_ALLOC_N(a, AstParam, 2);
    AstExpr *values[2];
    for (uint32_t i = 0; i < 2; i++) {
        ps[i].label = sv_from_cstr("_");
        ps[i].name = make_ident(a, i == 0 ? "lhs" : "rhs", loc);
        ps[i].type = make_named_type(a, NULL, sv_from_cstr(HELPER_MEMBER), NULL, 0, loc);
        values[i] = make_ident_expr(a, ps[i].name.name, loc);
    }
    d->as.func_decl.params = ps;
    d->as.func_decl.param_count = 2;
    d->as.func_decl.ret_type = make_named_type(a, NULL, sv_from_cstr("Bool"), NULL, 0, loc);
    AstExpr *result = ARENA_ALLOC(a, AstExpr);
    result->loc = loc;
    if (op) {
        result->kind = EXPR_BINARY;
        result->as.op_expr.op = sv_from_cstr(op);
        result->as.op_expr.lhs = values[0];
        result->as.op_expr.rhs = values[1];
    } else {
        result->kind = EXPR_BOOL;
        result->as.bool_val = true;
    }
    d->as.func_decl.has_body = true;
    d->as.func_decl.body = ARENA_ALLOC_N(a, AstStmt *, 1);
    d->as.func_decl.body[0] = make_return_stmt(a, result, loc);
    d->as.func_decl.body_count = 1;
    return d;
}

#define NOTIFY_OVERLOADS 4u /* in the order of add_observable_should_notify */

static void add_observable_should_notify(Arena *a, DeclVec *members, const bool *own, SrcLoc loc) {
    AstType *both = ARENA_ALLOC(a, AstType);
    both->kind = TYPE_COMPOSITION;
    both->loc = loc;
    both->as.comp.types = ARENA_ALLOC_N(a, AstType *, 2);
    both->as.comp.types[0] = make_named_type(a, NULL, sv_from_cstr("Equatable"), NULL, 0, loc);
    both->as.comp.types[1] = make_named_type(a, NULL, sv_from_cstr("AnyObject"), NULL, 0, loc);
    both->as.comp.type_count = 2;
    if (!own[0]) decl_vec_push(a, members, make_observable_should_notify(a, NULL, NULL, loc));
    if (!own[1]) decl_vec_push(a, members, make_observable_should_notify(a, both->as.comp.types[0], "!=", loc));
    if (!own[2]) decl_vec_push(a, members, make_observable_should_notify(a, both->as.comp.types[1], "!==", loc));
    if (!own[3]) decl_vec_push(a, members, make_observable_should_notify(a, both, "!=", loc));
}

/* The first name in a generic constraint, empty if there is none. False for forms that are not modeled. */
static bool constraint_head(const AstType *t, StrView *head) {
    *head = sv_empty();
    while (t && t->kind == TYPE_COMPOSITION && t->as.comp.type_count > 0) t = t->as.comp.types[0];
    if (!t || t->kind == TYPE_ANY) return true;
    if (t->kind != TYPE_NAMED || t->as.named.base) return false;
    *head = t->as.named.name.name;
    return true;
}

/* Finds the overloads of shouldNotifyObservers that the class declares itself. The macro leaves those out
 * whose parameters have the same constraint, by its first name only: one for Equatable also replaces the one
 * for Equatable & AnyObject. It ignores where clauses. Returns false if a declaration cannot be compared. */
static bool find_own_should_notify(const AstDecl *cls, bool *own) {
    memset(own, 0, NOTIFY_OVERLOADS * sizeof(*own));
    for (uint32_t i = 0; i < cls->as.type_decl.member_count; i++) {
        const AstDecl *m = cls->as.type_decl.members[i];
        if (!m || m->kind != DECL_FUNC || !sv_eq_cstr(m->as.func_decl.name.name, "shouldNotifyObservers")) continue;
        const AstGenericClause *g = &m->as.func_decl.generics;
        const AstParam *p = m->as.func_decl.params;
        const AstType *ret = m->as.func_decl.ret_type;
        if ((m->mods & (MOD_STATIC | MOD_CLASS)) || g->param_count == 0 || m->as.func_decl.param_count != 2 ||
            !sv_eq_cstr(p[0].label, "_") || !sv_eq_cstr(p[1].label, "_") ||
            !ret || ret->kind != TYPE_NAMED || ret->as.named.base || !sv_eq_cstr(ret->as.named.name.name, "Bool")) {
            continue; /* an overload next to the others */
        }
        StrView heads[2];
        for (uint32_t j = 0; j < 2; j++) {
            const AstType *t = p[j].type;
            const AstGenericParam *of = NULL;
            for (uint32_t k = 0; t && t->kind == TYPE_NAMED && !t->as.named.base && k < g->param_count; k++) {
                if (sv_eq(g->params[k].name.name, t->as.named.name.name)) of = &g->params[k];
            }
            if (!of || of->is_pack || of->is_suppressed || p[j].is_variadic) return false;
            if (!constraint_head(of->constraint, &heads[j])) return false;
        }
        if (!sv_eq(heads[0], heads[1])) continue;
        if (heads[0].len == 0) own[0] = true;
        if (sv_eq_cstr(heads[0], "Equatable")) own[1] = own[3] = true;
        if (sv_eq_cstr(heads[0], "AnyObject")) own[2] = true;
    }
    return true;
}

/* True if the class declares the helper itself: a generic instance method with the same labels whose
 * first parameter is a key path of the class. Anything else is an overload next to the helper, also a
 * method with a constraint in its generic parameters; the macro does not look at a where clause. */
static bool class_has_helper(const AstDecl *cls, const char *name, uint32_t param_count) {
    for (uint32_t i = 0; i < cls->as.type_decl.member_count; i++) {
        const AstDecl *m = cls->as.type_decl.members[i];
        if (!m || m->kind != DECL_FUNC || !sv_eq_cstr(m->as.func_decl.name.name, name)) continue;
        if ((m->mods & (MOD_STATIC | MOD_CLASS)) || m->as.func_decl.param_count != param_count ||
            m->as.func_decl.generics.param_count != param_count) {
            continue;
        }
        bool constrained = false;
        for (uint32_t k = 0; k < param_count; k++) {
            const AstType *constraint = m->as.func_decl.generics.params[k].constraint;
            constrained |= constraint && constraint->kind != TYPE_ANY;
        }
        if (constrained) continue;
        const AstParam *p = m->as.func_decl.params;
        if (!sv_eq_cstr(p[0].label, "keyPath") || (param_count > 1 && !sv_eq_cstr(p[1].label, "_"))) continue;
        const AstType *t = p[0].type;
        if (!t || t->kind != TYPE_NAMED || !sv_eq_cstr(t->as.named.name.name, "KeyPath") ||
            t->as.named.generic_arg_count != 2) {
            continue;
        }
        const AstType *root = t->as.named.generic_args[0];
        if (root->kind == TYPE_SELF || sv_eq(type_last_name(root), cls->as.type_decl.name.name)) return true;
    }
    return false;
}

static void append_inherit(Arena *a, AstDecl *d, AstType *t) {
    uint32_t n = d->as.type_decl.inherit_count;
    AstType **inh = ARENA_ALLOC_N(a, AstType *, (size_t)n + 1);
    for (uint32_t i = 0; i < n; i++) inh[i] = d->as.type_decl.inherits[i];
    inh[n] = t;
    d->as.type_decl.inherits = inh;
    d->as.type_decl.inherit_count = n + 1;
}

static bool type_has_instance_var(const AstDecl *cls, StrView name) {
    for (uint32_t i = 0; i < cls->as.type_decl.member_count; i++) {
        const AstDecl *m = cls->as.type_decl.members[i];
        if (!m || (m->kind != DECL_VAR && m->kind != DECL_LET)) continue;
        if (m->mods & (MOD_STATIC | MOD_CLASS)) continue;
        for (uint32_t j = 0; j < m->as.var_decl.binding_count; j++) {
            const AstPattern *p = m->as.var_decl.bindings[j].pattern;
            if (p && p->kind == PAT_IDENT && sv_eq(p->as.ident.name, name)) return true;
        }
    }
    return false;
}

/* True if the member m may declare properties that '@Observable' observes. */
static bool decl_is_observed(const AstDecl *m) {
    return m->kind == DECL_VAR && !(m->mods & (MOD_STATIC | MOD_CLASS | MOD_LAZY)) &&
           !find_attr(m->attrs, attr_is_observation_ignored);
}

static bool binding_is_observed(const AstPatternBinding *b) {
    return b->pattern && b->pattern->kind == PAT_IDENT && !is_binding_computed(b);
}

/* Modifiers describing how a value is stored; they move from the property to its backing var. */
#define MOD_STORAGE_MASK (MOD_WEAK | MOD_UNOWNED | MOD_UNOWNED_SAFE | MOD_UNOWNED_UNSAFE | MOD_UNSAFE)

/* @ObservationIgnored private var _x: T = init { willSet / didSet }
 * Observers stay on the storage: they then run on every write, with their own scope, so an early
 * `return` in willSet cannot skip the assignment. */
static AstDecl *make_observable_backing(Arena *a, const AstDecl *m, const AstPatternBinding *b,
                                        StrView backing_name) {
    SrcLoc loc = b->pattern->loc;
    AstDecl *d = make_binding_decl(a, DECL_VAR, make_ident_sv(a, backing_name, loc), b->type, b->init,
                                   MOD_PRIVATE | (m->mods & (MOD_STORAGE_MASK | MOD_NONISOLATED | MOD_FINAL)),
                                   loc);
    AstAttrList marker = make_single_attr(a, "@ObservationIgnored", loc);
    d->attrs = strip_attr_if(a, m->attrs, attr_is_observation_marker);
    for (uint32_t i = 0; i < d->attrs.count; i++) { /* two members cannot share a selector */
        if (!attr_is_objc(d->attrs.items[i].name) || !d->attrs.items[i].has_args) continue;
        d->attrs = strip_attr_if(a, d->attrs, attr_is_objc);
        break;
    }
    d->attrs = append_attr(a, d->attrs, marker.items[0]);
    AstPatternBinding *bb = &d->as.var_decl.bindings[0];
    bb->accessors = b->accessors;
    bb->accessor_count = b->accessor_count;
    bb->has_accessor_block = b->has_accessor_block;
    return d;
}

/* callee(first, second); an argument without a value is left out */
static AstExpr *make_simple_call(Arena *a, AstExpr *callee, const char *label0, AstExpr *arg0,
                                 const char *label1, AstExpr *arg1, SrcLoc loc) {
    AstCallArg *args = ARENA_ALLOC_N(a, AstCallArg, 2);
    args[0].label = label0 ? sv_from_cstr(label0) : sv_empty();
    args[0].value = arg0;
    args[0].loc = loc;
    if (arg1) {
        args[1].label = label1 ? sv_from_cstr(label1) : sv_empty();
        args[1].value = arg1;
        args[1].loc = loc;
    }
    return make_call_expr(a, callee, args, arg1 ? 2 : 1, NULL, 0, loc);
}

/* _$observationRegistrar.<method>(self, keyPath: \.x) */
static AstStmt *make_registrar_stmt(Arena *a, const char *method, StrView prop_name, SrcLoc loc) {
    AstExpr *reg = make_ident_expr(a, sv_from_cstr("_$observationRegistrar"), loc);
    return make_expr_stmt(a, make_simple_call(a, make_member_expr(a, reg, sv_from_cstr(method), loc),
                                              NULL, make_self_expr(a, loc),
                                              "keyPath", make_keypath_expr(a, prop_name, loc), loc), loc);
}

/* _x = newValue */
static AstStmt *make_store_stmt(Arena *a, StrView backing_name, SrcLoc loc) {
    return make_expr_stmt(a, make_assign_expr(a, make_ident_expr(a, backing_name, loc),
                                              make_ident_expr(a, sv_from_cstr("newValue"), loc), loc), loc);
}

/* access(keyPath: \.x) */
static AstStmt *make_access_stmt(Arena *a, StrView prop_name, SrcLoc loc) {
    return make_expr_stmt(a, make_simple_call(a, make_ident_expr(a, sv_from_cstr("access"), loc), "keyPath",
                                              make_keypath_expr(a, prop_name, loc), NULL, NULL, loc), loc);
}

/* guard shouldNotifyObservers(_x, newValue) else { _x = newValue; return } */
static AstStmt *make_notify_guard(Arena *a, StrView backing_name, SrcLoc loc) {
    AstStmt *s = ARENA_ALLOC(a, AstStmt);
    s->kind = STMT_GUARD;
    s->loc = loc;
    s->as.if_stmt.conds = ARENA_ALLOC(a, AstCondition);
    s->as.if_stmt.cond_count = 1;
    s->as.if_stmt.conds[0].kind = COND_EXPR;
    s->as.if_stmt.conds[0].loc = loc;
    s->as.if_stmt.conds[0].expr =
        make_simple_call(a, make_ident_expr(a, sv_from_cstr("shouldNotifyObservers"), loc),
                         NULL, make_ident_expr(a, backing_name, loc),
                         NULL, make_ident_expr(a, sv_from_cstr("newValue"), loc), loc);
    s->as.if_stmt.else_body = ARENA_ALLOC_N(a, AstStmt *, 2);
    s->as.if_stmt.else_body[0] = make_store_stmt(a, backing_name, loc);
    s->as.if_stmt.else_body[1] = make_return_stmt(a, NULL, loc);
    s->as.if_stmt.else_count = 2;
    return s;
}

/* Written as a call, since the parser reads `yield &x` as a binary expression. */
static AstStmt *make_yield_inout(Arena *a, AstExpr *value, SrcLoc loc) {
    AstExpr *storage = ARENA_ALLOC(a, AstExpr);
    storage->kind = EXPR_INOUT;
    storage->loc = loc;
    storage->as.unary.inner = value;
    AstExpr *yield = make_simple_call(a, make_ident_expr(a, sv_from_cstr("yield"), loc), NULL, storage, NULL, NULL, loc);
    return make_expr_stmt(a, yield, loc);
}

/* var x: T {
 *     get { access(keyPath: \.x); return _x }
 *     set {
 *         guard shouldNotifyObservers(_x, newValue) else { _x = newValue; return }
 *         withMutation(keyPath: \.x) { _x = newValue }
 *     }
 *     _modify {
 *         access(keyPath: \.x)
 *         _$observationRegistrar.willSet(self, keyPath: \.x)
 *         defer { _$observationRegistrar.didSet(self, keyPath: \.x) }
 *         yield(&_x)
 *     }
 * }
 * `x.append(1)` and `x += 1` go through _modify: in place, and always with a notification. */
static AstDecl *make_observable_computed(Arena *a, const AstDecl *m, const AstPatternBinding *b, AstType *type,
                                         StrView backing_name) {
    SrcLoc loc = b->pattern->loc;
    StrView prop_name = b->pattern->as.ident.name;
    AstDecl *d = make_binding_decl(a, DECL_VAR, b->pattern->as.ident, type, NULL,
                                   m->mods & ~(uint64_t)MOD_STORAGE_MASK, m->loc);
    d->attrs = strip_attr_if(a, m->attrs, attr_is_observation_marker);

    AstExpr *clos = ARENA_ALLOC(a, AstExpr);
    clos->kind = EXPR_CLOSURE;
    clos->loc = loc;
    clos->as.closure.body = ARENA_ALLOC_N(a, AstStmt *, 1);
    clos->as.closure.body[0] = make_store_stmt(a, backing_name, loc);
    clos->as.closure.body_count = 1;
    AstTrailingClosure *tr = ARENA_ALLOC(a, AstTrailingClosure);
    tr->label = sv_empty();
    tr->closure = clos;
    AstExpr *mutate = make_simple_call(a, make_ident_expr(a, sv_from_cstr("withMutation"), loc), "keyPath",
                                       make_keypath_expr(a, prop_name, loc), NULL, NULL, loc);
    mutate->as.call.trailers = tr;
    mutate->as.call.trailer_count = 1;

    AstStmt *finish = ARENA_ALLOC(a, AstStmt);
    finish->kind = STMT_DEFER;
    finish->loc = loc;
    finish->as.block.body = ARENA_ALLOC_N(a, AstStmt *, 1);
    finish->as.block.body[0] = make_registrar_stmt(a, "didSet", prop_name, loc);
    finish->as.block.body_count = 1;

    AstAccessor accs[3];
    accs[0] = make_accessor(a, "get", make_access_stmt(a, prop_name, loc),
                            make_return_stmt(a, make_ident_expr(a, backing_name, loc), loc));
    accs[1] = make_accessor(a, "set", make_notify_guard(a, backing_name, loc), make_expr_stmt(a, mutate, loc));
    memset(&accs[2], 0, sizeof(accs[2]));
    accs[2].kind = sv_from_cstr("_modify");
    accs[2].has_body = true;
    accs[2].body = ARENA_ALLOC_N(a, AstStmt *, 4);
    accs[2].body[0] = make_access_stmt(a, prop_name, loc);
    accs[2].body[1] = make_registrar_stmt(a, "willSet", prop_name, loc);
    accs[2].body[2] = finish;
    accs[2].body[3] = make_yield_inout(a, make_ident_expr(a, backing_name, loc), loc);
    accs[2].body_count = 4;
    set_accessors(a, &d->as.var_decl.bindings[0], accs, 3);
    return d;
}

static SuperKind find_superclass(const MacroCtx *ctx, const AstDecl *cls) {
    /* only a class with a superclass can override */
    for (uint32_t i = 0; i < cls->as.type_decl.member_count; i++) {
        if (cls->as.type_decl.members[i] && (cls->as.type_decl.members[i]->mods & MOD_OVERRIDE)) return SUPER_CLASS;
    }
    switch (has_superclass(ctx, cls)) {
        case TRI_NO:  return SUPER_NONE;
        case TRI_YES: return SUPER_CLASS;
        default:      return SUPER_UNKNOWN;
    }
}

/* True if the attribute is known not to be a property wrapper. */
static bool plain_attr(StrView name) {
    static const char *const k_plain[] = {
        "available", "objc", "nonobjc", "MainActor", "usableFromInline", "preconcurrency",
        "IBOutlet", "IBInspectable", "GKInspectable",
    };
    if (attr_is_observation_marker(name)) return true;
    for (size_t k = 0; k < sizeof(k_plain) / sizeof(k_plain[0]); k++) {
        if (sv_eq_attr(name, k_plain[k])) return true;
    }
    return false;
}

static bool attrs_exclude_wrapper(AstAttrList attrs) {
    for (uint32_t i = 0; i < attrs.count; i++) {
        if (!plain_attr(attrs.items[i].name)) return false;
    }
    return true;
}

/* `@W(1) var x`: without a type the attribute has to be a wrapper, and its arguments make the value. */
static bool wrapper_has_value(AstAttrList attrs, const AstPatternBinding *b) {
    bool any = false;
    for (uint32_t i = 0; !b->type && i < attrs.count; i++) {
        if (plain_attr(attrs.items[i].name)) continue;
        if (!attrs.items[i].has_args) return false;
        any = true;
    }
    return any;
}

/* Setting a computed property that has one initializes the storage it names. */
static bool class_has_init_accessor(const AstDecl *cls) {
    for (uint32_t i = 0; i < cls->as.type_decl.member_count; i++) {
        const AstDecl *m = cls->as.type_decl.members[i];
        if (!m || m->kind != DECL_VAR) continue;
        for (uint32_t j = 0; j < m->as.var_decl.binding_count; j++) {
            const AstPatternBinding *b = &m->as.var_decl.bindings[j];
            for (uint32_t k = 0; k < b->accessor_count; k++) {
                if (sv_eq_cstr(b->accessors[k].kind, "init")) return true;
            }
        }
    }
    return false;
}

typedef struct PropVec {
    StoredProp *data;
    uint32_t len;
    uint32_t cap;
    uint32_t bits;
} PropVec;

static void prop_vec_push(Arena *a, PropVec *v, StrView name, StrView backing, bool needs_init, bool maybe,
                          bool inhabited) {
    if (v->len == v->cap) {
        uint32_t ncap = v->cap ? v->cap * 2u : 16u;
        StoredProp *nd = ARENA_ALLOC_N(a, StoredProp, ncap);
        if (v->len) memcpy(nd, v->data, v->len * sizeof(StoredProp));
        v->data = nd;
        v->cap = ncap;
    }
    StoredProp *p = &v->data[v->len++];
    p->name = name;
    p->backing = backing;
    p->needs_init = needs_init;
    p->maybe = maybe;
    p->inhabited = inhabited;
    p->storage = maybe && backing.len == 0 ? sv_concat_cstr(a, "_", name) : sv_empty();
    p->bit = needs_init ? v->bits++ : 0;
}

/* Records what an initializer of the class `self` has to know about one stored binding of m. */
static void add_stored_prop(const MacroCtx *ctx, const NameEntry *self, PropVec *v, const AstDecl *m,
                            const AstPatternBinding *b, StrView backing) {
    if ((m->mods & (MOD_STATIC | MOD_CLASS)) || is_binding_computed(b)) return;
    const bool needs_init = !binding_has_default(m, b) && !type_has_default(b->type, false, false) &&
                            !find_attr(m->attrs, attr_is_nsmanaged) && !wrapper_has_value(m->attrs, b);
    /* an alias of an optional does not start out as nil, but one of () needs no value */
    const bool maybe = needs_init && (class_has_init_accessor(self->decl) || !attrs_exclude_wrapper(m->attrs) ||
                                      type_has_default(b->type, m->kind == DECL_VAR, true) ||
                                      type_has_default(strip_typealiases(ctx, self, b->type), false, true));
    const bool inhabited = b->pattern && b->pattern->kind == PAT_IDENT && type_is_inhabited(ctx, self, b->type);
    StrVec names = {0};
    collect_pattern_names(ctx->arena, &names, b->pattern, true);
    for (uint32_t i = 0; i < names.len; i++) {
        prop_vec_push(ctx->arena, v, names.data[i], backing, needs_init, maybe, inhabited);
    }
}

/* Reports the properties whose accessors of '@Observable' clash with their `@ObservationIgnored`. */
static bool clashes_with_ignored(MacroCtx *ctx, const AstDecl *cls) {
    bool clashes = false;
    for (uint32_t i = 0; i < cls->as.type_decl.member_count; i++) {
        const AstDecl *m = cls->as.type_decl.members[i];
        if (!m || m->kind != DECL_VAR || (m->mods & (MOD_STATIC | MOD_CLASS))) continue;
        if (!find_attr(m->attrs, attr_is_ignored_by_any_name) || find_attr(m->attrs, attr_is_ignored_bare)) continue;
        for (uint32_t j = 0; j < m->as.var_decl.binding_count; j++) {
            if (!binding_is_observed(&m->as.var_decl.bindings[j])) continue;
            emit_diag(ctx, MACRO_DIAG_ERROR, m->loc, sv_from_cstr("@ObservationIgnored"),
                      "'@Observable' does not know '@ObservationIgnored' by this name");
            clashes = true;
            break;
        }
    }
    return clashes;
}

static void expand_observable_class(MacroCtx *ctx, AstDecl *cls) {
    Arena *a = ctx->arena;
    if (clashes_with_ignored(ctx, cls)) return;
    const NameEntry *self = entry_of(ctx, cls);
    if (nests_own_name(ctx, self)) { /* the helpers name the class from inside it */
        leave_to_compiler(ctx, cls->loc, sv_from_cstr("@Observable"),
                          "'@Observable' class with a nested type of the same name is not expanded");
        return;
    }
    const bool add_helpers = !ctx->cfg || ctx->cfg->emit_observable_helpers;
    bool own_notify[NOTIFY_OVERLOADS];
    if (!find_own_should_notify(cls, own_notify) && add_helpers) {
        leave_to_compiler(ctx, cls->loc, sv_from_cstr("@Observable"),
                          "'@Observable' class with this overload of 'shouldNotifyObservers' is not expanded");
        return;
    }
    cls->attrs = strip_attr_by_name(a, cls->attrs, "Observable");
    cls->attrs = strip_attr_by_name(a, cls->attrs, "Observation.Observable");
    SuperKind super_kind = find_superclass(ctx, cls);

    /* Add Observable conformance if not already present or inherited */
    const Tri already_obs = conforms_to(ctx, self, "Observation", "Observable");
    if (already_obs == TRI_UNSURE) {
        leave_to_compiler(ctx, cls->loc, sv_from_cstr("@Observable"),
                          "cannot tell whether the class already conforms to 'Observable'");
    } else if (already_obs == TRI_NO && cls->as.type_decl.inherit_count > 0 &&
               may_inherit_observable(ctx, scope_around(self), cls->as.type_decl.inherits[0], 0)) {
        leave_to_compiler(ctx, cls->loc, sv_from_cstr("@Observable"),
                          "cannot tell whether a superclass in another file already conforms to 'Observable'");
    }
    if (already_obs != TRI_YES) {
        AstType *obs_mod = make_named_type(a, NULL, sv_from_cstr("Observation"), NULL, 0, cls->loc);
        append_inherit(a, cls, make_named_type(a, obs_mod, sv_from_cstr("Observable"), NULL, 0, cls->loc));
    }

    DeclVec new_members = {0};
    /* Synthesize _$observationRegistrar */
    bool has_reg = false;
    for (uint32_t i = 0; i < cls->as.type_decl.member_count; i++) {
        const AstDecl *m = cls->as.type_decl.members[i];
        if (m && (m->kind == DECL_LET || m->kind == DECL_VAR)) {
            for (uint32_t j = 0; j < m->as.var_decl.binding_count; j++) {
                const AstPattern *p = m->as.var_decl.bindings[j].pattern;
                if (p && p->kind == PAT_IDENT && sv_eq_cstr(p->as.ident.name, "_$observationRegistrar")) {
                    has_reg = true;
                }
            }
        }
    }

    PropVec props = {0};
    uint32_t tracked = 0;
    for (uint32_t i = 0; i < cls->as.type_decl.member_count; i++) {
        AstDecl *m = cls->as.type_decl.members[i];
        if (!m) continue;

        if (!decl_is_observed(m)) {
            decl_vec_push(a, &new_members, m);
            if (m->kind != DECL_VAR && m->kind != DECL_LET) continue;
            for (uint32_t j = 0; j < m->as.var_decl.binding_count; j++) {
                add_stored_prop(ctx, self, &props, m, &m->as.var_decl.bindings[j], sv_empty());
            }
            continue;
        }

        for (uint32_t j = 0; j < m->as.var_decl.binding_count; j++) {
            AstPatternBinding *b = &m->as.var_decl.bindings[j];
            /* `var a, b: Int` annotates only the last binding; it applies to the ones before it */
            for (uint32_t k = j + 1; !b->type && !b->init && k < m->as.var_decl.binding_count; k++) {
                const AstPatternBinding *next = &m->as.var_decl.bindings[k];
                b->type = next->type;
                if (next->init) break;
            }

            bool is_tracked = binding_is_observed(b);
            StrView backing_name = is_tracked ? sv_concat_cstr(a, "_", b->pattern->as.ident.name) : sv_empty();
            if (is_tracked && type_has_instance_var(cls, backing_name)) {
                emit_diag(ctx, MACRO_DIAG_ERROR, b->pattern->loc, backing_name,
                          "invalid redeclaration of property synthesized by '@Observable'");
                is_tracked = false;
                backing_name = sv_empty();
            }
            add_stored_prop(ctx, self, &props, m, b, backing_name);
            if (!is_tracked) {
                AstDecl *single = ARENA_ALLOC(a, AstDecl);
                *single = *m;
                single->as.var_decl.bindings = b;
                single->as.var_decl.binding_count = 1;
                decl_vec_push(a, &new_members, single);
                continue;
            }

            tracked++;
            type_into_value(ctx, cls, b);
            const AstAttr *objc = find_attr(m->attrs, attr_is_objc);
            if (objc && objc->has_args && !raw_args_are_empty(objc->raw_args)) {
                leave_to_compiler(ctx, objc->loc, objc->name, "'@Observable' property with a selector name is not expanded");
            }
            decl_vec_push(a, &new_members, make_observable_backing(a, m, b, backing_name));
            bool certain;
            AstType *type = computed_type(ctx, self, b, &certain);
            if (!certain) {
                leave_to_compiler(ctx, b->pattern->loc, b->pattern->as.ident.name,
                                  "'@Observable' property needs a complete type annotation to be expanded");
            }
            /* `weak var x = f()` has the type of an optional */
            if (type && !b->type && (m->mods & MOD_WEAK) && type->kind != TYPE_OPTIONAL && type->kind != TYPE_IUO) {
                type = make_unary_type(a, TYPE_OPTIONAL, type, type->loc);
            }
            decl_vec_push(a, &new_members, make_observable_computed(a, m, b, type, backing_name));
            ctx->stats.observable_props_rewritten++;
        }
    }

    /* A super.init in one initializer tells that there is a superclass for all of them. */
    for (uint32_t i = 0; tracked > 0 && super_kind == SUPER_UNKNOWN && i < new_members.len; i++) {
        const AstDecl *m = new_members.data[i];
        if (m->kind != DECL_INIT || props.bits > INIT_MAX_TRACKED) continue;
        InitFlow f;
        memset(&f, 0, sizeof(f));
        f.ctx = ctx;
        f.props = props.data;
        f.prop_count = props.len;
        f.super_kind = super_kind;
        flow_init(&f, m);
        if (f.saw_super_init) super_kind = SUPER_CLASS;
    }
    /* A convenience init assigns only after self.init(...), so it always uses the setters. */
    for (uint32_t i = 0; tracked > 0 && i < new_members.len; i++) {
        AstDecl *m = new_members.data[i];
        if (m->kind != DECL_INIT || !m->as.func_decl.has_body || (m->mods & MOD_CONVENIENCE)) continue;
        SrcLoc where = m->loc;
        if (props.bits > INIT_MAX_TRACKED ||
            !rewrite_init(ctx, m, props.data, props.len, super_kind, &where)) {
            leave_to_compiler(ctx, where, sv_from_cstr("@Observable"),
                              "cannot tell whether this assignment initializes the property or changes it");
        }
    }

    /* After the properties of the class: Mirror lists them, and deinit destroys them, in this order. */
    if (!has_reg) {
        decl_vec_push(a, &new_members, make_observable_registrar_decl(a, cls->loc));
    }

    /* Synthesize Observation helper methods */
    if (add_helpers) {
        if (!class_has_helper(cls, "access", 1)) {
            decl_vec_push(a, &new_members, make_observable_access_helper(a, cls));
        }
        if (!class_has_helper(cls, "withMutation", 2)) {
            decl_vec_push(a, &new_members, make_observable_with_mutation_helper(a, cls));
        }
        add_observable_should_notify(a, &new_members, own_notify, cls->loc);
    }

    cls->as.type_decl.members = new_members.data;
    cls->as.type_decl.member_count = new_members.len;
    ctx->stats.observable_classes_expanded++;
}

bool macro_decl_is_observable(const AstDecl *d) {
    if (!d || d->kind != DECL_CLASS) return false;
    if (has_attr_qualified(d->attrs, "Observable", "Observation.Observable")) return true;
    if (has_attr_qualified(d->attrs, "Model", "SwiftData.Model")) return true;
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++) {
        if (type_is_observable(d->as.type_decl.inherits[i])) return true;
    }
    /* expanded, with the conformance inherited from the superclass */
    return type_has_instance_var(d, sv_from_cstr("_$observationRegistrar"));
}

/* ---- @Entry expansion ---- */

typedef struct EntryContainer {
    const char *type_name;
    const char *key_protocol;
    bool optional_value; /* the key has `typealias Value` and no default; the property is optional */
} EntryContainer;

static const EntryContainer *find_entry_container(const AstDecl *d) {
    static const EntryContainer k_containers[] = {
        { "EnvironmentValues", "EnvironmentKey", false },
        { "Transaction", "TransactionKey", false },
        { "ContainerValues", "ContainerValueKey", false },
        { "FocusedValues", "FocusedValueKey", true },
    };
    if (d->kind != DECL_EXTENSION) return NULL;
    const AstType *t = d->as.type_decl.ext_type;
    if (!t || t->kind != TYPE_NAMED || t->as.named.generic_arg_count > 0) return NULL;
    const AstType *mod = t->as.named.base;
    if (mod && (mod->kind != TYPE_NAMED || mod->as.named.base ||
                (!sv_eq_cstr(mod->as.named.name.name, "SwiftUI") &&
                 !sv_eq_cstr(mod->as.named.name.name, "SwiftUICore")))) {
        return NULL;
    }
    for (size_t i = 0; i < sizeof(k_containers) / sizeof(k_containers[0]); i++) {
        if (sv_eq_cstr(t->as.named.name.name, k_containers[i].type_name)) return &k_containers[i];
    }
    return NULL;
}

static bool attr_is_available(StrView name) {
    return sv_eq_attr(name, "available");
}

static bool attr_is_not_available(StrView name) {
    return !attr_is_available(name);
}

/* self[__Entry_x.self] */
static AstExpr *make_entry_subscript(Arena *a, StrView key_name, SrcLoc loc) {
    AstExpr *e = ARENA_ALLOC(a, AstExpr);
    e->kind = EXPR_SUBSCRIPT;
    e->loc = loc;
    e->as.call.callee = make_self_expr(a, loc);
    AstCallArg *arg = ARENA_ALLOC(a, AstCallArg);
    arg->label = sv_empty();
    arg->value = make_member_expr(a, make_ident_expr(a, key_name, loc), sv_from_cstr("self"), loc);
    arg->loc = loc;
    e->as.call.args = arg;
    e->as.call.arg_count = 1;
    return e;
}

/* Returns the reason an @Entry declaration is invalid, or NULL. */
static const char *entry_decl_error(const EntryContainer *container, const AstDecl *m) {
    if (m->kind != DECL_VAR) return "'@Entry' can only be applied to a 'var' declaration";
    if (m->mods & (MOD_STATIC | MOD_CLASS)) return "'@Entry' cannot be applied to a static member";
    if (m->mods & MOD_LAZY) return "'@Entry' cannot be applied to a lazy property";
    if (m->as.var_decl.binding_count != 1 || !m->as.var_decl.bindings[0].pattern ||
        m->as.var_decl.bindings[0].pattern->kind != PAT_IDENT) {
        return "'@Entry' can only be applied to a 'var' declaration with a simple name";
    }
    const AstPatternBinding *b = &m->as.var_decl.bindings[0];
    if (is_binding_computed(b)) return "'@Entry' can only be applied to a stored property";
    bool is_optional = b->type && (b->type->kind == TYPE_OPTIONAL || b->type->kind == TYPE_IUO);
    if (container->optional_value) {
        if (!is_optional) return "custom 'FocusedValues' entry must be Optional";
        if (b->init && b->init->kind != EXPR_NIL) {
            return "default value for custom 'FocusedValues' entry must be 'nil'";
        }
    } else if (!b->init && !is_optional) {
        return "'@Entry' property is missing a default value";
    }
    return NULL;
}

/* private struct __Entry_x: <KeyProtocol> { static var defaultValue: T { get { return init } } }
 * The default is computed, not stored: it is re-evaluated on each read and needs no Sendable. */
static AstDecl *make_entry_key(Arena *a, const EntryContainer *container, const AstDecl *m,
                               const AstPatternBinding *b, AstType *type, StrView key_name) {
    SrcLoc loc = b->pattern->loc;
    AstDecl *member;
    if (container->optional_value) {
        member = ARENA_ALLOC(a, AstDecl);
        member->kind = DECL_TYPEALIAS;
        member->loc = loc;
        member->as.alias_decl.name = make_ident(a, "Value", loc);
        member->as.alias_decl.aliased_type = type->as.unary.inner;
    } else {
        AstExpr *value = b->init;
        if (!value) {
            value = ARENA_ALLOC(a, AstExpr);
            value->kind = EXPR_NIL;
            value->loc = loc;
        }
        /* `T!` is only allowed on the property itself; the key uses `T?` */
        AstType *value_type = type && type->kind == TYPE_IUO
            ? make_unary_type(a, TYPE_OPTIONAL, type->as.unary.inner, type->loc) : type;
        member = make_binding_decl(a, DECL_VAR, make_ident(a, "defaultValue", loc), value_type, NULL,
                                   MOD_STATIC, loc);
        AstAccessor get = make_accessor(a, "get", make_return_stmt(a, value, loc), NULL);
        set_accessors(a, &member->as.var_decl.bindings[0], &get, 1);
    }

    AstDecl *key = ARENA_ALLOC(a, AstDecl);
    key->kind = DECL_STRUCT;
    key->loc = loc;
    key->attrs = strip_attr_if(a, m->attrs, attr_is_not_available);
    key->mods = MOD_PRIVATE;
    key->as.type_decl.name = make_ident_sv(a, key_name, loc);
    key->as.type_decl.inherits = ARENA_ALLOC_N(a, AstType *, 1);
    key->as.type_decl.inherits[0] =
        make_named_type(a, NULL, sv_from_cstr(container->key_protocol), NULL, 0, loc);
    key->as.type_decl.inherit_count = 1;
    key->as.type_decl.members = ARENA_ALLOC_N(a, AstDecl *, 1);
    key->as.type_decl.members[0] = member;
    key->as.type_decl.member_count = 1;
    return key;
}

typedef struct KeyScan {
    AstWalk walk; /* first, so that the callback can get back to this struct */
    bool found;
} KeyScan;

/* Names that mean something else inside the key: `Self` is the key, the others are its own members. */
static void scan_key_name(AstWalk *w, StrView name) {
    if (sv_eq_cstr(name, "Self") || sv_eq_cstr(name, "Value") || sv_eq_cstr(name, "defaultValue")) {
        ((KeyScan *)w)->found = true;
    }
}

/* True if the type or the default of an entry may change meaning when moved into the key. */
static bool entry_names_key_scope(const MacroCtx *ctx, const AstType *type, const AstExpr *init) {
    KeyScan scan;
    memset(&scan, 0, sizeof(scan));
    scan.walk.cfg = ctx->cfg;
    scan.walk.on_name = scan_key_name;
    walk_type(&scan.walk, type);
    walk_expr(&scan.walk, init);
    return scan.found || scan.walk.too_deep || scan.walk.has_gap;
}

/* Expands every @Entry member of d. */
static void expand_entry_members(MacroCtx *ctx, AstDecl *d) {
    Arena *a = ctx->arena;
    bool any = false;
    for (uint32_t i = 0; i < d->as.type_decl.member_count && !any; i++) {
        any = d->as.type_decl.members[i] && find_attr(d->as.type_decl.members[i]->attrs, attr_is_entry);
    }
    if (!any) return;

    /* A project may have its own attribute or container of these names. */
    const EntryContainer *container = find_entry_container(d);
    const NameEntry *self = entry_of(ctx, d);
    if (container && (is_declared_here(ctx, self, "Entry") || file_declares_macro(ctx, sv_from_cstr("Entry")))) {
        container = NULL;
    } else if (container && !d->as.type_decl.ext_type->as.named.base &&
               is_declared_here(ctx, NULL, container->type_name)) {
        container = NULL;
    }
    const bool own_protocol = container && is_declared_here(ctx, self, container->key_protocol);
    const bool is_swiftui = file_imports_swiftui(ctx);
    DeclVec out = {0};
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        AstDecl *m = d->as.type_decl.members[i];
        const AstAttr *attr = m ? find_attr(m->attrs, attr_is_entry) : NULL;
        if (!attr) {
            decl_vec_push(a, &out, m);
            continue;
        }
        if (!container) {
            leave_to_compiler(ctx, attr->loc, attr->name,
                              "'@Entry' is only expanded inside extensions of SwiftUI's EnvironmentValues, "
                              "Transaction, ContainerValues, or FocusedValues");
            decl_vec_push(a, &out, m);
            continue;
        }
        const char *err = entry_decl_error(container, m);
        if (err) {
            if (is_swiftui) emit_diag(ctx, MACRO_DIAG_ERROR, attr->loc, attr->name, err);
            else leave_to_compiler(ctx, attr->loc, attr->name, err);
            decl_vec_push(a, &out, m);
            continue;
        }

        AstPatternBinding *b = &m->as.var_decl.bindings[0];
        type_into_value(ctx, d, b);
        bool certain;
        AstType *type = computed_type(ctx, self, b, &certain);
        if (!type && b->type) certain = false;         /* the key would not have the type that is written */
        const char *skip = NULL;
        if (!certain || (b->type && !type)) {       /* the value alone says something else than the annotation */
            skip = "'@Entry' property needs a complete type annotation to be expanded";
        } else if (m->mods & MOD_STORAGE_MASK & ~(uint64_t)MOD_UNSAFE) {
            skip = "'@Entry' on a weak or unowned property is not expanded";
        } else if (own_protocol) {
            skip = "'@Entry' is not expanded in a file that declares a type named like the key's protocol";
        } else if (entry_names_key_scope(ctx, type, b->init)) {
            skip = "'@Entry' whose type or default uses 'Self', 'Value' or 'defaultValue' is not expanded";
        }
        if (skip) {
            leave_to_compiler(ctx, attr->loc, attr->name, skip);
            decl_vec_push(a, &out, m);
            continue;
        }
        if (b->accessor_count > 0) {
            emit_diag(ctx, MACRO_DIAG_WARNING, attr->loc, attr->name,
                      "property observers have no effect on '@Entry'");
        }

        SrcLoc loc = b->pattern->loc;
        StrView key_name = sv_concat_cstr(a, "__Entry_", b->pattern->as.ident.name);
        decl_vec_push(a, &out, make_entry_key(a, container, m, b, type, key_name));

        AstDecl *prop = make_binding_decl(a, DECL_VAR, b->pattern->as.ident, type, NULL, m->mods, m->loc);
        prop->attrs = strip_attr_if(a, m->attrs, attr_is_entry);
        AstAccessor accs[3];
        accs[0] = make_accessor(a, "get", make_return_stmt(a, make_entry_subscript(a, key_name, loc), loc), NULL);
        accs[1] = make_accessor(a, "set", make_expr_stmt(a, make_assign_expr(a,
                                    make_entry_subscript(a, key_name, loc),
                                    make_ident_expr(a, sv_from_cstr("newValue"), loc), loc), loc), NULL);
        /* Only this expansion can promise that changing the subscript in place preserves the setter's effects. */
        if (ctx->cfg->emit_entry_modify) {
            AstExpr *value = make_entry_subscript(a, key_name, loc);
            accs[2] = make_accessor(a, "_modify", make_yield_inout(a, value, loc), NULL);
        }
        set_accessors(a, &prop->as.var_decl.bindings[0], accs, ctx->cfg->emit_entry_modify ? 3 : 2);
        decl_vec_push(a, &out, prop);
        ctx->stats.entry_props_expanded++;
    }
    d->as.type_decl.members = out.data;
    d->as.type_decl.member_count = out.len;
}

/* ---- @OptionSet<RawType> expansion ---- */

static bool is_non_integer_raw_type(const MacroCtx *ctx, const NameEntry *scope, const AstType *t) {
    if (!t || t->kind != TYPE_NAMED) return false;
    const AstType *mod = t->as.named.base;
    if (mod && (mod->kind != TYPE_NAMED || mod->as.named.base || !sv_eq_cstr(mod->as.named.name.name, "Swift"))) {
        return false;
    }
    StrView name = t->as.named.name.name;
    const NameEntry *own;
    if (!mod && lookup_name(ctx, scope, name, &own) != NAME_NONE) return false; /* the project's own */
    return sv_eq_cstr(name, "String") || sv_eq_cstr(name, "Character") || sv_eq_cstr(name, "Bool") ||
           sv_eq_cstr(name, "Double") || sv_eq_cstr(name, "Float") || sv_eq_cstr(name, "CGFloat");
}

/* True if t certainly is an integer type of the library. */
static bool is_integer_raw_type(const MacroCtx *ctx, const NameEntry *scope, const AstType *t) {
    static const char *const k_integers[] = {
        "Int", "Int8", "Int16", "Int32", "Int64", "UInt", "UInt8", "UInt16", "UInt32", "UInt64",
    };
    for (uint32_t depth = 0; depth < 16; depth++) {
        if (!t || t->kind != TYPE_NAMED || t->as.named.generic_arg_count > 0) return false;
        const NameEntry *e;
        const NameResult r = resolve_type(ctx, scope, t, &e);
        if (r == NAME_TYPE && e->decl->kind == DECL_TYPEALIAS) {
            t = e->decl->as.alias_decl.aliased_type;
            scope = e->parent;
            continue;
        }
        const AstType *mod = t->as.named.base;
        if (r != NAME_NONE || (mod && !(is_module_name(ctx, mod) && sv_eq_cstr(type_last_name(mod), "Swift")))) return false;
        for (size_t i = 0; i < sizeof(k_integers) / sizeof(k_integers[0]); i++) {
            if (sv_eq_cstr(t->as.named.name.name, k_integers[i])) return true;
        }
        return false;
    }
    return false;
}

/* The parser keeps an attribute's generic arguments only as text. Parses the `Name` or
 * `A.B.Name` between '<' and '>'; returns NULL for anything else. */
static AstType *parse_attr_raw_type(Arena *a, const AstAttr *attr) {
    StrView n = attr->name;
    uint32_t i = 0;
    while (i < n.len && n.ptr[i] != '<') i++;
    if (i == n.len) return NULL;
    i++;
    AstType *type = NULL;
    for (;;) {
        while (i < n.len && isspace((unsigned char)n.ptr[i])) i++;
        uint32_t start = i;
        while (i < n.len && (isalnum((unsigned char)n.ptr[i]) || n.ptr[i] == '_')) i++;
        if (i == start || isdigit((unsigned char)n.ptr[start])) return NULL;
        type = make_named_type(a, type, sv_make(n.ptr + start, i - start), NULL, 0, attr->loc);
        while (i < n.len && isspace((unsigned char)n.ptr[i])) i++;
        if (i == n.len) return NULL;
        if (n.ptr[i] == '>') return type;
        if (n.ptr[i] != '.') return NULL;
        i++;
    }
}

/* Parses a decimal, 0x, 0o or 0b literal with '_' separators; false if malformed or > UINT32_MAX. */
static bool parse_int_literal(StrView s, uint32_t *out) {
    uint32_t base = 10, i = 0;
    if (s.len > 2 && s.ptr[0] == '0') {
        char c = s.ptr[1];
        if (c == 'x') base = 16;
        else if (c == 'o') base = 8;
        else if (c == 'b') base = 2;
        if (base != 10) i = 2;
    }
    uint64_t v = 0;
    bool any = false;
    for (; i < s.len; i++) {
        char c = s.ptr[i];
        if (c == '_') continue;
        uint32_t digit;
        if (c >= '0' && c <= '9') digit = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') digit = (uint32_t)(c - 'a') + 10u;
        else if (c >= 'A' && c <= 'F') digit = (uint32_t)(c - 'A') + 10u;
        else return false;
        if (digit >= base) return false;
        v = v * base + digit;
        if (v > UINT32_MAX) return false;
        any = true;
    }
    *out = (uint32_t)v;
    return any;
}

static const AstDecl *find_nested_enum(const AstDecl *d, const char *name) {
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (m && m->kind == DECL_ENUM && sv_eq_cstr(m->as.type_decl.name.name, name)) return m;
    }
    return NULL;
}

static bool struct_has_static(const AstDecl *d, StrView name) {
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (!m || (m->kind != DECL_VAR && m->kind != DECL_LET) || !(m->mods & MOD_STATIC)) continue;
        for (uint32_t j = 0; j < m->as.var_decl.binding_count; j++) {
            const AstPattern *p = m->as.var_decl.bindings[j].pattern;
            if (p && p->kind == PAT_IDENT && sv_eq(p->as.ident.name, name)) return true;
        }
    }
    return false;
}

static bool struct_has_raw_value_init(const AstDecl *d) {
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (m && m->kind == DECL_INIT && init_is_raw_value(m)) return true;
    }
    return false;
}

/* May the enum `options` conform to the protocol called `name`, which this file does not declare? */
static bool options_may_conform(const MacroCtx *ctx, const NameEntry *options, StrView name) {
    static const char *const k_implied[] = { /* by every such enum, or through a protocol of the library */
        "RawRepresentable", "Equatable", "Hashable", "Sendable", "Copyable", "BitwiseCopyable", "Escapable",
        "Encodable", "Decodable", "Error",
    };
    for (size_t i = 0; i < sizeof(k_implied) / sizeof(k_implied[0]); i++) {
        if (sv_eq_cstr(name, k_implied[i])) return true;
    }
    const NameIndex *ix = name_index(ctx);
    for (const NameEntry *e = options; e; e = e == options ? ix->extensions : e->next_extension) {
        if (e != options && !sv_eq(e->name, options->name) && !is_typealias_name(ix, e->name)) continue;
        const AstDecl *d = e->decl;
        for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++) {
            const AstType *t = strip_type_attrs(d->as.type_decl.inherits[i]);
            if (!t || t->kind != TYPE_NAMED || sv_eq(t->as.named.name.name, name) ||
                !inherits_only_library(ctx, &d->as.type_decl.inherits[i], 1)) {
                return true;
            }
        }
    }
    return false;
}

/* True if `Options` may have a hand-written rawValue or init(rawValue:), in its body, in an extension
 * or from a protocol. The bits then follow from code, not from the cases. */
static bool options_declare_raw_value(const MacroCtx *ctx, const NameEntry *options) {
    static const char *const k_names[] = { "rawValue", INIT_RAW_VALUE };
    const NameIndex *ix = name_index(ctx);
    const AstDecl *d = options->decl;
    if (!d || ix->incomplete) return true;
    for (size_t i = 0; i < sizeof(k_names) / sizeof(k_names[0]); i++) {
        StrView name = sv_from_cstr(k_names[i]);
        for (const NameEntry *e = next_named(ix, name, NULL); e; e = next_named(ix, name, e)) {
            if (e->kind == KIND_VALUE) continue; /* a static variable */
            if (e->parent == options) return true;
            if (!e->parent || e->parent->kind != KIND_EXTENSION) continue;
            const AstType *extends = strip_type_attrs(e->parent->decl->as.type_decl.ext_type);
            if (extends && extends->kind != TYPE_NAMED) continue; /* [T], [K: V] or T? */
            const NameEntry *target;
            const NameResult r = resolve_nominal(ctx, NULL, extends, &target);
            if (r == NAME_NONE) { /* a type or protocol from elsewhere; a qualified name may mean this enum */
                const AstType *base = extends->as.named.base;
                if ((base && !is_module_name(ctx, base)) || options_may_conform(ctx, options, e->parent->name)) return true;
                continue;
            }
            if (r == NAME_TYPE && target == options) return true;
            if (r == NAME_TYPE && target->decl->kind == DECL_PROTOCOL &&
                !inherits_only_library(ctx, d->as.type_decl.inherits, d->as.type_decl.inherit_count)) {
                return true;
            }
            StrView extended = e->parent->name;
            if (r == NAME_UNSURE && (sv_eq(extended, options->name) || is_typealias_name(ix, extended))) return true;
        }
    }
    return false;
}

/* public init(rawValue: Raw) { self.rawValue = rawValue } */
static AstDecl *make_raw_value_init(Arena *a, AstType *raw_type, SrcLoc loc) {
    AstDecl *d = ARENA_ALLOC(a, AstDecl);
    d->kind = DECL_INIT;
    d->loc = loc;
    d->mods = MOD_PUBLIC;
    d->as.func_decl.name = make_ident(a, "init", loc);
    AstParam *p = ARENA_ALLOC(a, AstParam);
    p->label = sv_from_cstr("rawValue");
    p->name = make_ident(a, "rawValue", loc);
    p->type = raw_type;
    d->as.func_decl.params = p;
    d->as.func_decl.param_count = 1;
    AstExpr *assign = make_assign_expr(a, make_member_expr(a, make_self_expr(a, loc), sv_from_cstr("rawValue"), loc),
                                       make_ident_expr(a, sv_from_cstr("rawValue"), loc), loc);
    d->as.func_decl.body = ARENA_ALLOC_N(a, AstStmt *, 1);
    d->as.func_decl.body[0] = make_expr_stmt(a, assign, loc);
    d->as.func_decl.body_count = 1;
    d->as.func_decl.has_body = true;
    return d;
}

/* public static let name: S = S(rawValue: 1 << bit) */
static AstDecl *make_option_constant(Arena *a, const AstDecl *st, AstIdent name, uint32_t bit) {
    SrcLoc loc = name.loc;
    AstExpr *shift = ARENA_ALLOC(a, AstExpr);
    shift->kind = EXPR_BINARY;
    shift->loc = loc;
    shift->as.op_expr.op = sv_from_cstr("<<");
    shift->as.op_expr.lhs = make_int_expr(a, 1, loc);
    shift->as.op_expr.rhs = make_int_expr(a, bit, loc);
    AstCallArg *arg = ARENA_ALLOC(a, AstCallArg);
    arg->label = sv_from_cstr("rawValue");
    arg->value = shift;
    arg->loc = loc;
    StrView st_name = st->as.type_decl.name.name;
    return make_binding_decl(a, DECL_LET, name, make_named_type(a, NULL, st_name, NULL, 0, loc),
                             make_call_expr(a, make_ident_expr(a, st_name, loc), arg, 1, NULL, 0, loc),
                             MOD_PUBLIC | MOD_STATIC, loc);
}

/* The nested `Options` of an option set, before #if is resolved in it. */
typedef struct OptionCases {
    const AstDecl *options; /* NULL if there is none, or only under #if */
    DeclVec direct;         /* its case declarations that are not under #if */
} OptionCases;

static OptionCases find_option_cases(MacroCtx *ctx, const AstDecl *st) {
    OptionCases cases;
    memset(&cases, 0, sizeof(cases));
    cases.options = find_nested_enum(st, "Options");
    for (uint32_t i = 0; cases.options && i < cases.options->as.type_decl.member_count; i++) {
        AstDecl *m = cases.options->as.type_decl.members[i];
        if (m && m->kind == DECL_ENUM_CASE) decl_vec_push(ctx->arena, &cases.direct, m);
    }
    return cases;
}

/* Builds one constant per case of the options, except for cases under #if, which the macro does not
 * see. A case's bit is its raw value: the explicit one, else one more than the previous case, starting
 * at 0. A bit beyond the raw type is legal and yields 0, because `<<` is a smart shift. Returns false
 * after a diagnostic. */
static bool make_option_constants(MacroCtx *ctx, const AstDecl *st, const OptionCases *cases, DeclVec *out) {
    const AstDecl *options = cases->options;
    uint32_t next_bit = 0, next_direct = 0;
    for (uint32_t i = 0; i < options->as.type_decl.member_count; i++) {
        const AstDecl *m = options->as.type_decl.members[i];
        if (!m || m->kind != DECL_ENUM_CASE) continue;
        const bool is_direct = next_direct < cases->direct.len && cases->direct.data[next_direct] == m;
        if (is_direct) next_direct++;
        for (uint32_t j = 0; j < m->as.enum_case.elem_count; j++) {
            const AstEnumCaseElem *el = &m->as.enum_case.elems[j];
            const char *err = NULL;
            uint32_t bit = next_bit;
            const bool readable = !el->raw_value || (el->raw_value->kind == EXPR_INT &&
                                                     parse_int_literal(el->raw_value->as.lit, &bit));
            if (!readable || bit == UINT32_MAX) {
                leave_to_compiler(ctx, el->name.loc, el->name.name,
                                  "'@OptionSet' is only expanded for small non-negative raw values");
                return false;
            }
            next_bit = bit + 1;
            if (!is_direct) continue;
            if (sv_eq(el->name.name, st->as.type_decl.name.name)) {
                leave_to_compiler(ctx, el->name.loc, el->name.name,
                                  "'@OptionSet' option named like its struct is not expanded");
                return false;
            }
            if (el->has_assoc_params) {
                err = "'@OptionSet' options cannot have associated values";
            } else if (struct_has_static(st, el->name.name)) {
                err = "invalid redeclaration of option synthesized by '@OptionSet'";
            }
            if (err) {
                emit_diag(ctx, MACRO_DIAG_ERROR, el->name.loc, el->name.name, err);
                return false;
            }
            decl_vec_push(ctx->arena, out, make_option_constant(ctx->arena, st, el->name, bit));
        }
    }
    return true;
}

static void expand_option_set(MacroCtx *ctx, AstDecl *st, const AstAttr *attr, const OptionCases *cases) {
    Arena *a = ctx->arena;
    SrcLoc loc = attr->loc;
    AstType *raw_type = parse_attr_raw_type(a, attr);
    const AstDecl *options = st->kind == DECL_STRUCT ? find_nested_enum(st, "Options") : NULL;
    const bool has_generic_arg = attr_base_name(attr->name).len < attr_bare_name(attr->name).len;
    const NameEntry *self = entry_of(ctx, st);
    const char *err = NULL, *skip = NULL;
    if (!has_generic_arg) { /* may be the project's own attribute */
        skip = "'@OptionSet' is only expanded with a raw type, as in '@OptionSet<Int>'";
    } else if (is_declared_here(ctx, self, "OptionSet")) {
        skip = "'@OptionSet' is not expanded in a file that declares its own 'OptionSet'";
    } else if (st->kind != DECL_STRUCT) {
        err = "'@OptionSet' can only be applied to a struct";
    } else if (!raw_type) {
        skip = "this '@OptionSet' raw type is not expanded; use a plain type name";
    } else if (is_non_integer_raw_type(ctx, self, raw_type)) {
        err = "'@OptionSet' raw type must be an integer type";
    } else if (attr->has_args && !raw_args_are_empty(attr->raw_args)) {
        skip = "'@OptionSet' with arguments is not expanded";
    } else if (!options) {
        err = "'@OptionSet' requires a nested enum named 'Options'";
    } else if (options != cases->options) {
        skip = "'@OptionSet' with its options under #if is not expanded";
    } else if (options->as.type_decl.inherit_count > 0 &&
               is_non_integer_raw_type(ctx, self, options->as.type_decl.inherits[0])) {
        err = "'@OptionSet' options must have an integer raw type";
    } else if (nests_own_name(ctx, self)) {
        skip = "'@OptionSet' struct with a nested type of the same name is not expanded";
    } else if (options_declare_raw_value(ctx, entry_of(ctx, options))) {
        skip = "'@OptionSet' options with a hand-written 'rawValue' are not expanded";
    }
    if (skip) {
        leave_to_compiler(ctx, loc, attr->name, skip);
        return;
    }
    if (err) {
        emit_diag(ctx, MACRO_DIAG_ERROR, loc, attr->name, err);
        return;
    }

    DeclVec constants = {0};
    if (!make_option_constants(ctx, st, cases, &constants)) return;
    /* Options without a raw type count from 0. With an inherited type that is not a known integer type,
     * the bits may come from a rawValue that is declared elsewhere. */
    if (options->as.type_decl.inherit_count > 0 &&
        !is_integer_raw_type(ctx, self, options->as.type_decl.inherits[0])) {
        leave_to_compiler(ctx, loc, attr->name, "'@OptionSet' is only expanded if its options have an integer raw type or none");
        return;
    }

    DeclVec members = {0};
    if (!type_has_instance_var(st, sv_from_cstr("rawValue"))) {
        decl_vec_push(a, &members, make_binding_decl(a, DECL_LET, make_ident(a, "rawValue", loc), raw_type,
                                                     NULL, MOD_PUBLIC, loc));
    }
    if (!struct_has_raw_value_init(st)) {
        decl_vec_push(a, &members, make_raw_value_init(a, raw_type, loc));
    }
    for (uint32_t i = 0; i < st->as.type_decl.member_count; i++) {
        decl_vec_push(a, &members, st->as.type_decl.members[i]);
    }
    for (uint32_t i = 0; i < constants.len; i++) decl_vec_push(a, &members, constants.data[i]);
    st->as.type_decl.members = members.data;
    st->as.type_decl.member_count = members.len;

    const Tri conforms = conforms_to(ctx, self, "Swift", "OptionSet");
    if (conforms == TRI_UNSURE) {
        leave_to_compiler(ctx, loc, attr->name, "cannot tell whether the struct already conforms to 'OptionSet'");
    }
    if (conforms != TRI_YES) {
        append_inherit(a, st, make_named_type(a, NULL, sv_from_cstr("OptionSet"), NULL, 0, loc));
    }
    st->attrs = strip_attr_if(a, st->attrs, attr_is_option_set);
    ctx->stats.option_sets_expanded++;
    ctx->stats.option_set_cases_synthesized += constants.len;
}

/* ---- Pound expression expansion ---- */

static void expand_pound_args(MacroCtx *ctx, AstExpr *e) {
    for (uint32_t i = 0; i < e->as.pound.arg_count; i++) {
        e->as.pound.args[i].value = expand_expr(ctx, e->as.pound.args[i].value);
    }
    for (uint32_t i = 0; i < e->as.pound.trailer_count; i++) {
        e->as.pound.trailers[i].closure = expand_expr(ctx, e->as.pound.trailers[i].closure);
    }
}

/* The older path takes previews out. A macro of the project with that name is none. */
static bool is_library_preview(const MacroCtx *ctx, const AstExpr *use) {
    if (ctx->cfg && ctx->cfg->previews_belong) return false;
    return sv_eq_cstr(use->as.pound.name, "#Preview") && !file_declares_macro(ctx, sv_from_cstr("Preview"));
}

static AstExpr *expand_pound_expr(MacroCtx *ctx, AstExpr *e) {
    Arena *a = ctx->arena;
    StrView name = e->as.pound.name;
    SrcLoc loc = e->loc;

    if (sv_eq_cstr(name, "#file")) {
        ctx->stats.pound_exprs_expanded++;
        AstExpr *r = ARENA_ALLOC(a, AstExpr);
        r->kind = EXPR_STRING;
        r->loc = loc;
        r->as.lit = sv_quote_swift_string(a, ctx->file_name);
        return r;
    }
    if (sv_eq_cstr(name, "#fileID")) {
        ctx->stats.pound_exprs_expanded++;
        AstExpr *r = ARENA_ALLOC(a, AstExpr);
        r->kind = EXPR_STRING;
        r->loc = loc;
        r->as.lit = sv_quote_swift_string(a, ctx->file_id);
        return r;
    }
    if (sv_eq_cstr(name, "#filePath")) {
        ctx->stats.pound_exprs_expanded++;
        AstExpr *r = ARENA_ALLOC(a, AstExpr);
        r->kind = EXPR_STRING;
        r->loc = loc;
        r->as.lit = sv_quote_swift_string(a, ctx->file_path);
        return r;
    }
    if (sv_eq_cstr(name, "#line")) {
        ctx->stats.pound_exprs_expanded++;
        AstExpr *r = ARENA_ALLOC(a, AstExpr);
        r->kind = EXPR_INT;
        r->loc = loc;
        r->as.lit = sv_from_fmt_u32(a, loc.line ? loc.line : 1u);
        return r;
    }
    if (sv_eq_cstr(name, "#column")) {
        ctx->stats.pound_exprs_expanded++;
        AstExpr *r = ARENA_ALLOC(a, AstExpr);
        r->kind = EXPR_INT;
        r->loc = loc;
        r->as.lit = sv_from_fmt_u32(a, loc.col ? loc.col : 1u);
        return r;
    }
    if (sv_eq_cstr(name, "#function")) {
        ctx->stats.pound_exprs_expanded++;
        AstExpr *r = ARENA_ALLOC(a, AstExpr);
        r->kind = EXPR_STRING;
        r->loc = loc;
        r->as.lit = sv_quote_swift_string(a, current_fn_name(ctx));
        return r;
    }
    if (sv_eq_cstr(name, "#dsohandle")) {
        ctx->stats.pound_exprs_expanded++;
        return make_ident_expr(a, sv_from_cstr("__dso_handle"), loc);
    }

    /* Compiler diagnostic directives */
    if (sv_eq_cstr(name, "#warning") || sv_eq_cstr(name, "#error")) {
        StrView msg = sv_empty();
        if (e->as.pound.arg_count >= 1 && e->as.pound.args[0].value &&
            e->as.pound.args[0].value->kind == EXPR_STRING) {
            msg = sv_unquote_swift_string(a, e->as.pound.args[0].value->as.lit);
        }
        MacroDiagKind dk = sv_eq_cstr(name, "#error") ? MACRO_DIAG_ERROR : MACRO_DIAG_WARNING;
        emit_diag(ctx, dk, loc, name, msg.ptr ? msg.ptr : "");
        return e;
    }

    if (sv_eq_cstr(name, "#sourceLocation") && e->as.pound.arg_count > 0) {
        leave_to_compiler(ctx, loc, name, "'#sourceLocation' is not applied to '#line' and '#file'");
        return e;
    }

    /* Recognized built-in pound expressions (no expansion needed here) */
    if (sv_eq_cstr(name, "#selector") || sv_eq_cstr(name, "#keyPath") ||
        sv_eq_cstr(name, "#available") || sv_eq_cstr(name, "#unavailable") ||
        sv_eq_cstr(name, "#sourceLocation") || is_library_preview(ctx, e) ||
        sv_eq_cstr(name, "#colorLiteral") || sv_eq_cstr(name, "#imageLiteral") ||
        sv_eq_cstr(name, "#fileLiteral")) {
        expand_pound_args(ctx, e);
        return e;
    }

    /* Unsupported freestanding macro: diagnose cleanly (never silently miscompile) */
    ctx->stats.unsupported_macros++;
    leave_to_compiler(ctx, loc, name, "freestanding macros are not expanded");
    return e;
}

/* A literal such as `#line` that is all of a default argument stands for the place of the call, which
 * may be in another file. As a part of the default, `(#line)`, it stands for its own place. */
static AstExpr *expand_default(MacroCtx *ctx, AstExpr *e) {
    static const char *const k_literals[] = {
        "#line", "#column", "#file", "#fileID", "#filePath", "#function", "#dsohandle",
    };
    while (e && e->kind == EXPR_IF_CONFIG) { /* it may leave only the literal */
        if (!resolve_member_branch(ctx, e)) return e;
    }
    for (size_t i = 0; e && e->kind == EXPR_POUND_EXPR && i < sizeof(k_literals) / sizeof(k_literals[0]); i++) {
        if (!sv_eq_cstr(e->as.pound.name, k_literals[i])) continue;
        leave_to_compiler(ctx, e->loc, e->as.pound.name, "a default argument that depends on the call is not expanded");
        return e;
    }
    return expand_expr(ctx, e);
}

/* ---- Expression walker ---- */

static AstExpr *expand_expr(MacroCtx *ctx, AstExpr *e) {
    if (!e || is_too_deep(ctx, e->loc)) return e;
    if (e->fold_error) leave_to_compiler(ctx, e->loc, sv_empty(), e->fold_error);
    ctx->depth++;
    switch (e->kind) {
        case EXPR_POUND_EXPR:
            e = expand_pound_expr(ctx, e);
            break;
        case EXPR_STRING_INTERP:
            for (uint32_t i = 0; i < e->as.interp.part_count; i++) {
                e->as.interp.parts[i] = expand_expr(ctx, e->as.interp.parts[i]);
            }
            break;
        case EXPR_MEMBER:
        case EXPR_OPTIONAL_CHAIN:
            e->as.member.base = expand_expr(ctx, e->as.member.base);
            break;
        case EXPR_FORCE_UNWRAP:
        case EXPR_AWAIT:
        case EXPR_UNSAFE:
        case EXPR_CONSUME:
        case EXPR_COPY:
        case EXPR_EACH:
        case EXPR_REPEAT:
        case EXPR_INOUT:
            e->as.unary.inner = expand_expr(ctx, e->as.unary.inner);
            break;
        case EXPR_TRY:
            e->as.try_expr.expr = expand_expr(ctx, e->as.try_expr.expr);
            break;
        case EXPR_CALL:
        case EXPR_SUBSCRIPT:
            e->as.call.callee = expand_expr(ctx, e->as.call.callee);
            for (uint32_t i = 0; i < e->as.call.arg_count; i++) {
                e->as.call.args[i].value = expand_expr(ctx, e->as.call.args[i].value);
            }
            for (uint32_t i = 0; i < e->as.call.trailer_count; i++) {
                e->as.call.trailers[i].closure = expand_expr(ctx, e->as.call.trailers[i].closure);
            }
            break;
        case EXPR_SPECIALIZE:
            e->as.specialize.base = expand_expr(ctx, e->as.specialize.base);
            for (uint32_t i = 0; i < e->as.specialize.type_arg_count; i++) {
                check_type(ctx, e->as.specialize.type_args[i]);
            }
            break;
        case EXPR_PREFIX:
        case EXPR_POSTFIX:
        case EXPR_BINARY:
        case EXPR_ASSIGN:
            e->as.op_expr.lhs = expand_expr(ctx, e->as.op_expr.lhs);
            e->as.op_expr.rhs = expand_expr(ctx, e->as.op_expr.rhs);
            break;
        case EXPR_TERNARY:
            e->as.ternary.cond = expand_expr(ctx, e->as.ternary.cond);
            e->as.ternary.then_expr = expand_expr(ctx, e->as.ternary.then_expr);
            e->as.ternary.else_expr = expand_expr(ctx, e->as.ternary.else_expr);
            break;
        case EXPR_CAST:
            e->as.cast.expr = expand_expr(ctx, e->as.cast.expr);
            check_type(ctx, e->as.cast.type);
            break;
        case EXPR_CLOSURE:
            for (uint32_t i = 0; i < e->as.closure.capture_count; i++) {
                e->as.closure.captures[i].init = expand_expr(ctx, e->as.closure.captures[i].init);
            }
            for (uint32_t i = 0; i < e->as.closure.param_count; i++) {
                check_attrs(ctx, e->as.closure.params[i].attrs);
                check_type(ctx, e->as.closure.params[i].type);
            }
            check_attrs(ctx, e->as.closure.attrs);
            check_type(ctx, e->as.closure.throws_type);
            check_type(ctx, e->as.closure.ret_type);
            expand_stmt_list(ctx, &e->as.closure.body, &e->as.closure.body_count);
            break;
        case EXPR_TYPE:
            check_type(ctx, e->as.type_expr.type);
            break;
        case EXPR_KEYPATH:
            check_type(ctx, e->as.keypath.root_type);
            for (uint32_t i = 0; i < e->as.keypath.comp_count; i++) {
                const AstKeyPathComp *comp = &e->as.keypath.comps[i];
                for (uint32_t j = 0; j < comp->type_arg_count; j++) check_type(ctx, comp->type_args[j]);
            }
            if (text_has_pound_name(e->as.keypath.path_raw)) {
                leave_to_compiler(ctx, e->loc, sv_from_cstr("\\"), "a '#' expression in a key path is not expanded");
                break;
            }
            for (uint32_t i = 0; i < e->as.keypath.comp_count; i++) {
                const AstKeyPathComp *comp = &e->as.keypath.comps[i];
                for (uint32_t j = 0; j < comp->arg_count; j++) {
                    comp->args[j].value = expand_expr(ctx, comp->args[j].value);
                }
            }
            break;
        case EXPR_TUPLE:
            for (uint32_t i = 0; i < e->as.tuple.elem_count; i++) {
                e->as.tuple.elems[i].value = expand_expr(ctx, e->as.tuple.elems[i].value);
            }
            break;
        case EXPR_ARRAY:
            for (uint32_t i = 0; i < e->as.array.elem_count; i++) {
                e->as.array.elems[i] = expand_expr(ctx, e->as.array.elems[i]);
            }
            break;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
                e->as.dict.elems[i].key = expand_expr(ctx, e->as.dict.elems[i].key);
                e->as.dict.elems[i].value = expand_expr(ctx, e->as.dict.elems[i].value);
            }
            break;
        case EXPR_IF:
        case EXPR_SWITCH:
        case EXPR_DO:
            expand_stmt(ctx, e->as.stmt_expr.stmt);
            break;
        case EXPR_IF_CONFIG:
            if (resolve_member_branch(ctx, e)) e = expand_expr(ctx, e);
            break;
        default:
            break;
    }
    ctx->depth--;
    return e;
}

/* ---- Statement walker ---- */

/* The expressions a pattern compares against. */
static void expand_pattern(MacroCtx *ctx, AstPattern *p) {
    if (!p || is_too_deep(ctx, p->loc)) return;
    ctx->depth++;
    switch (p->kind) {
        case PAT_VALUE_BINDING: expand_pattern(ctx, p->as.binding.inner); break;
        case PAT_OPTIONAL: expand_pattern(ctx, p->as.optional.inner); break;
        case PAT_ENUM_CASE: expand_pattern(ctx, p->as.enum_case.sub_pat); break;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) expand_pattern(ctx, p->as.tuple.elems[i].pat);
            break;
        case PAT_IS:
            expand_pattern(ctx, p->as.is_pat.sub);
            check_type(ctx, p->as.is_pat.type);
            break;
        case PAT_EXPR: {
            const bool had_branches = p->as.expr_pat.expr && p->as.expr_pat.expr->kind == EXPR_IF_CONFIG;
            AstExpr *e = expand_expr(ctx, p->as.expr_pat.expr);
            p->as.expr_pat.expr = e;
            if (had_branches && e && e->kind == EXPR_IMPLICIT_MEMBER) { /* `.a` alone is what the parser calls a case */
                const AstIdent name = e->as.ident;
                memset(&p->as, 0, sizeof(p->as));
                p->kind = PAT_ENUM_CASE;
                p->as.enum_case.case_name = name;
            }
            break;
        }
        default: break;
    }
    ctx->depth--;
}

static void expand_conditions(MacroCtx *ctx, AstCondition *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        expand_pattern(ctx, conds[i].pattern);
        check_type(ctx, conds[i].type);
        conds[i].expr = expand_expr(ctx, conds[i].expr);
    }
}

static void expand_stmt(MacroCtx *ctx, AstStmt *s) {
    if (!s || is_too_deep(ctx, s->loc)) return;
    ctx->depth++;
    switch (s->kind) {
        case STMT_DECL:
            expand_decl(ctx, s->as.decl);
            break;
        case STMT_EXPR:
        case STMT_RETURN:
        case STMT_THROW:
            s->as.expr = expand_expr(ctx, s->as.expr);
            break;
        case STMT_DEFER:
            expand_stmt_list(ctx, &s->as.block.body, &s->as.block.body_count);
            break;
        case STMT_IF:
        case STMT_GUARD:
            expand_conditions(ctx, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
            expand_stmt_list(ctx, &s->as.if_stmt.then_body, &s->as.if_stmt.then_count);
            if (s->as.if_stmt.else_if) expand_stmt(ctx, s->as.if_stmt.else_if);
            expand_stmt_list(ctx, &s->as.if_stmt.else_body, &s->as.if_stmt.else_count);
            break;
        case STMT_SWITCH:
            s->as.switch_stmt.subject = expand_expr(ctx, s->as.switch_stmt.subject);
            resolve_switch_cases(ctx, s);
            for (uint32_t i = 0; i < s->as.switch_stmt.case_count; i++) {
                AstSwitchCase *sc = &s->as.switch_stmt.cases[i];
                for (uint32_t j = 0; j < sc->pattern_count; j++) {
                    expand_pattern(ctx, sc->patterns[j]);
                    sc->where_clauses[j] = expand_expr(ctx, sc->where_clauses[j]);
                }
                expand_stmt_list(ctx, &sc->stmts, &sc->stmt_count);
            }
            break;
        case STMT_FOR_IN:
            expand_pattern(ctx, s->as.for_in.pattern);
            check_type(ctx, s->as.for_in.type);
            s->as.for_in.sequence = expand_expr(ctx, s->as.for_in.sequence);
            s->as.for_in.where_expr = expand_expr(ctx, s->as.for_in.where_expr);
            expand_stmt_list(ctx, &s->as.for_in.body, &s->as.for_in.body_count);
            break;
        case STMT_WHILE:
            expand_conditions(ctx, s->as.while_stmt.conds, s->as.while_stmt.cond_count);
            expand_stmt_list(ctx, &s->as.while_stmt.body, &s->as.while_stmt.body_count);
            break;
        case STMT_REPEAT_WHILE:
            expand_stmt_list(ctx, &s->as.repeat_while.body, &s->as.repeat_while.body_count);
            s->as.repeat_while.cond = expand_expr(ctx, s->as.repeat_while.cond);
            break;
        case STMT_DO:
            check_type(ctx, s->as.do_stmt.throws_type);
            expand_stmt_list(ctx, &s->as.do_stmt.body, &s->as.do_stmt.body_count);
            for (uint32_t i = 0; i < s->as.do_stmt.catch_count; i++) {
                AstCatchClause *cc = &s->as.do_stmt.catches[i];
                for (uint32_t j = 0; j < cc->pattern_count; j++) {
                    expand_pattern(ctx, cc->patterns[j]);
                    cc->where_clauses[j] = expand_expr(ctx, cc->where_clauses[j]);
                }
                expand_stmt_list(ctx, &cc->body, &cc->body_count);
            }
            break;
        case STMT_LABELED:
            expand_stmt(ctx, s->as.labeled.stmt);
            break;
        default:
            break;
    }
    ctx->depth--;
}

/* ---- Conditional compilation: which branch to keep ---- */

static AstIfConfigClause *select_branch(MacroCtx *ctx, AstIfConfigClause *clauses, uint32_t count) {
    AstIfConfigClause *chosen = NULL;
    ctx->stats.if_configs_evaluated++;
    for (uint32_t c = 0; c < count; c++) {
        AstIfConfigClause *cl = &clauses[c];
        bool take = false;
        if (!chosen) {
            if (sv_eq_cstr(cl->directive, "#else")) {
                take = true;
            } else if (!macro_eval_if_config(ctx->cfg, cl->condition, &take)) {
                leave_to_compiler(ctx, cl->loc, cl->directive, "unrecognized #if condition; treating as false");
                take = false;
            }
        }
        if (take) {
            chosen = cl;
            ctx->stats.if_configs_taken_branches++;
        } else {
            ctx->stats.if_configs_dropped_branches++;
        }
    }
    return chosen;
}

/* Count the cases that remain once every `#if` around cases is replaced by those of its branch, and write
   them to `out` if it is not NULL. Reports each `#warning` and `#error` between the cases. */
static uint32_t splice_cases(MacroCtx *ctx, AstSwitchCase *cases, uint32_t count, AstSwitchCase *out) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (cases[i].directive) {
            if (!out) (void)expand_pound_expr(ctx, cases[i].directive);
            continue;
        }
        if (cases[i].if_config_count == 0) {
            if (out) out[n] = cases[i];
            n++;
            continue;
        }
        if (!out) { /* decide once, on the counting pass, and leave only the branch that was taken */
            AstIfConfigClause *cl = select_branch(ctx, cases[i].if_config, cases[i].if_config_count);
            static const AstIfConfigClause none;
            if (cl && cl->case_count == 0 && cl->stmt_count > 0) {
                leave_to_compiler(ctx, cl->loc, cl->directive, "this branch could not be parsed");
            }
            cases[i].if_config[0] = cl ? *cl : none;
            cases[i].if_config_count = 1;
        }
        AstIfConfigClause *kept = &cases[i].if_config[0];
        n += splice_cases(ctx, kept->cases, kept->case_count, out ? out + n : NULL);
    }
    return n;
}

static void resolve_switch_cases(MacroCtx *ctx, AstStmt *s) {
    AstSwitchCase *cases = s->as.switch_stmt.cases;
    const uint32_t count = s->as.switch_stmt.case_count;
    bool any = false;
    for (uint32_t i = 0; i < count; i++) any |= cases[i].if_config_count > 0 || cases[i].directive;
    if (!any) return;
    const uint32_t n = splice_cases(ctx, cases, count, NULL);
    AstSwitchCase *out = n ? ARENA_ALLOC_N(ctx->arena, AstSwitchCase, n) : NULL;
    if (out) splice_cases(ctx, cases, count, out);
    else leave_to_compiler(ctx, s->loc, sv_from_cstr("switch"), "no case is left after '#if'");
    for (uint32_t i = 1; i < n; i++) { /* the parser cannot see this across the branches of a `#if` */
        if (out[i - 1].is_default) leave_to_compiler(ctx, out[i].loc, sv_from_cstr("case"), "this case follows 'default'");
        if (out[i - 1].stmt_count == 0) {
            leave_to_compiler(ctx, out[i - 1].loc, sv_from_cstr("case"), "this case has no statements");
        }
    }
    if (n && out[n - 1].stmt_count == 0) {
        leave_to_compiler(ctx, out[n - 1].loc, sv_from_cstr("case"), "this case has no statements");
    }
    s->as.switch_stmt.cases = out;
    s->as.switch_stmt.case_count = n;
}

/* `base #if A .b() #endif`: turns e into what remains of it. The branches and the base are then no longer
 * reachable through e, so nothing is visited twice. False if e had to be left as it is. */
static bool resolve_member_branch(MacroCtx *ctx, AstExpr *e) {
    const AstExpr *base = e->as.if_config.base;
    const AstIfConfigClause *cl = select_branch(ctx, e->as.if_config.clauses, e->as.if_config.clause_count);
    if (!base || (cl && (!cl->chain || !cl->chain_base))) {
        leave_to_compiler(ctx, e->loc, sv_from_cstr("#if"), "a postfix '#if' could not be parsed");
        return false;
    }
    if (cl && base->kind == EXPR_KEYPATH && cl->chain != cl->chain_base) { /* its members would have to join the path */
        leave_to_compiler(ctx, e->loc, sv_from_cstr("#if"), "a '#if' in a key path is not expanded");
        return false;
    }
    if (cl) {
        *cl->chain_base = *base;
        base = cl->chain;
    }
    *e = *base;
    return true;
}

static void expand_stmt_list(MacroCtx *ctx, AstStmt ***io_stmts, uint32_t *io_count) {
    if (!io_stmts || !*io_stmts || !io_count || *io_count == 0) return;
    StmtVec out = {0};
    AstStmt **stmts = *io_stmts;
    uint32_t count = *io_count;

    for (uint32_t i = 0; i < count; i++) {
        AstStmt *s = stmts[i];
        if (!s) continue;

        if (s->kind == STMT_IF_CONFIG) {
            const AstIfConfigClause *cl =
                select_branch(ctx, s->as.if_config.clauses, s->as.if_config.clause_count);
            AstStmt **chosen = cl ? cl->stmts : NULL;
            uint32_t chosen_n = cl ? cl->stmt_count : 0;
            if (chosen && chosen_n > 0) {
                expand_stmt_list(ctx, &chosen, &chosen_n);
                for (uint32_t k = 0; k < chosen_n; k++) {
                    stmt_vec_push(ctx->arena, &out, chosen[k]);
                }
            }
            continue;
        }

        if (s->kind == STMT_EXPR && s->as.expr && s->as.expr->kind == EXPR_POUND_EXPR) {
            StrView pname = s->as.expr->as.pound.name;
            if (is_library_preview(ctx, s->as.expr)) {
                ctx->stats.previews_stripped++;
                continue;
            }
            if (sv_eq_cstr(pname, "#warning") || sv_eq_cstr(pname, "#error")) {
                (void)expand_pound_expr(ctx, s->as.expr);
                continue;
            }
        }

        if (s->kind == STMT_DECL && s->as.decl && s->as.decl->kind == DECL_IF_CONFIG) {
            AstDecl **arr = ARENA_ALLOC_N(ctx->arena, AstDecl *, 1);
            arr[0] = s->as.decl;
            uint32_t dc = 1;
            expand_decl_list(ctx, &arr, &dc);
            for (uint32_t k = 0; k < dc; k++) {
                AstStmt *ns = ARENA_ALLOC(ctx->arena, AstStmt);
                ns->kind = STMT_DECL;
                ns->loc = arr[k]->loc;
                ns->as.decl = arr[k];
                stmt_vec_push(ctx->arena, &out, ns);
            }
            continue;
        }

        expand_stmt(ctx, s);
        stmt_vec_push(ctx->arena, &out, s);
    }

    *io_stmts = out.data;
    *io_count = out.len;
}

/* ---- Declaration walker ---- */

/* The parser's stand-in for a branch of `#if` that it could not represent, or for the attributes of the next
 * declaration when an `#if` adds to them. No macro can have such a name. */
static bool is_unparsed_marker(const AstDecl *d) {
    return d->kind == DECL_MACRO && sv_eq_cstr(d->as.macro_decl.name.name, "unparsed #if branch");
}

static void check_types(MacroCtx *ctx, AstType *const *types, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) check_type(ctx, types[i]);
}

static void check_generics(MacroCtx *ctx, const AstGenericClause *g, const AstWhereClause *w) {
    for (uint32_t i = 0; i < g->param_count; i++) {
        check_attrs(ctx, g->params[i].attrs);
        check_type(ctx, g->params[i].constraint);
    }
    for (uint32_t i = 0; i < w->req_count; i++) {
        check_type(ctx, w->reqs[i].lhs);
        check_type(ctx, w->reqs[i].rhs);
    }
}

static void check_params(MacroCtx *ctx, const AstParam *params, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        check_attrs(ctx, params[i].attrs);
        check_type(ctx, params[i].type);
    }
}

static void expand_decl(MacroCtx *ctx, AstDecl *d) {
    if (!d || is_too_deep(ctx, d->loc)) return;
    if (is_unparsed_marker(d)) { /* its attributes are those of the next declaration: one report for all */
        leave_to_compiler(ctx, d->loc, sv_from_cstr("#if"), "this '#if', or the attributes at it, cannot be expanded");
        return;
    }
    ctx->depth++;

    bool has_obs = has_attr_qualified(d->attrs, "Observable", "Observation.Observable");
    bool is_type = d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ACTOR ||
                   d->kind == DECL_ENUM || d->kind == DECL_PROTOCOL || d->kind == DECL_EXTENSION;
    const AstAttr *option_set = is_type ? find_attr(d->attrs, attr_is_option_set) : NULL;
    const uint32_t type_depth = ctx->type_depth;
    const AstDecl *owner = ctx->at_members && type_depth > 0 ? ctx->type_stack[type_depth - 1] : NULL;
    check_decl_attrs(ctx, d, owner, has_obs, option_set != NULL);
    if (has_obs && file_redeclares_observable(ctx, d->attrs)) {
        leave_to_compiler(ctx, d->loc, sv_from_cstr("@Observable"),
                          "'@Observable' is not expanded in a file that declares this name itself");
        has_obs = false;
    }
    if (is_type) {
        check_type(ctx, d->as.type_decl.ext_type);
        check_types(ctx, d->as.type_decl.inherits, d->as.type_decl.inherit_count);
        check_generics(ctx, &d->as.type_decl.generics, &d->as.type_decl.where_clause);
    }
    if (is_type && type_depth < MACRO_MAX_SCOPE_DEPTH) ctx->type_stack[ctx->type_depth++] = d;
    const bool at_members = ctx->at_members;
    ctx->at_members = is_type;

    switch (d->kind) {
        case DECL_CLASS: {
            push_fn_name(ctx, d->as.type_decl.name.name);
            expand_decl_list(ctx, &d->as.type_decl.members, &d->as.type_decl.member_count);
            expand_entry_members(ctx, d);
            if (option_set) expand_option_set(ctx, d, option_set, NULL);
            if (has_obs) {
                expand_observable_class(ctx, d);
            }
            pop_fn_name(ctx);
            break;
        }
        case DECL_STRUCT:
        case DECL_ACTOR:
        case DECL_ENUM:
        case DECL_PROTOCOL:
        case DECL_EXTENSION: {
            if (has_obs) {
                ctx->stats.unsupported_macros++;
                emit_diag(ctx, MACRO_DIAG_ERROR, d->loc, sv_from_cstr("@Observable"),
                          "@Observable can only be applied to a class");
            }
            push_fn_name(ctx, d->kind == DECL_EXTENSION
                                  ? type_last_name(strip_typealiases(ctx, NULL, d->as.type_decl.ext_type))
                                  : d->as.type_decl.name.name);
            OptionCases cases;
            memset(&cases, 0, sizeof(cases));
            if (option_set) cases = find_option_cases(ctx, d);
            expand_decl_list(ctx, &d->as.type_decl.members, &d->as.type_decl.member_count);
            expand_entry_members(ctx, d);
            if (option_set) expand_option_set(ctx, d, option_set, &cases);
            pop_fn_name(ctx);
            break;
        }
        case DECL_FUNC:
        case DECL_INIT:
        case DECL_DEINIT:
        case DECL_SUBSCRIPT: {
            StrView sig = format_func_signature_name(ctx->arena, d);
            push_fn_name(ctx, sig);
            check_params(ctx, d->as.func_decl.params, d->as.func_decl.param_count);
            check_generics(ctx, &d->as.func_decl.generics, &d->as.func_decl.where_clause);
            check_type(ctx, d->as.func_decl.throws_type);
            check_type(ctx, d->as.func_decl.ret_type);
            for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) {
                d->as.func_decl.params[i].default_val = expand_default(ctx, d->as.func_decl.params[i].default_val);
            }
            if (d->as.func_decl.has_body) {
                expand_stmt_list(ctx, &d->as.func_decl.body, &d->as.func_decl.body_count);
            }
            check_accessor_attrs(ctx, d, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
            for (uint32_t i = 0; i < d->as.func_decl.accessor_count; i++) {
                if (d->as.func_decl.accessors[i].has_body) {
                    expand_stmt_list(ctx, &d->as.func_decl.accessors[i].body,
                                     &d->as.func_decl.accessors[i].body_count);
                }
            }
            pop_fn_name(ctx);
            break;
        }
        case DECL_VAR:
        case DECL_LET: {
            /* The default of an @Entry moves into the key's `defaultValue`, as does its #function. */
            const bool is_entry = owner && find_attr(d->attrs, attr_is_entry) && find_entry_container(owner);
            /* The observers of a property that '@Observable' observes move to its storage `_x`. */
            const bool is_observed = owner && owner->kind == DECL_CLASS && decl_is_observed(d) &&
                                     find_attr(owner->attrs, attr_is_observable);
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
                AstPatternBinding *b = &d->as.var_decl.bindings[i];
                if (i == 0 || b->type != b[-1].type) check_type(ctx, b->type); /* `var a, b: T` share one */
                const StrView own_name = b->pattern && b->pattern->kind == PAT_IDENT ? b->pattern->as.ident.name
                                                                                     : current_fn_name(ctx);
                StrView init_name = current_fn_name(ctx);
                if (is_entry) init_name = sv_from_cstr("defaultValue");
                else if (d->mods & MOD_LAZY) init_name = own_name; /* it runs in the getter */
                push_fn_name(ctx, init_name);
                b->init = expand_expr(ctx, b->init);
                pop_fn_name(ctx);
                if (b->has_accessor_block) {
                    check_accessor_attrs(ctx, d, b->accessors, b->accessor_count);
                    push_fn_name(ctx, is_observed && binding_is_observed(b) ? sv_concat_cstr(ctx->arena, "_", own_name)
                                                                            : own_name);
                    for (uint32_t k = 0; k < b->accessor_count; k++) {
                        if (b->accessors[k].has_body) {
                            expand_stmt_list(ctx, &b->accessors[k].body,
                                             &b->accessors[k].body_count);
                        }
                    }
                    pop_fn_name(ctx);
                }
            }
            break;
        }
        case DECL_ENUM_CASE:
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++) {
                AstEnumCaseElem *el = &d->as.enum_case.elems[i];
                push_fn_name(ctx, format_signature_name(ctx->arena, d, el->name.name, el->assoc_params, el->assoc_count));
                check_params(ctx, el->assoc_params, el->assoc_count);
                for (uint32_t j = 0; j < el->assoc_count; j++) {
                    el->assoc_params[j].default_val = expand_default(ctx, el->assoc_params[j].default_val);
                }
                pop_fn_name(ctx);
                el->raw_value = expand_expr(ctx, el->raw_value);
            }
            break;
        case DECL_TYPEALIAS:
        case DECL_ASSOCIATEDTYPE:
            check_types(ctx, d->as.alias_decl.inherits, d->as.alias_decl.inherit_count);
            check_generics(ctx, &d->as.alias_decl.generics, &d->as.alias_decl.where_clause);
            check_type(ctx, d->as.alias_decl.aliased_type);
            break;
        case DECL_STMT:
            expand_stmt(ctx, d->as.stmt_decl.stmt);
            break;
        case DECL_POUND_EXPR:
            d->as.pound_decl.expr = expand_expr(ctx, d->as.pound_decl.expr);
            break;
        default:
            break;
    }
    ctx->type_depth = type_depth;
    ctx->at_members = at_members;
    ctx->depth--;
}

static void expand_decl_list(MacroCtx *ctx, AstDecl ***io_decls, uint32_t *io_count) {
    if (!io_decls || !*io_decls || !io_count || *io_count == 0) return;
    DeclVec out = {0};
    AstDecl **decls = *io_decls;
    uint32_t count = *io_count;

    for (uint32_t i = 0; i < count; i++) {
        AstDecl *d = decls[i];
        if (!d) continue;

        if (d->kind == DECL_IF_CONFIG) {
            ctx->stats.if_configs_evaluated++;
            bool matched = false;
            AstDecl **chosen = NULL;
            uint32_t chosen_n = 0;
            for (uint32_t c = 0; c < d->as.if_config.clause_count; c++) {
                AstIfConfigClause *cl = &d->as.if_config.clauses[c];
                bool take = false;
                if (!matched) {
                    if (sv_eq_cstr(cl->directive, "#else")) {
                        take = true;
                    } else if (!macro_eval_if_config(ctx->cfg, cl->condition, &take)) {
                        leave_to_compiler(ctx, cl->loc, cl->directive,
                                          "unrecognized #if condition; treating as false");
                        take = false;
                    }
                }
                if (take) {
                    matched = true;
                    chosen = cl->decls;
                    chosen_n = cl->decl_count;
                    ctx->stats.if_configs_taken_branches++;
                } else {
                    ctx->stats.if_configs_dropped_branches++;
                }
            }
            if (chosen && chosen_n > 0) {
                expand_decl_list(ctx, &chosen, &chosen_n);
                for (uint32_t k = 0; k < chosen_n; k++) {
                    decl_vec_push(ctx->arena, &out, chosen[k]);
                }
            }
            continue;
        }

        if (d->kind == DECL_POUND_EXPR && d->as.pound_decl.expr &&
            d->as.pound_decl.expr->kind == EXPR_POUND_EXPR) {
            StrView pname = d->as.pound_decl.expr->as.pound.name;
            if (is_library_preview(ctx, d->as.pound_decl.expr)) {
                ctx->stats.previews_stripped++;
                if (ctx->cfg && ctx->cfg->keep_preview_stubs) {
                    decl_vec_push(ctx->arena, &out,
                                  make_preview_stub_decl(ctx->arena, ctx->preview_counter++, d->loc));
                }
                continue;
            }
            if (d->as.pound_decl.expr->as.pound.choice_count) {    /* expanded; its arguments are still checked */
                expand_pound_args(ctx, d->as.pound_decl.expr);
                decl_vec_push(ctx->arena, &out, d);
                continue;
            }
            if (sv_eq_cstr(pname, "#warning") || sv_eq_cstr(pname, "#error")) {
                (void)expand_pound_expr(ctx, d->as.pound_decl.expr);
                continue;
            }
        }

        /* Handle #Preview / #warning / #error wrapped in DECL_STMT */
        if (d->kind == DECL_STMT && d->as.stmt_decl.stmt &&
            d->as.stmt_decl.stmt->kind == STMT_EXPR &&
            d->as.stmt_decl.stmt->as.expr &&
            d->as.stmt_decl.stmt->as.expr->kind == EXPR_POUND_EXPR) {
            StrView pname = d->as.stmt_decl.stmt->as.expr->as.pound.name;
            if (is_library_preview(ctx, d->as.pound_decl.expr)) {
                ctx->stats.previews_stripped++;
                if (ctx->cfg && ctx->cfg->keep_preview_stubs) {
                    decl_vec_push(ctx->arena, &out,
                                  make_preview_stub_decl(ctx->arena, ctx->preview_counter++, d->loc));
                }
                continue;
            }
            if (sv_eq_cstr(pname, "#warning") || sv_eq_cstr(pname, "#error")) {
                (void)expand_pound_expr(ctx, d->as.stmt_decl.stmt->as.expr);
                continue;
            }
        }

        expand_decl(ctx, d);
        decl_vec_push(ctx->arena, &out, d);
    }

    *io_decls = out.data;
    *io_count = out.len;
}

/* ---- Entry point ---- */

bool macro_expand_file(Arena *arena, SourceFile *sf, const MacroConfig *cfg,
                       MacroExpandResult *out_result) {
    if (!arena || !sf) return false;
    MacroConfig defaults;
    if (!cfg) {
        macro_config_init_defaults(&defaults);
        cfg = &defaults;
    }

    MacroCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.arena = arena;
    ctx.cfg = cfg;
    ctx.file_decls = sf->decls;
    ctx.file_decl_count = sf->decl_count;
    ctx.names = ARENA_ALLOC(arena, NameIndex);

    if (cfg->file_path) {
        ctx.file_path = sv_from_cstr(arena_copy_cstr(arena, cfg->file_path));
    } else {
        ctx.file_path = sv_from_cstr("<unknown>");
    }

    if (cfg->file_id) {
        ctx.file_id = sv_from_cstr(arena_copy_cstr(arena, cfg->file_id));
    } else {
        StrView base = sv_basename(ctx.file_path);
        if (cfg->module_name && cfg->module_name[0] != '\0') {
            ctx.file_id = sv_concat2(arena, sv_concat_cstr(arena, "", sv_from_cstr(cfg->module_name)),
                                     sv_concat_cstr(arena, "/", base));
        } else {
            ctx.file_id = arena_copy_sv(arena, base);
        }
    }

    if (cfg->file_name) {
        ctx.file_name = sv_from_cstr(arena_copy_cstr(arena, cfg->file_name));
    } else {
        ctx.file_name = ctx.file_id;
    }

    /* Top-level #function defaults to module_name or basename */
    StrView top_fn = (cfg->module_name && cfg->module_name[0] != '\0')
        ? sv_from_cstr(arena_copy_cstr(arena, cfg->module_name))
        : sv_basename(ctx.file_path);
    push_fn_name(&ctx, top_fn);

    expand_decl_list(&ctx, &sf->decls, &sf->decl_count);

    bool ok = (ctx.error_count == 0);
    if (out_result) {
        out_result->ok = ok;
        out_result->diags = ctx.diags.data;
        out_result->diag_count = ctx.diags.len;
        out_result->warning_count = ctx.warning_count;
        out_result->error_count = ctx.error_count;
        out_result->stats = ctx.stats;
    }
    return ok;
}
