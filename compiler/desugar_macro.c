/* Macros of the toolchain and the SDK that macro_expand.c leaves alone.
 *
 * A macro is identified by its implementation, "Module.TypeName" of its `#externalMacro`. Which declarations a use can
 * refer to is answered by DsFacts.macro_impl. Imports alone cannot identify an implementation. The expansions
 * are those of the reference compiler, `swiftc -Xfrontend -dump-macro-expansions`, with two differences that do not
 * change the meaning:
 * - A computed property that has an initial value only to give it a type, `$x` of a state, has the type instead.
 * - The value that a late state gets back is written where it is used, not in a static property with a unique name.
 * `init` accessors are kept: a later stage has to understand `@storageRestrictions`, also next to an initial value.
 *
 * Expansions are written as Swift text with holes and parsed; the holes are then filled with copies of the nodes of the
 * use. This keeps them easy to compare with what the reference compiler prints. */

#include "desugar_macro.h"
#include "parser.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static const char PASS[] = "macros";

/* ---- Which macros exist ---- */

typedef enum MacroId {
    MAC_NONE = 0,       /* no macro, or none that is this pass's business */
    MAC_REFUSED,        /* `why` says why */
    MAC_STATE,
    MAC_QUERY,
    MAC_TASK_LOCAL,
    MAC_MODEL,
    MAC_MODEL_ACTOR,
    MAC_MODEL_MARK,     /* attributes of a model's property: read by MAC_MODEL */
    MAC_MODEL_SCHEMA,   /* `#Unique` and `#Index` in a model: read by MAC_MODEL */
    MAC_GENERABLE,
    MAC_GUIDE,          /* read by MAC_GENERABLE */
    MAC_PREDICATE,
    MAC_EXPRESSION,
    MAC_BUNDLE,
    MAC_EXPECT,
    MAC_REQUIRE,
    MAC_SOURCE_LOCATION,
    MAC_TEST,
    MAC_SUITE,
    MAC_TAG,
    MAC_UNION_VALUE,
    MAC_APP_INTENT,
    MAC_APP_ENTITY,
    MAC_RESOLVABLE,
    MAC_SESSION_ENTRY,
    MAC_REPORTABLE,
    MAC_TIP_PARAMETER,
    MAC_TIP_RULE,
    MAC_PLAYGROUND,
    MAC_NOTHING,        /* expands to nothing */
} MacroId;

static const char k_no_plugin[] = "'#Preview' is expanded by a plugin, and none is found beside the SDK";

static const struct MacroImpl {
    const char *type;   /* "Module.TypeName" */
    MacroId id;
    const char *why;    /* for MAC_REFUSED */
} k_impls[] = {
    { "SwiftUIMacros.StateMacro", MAC_STATE, NULL },
    { "SwiftDataMacros.QueryMacro", MAC_QUERY, NULL },
    { "SwiftMacros.TaskLocalMacro", MAC_TASK_LOCAL, NULL },
    { "SwiftDataMacros.PersistentModelMacro", MAC_MODEL, NULL },
    { "SwiftDataMacros.PersistentModelActorMacro", MAC_MODEL_ACTOR, NULL },
    { "SwiftDataMacros.AttributePropertyMacro", MAC_MODEL_MARK, NULL },
    { "SwiftDataMacros.RelationshipPropertyMacro", MAC_MODEL_MARK, NULL },
    { "SwiftDataMacros.TransientPropertyMacro", MAC_MODEL_MARK, NULL },
    { "SwiftDataMacros.UniqueConstraintsMacro", MAC_MODEL_SCHEMA, NULL },
    { "SwiftDataMacros.IndexMacro", MAC_MODEL_SCHEMA, NULL },
    { "FoundationModelsMacros.GenerableMacro", MAC_GENERABLE, NULL },
    { "FoundationModelsMacros.GuideMacro", MAC_GUIDE, NULL },
    { "FoundationMacros.PredicateMacro", MAC_PREDICATE, NULL },
    { "FoundationMacros.ExpressionMacro", MAC_EXPRESSION, NULL },
    { "FoundationMacros.BundleMacro", MAC_BUNDLE, NULL },
    { "ObservationMacros.ObservationIgnoredMacro", MAC_NOTHING, NULL },
    { "ObservationMacros.ObservableMacro", MAC_REFUSED, "'@Observable' was left by the stage that expands it" },
    { "ObservationMacros.ObservationTrackedMacro", MAC_REFUSED,
      "'@ObservationTracked' is expanded only as a part of '@Observable'" },
    { "SwiftUIMacros.EntryMacro", MAC_REFUSED, "'@Entry' was left by the stage that expands it" },
    { "SwiftUIMacros.AnimatableValuesMacro", MAC_REFUSED,
      "'@Animatable' depends on which property types are animatable, which is not known here" },
    { "SwiftUIMacros.AnimatableIgnoredMacro", MAC_REFUSED, "'@AnimatableIgnored' is a part of '@Animatable'" },
    { "PreviewsMacros.Previewable", MAC_REFUSED, "'@Previewable' outside of a preview" },
    { "PreviewsMacros.SwiftUIView", MAC_REFUSED, k_no_plugin },
    { "PlaygroundMacros.Playground", MAC_PLAYGROUND, NULL },
    { "SwiftMacros.DebugDescriptionMacro", MAC_REFUSED,
      "'@DebugDescription' writes the name of the module into the object file, which is not known here" },
    { "SwiftMacros.OptionSetMacro", MAC_REFUSED, "'@OptionSet' was left by the stage that expands it" },
    { "SwiftMacros.DistributedResolvableMacro", MAC_RESOLVABLE, NULL },
    { "TestingMacros.TestDeclarationMacro", MAC_TEST, NULL },
    { "TestingMacros.SuiteDeclarationMacro", MAC_SUITE, NULL },
    { "TestingMacros.TagMacro", MAC_TAG, NULL },
    { "TestingMacros.ExpectMacro", MAC_EXPECT, NULL },
    { "TestingMacros.RequireMacro", MAC_REQUIRE, NULL },
    { "TestingMacros.AmbiguousRequireMacro", MAC_REQUIRE, NULL },
    { "TestingMacros.NonOptionalRequireMacro", MAC_REQUIRE, NULL },
    { "TestingMacros.ExpectThrowsMacro", MAC_EXPECT, NULL },
    { "TestingMacros.RequireThrowsMacro", MAC_REQUIRE, NULL },
    { "TestingMacros.RequireThrowsNeverMacro", MAC_REQUIRE, NULL },
    { "TestingMacros.ExitTestExpectMacro", MAC_REFUSED, "a check of how a process ends is not expanded" },
    { "TestingMacros.ExitTestRequireMacro", MAC_REFUSED, "a check of how a process ends is not expanded" },
    { "TestingMacros.SourceLocationMacro", MAC_SOURCE_LOCATION, NULL },
    { "FoundationModelsMacros.SessionPropertyEntryMacro", MAC_SESSION_ENTRY, NULL },
    { "StateReportingMacros.ReportableMetadata", MAC_REPORTABLE, NULL },
    { "StateReportingMacros.ReportableMetadataKey", MAC_NOTHING, NULL },        /* read by MAC_REPORTABLE */
    { "StateReportingMacros.ReportableMetadataIgnored", MAC_NOTHING, NULL },
    { "PreviewsMacros.SwiftUIViewGroup_1", MAC_REFUSED, k_no_plugin },
    { "PreviewsMacros.KitViewMacro", MAC_REFUSED, k_no_plugin },
    { "PreviewsMacros.PreviewCommonGroup", MAC_REFUSED, k_no_plugin },
    { "PreviewsMacros.Common", MAC_REFUSED, k_no_plugin },
    { "SwiftMacros.SwiftifyImportMacro", MAC_REFUSED, "'@_SwiftifyImport' is written by the importer of C headers only" },
    { "SwiftMacros.SwiftifyImportProtocolMacro", MAC_REFUSED,
      "'@_SwiftifyImportProtocol' is written by the importer of C headers only" },
    { "SwiftMacros._DebugDescriptionPropertyMacro", MAC_REFUSED, "a part of '@DebugDescription'" },
    { "FoundationModelsMacros.SessionPropertyEntryDefaultValueMacro", MAC_REFUSED, "a part of '@SessionPropertyEntry'" },
    { "SwiftDataMacros.PersistedPropertyMacro", MAC_REFUSED, "a part of '@Model'" },
    { "SwiftDataMacros.TransformablePersistedPropertyMacro", MAC_REFUSED, "a part of '@Model'" },
    { "SwiftUIMacros.StateInitialStoredValueMacro", MAC_REFUSED, "a part of '@State'" },
    { "SwiftUIMacros.StateProjectedValueMacro", MAC_REFUSED, "a part of '@State'" },
    { "SwiftUIMacros.StatePropertyWrapperStorageMacro", MAC_REFUSED, "a part of '@State'" },
    { "SwiftUIMacros.StateTypeMacro", MAC_REFUSED, "a part of '@State'" },
    { "SwiftUIMacros.ProjectedValueMacro", MAC_REFUSED, "a part of '@State'" },
    { "SwiftUIMacros.EntryDefaultValueMacro", MAC_REFUSED, "a part of '@Entry'" },
    { "SwiftUIMacros.EntryTypeCheckMacro", MAC_REFUSED, "a part of '@Entry'" },
    { "SwiftUIMacros.EntryTypeCheckClassMacro", MAC_REFUSED, "a part of '@Entry'" },
    { "SwiftUIMacros.SendableEntryDefaultMacro", MAC_REFUSED, "a part of '@Entry'" },
    { "SwiftUIMacros.UnsafeEntryDefaultMacro", MAC_REFUSED, "a part of '@Entry'" },
    { "SwiftUIMacros.AnimatableValuesDataMacro", MAC_REFUSED, "a part of '@Animatable'" },
    { "SwiftUIMacros.AnimatableValuesDataPropertyMacro", MAC_REFUSED, "a part of '@Animatable'" },
    { "SwiftUIMacros.AnimatablePairDataMacro", MAC_REFUSED, "a part of '@Animatable'" },
    { "SwiftUIMacros.AnimatablePairDataPropertyMacro", MAC_REFUSED, "a part of '@Animatable'" },
    { "SwiftUIMacros.AnimatablePropertyMacro", MAC_REFUSED, "a part of '@Animatable'" },
    { "SwiftUIMacros.InvalidAnimatablePropertyMacro", MAC_REFUSED, "a part of '@Animatable'" },
    { "AppIntentsMacros.AppIntentMacro", MAC_APP_INTENT, NULL },
    { "AppIntentsMacros.AppEntityMacro", MAC_APP_ENTITY, NULL },
    { "AppIntentsMacros.AppEnumMacro", MAC_REFUSED,
      "'@AppEnum(schema:)' adds what a table in its plug-in says, which is not known here" },
    { "AppIntentsMacros.AssistantIntentMacros", MAC_REFUSED,
      "'@AssistantIntent(schema:)' adds what a table in its plug-in says, which is not known here" },
    { "AppIntentsMacros.AssistantEntityMacros", MAC_REFUSED,
      "'@AssistantEntity(schema:)' adds what a table in its plug-in says, which is not known here" },
    { "AppIntentsMacros.AssistantEnumMacros", MAC_REFUSED,
      "'@AssistantEnum(schema:)' adds what a table in its plug-in says, which is not known here" },
    { "AppIntentsMacros._UnionValueMacro", MAC_UNION_VALUE, NULL },
    { "AppIntentsMacros.EntityPropertyMacro", MAC_REFUSED,
      "'@ComputedProperty' and '@DeferredProperty' are not expanded" },
    { "TipKitMacros.ParameterMacro", MAC_TIP_PARAMETER, NULL },
    { "TipKitMacros.RuleMacro", MAC_TIP_RULE, NULL },
};

/* `#name` expressions that are part of the language. */
static const char *const k_language_pounds[] = {
    "#file", "#fileID", "#filePath", "#line", "#column", "#function", "#dsohandle", "#selector", "#keyPath",
    "#isolation", "#externalMacro", "#available", "#unavailable", "#colorLiteral", "#imageLiteral", "#fileLiteral",
    "#sourceLocation", "#warning", "#error",
};

/* ---- State of the pass ---- */

bool mac_refuse(Mac *m, SrcLoc loc, const char *why) {
    return ds_refuse(m->c, PASS, loc, why);
}

const char *mac_format(Mac *m, const char *format, ...) {
    va_list args, again;
    va_start(args, format);
    va_copy(again, args);
    int len = vsnprintf(NULL, 0, format, args);
    va_end(args);
    char *text = (char *)arena_alloc(m->c->arena, (size_t)len + 1, 1);
    vsnprintf(text, (size_t)len + 1, format, again);
    va_end(again);
    return text;
}

/* "why 'name'": for reasons that name the culprit. */
bool mac_refuse_name(Mac *m, SrcLoc loc, const char *why, StrView name) {
    return mac_refuse(m, loc, mac_format(m, "%s '%.*s'", why, (int)name.len, name.ptr));
}

/* ---- Text with holes ---- */

#define HOLE_EXPR "ds_hole_e"
#define HOLE_TYPE "ds_hole_t"

static void put_bytes(Text *t, const char *s, size_t len) {
    if (t->len + len + 1 > t->cap) {
        size_t cap = t->cap ? t->cap * 2 : 1024;
        while (cap < t->len + len + 1) cap *= 2;
        char *ptr = (char *)arena_alloc(t->c->arena, cap, 1);
        if (t->len) memcpy(ptr, t->ptr, t->len);
        t->ptr = ptr;
        t->cap = cap;
    }
    memcpy(t->ptr + t->len, s, len);
    t->len += len;
    t->ptr[t->len] = '\0';
}

static void put_hole(Text *t, const char *stem, DsVec *list, void *node) {
    char name[48];
    int len = snprintf(name, sizeof(name), "%s%u", stem, list->count);
    ds_push(t->c, list, node);
    put_bytes(t, name, (size_t)len);
}

void mac_put(Text *t, const char *format, ...) {
    va_list args;
    va_start(args, format);
    for (const char *p = format; *p;) {
        const char *next = strchr(p, '%');
        if (!next) {
            put_bytes(t, p, strlen(p));
            break;
        }
        put_bytes(t, p, (size_t)(next - p));
        p = next + 2;
        switch (next[1]) {
            case 's': {
                const char *s = va_arg(args, const char *);
                put_bytes(t, s, strlen(s));
                break;
            }
            case 'v': {
                StrView s = va_arg(args, StrView);
                put_bytes(t, s.ptr, s.len);
                break;
            }
            case 'n': {
                const AstIdent *id = va_arg(args, const AstIdent *);
                if (id->backticked) put_bytes(t, "`", 1);
                put_bytes(t, id->name.ptr, id->name.len);
                if (id->backticked) put_bytes(t, "`", 1);
                break;
            }
            case 'd': {
                char number[16];
                int len = snprintf(number, sizeof(number), "%u", va_arg(args, unsigned));
                put_bytes(t, number, (size_t)len);
                break;
            }
            case 'e': put_hole(t, HOLE_EXPR, &t->exprs, va_arg(args, AstExpr *)); break;
            case 't': put_hole(t, HOLE_TYPE, &t->types, va_arg(args, AstType *)); break;
            default: put_bytes(t, next, 2); break;
        }
    }
    va_end(args);
}

void mac_append(Text *t, const Text *more) {
    static const char k_stem[] = "ds_hole_";    /* and `e` or `t`, and the number */
    const char *from = more->ptr, *hole;
    if (!from) return;
    while ((hole = strstr(from, k_stem)) != NULL) {
        put_bytes(t, from, (size_t)(hole - from));
        const char *at = hole + sizeof(k_stem) - 1;
        const bool is_type = *at++ == 't';
        uint32_t n = 0;
        for (; *at >= '0' && *at <= '9'; at++) n = n * 10 + (uint32_t)(*at - '0');
        const DsVec *list = is_type ? &more->types : &more->exprs;
        put_hole(t, is_type ? HOLE_TYPE : HOLE_EXPR, is_type ? &t->types : &t->exprs, list->items[n]);
        from = at;
    }
    put_bytes(t, from, strlen(from));
}

typedef struct Fill {
    const Text *text;
    SrcLoc loc;
} Fill;

static bool hole_index(StrView name, const char *stem, const DsVec *list, uint32_t *index) {
    if (!sv_starts_with_cstr(name, stem)) return false;
    uint32_t n = 0;
    for (uint32_t i = (uint32_t)strlen(stem); i < name.len; i++) n = n * 10 + (uint32_t)(name.ptr[i] - '0');
    *index = n;
    return n < list->count;
}

static void fill_ident(const Fill *f, AstIdent *id) {
    id->loc = f->loc;
    if (!sv_starts_with_cstr(id->name, DOLLAR)) return;
    const uint32_t skip = (uint32_t)strlen(DOLLAR);
    char *name = (char *)arena_alloc(f->text->c->arena, id->name.len - skip + 1, 1);
    name[0] = '$';
    memcpy(name + 1, id->name.ptr + skip, id->name.len - skip);
    id->name = sv_make(name, id->name.len - skip + 1);
}

static void fill_args(const Fill *f, AstCallArg *args, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) args[i].loc = f->loc;
}

static DsWalk fill_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    Fill *f = (Fill *)ctx;
    AstExpr *e = *slot;
    uint32_t i;
    e->loc = f->loc;
    switch (e->kind) {
        case EXPR_IDENT:
            if (hole_index(e->as.ident.name, HOLE_EXPR, &f->text->exprs, &i)) {
                *slot = ds_clone_expr(f->text->c, (const AstExpr *)f->text->exprs.items[i]);
                return DS_SKIP;
            }
            if (hole_index(e->as.ident.name, HOLE_TYPE, &f->text->types, &i)) {
                AstType *type = ds_clone_type(f->text->c, (const AstType *)f->text->types.items[i]);
                *slot = ds_type_expr(f->text->c, type, f->loc);
                return DS_SKIP;
            }
            fill_ident(f, &e->as.ident);
            break;
        case EXPR_IMPLICIT_MEMBER: fill_ident(f, &e->as.ident); break;
        case EXPR_MEMBER: fill_ident(f, &e->as.member.member); break;
        case EXPR_CALL: case EXPR_SUBSCRIPT: fill_args(f, e->as.call.args, e->as.call.arg_count); break;
        case EXPR_TUPLE: fill_args(f, e->as.tuple.elems, e->as.tuple.elem_count); break;
        case EXPR_POUND_EXPR: fill_args(f, e->as.pound.args, e->as.pound.arg_count); break;
        default: break;
    }
    return DS_GO;
}

static DsWalk fill_type(void *ctx, AstType **slot, const DsScope *scope) {
    (void)scope;
    Fill *f = (Fill *)ctx;
    AstType *t = *slot;
    uint32_t i;
    t->loc = f->loc;
    if (t->kind != TYPE_NAMED) return DS_GO;
    t->as.named.name.loc = f->loc;
    if (t->as.named.base || !hole_index(t->as.named.name.name, HOLE_TYPE, &f->text->types, &i)) return DS_GO;
    *slot = ds_clone_type(f->text->c, (const AstType *)f->text->types.items[i]);
    return DS_SKIP;
}

static DsWalk fill_pattern(void *ctx, AstPattern **slot, const DsScope *scope) {
    (void)scope;
    const Fill *f = (const Fill *)ctx;
    (*slot)->loc = f->loc;
    if ((*slot)->kind == PAT_IDENT) fill_ident(f, &(*slot)->as.ident);
    if ((*slot)->kind == PAT_ENUM_CASE) fill_ident(f, &(*slot)->as.enum_case.case_name);
    return DS_GO;
}

static DsWalk fill_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    const Fill *f = (const Fill *)ctx;
    AstStmt *s = *slot;
    s->loc = f->loc;
    if (s->kind == STMT_IF || s->kind == STMT_GUARD) {
        for (uint32_t i = 0; i < s->as.if_stmt.cond_count; i++) s->as.if_stmt.conds[i].loc = f->loc;
    } else if (s->kind == STMT_WHILE) {
        for (uint32_t i = 0; i < s->as.while_stmt.cond_count; i++) s->as.while_stmt.conds[i].loc = f->loc;
    }
    return DS_GO;
}

static DsWalk fill_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    const Fill *f = (const Fill *)ctx;
    AstDecl *d = *slot;
    d->loc = f->loc;
    for (uint32_t i = 0; i < d->attrs.count; i++) d->attrs.items[i].loc = f->loc;
    switch (d->kind) {
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: fill_ident(f, &d->as.type_decl.name); break;
        case DECL_FUNC: case DECL_INIT:
            fill_ident(f, &d->as.func_decl.name);
            for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) d->as.func_decl.params[i].name.loc = f->loc;
            break;
        default: break;
    }
    return DS_GO;
}

/* The declarations of a text, or false if it does not parse, which is a mistake in this file or a name that needs
 * backticks where the source had none. */
bool mac_parse(Mac *m, const Text *t, SrcLoc loc, AstDecl ***decls, uint32_t *count) {
    ParseResult result;
    SourceFile *sf = parse_source_file(m->c->arena, t->ptr, (uint32_t)t->len, &result);
    if (!sf || !result.ok) {
        const char *msg = result.first_error.msg ? result.first_error.msg : "?";
        return mac_refuse(m, loc, mac_format(m, "the expansion does not parse: %s in line %u: %.200s", msg,
                                          result.first_error.loc.line, t->ptr));
    }
    Fill fill = { .text = t, .loc = loc };
    DsVisitor v = { .ctx = &fill, .decl = fill_decl, .stmt = fill_stmt, .expr = fill_expr, .type = fill_type,
                    .pattern = fill_pattern };
    ds_walk_file(&v, sf);
    *decls = sf->decls;
    *count = sf->decl_count;
    return true;
}

/* The text between begin_members and end_members is that of members of a type. */
void mac_begin_members(Text *t, AstDeclKind owner) {
    mac_put(t, "%s ds_owner {\n", owner == DECL_CLASS ? "class" : owner == DECL_ACTOR ? "actor" : "struct");
}

bool mac_end_members(Mac *m, Text *t, SrcLoc loc, DsVec *out) {
    mac_put(t, "\n}\n");
    AstDecl **decls;
    uint32_t count;
    if (!mac_parse(m, t, loc, &decls, &count)) return false;
    if (count != 1) return mac_refuse(m, loc, "the expansion is not one type");
    for (uint32_t i = 0; i < decls[0]->as.type_decl.member_count; i++) {
        ds_push(m->c, out, decls[0]->as.type_decl.members[i]);
    }
    return true;
}

/* Gives the property `b` the accessors in the text, which starts after the `{`. */
bool mac_set_accessors(Mac *m, AstPatternBinding *b, Text *accessors, SrcLoc loc) {
    Text t = { .c = m->c };
    mac_put(&t, "struct ds_owner { var ds_property: Int {\n%s\n} }\n", accessors->ptr);
    t.exprs = accessors->exprs;
    t.types = accessors->types;
    AstDecl **decls;
    uint32_t count;
    if (!mac_parse(m, &t, loc, &decls, &count)) return false;
    const AstPatternBinding *from = &decls[0]->as.type_decl.members[0]->as.var_decl.bindings[0];
    b->accessors = from->accessors;
    b->accessor_count = from->accessor_count;
    b->has_accessor_block = true;
    return true;
}

/* ---- Small questions about nodes ---- */

AstAttrList mac_without_attr(Mac *m, AstAttrList list, const AstAttr *gone) {
    AstAttrList out = { ARENA_ALLOC_N(m->c->arena, AstAttr, list.count), 0 };
    for (uint32_t i = 0; i < list.count; i++) {
        if (&list.items[i] != gone) out.items[out.count++] = list.items[i];
    }
    return out;
}

static bool is_type_decl(const AstDecl *d) {
    return d && (d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ACTOR || d->kind == DECL_ENUM ||
                 d->kind == DECL_PROTOCOL || d->kind == DECL_EXTENSION);
}

static bool is_nominal(const AstDecl *d) {
    return is_type_decl(d) && d->kind != DECL_EXTENSION;
}

static bool is_named(const AstType *t, const char *name) {
    return t && t->kind == TYPE_NAMED && !t->as.named.base && t->as.named.generic_arg_count == 0 &&
           sv_eq_cstr(t->as.named.name.name, name);
}

static bool is_optional_type(const AstType *t) {
    return t && (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO);
}

/* `T!` is only allowed on the property itself. */
static AstType *without_iuo(Mac *m, AstType *t) {
    return t && t->kind == TYPE_IUO ? ds_unary_type(m->c, TYPE_OPTIONAL, t->as.unary.inner, t->loc) : t;
}

/* The access level that is written, as text with a space after it; `private(set)` is none. */
static const char *access_text(uint64_t mods) {
    if (mods & MOD_PRIVATE) return "private ";
    if (mods & MOD_FILEPRIVATE) return "fileprivate ";
    if (mods & MOD_INTERNAL) return "internal ";
    if (mods & MOD_PACKAGE) return "package ";
    if (mods & MOD_PUBLIC) return "public ";
    if (mods & MOD_OPEN) return "open ";
    return "";
}

typedef struct NameSearch {
    const char *name;
    bool found;
} NameSearch;

static DsWalk search_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    NameSearch *s = (NameSearch *)ctx;
    if ((*slot)->kind == EXPR_IDENT && sv_eq_cstr((*slot)->as.ident.name, s->name)) s->found = true;
    return s->found ? DS_STOP : DS_GO;
}

static bool mentions(AstExpr *e, const char *name) {
    NameSearch s = { .name = name };
    DsVisitor v = { .ctx = &s, .expr = search_expr };
    ds_walk_expr(&v, &e, NULL);
    return s.found;
}

/* ---- What the file declares and imports ---- */

/* One walk makes a table of all names. What expansions add is not in it: no program names that before it is there. */
static uint32_t name_slot(const Mac *m, StrView name) {
    uint32_t i = (uint32_t)sv_hash(name) & (m->slot_count - 1);
    while (m->slots[i].name.len > 0 && !sv_eq(m->slots[i].name, name)) i = (i + 1) & (m->slot_count - 1);
    return i;
}

static StrView declared_name(const AstDecl *d) {
    if (is_nominal(d)) return d->as.type_decl.name.name;
    if (d->kind == DECL_TYPEALIAS || d->kind == DECL_ASSOCIATEDTYPE) return d->as.alias_decl.name.name;
    if (d->kind == DECL_MACRO) return d->as.macro_decl.name.name;
    return d->kind == DECL_FUNC ? d->as.func_decl.name.name : sv_empty();
}

static DsWalk count_name(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    Mac *m = (Mac *)ctx;
    m->name_count += declared_name(*slot).len > 0;
    return DS_GO;
}

static DsWalk note_name(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    Mac *m = (Mac *)ctx;
    const AstDecl *d = *slot;
    StrView name = declared_name(d);
    if (name.len == 0) return DS_GO;
    DeclSearch *s = &m->slots[name_slot(m, name)];
    s->name = name;
    if (d->kind == DECL_MACRO) s->macros++;
    else if (d->kind == DECL_FUNC) s->funcs++;
    else {
        s->type = d;
        s->types++;
    }
    return DS_GO;
}

static void index_names(Mac *m) {
    ds_walk_file(&(DsVisitor){ .ctx = m, .decl = count_name }, m->sf);
    m->slot_count = 16;
    while (m->slot_count < m->name_count * 2) m->slot_count *= 2;
    m->slots = ARENA_ALLOC_N(m->c->arena, DeclSearch, m->slot_count);
    ds_walk_file(&(DsVisitor){ .ctx = m, .decl = note_name }, m->sf);
}

static DeclSearch find_decls(const Mac *m, StrView name) {
    return name.len > 0 ? m->slots[name_slot(m, name)] : (DeclSearch){0};
}

/* A type of the standard library by its plain name, unless the file has its own of that name. */
static AstType *library_type(Mac *m, const char *name, SrcLoc loc) {
    StrView sv = sv_from_cstr(name);
    return find_decls(m, sv).types == 0 ? ds_named_type(m->c, sv, NULL, 0, loc) : NULL;
}

bool mac_declares_type(const Mac *m, const char *name) {
    return find_decls(m, sv_from_cstr(name)).types > 0;
}

/* ---- Types of initial values ----
 *
 * A property with accessors needs its type written. Without an annotation it follows from the initial value, which is
 * the business of the type checker (DsFacts.expr_type). What literals and plain constructor calls give is certain. */

static bool same_name_type(const AstType *a, const AstType *b) {
    if (!a || !b || a->kind != b->kind) return false;
    if (a->kind == TYPE_ARRAY || a->kind == TYPE_OPTIONAL) return same_name_type(a->as.unary.inner, b->as.unary.inner);
    if (a->kind == TYPE_DICT) {
        return same_name_type(a->as.dict.key, b->as.dict.key) && same_name_type(a->as.dict.value, b->as.dict.value);
    }
    if (a->kind != TYPE_NAMED || a->as.named.generic_arg_count || b->as.named.generic_arg_count) return false;
    if ((a->as.named.base != NULL) != (b->as.named.base != NULL)) return false;
    if (a->as.named.base && !same_name_type(a->as.named.base, b->as.named.base)) return false;
    return sv_eq(a->as.named.name.name, b->as.named.name.name);
}

static AstType *literal_type(Mac *m, const char *name, const char *override, SrcLoc loc) {
    /* `typealias IntegerLiteralType = Double` changes what a literal is. */
    return find_decls(m, sv_from_cstr(override)).types == 0 ? library_type(m, name, loc) : NULL;
}

/* The type that the file declares once under this name, if it is not generic and `use` is inside of what holds it. */
static const AstDecl *own_plain_type(Mac *m, StrView name) {
    DeclSearch s = find_decls(m, name);
    if (s.types != 1 || s.funcs > 0 || !is_nominal(s.type) || s.type->kind == DECL_PROTOCOL) return NULL;
    return s.type->as.type_decl.generics.param_count == 0 ? s.type : NULL;
}

static bool is_failable_init(const AstDecl *d) {
    return d->kind == DECL_INIT && d->as.func_decl.failable.len > 0;
}

typedef struct InitSearch {
    StrView type;
    bool failable;
} InitSearch;

static DsWalk search_failable(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    InitSearch *s = (InitSearch *)ctx;
    const AstDecl *d = *slot;
    if (!is_type_decl(d)) return DS_GO;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        if (d->as.type_decl.members[i] && is_failable_init(d->as.type_decl.members[i])) s->failable = true;
        if (d->as.type_decl.members[i] && d->as.type_decl.members[i]->kind == DECL_IF_CONFIG) s->failable = true;
    }
    return DS_GO;
}

/* Might `Name(...)` give an optional? An enum with a raw type has such an initializer without one being written. */
static bool may_be_failable(Mac *m, const AstDecl *type) {
    if (type->kind == DECL_ENUM) return true;
    InitSearch s = { .type = type->as.type_decl.name.name };
    DsVisitor v = { .ctx = &s, .decl = search_failable };
    ds_walk_file(&v, m->sf);
    return s.failable;
}

static bool enum_has_plain_case(const AstDecl *d, StrView name) {
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *c = d->as.type_decl.members[i];
        if (!c || c->kind != DECL_ENUM_CASE) continue;
        for (uint32_t j = 0; j < c->as.enum_case.elem_count; j++) {
            const AstEnumCaseElem *e = &c->as.enum_case.elems[j];
            if (sv_eq(e->name.name, name) && !e->has_assoc_params) return true;
        }
    }
    return false;
}

static AstType *initial_type(Mac *m, const AstExpr *e);

static AstType *elements_type(Mac *m, AstExpr *const *elems, uint32_t count) {
    AstType *first = count > 0 ? initial_type(m, elems[0]) : NULL;
    for (uint32_t i = 1; first && i < count; i++) {
        if (!same_name_type(first, initial_type(m, elems[i]))) return NULL;
    }
    return first && same_name_type(first, first) ? first : NULL;
}

static AstType *dict_type(Mac *m, const AstExpr *e) {
    AstType *key = NULL, *value = NULL;
    for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
        AstType *k = initial_type(m, e->as.dict.elems[i].key), *v = initial_type(m, e->as.dict.elems[i].value);
        if (!same_name_type(k, k) || !same_name_type(v, v)) return NULL;
        if (key && (!same_name_type(k, key) || !same_name_type(v, value))) return NULL;
        key = k;
        value = v;
    }
    if (!key) return NULL;
    AstType *t = ds_unary_type(m->c, TYPE_DICT, NULL, e->loc);
    t->as.dict.key = key;
    t->as.dict.value = value;
    return t;
}

/* `[Int]()` and `Name(...)`. */
static AstType *constructed_type(Mac *m, const AstExpr *e) {
    const AstExpr *callee = e->as.call.callee;
    if (callee->kind == EXPR_IDENT) {
        const AstDecl *own = own_plain_type(m, callee->as.ident.name);
        if (!own || own->kind == DECL_ENUM || may_be_failable(m, own)) return NULL;
        return ds_named_type(m->c, callee->as.ident.name, NULL, 0, e->loc);
    }
    if (callee->kind == EXPR_ARRAY && callee->as.array.elem_count == 1 && e->as.call.trailer_count == 0) {
        const AstExpr *elem = callee->as.array.elems[0];
        if (elem->kind != EXPR_IDENT || e->as.call.arg_count > 0) return NULL;
        AstType *inner = ds_named_type(m->c, elem->as.ident.name, NULL, 0, e->loc);
        return ds_unary_type(m->c, TYPE_ARRAY, inner, e->loc);
    }
    return NULL;
}

static AstType *initial_type(Mac *m, const AstExpr *e) {
    const DsFacts *f = m->c->facts;
    AstType *known = f->expr_type ? f->expr_type(f->ctx, e) : NULL;
    if (known) return known;
    switch (e->kind) {
        case EXPR_INT: return literal_type(m, "Int", "IntegerLiteralType", e->loc);
        case EXPR_FLOAT: return literal_type(m, "Double", "FloatLiteralType", e->loc);
        case EXPR_BOOL: return literal_type(m, "Bool", "BooleanLiteralType", e->loc);
        case EXPR_STRING: case EXPR_STRING_INTERP: return literal_type(m, "String", "StringLiteralType", e->loc);
        case EXPR_PREFIX: {
            const AstExpr *inner = e->as.op_expr.rhs ? e->as.op_expr.rhs : e->as.op_expr.lhs;
            bool number = inner && (inner->kind == EXPR_INT || inner->kind == EXPR_FLOAT);
            return number && sv_eq_cstr(e->as.op_expr.op, "-") ? initial_type(m, inner) : NULL;
        }
        case EXPR_ARRAY: {
            AstType *t = elements_type(m, e->as.array.elems, e->as.array.elem_count);
            return t ? ds_unary_type(m->c, TYPE_ARRAY, t, e->loc) : NULL;
        }
        case EXPR_DICT: return dict_type(m, e);
        case EXPR_CAST: return sv_eq_cstr(e->as.cast.op, "as") ? e->as.cast.type : NULL;
        case EXPR_CALL: return constructed_type(m, e);
        case EXPR_MEMBER: {
            const AstExpr *base = e->as.member.base;
            const AstDecl *own = base && base->kind == EXPR_IDENT ? own_plain_type(m, base->as.ident.name) : NULL;
            if (!own || own->kind != DECL_ENUM || !enum_has_plain_case(own, e->as.member.member.name)) return NULL;
            return ds_named_type(m->c, base->as.ident.name, NULL, 0, e->loc);
        }
        case EXPR_TUPLE: /* parentheses */
            if (e->as.tuple.elem_count != 1 || e->as.tuple.elems[0].label.len > 0) return NULL;
            return initial_type(m, e->as.tuple.elems[0].value);
        default: return NULL;
    }
}

typedef struct TypeCheck {
    Mac *m;
    bool incomplete;
} TypeCheck;

/* `_`, `some P`, and a generic type whose arguments are left to be inferred. */
static DsWalk check_complete(void *ctx, AstType **slot, const DsScope *scope) {
    (void)scope;
    TypeCheck *k = (TypeCheck *)ctx;
    const AstType *t = *slot;
    if (t->kind == TYPE_OPAQUE || t->kind == TYPE_ERROR) k->incomplete = true;
    if (t->kind != TYPE_NAMED || t->as.named.generic_arg_count > 0) return k->incomplete ? DS_STOP : DS_GO;
    static const char *const k_generic[] = { "_", "Array", "Dictionary", "Set", "Optional", "Result", "Range",
                                             "ClosedRange", "ContiguousArray", "ArraySlice", "CollectionOfOne" };
    StrView name = t->as.named.name.name;
    DeclSearch own = find_decls(k->m, name);
    for (size_t i = 0; own.types == 0 && i < sizeof(k_generic) / sizeof(k_generic[0]); i++) {
        k->incomplete |= sv_eq_cstr(name, k_generic[i]);
    }
    if (own.types > 0 && is_nominal(own.type)) k->incomplete |= own.type->as.type_decl.generics.param_count > 0;
    return k->incomplete ? DS_STOP : DS_GO;
}

static bool is_complete_type(Mac *m, AstType *t) {
    /* types are walked as the annotation of a variable */
    TypeCheck k = { .m = m };
    DsVisitor v = { .ctx = &k, .type = check_complete };
    AstDecl *d = ds_var(m->c, true, sv_from_cstr("x"), t, NULL, t->loc);
    ds_walk_decl(&v, &d, NULL);
    return !k.incomplete;
}

/* The full type of a property: as annotated, or of its initial value. False after a refusal. NULL: later stages take it
 * from the initial value. */
static bool property_type(Mac *m, AstType *annotation, const AstExpr *init, SrcLoc loc, AstType **out) {
    *out = annotation;
    if (annotation && is_complete_type(m, annotation)) return true;
    /* `Set = [1]`: the annotation says what the literal is, so only a type checker can tell. */
    const DsFacts *f = m->c->facts;
    AstType *t = !init ? NULL : !annotation ? initial_type(m, init) : f->expr_type ? f->expr_type(f->ctx, init) : NULL;
    if (t && annotation && t->kind == TYPE_ARRAY) t = NULL; /* looked at the literal alone */
    *out = t && is_complete_type(m, t) ? t : NULL;
    if (*out || (init && !annotation && f->infers_types)) return true;
    return mac_refuse(m, loc, annotation
           ? "a macro gives this property accessors, and its annotation is not a complete type"
           : "a macro gives this property accessors, so the type of its initial value must be known");
}

AstType *mac_property_type(Mac *m, AstType *annotation, const AstExpr *init, SrcLoc loc) {
    AstType *type;
    if (property_type(m, annotation, init, loc, &type) && !type) {
        mac_refuse(m, loc, "a macro repeats the type of this property, so that of its initial value must be known");
    }
    return type;
}

/* ---- Macros on properties ---- */

/* `var name: T = init`, one name, no accessors. */
typedef struct Prop {
    AstDecl *decl;
    AstPatternBinding *binding;
    const AstIdent *name;
    const AstAttr *attr;
    SrcLoc loc;
} Prop;

static bool simple_property(Mac *m, AstDecl *d, const AstAttr *attr, Prop *p) {
    if (d->kind != DECL_VAR) return mac_refuse_name(m, attr->loc, "only a 'var' can have the attribute", attr->name);
    const AstPatternBinding *b = &d->as.var_decl.bindings[0];
    if (d->as.var_decl.binding_count != 1 || !b->pattern || b->pattern->kind != PAT_IDENT) {
        return mac_refuse_name(m, attr->loc, "a macro applies to a single name only:", attr->name);
    }
    if (b->has_accessor_block || b->accessor_count > 0) {
        return mac_refuse_name(m, attr->loc, "the property has accessors or observers besides", attr->name);
    }
    if (d->mods & (MOD_LAZY | MOD_WEAK | MOD_UNOWNED | MOD_UNOWNED_SAFE | MOD_UNOWNED_UNSAFE | MOD_OVERRIDE)) {
        return mac_refuse_name(m, attr->loc, "'lazy', 'weak', 'unowned' or 'override' together with", attr->name);
    }
    *p = (Prop){ .decl = d, .binding = &d->as.var_decl.bindings[0], .name = &b->pattern->as.ident, .attr = attr,
                 .loc = attr->loc };
    return true;
}

/* The property without its macro and with the accessors; the declaration itself stays as it is. */
static bool push_accessor_property(Mac *m, const Prop *p, AstType *type, AstExpr *init, Text *accessors, DsVec *out) {
    AstDecl *d = ARENA_ALLOC(m->c->arena, AstDecl);
    *d = *p->decl;
    d->attrs = mac_without_attr(m, d->attrs, p->attr);
    AstPatternBinding *b = ARENA_ALLOC(m->c->arena, AstPatternBinding);
    *b = *p->binding;
    b->type = type;
    b->init = init;
    d->as.var_decl.bindings = b;
    if (!mac_set_accessors(m, b, accessors, p->loc)) return false;
    ds_push(m->c, out, d);
    return true;
}

/* A type with a macro or a wrapper of its own besides this one: their order matters. */
static bool has_other_custom_attr(Mac *m, const AstDecl *d, const AstAttr *attr) {
    const DsFacts *f = m->c->facts;
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        const AstAttr *a = &d->attrs.items[i];
        if (a != attr && !(f->plain_attr && f->plain_attr(f->ctx, a))) return true;
    }
    return false;
}

/* The value that a wrapper macro starts with: its argument, or the initial value of the property. */
static bool initial_value(Mac *m, const Prop *p, AstExpr **init) {
    AstCallArg *args;
    uint32_t count;
    *init = p->binding->init;
    if (!ds_parse_attr_args(m->c, p->attr, &args, &count)) {
        return mac_refuse_name(m, p->loc, "the arguments cannot be parsed of", p->attr->name);
    }
    if (count == 0) return true;
    if (count != 1 || !sv_eq_cstr(args[0].label, "initialValue")) {
        return mac_refuse_name(m, p->loc, "unknown arguments of", p->attr->name);
    }
    if (p->binding->init) return mac_refuse_name(m, p->loc, "two initial values with", p->attr->name);
    if (!p->binding->type) return mac_refuse_name(m, p->loc, "a type annotation is missing besides", p->attr->name);
    if (is_optional_type(p->binding->type)) {
        return mac_refuse_name(m, p->loc, "an optional starts as nil, so it takes no argument of", p->attr->name);
    }
    *init = args[0].value;
    return true;
}

/* A name for the parameter of an `init` accessor that `e`, which is used in its body, does not mention. */
static const char *initial_value_name(Mac *m, AstExpr *e) {
    const char *name = "initialValue";
    while (mentions(e, name)) name = mac_format(m, "%s_", name);
    return name;
}

/* The macro writes `nonmutating` in classes too, where source may not. */
static const char *setter_modifier(AstDeclKind owner) {
    return owner == DECL_CLASS || owner == DECL_ACTOR ? "" : "nonmutating ";
}

/* `$x`. Where the type is left to later stages the text has a mark in its place, since a computed property is written
 * with one: `forget_projected_type` takes it out again. */
static void put_projected(Mac *m, Text *t, const Prop *p, const char *stat, AstType *value) {
    mac_put(t, "%s%svar " DOLLAR "%v: ", access_text(p->decl->mods), stat, p->name->name);
    if (value) mac_put(t, "SwiftUICore.Binding<%t>", value);
    else mac_put(t, "%t", ds_named_type(m->c, sv_from_cstr("_"), NULL, 0, p->loc));
}
static void forget_projected_type(AstDecl *projected, const AstType *value) {
    if (!value) projected->as.var_decl.bindings[0].type = NULL;
}

/* `@State var x: T = v`, in the form for all but private properties. The value is made at once. */
static bool expand_eager_state(Mac *m, const Prop *p, AstDeclKind owner, AstExpr *init, AstType *type, DsVec *out) {
    const bool is_static = p->decl->mods & (MOD_STATIC | MOD_CLASS);
    const char *stat = is_static ? "static " : "";
    const AstIdent under = { .name = sv_from_cstr(mac_format(m, "_%.*s", (int)p->name->name.len, p->name->name.ptr)) };
    AstType *value = without_iuo(m, type);
    Text t = { .c = m->c };
    mac_begin_members(&t, owner);
    if (owner == DECL_STRUCT) mac_put(&t, "private ");
    if (init) {
        mac_put(&t, "%svar %n = SwiftUICore.State", stat, &under);
        if (p->binding->type) mac_put(&t, "<%t>", value);
        mac_put(&t, "(initialValue: %e)\n", init);
    } else {
        mac_put(&t, "%svar %n: SwiftUICore.State<%t>\n", stat, &under, value);
    }
    put_projected(m, &t, p, stat, value);
    mac_put(&t, " { get { %n.projectedValue } }", &under);
    const uint32_t first = out->count;
    if (!mac_end_members(m, &t, p->loc, out)) return false;
    forget_projected_type((AstDecl *)out->items[first + 1], value);
    Text a = { .c = m->c };
    if (!is_static) {
        mac_put(&a, "@storageRestrictions(initializes: %n) init(initialValue) { "
                "%n = SwiftUICore.State(initialValue: initialValue) }\n", &under, &under);
    }
    mac_put(&a, "get { %n.wrappedValue }\n%sset { %n.wrappedValue = newValue }", &under,
        is_static ? "" : setter_modifier(owner), &under);
    /* The nil that a `T?` starts with by itself stays unwritten: a caller that leaves it out passes nil, and calls no function. */
    const bool starts_as_nil = is_optional_type(p->binding->type) && !p->binding->init;
    AstExpr *own_init = is_static || !init || starts_as_nil ? NULL : ds_clone_expr(m->c, init);
    return push_accessor_property(m, p, type, own_init, &a, out);
}

/* The closure that makes the initial value of a private property when it is first needed. */
static void put_state_thunk(Text *t, const Prop *p, AstExpr *init, AstType *value) {
    if (p->binding->type) {
        mac_put(t, "SwiftUICore.State._makeStorage(({\nlet value: %t = %e\nreturn value\n}))", value, init);
    } else {
        mac_put(t, "SwiftUICore.State._makeStorage({ %e })", init);
    }
}

/* `@State private var x: T = v`. The value is made late: `__x` holds a closure, and `_x` is there for initializers
 * that assign a whole `State`. The reference compiler keeps what `init` does with nil in a static property. */
static bool expand_lazy_state(Mac *m, const Prop *p, AstDeclKind owner, AstExpr *init, AstType *type, DsVec *out) {
    const char *priv = owner == DECL_STRUCT ? "private " : "", *param = initial_value_name(m, init);
    const StrView n = p->name->name;
    AstType *value = without_iuo(m, type);
    Text t = { .c = m->c };
    mac_begin_members(&t, owner);
    mac_put(&t, "%svar __%v = ", priv, n);
    put_state_thunk(&t, p, init, value);
    AstType *of_state = value ? value : ds_named_type(m->c, sv_from_cstr("_"), NULL, 0, p->loc);
    mac_put(&t, "\n%svar _%v: SwiftUICore.State<%t>! = ds_nil_state\n", priv, n, of_state);
    put_projected(m, &t, p, "", value);
    mac_put(&t, " { get { __%v.projectedValue } }", n);
    const uint32_t first = out->count;
    if (!mac_end_members(m, &t, p->loc, out)) return false;
    forget_projected_type((AstDecl *)out->items[first + 2], value);

    Text nil = { .c = m->c };
    mac_put(&nil, "let x = SwiftUICore._stateNil(of: { SwiftUICore.State");
    if (p->binding->type) mac_put(&nil, "<%t>", value);
    mac_put(&nil, "(initialValue: %e) })\n", init);
    AstDecl **decls;
    uint32_t count;
    if (!mac_parse(m, &nil, p->loc, &decls, &count)) return false;
    AstPatternBinding *storage = &((AstDecl *)out->items[first + 1])->as.var_decl.bindings[0];
    storage->init = decls[0]->as.var_decl.bindings[0].init;

    Text s = { .c = m->c };
    mac_put(&s, "@storageRestrictions(initializes: __%v) init(%s) {\nif %s == nil {\n__%v = ", n, param, param, n);
    put_state_thunk(&s, p, init, value);
    mac_put(&s, "\n} else {\n__%v = SwiftUICore.State._makeStorage(initialValue: %s.wrappedValue)\n}\n}\n", n, param);
    mac_put(&s, "get { SwiftUICore.State(initialValue: __%v.wrappedValue) }\n", n);
    mac_put(&s, "set {\nif newValue != nil {\n"
            "__%v = SwiftUICore.State._makeStorage(initialValue: newValue.wrappedValue)\n}\n}", n);
    if (!mac_set_accessors(m, storage, &s, p->loc)) return false;
    /* The first of the two is the value as it stands at the property. */
    storage->accessors[0].body[0]->as.if_stmt.then_body[0]->as.expr->as.op_expr.is_initial = true;

    Text a = { .c = m->c };
    const bool starts_as_nil = is_optional_type(p->binding->type) && !p->binding->init;
    if (starts_as_nil) {
        mac_put(&a, "@storageRestrictions(initializes: __%v) init(initialValue) { "
                "__%v = SwiftUICore.State._makeStorage(initialValue: initialValue) }\n", n, n);
    }
    mac_put(&a, "get { __%v.wrappedValue }\n%sset { __%v.wrappedValue = newValue }", n, setter_modifier(owner), n);
    return push_accessor_property(m, p, type, NULL, &a, out);
}

static bool expand_state(Mac *m, const AstDecl *owner, AstDecl *d, const AstAttr *attr, DsVec *out) {
    Prop p;
    AstExpr *init;
    if (!simple_property(m, d, attr, &p)) return false;
    if (!owner) return mac_refuse(m, attr->loc, "'@State' outside of a type");
    if (m->c->facts->type_into_value) m->c->facts->type_into_value(m->c->facts->ctx, owner, p.binding);
    if (attr->name.ptr[attr->name.len - 1] == '>') return mac_refuse(m, attr->loc, "'@State' with generic arguments");
    if (has_other_custom_attr(m, d, attr)) {
        return mac_refuse(m, attr->loc, "'@State' together with another custom attribute");
    }
    if (!initial_value(m, &p, &init)) return false;
    if (!init && is_optional_type(p.binding->type)) init = ds_nil(m->c, p.loc);
    if (!init && !p.binding->type) return mac_refuse(m, attr->loc, "'@State' without a type and an initial value");
    AstType *type;
    if (!property_type(m, p.binding->type, init, p.loc, &type)) return false;
    const bool is_private = d->mods & (MOD_PRIVATE | MOD_FILEPRIVATE), is_static = d->mods & (MOD_STATIC | MOD_CLASS);
    if (is_private && init && !is_static) return expand_lazy_state(m, &p, owner->kind, init, type, out);
    return expand_eager_state(m, &p, owner->kind, init, type, out);
}

/* `@TaskLocal static var x: T = v`, or a global variable. */
static bool expand_task_local(Mac *m, const AstDecl *owner, AstDecl *d, const AstAttr *attr, DsVec *out) {
    Prop p;
    if (!simple_property(m, d, attr, &p)) return false;
    if (attr->has_args) return mac_refuse(m, attr->loc, "'@TaskLocal' has no arguments");
    if (has_other_custom_attr(m, d, attr)) {
        return mac_refuse(m, attr->loc, "'@TaskLocal' together with another custom attribute");
    }
    if (owner && !(d->mods & MOD_STATIC)) return mac_refuse(m, attr->loc, "'@TaskLocal' needs a static property");
    if (p.name->backticked) return mac_refuse(m, attr->loc, "'@TaskLocal' on a name in backticks");
    if (d->mods & (MOD_PRIVATE_SET | MOD_FILEPRIV_SET | MOD_INTERNAL_SET | MOD_PACKAGE_SET | MOD_PUBLIC_SET)) {
        return mac_refuse(m, attr->loc, "'@TaskLocal' makes the property read-only, so its setter has no access level");
    }
    if (find_decls(m, sv_from_cstr("TaskLocal")).types > 0) {
        return mac_refuse(m, attr->loc, "'@TaskLocal' in a file that declares a type 'TaskLocal'");
    }
    if (m->c->facts->type_into_value) m->c->facts->type_into_value(m->c->facts->ctx, owner, p.binding);
    AstExpr *init = p.binding->init;
    if (!init && is_optional_type(p.binding->type)) init = ds_nil(m->c, p.loc);
    if (!init) return mac_refuse(m, attr->loc, "'@TaskLocal' needs an initial value or an optional type");
    AstType *type;
    if (!property_type(m, p.binding->type, init, p.loc, &type)) return false;
    Text t = { .c = m->c };
    if (owner) mac_begin_members(&t, owner->kind);
    mac_put(&t, "%snonisolated %slet " DOLLAR "%v", access_text(d->mods), owner ? "static " : "", p.name->name);
    if (p.binding->type) mac_put(&t, ": TaskLocal<%t>", without_iuo(m, type));
    mac_put(&t, " = TaskLocal(wrappedValue: %e)\n", init);
    if (owner) {
        if (!mac_end_members(m, &t, p.loc, out)) return false;
    } else {
        AstDecl **decls;
        uint32_t count;
        if (!mac_parse(m, &t, p.loc, &decls, &count)) return false;
        for (uint32_t i = 0; i < count; i++) ds_push(m->c, out, decls[i]);
    }
    Text a = { .c = m->c };
    mac_put(&a, "get { " DOLLAR "%v.get() }", p.name->name);
    return push_accessor_property(m, &p, type, NULL, &a, out);
}

/* Text of the arguments of a call, without the parentheses. */
static void put_args(Text *t, const AstCallArg *args, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (i > 0) mac_put(t, ", ");
        if (args[i].label.len > 0) mac_put(t, "%v: ", args[i].label);
        mac_put(t, "%e", args[i].value);
    }
}

static bool expand_pounds(Mac *m, AstExpr **slot);

/* The arguments of an attribute, with the macros in them expanded. */
static bool attr_args(Mac *m, const AstAttr *attr, AstCallArg **args, uint32_t *count) {
    if (!ds_parse_attr_args(m->c, attr, args, count)) {
        return mac_refuse_name(m, attr->loc, "the arguments cannot be parsed of", attr->name);
    }
    for (uint32_t i = 0; i < *count; i++) {
        if (!expand_pounds(m, &(*args)[i].value)) return false;
    }
    return true;
}

static bool expand_query(Mac *m, const AstDecl *owner, AstDecl *d, const AstAttr *attr, DsVec *out) {
    Prop p;
    AstCallArg *args;
    uint32_t count;
    if (!simple_property(m, d, attr, &p)) return false;
    if (!owner) return mac_refuse(m, attr->loc, "'@Query' outside of a type");
    if (has_other_custom_attr(m, d, attr)) {
        return mac_refuse(m, attr->loc, "'@Query' together with another custom attribute");
    }
    if (d->mods & (MOD_STATIC | MOD_CLASS)) return mac_refuse(m, attr->loc, "'@Query' on a static property");
    if (p.binding->init) return mac_refuse(m, attr->loc, "'@Query' on a property with an initial value");
    if (!p.binding->type || p.binding->type->kind != TYPE_ARRAY || !is_complete_type(m, p.binding->type)) {
        return mac_refuse(m, attr->loc, "'@Query' needs the annotation '[Element]'");
    }
    if (p.name->backticked) return mac_refuse(m, attr->loc, "'@Query' on a name in backticks");
    if (!attr_args(m, attr, &args, &count)) return false;
    for (uint32_t i = 0; i < count; i++) {
        if (sv_starts_with_cstr(args[i].label, "section")) return mac_refuse(m, attr->loc, "'@Query' with sections");
    }
    Text t = { .c = m->c };
    mac_begin_members(&t, owner->kind);
    mac_put(&t, "private(set) var _%v: SwiftData.Query<%t.Element, %t> = .init(", p.name->name, p.binding->type,
        p.binding->type);
    put_args(&t, args, count);
    mac_put(&t, ")");
    if (!mac_end_members(m, &t, p.loc, out)) return false;
    Text a = { .c = m->c };
    mac_put(&a, "get { _%v.wrappedValue }", p.name->name);
    return push_accessor_property(m, &p, p.binding->type, NULL, &a, out);
}

/* ---- Predicates ----
 *
 * `#Predicate<T> { x in x.a == 1 }` builds the closure's value from calls of `PredicateExpressions.build_...`. The
 * macro of the reference compiler works on the syntax alone, like this, and rejects everything not listed here. */

typedef struct Pred {
    Mac *m;
    bool ok;
} Pred;

static AstExpr *pred_expr(Pred *p, AstExpr *e);

static AstExpr *pred_refuse(Pred *p, SrcLoc loc, const char *why) {
    if (p->ok) mac_refuse(p->m, loc, why);
    p->ok = false;
    return ds_nil(p->m->c, loc);
}

static AstExpr *pred_callee(Pred *p, const char *name, SrcLoc loc) {
    return ds_member(p->m->c, ds_ident(p->m->c, sv_from_cstr("PredicateExpressions"), loc), name, loc);
}

static AstExpr *pred_build(Pred *p, const char *name, const char *const *labels, AstExpr *const *args, uint32_t count,
                           SrcLoc loc) {
    return ds_call(p->m->c, pred_callee(p, name, loc), labels, args, count, loc);
}

static AstExpr *pred_build1(Pred *p, const char *name, AstExpr *arg, SrcLoc loc) {
    return pred_build(p, name, NULL, &arg, 1, loc);
}

/* Names count as well: `[a, 1]` is taken as a whole. */
static bool is_plain_literal(const AstExpr *e) {
    switch (e->kind) {
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_BOOL: case EXPR_IDENT: return true;
        case EXPR_ARRAY:
            for (uint32_t i = 0; i < e->as.array.elem_count; i++) {
                if (!is_plain_literal(e->as.array.elems[i])) return false;
            }
            return true;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
                const AstDictElem *d = &e->as.dict.elems[i];
                if (!is_plain_literal(d->key) || !is_plain_literal(d->value)) return false;
            }
            return true;
        default: return false;
    }
}

static AstExpr *pred_binary(Pred *p, AstExpr *e) {
    static const struct { const char *op, *build, *kind; } k_ops[] = {
        { "==", "build_Equal", NULL }, { "!=", "build_NotEqual", NULL },
        { "<", "build_Comparison", "lessThan" }, { "<=", "build_Comparison", "lessThanOrEqual" },
        { ">", "build_Comparison", "greaterThan" }, { ">=", "build_Comparison", "greaterThanOrEqual" },
        { "&&", "build_Conjunction", NULL }, { "||", "build_Disjunction", NULL },
        { "+", "build_Arithmetic", "add" }, { "-", "build_Arithmetic", "subtract" },
        { "*", "build_Arithmetic", "multiply" }, { "/", "build_Division", NULL }, { "%", "build_Remainder", NULL },
        { "??", "build_NilCoalesce", NULL }, { "...", "build_ClosedRange", "" }, { "..<", "build_Range", "" },
    };
    static const char *const k_sides[] = { "lhs", "rhs", "op" }, *const k_bounds[] = { "lower", "upper" };
    if (e->fold_error) return pred_refuse(p, e->loc, "the order of the operators in a predicate is open");
    for (size_t i = 0; i < sizeof(k_ops) / sizeof(k_ops[0]); i++) {
        if (!sv_eq_cstr(e->as.op_expr.op, k_ops[i].op)) continue;
        AstExpr *args[3] = { pred_expr(p, e->as.op_expr.lhs), pred_expr(p, e->as.op_expr.rhs), NULL };
        const bool is_range = k_ops[i].kind && !*k_ops[i].kind;
        uint32_t count = 2;
        if (k_ops[i].kind && !is_range) {
            args[count] = ds_expr(p->m->c, EXPR_IMPLICIT_MEMBER, e->loc);
            args[count++]->as.ident = ds_id(sv_from_cstr(k_ops[i].kind), e->loc);
        }
        return pred_build(p, k_ops[i].build, is_range ? k_bounds : k_sides, args, count, e->loc);
    }
    return pred_refuse(p, e->loc, mac_format(p->m, "the operator '%.*s' is not supported in a predicate",
                                              (int)e->as.op_expr.op.len, e->as.op_expr.op.ptr));
}

/* `TypeCheck<_, T>(x)` */
static AstExpr *pred_cast(Pred *p, AstExpr *e) {
    DsCtx *c = p->m->c;
    const char *name = sv_eq_cstr(e->as.cast.op, "is") ? "TypeCheck"
                       : sv_eq_cstr(e->as.cast.op, "as?") ? "ConditionalCast" : "ForceCast";
    AstExpr *s = ds_expr(c, EXPR_SPECIALIZE, e->loc);
    s->as.specialize.base = pred_callee(p, name, e->loc);
    s->as.specialize.type_args = ARENA_ALLOC_N(c->arena, AstType *, 2);
    s->as.specialize.type_args[0] = ds_named_type(c, sv_from_cstr("_"), NULL, 0, e->loc);
    s->as.specialize.type_args[1] = e->as.cast.type;
    s->as.specialize.type_arg_count = 2;
    return ds_call1(c, s, NULL, pred_expr(p, e->as.cast.expr), e->loc);
}

/* The `?` that is applied last in `a?.b?.c(d)`, or NULL. *other is set if an index, `!` or `)` follows it. */
static AstExpr **last_chain(AstExpr **slot, bool *other) {
    for (;;) {
        AstExpr *e = *slot;
        switch (e->kind) {
            case EXPR_OPTIONAL_CHAIN: return slot;
            case EXPR_MEMBER:
                if (!e->as.member.base) return NULL;
                slot = &e->as.member.base;
                break;
            case EXPR_CALL: slot = &e->as.call.callee; break;
            case EXPR_SUBSCRIPT: slot = &e->as.call.callee; *other = true; break;
            case EXPR_FORCE_UNWRAP: slot = &e->as.unary.inner; *other = true; break;
            case EXPR_TUPLE:
                if (e->as.tuple.elem_count != 1) return NULL;
                slot = &e->as.tuple.elems[0].value;
                *other = true;
                break;
            default: return NULL;
        }
    }
}

/* `x?.rest` as `build_flatMap(x) { $0.rest }`, or NULL if `e` is no such chain. */
static AstExpr *pred_chain(Pred *p, AstExpr *e) {
    bool other = false;
    AstExpr **chain = e->kind == EXPR_TUPLE ? NULL : last_chain(&e, &other);
    if (!chain) return NULL;
    if (other) return pred_refuse(p, e->loc, "an index, '!' or ')' after '?' in a predicate");
    if (mentions(e, "$0")) {
        /* `$0?.a` is fine, but behind the `?` the name means something else */
        AstExpr *base = (*chain)->as.unary.inner, *hole = ds_nil(p->m->c, e->loc);
        (*chain)->as.unary.inner = hole;
        const bool clash = mentions(e, "$0");
        (*chain)->as.unary.inner = base;
        if (clash) return pred_refuse(p, e->loc, "'$0' behind '?' in a predicate");
    }
    DsCtx *c = p->m->c;
    AstExpr *base = pred_expr(p, (*chain)->as.unary.inner);
    *chain = ds_ident(c, sv_from_cstr("$0"), e->loc);
    AstStmt **body = ARENA_ALLOC(c->arena, AstStmt *);
    body[0] = ds_expr_stmt(c, pred_expr(p, e));
    AstExpr *call = pred_build1(p, "build_flatMap", base, e->loc);
    call->as.call.trailers = ARENA_ALLOC(c->arena, AstTrailingClosure);
    call->as.call.trailers[0] = (AstTrailingClosure){ .closure = ds_closure(c, body, 1, e->loc) };
    call->as.call.trailer_count = 1;
    return call;
}

static AstExpr *pred_closure(Pred *p, AstExpr *e);

static AstExpr *pred_arg(Pred *p, AstExpr *e) {
    return e->kind == EXPR_CLOSURE ? pred_closure(p, e) : pred_expr(p, e);
}

static AstExpr *pred_call(Pred *p, AstExpr *e) {
    static const char *const k_methods[] = {
        "contains", "allSatisfy", "filter", "starts", "min", "max", "flatMap", "localizedStandardContains",
        "localizedCompare", "caseInsensitiveCompare",
    };
    DsCtx *c = p->m->c;
    AstExpr *callee = e->as.call.callee;
    bool known = false;
    for (size_t i = 0; callee->kind == EXPR_MEMBER && i < sizeof(k_methods) / sizeof(k_methods[0]); i++) {
        known |= sv_eq_cstr(callee->as.member.member.name, k_methods[i]);
    }
    if (!known || !callee->as.member.base) return pred_refuse(p, e->loc, "this call is not supported in a predicate");
    const StrView method = callee->as.member.member.name;
    AstExpr *call = ds_expr(c, EXPR_CALL, e->loc);
    call->as.call.callee = pred_callee(p, mac_format(p->m, "build_%.*s", (int)method.len, method.ptr), e->loc);
    call->as.call.arg_count = e->as.call.arg_count + 1;
    call->as.call.args = ARENA_ALLOC_N(c->arena, AstCallArg, call->as.call.arg_count);
    call->as.call.args[0] = (AstCallArg){ .value = pred_expr(p, callee->as.member.base), .loc = e->loc };
    for (uint32_t i = 0; i < e->as.call.arg_count; i++) {
        call->as.call.args[i + 1] = e->as.call.args[i];
        call->as.call.args[i + 1].value = pred_arg(p, e->as.call.args[i].value);
    }
    call->as.call.trailer_count = e->as.call.trailer_count;
    call->as.call.trailers = ARENA_ALLOC_N(c->arena, AstTrailingClosure, e->as.call.trailer_count + 1);
    for (uint32_t i = 0; i < e->as.call.trailer_count; i++) {
        call->as.call.trailers[i] = e->as.call.trailers[i];
        call->as.call.trailers[i].closure = pred_arg(p, e->as.call.trailers[i].closure);
    }
    return call;
}

static AstExpr *pred_subscript(Pred *p, AstExpr *e) {
    const AstCallArg *a = e->as.call.args;
    const uint32_t count = e->as.call.arg_count;
    const bool with_default = count == 2 && sv_eq_cstr(a[1].label, "default");
    if ((count != 1 && !with_default) || a[0].label.len > 0 || e->as.call.trailer_count > 0) {
        return pred_refuse(p, e->loc, "this subscript is not supported in a predicate");
    }
    static const char *const k_labels[] = { NULL, NULL, "default" };
    AstExpr *args[3] = { pred_expr(p, e->as.call.callee), pred_expr(p, a[0].value), NULL };
    if (with_default) args[2] = pred_expr(p, a[1].value);
    return pred_build(p, "build_subscript", k_labels, args, count + 1, e->loc);
}

/* The value of a body: one expression, `return` of one, or an `if`. */
static AstExpr *pred_body(Pred *p, AstStmt *const *body, uint32_t count, SrcLoc loc);

static AstExpr *pred_else(Pred *p, const AstStmt *s) {
    AstStmt *else_if = s->as.if_stmt.else_if;
    if (else_if) return pred_body(p, &else_if, 1, s->loc);
    if (s->as.if_stmt.else_count == 0) return pred_refuse(p, s->loc, "an 'if' without 'else' in a predicate");
    return pred_body(p, s->as.if_stmt.else_body, s->as.if_stmt.else_count, s->loc);
}

/* `if let a = x, let b = y { A } else { B }` is
 * `build_NilCoalesce(lhs: build_flatMap(x) { a in build_flatMap(y) { b in A } }, rhs: B)`. */
static AstExpr *pred_if_let(Pred *p, const AstStmt *s) {
    DsCtx *c = p->m->c;
    AstExpr *value = pred_body(p, s->as.if_stmt.then_body, s->as.if_stmt.then_count, s->loc);
    for (uint32_t i = s->as.if_stmt.cond_count; i-- > 0;) {
        const AstCondition *cond = &s->as.if_stmt.conds[i];
        const AstPattern *pat = cond->pattern;
        if (pat && pat->kind == PAT_VALUE_BINDING) pat = pat->as.binding.inner;
        if (cond->is_var || cond->type || !pat || pat->kind != PAT_IDENT) {
            return pred_refuse(p, s->loc, "only 'if let name = value' is supported in a predicate");
        }
        AstStmt **body = ARENA_ALLOC(c->arena, AstStmt *);
        body[0] = ds_expr_stmt(c, value);
        AstExpr *closure = ds_closure(c, body, 1, s->loc);
        closure->as.closure.params = ARENA_ALLOC(c->arena, AstClosureParam);
        closure->as.closure.params[0] = (AstClosureParam){ .first_name = pat->as.ident };
        closure->as.closure.param_count = 1;
        AstExpr *from = cond->expr; /* none in `if let name` */
        if (!from) {
            from = ds_ident(c, pat->as.ident.name, s->loc);
            from->as.ident.backticked = pat->as.ident.backticked;
        }
        value = pred_build1(p, "build_flatMap", pred_expr(p, from), s->loc);
        value->as.call.trailers = ARENA_ALLOC(c->arena, AstTrailingClosure);
        value->as.call.trailers[0] = (AstTrailingClosure){ .closure = closure };
        value->as.call.trailer_count = 1;
    }
    static const char *const k_sides[] = { "lhs", "rhs" };
    AstExpr *args[2] = { value, pred_else(p, s) };
    return pred_build(p, "build_NilCoalesce", k_sides, args, 2, s->loc);
}

static AstExpr *pred_if(Pred *p, const AstStmt *s) {
    static const char *const k_sides[] = { "lhs", "rhs" };
    uint32_t lets = 0;
    for (uint32_t i = 0; i < s->as.if_stmt.cond_count; i++) {
        const AstCondition *cond = &s->as.if_stmt.conds[i];
        lets += cond->kind == COND_BINDING;
        if (cond->kind != COND_BINDING && cond->kind != COND_EXPR) {
            return pred_refuse(p, s->loc, "this condition is not supported in a predicate");
        }
    }
    if (lets > 0 && lets < s->as.if_stmt.cond_count) {
        return pred_refuse(p, s->loc, "optional bindings mixed with other conditions in a predicate");
    }
    if (lets > 0) return pred_if_let(p, s);
    AstExpr *cond = NULL;
    for (uint32_t i = 0; i < s->as.if_stmt.cond_count; i++) {
        AstExpr *pair[2] = { cond, pred_expr(p, s->as.if_stmt.conds[i].expr) };
        cond = cond ? pred_build(p, "build_Conjunction", k_sides, pair, 2, s->loc) : pair[1];
    }
    AstExpr *args[3] = { cond, NULL, NULL };
    args[1] = pred_body(p, s->as.if_stmt.then_body, s->as.if_stmt.then_count, s->loc);
    args[2] = pred_else(p, s);
    return cond ? pred_build(p, "build_Conditional", NULL, args, 3, s->loc) : pred_refuse(p, s->loc, "no condition");
}

static AstExpr *pred_body(Pred *p, AstStmt *const *body, uint32_t count, SrcLoc loc) {
    if (count != 1) return pred_refuse(p, loc, "a predicate has to be a single expression");
    const AstStmt *s = body[0];
    if ((s->kind == STMT_EXPR || s->kind == STMT_RETURN) && s->as.expr) return pred_expr(p, s->as.expr);
    if (s->kind == STMT_IF) return pred_if(p, s);
    return pred_refuse(p, loc, "a predicate has to be a single expression");
}

static AstExpr *pred_expr(Pred *p, AstExpr *e) {
    DsCtx *c = p->m->c;
    if (!p->ok) return e;
    AstExpr *chain = pred_chain(p, e);
    if (chain) return chain;
    switch (e->kind) {
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_STRING_INTERP: case EXPR_BOOL: case EXPR_IDENT:
        case EXPR_SELF:
            return pred_build1(p, "build_Arg", e, e->loc);
        case EXPR_NIL: return pred_build(p, "build_NilLiteral", NULL, NULL, 0, e->loc);
        case EXPR_ARRAY: case EXPR_DICT:
            if (is_plain_literal(e)) return pred_build1(p, "build_Arg", e, e->loc);
            return pred_refuse(p, e->loc, "a collection literal in a predicate, not only of literals and names");
        case EXPR_TUPLE: {
            const AstCallArg *a = e->as.tuple.elems;
            if (e->as.tuple.elem_count != 1 || a[0].label.len > 0) break;
            if (is_plain_literal(a[0].value)) {
                return pred_refuse(p, e->loc, "a literal or name in parentheses in a predicate");
            }
            return pred_expr(p, a[0].value);
        }
        case EXPR_MEMBER: {
            if (!e->as.member.base) break;
            static const char *const k_labels[] = { "root", "keyPath" };
            const AstIdent name = e->as.member.member;
            AstExpr *path = ds_expr(c, EXPR_KEYPATH, e->loc);
            Text raw = { .c = c };
            mac_put(&raw, ".%n", &name);
            path->as.keypath.path_raw = sv_make(raw.ptr, (uint32_t)raw.len);
            path->as.keypath.comps = ARENA_ALLOC(c->arena, AstKeyPathComp);
            path->as.keypath.comps[0] = (AstKeyPathComp){ .kind = KEYPATH_MEMBER, .loc = e->loc, .name = name };
            path->as.keypath.comp_count = 1;
            AstExpr *args[2] = { pred_expr(p, e->as.member.base), path };
            return pred_build(p, "build_KeyPath", k_labels, args, 2, e->loc);
        }
        case EXPR_FORCE_UNWRAP: return pred_build1(p, "build_ForcedUnwrap", pred_expr(p, e->as.unary.inner), e->loc);
        case EXPR_BINARY: return pred_binary(p, e);
        case EXPR_PREFIX: {
            AstExpr *inner = e->as.op_expr.rhs ? e->as.op_expr.rhs : e->as.op_expr.lhs;
            const bool minus = sv_eq_cstr(e->as.op_expr.op, "-");
            if (!minus && !sv_eq_cstr(e->as.op_expr.op, "!")) break;
            return pred_build1(p, minus ? "build_UnaryMinus" : "build_Negation", pred_expr(p, inner), e->loc);
        }
        case EXPR_TERNARY: {
            AstExpr *args[3] = { pred_expr(p, e->as.ternary.cond), pred_expr(p, e->as.ternary.then_expr),
                                 pred_expr(p, e->as.ternary.else_expr) };
            return pred_build(p, "build_Conditional", NULL, args, 3, e->loc);
        }
        case EXPR_CAST: return pred_cast(p, e);
        case EXPR_CALL: return pred_call(p, e);
        case EXPR_SUBSCRIPT: return pred_subscript(p, e);
        case EXPR_IF:
            if (e->as.stmt_expr.stmt && e->as.stmt_expr.stmt->kind == STMT_IF) return pred_if(p, e->as.stmt_expr.stmt);
            break;
        default: break;
    }
    return pred_refuse(p, e->loc, "this expression is not supported in a predicate");
}

/* `{ (x: T) in value }` as `{ (x: PredicateExpressions.Variable<T>) in built }` */
static AstExpr *pred_closure(Pred *p, AstExpr *e) {
    DsCtx *c = p->m->c;
    if (e->as.closure.is_async || e->as.closure.is_throws || e->as.closure.attrs.count > 0) {
        return pred_refuse(p, e->loc, "a predicate's closure with effects or attributes");
    }
    if (e->as.closure.capture_count > 0) return pred_refuse(p, e->loc, "a predicate's closure with a capture list");
    AstExpr *out = ds_expr(c, EXPR_CLOSURE, e->loc);
    out->as = e->as;
    out->as.closure.ret_type = NULL;
    out->as.closure.params = ARENA_ALLOC_N(c->arena, AstClosureParam, e->as.closure.param_count + 1);
    for (uint32_t i = 0; i < e->as.closure.param_count; i++) {
        AstClosureParam param = e->as.closure.params[i];
        if (param.is_variadic || param.attrs.count > 0) return pred_refuse(p, e->loc, "this parameter of a predicate");
        if (param.type) {
            AstType **arg = ARENA_ALLOC(c->arena, AstType *);
            arg[0] = param.type;
            param.type = ds_named_type(c, sv_from_cstr("Variable"), arg, 1, e->loc);
            param.type->as.named.base = ds_named_type(c, sv_from_cstr("PredicateExpressions"), NULL, 0, e->loc);
        }
        out->as.closure.params[i] = param;
    }
    AstStmt *const *body = e->as.closure.body;
    const bool returns = e->as.closure.body_count == 1 && body[0]->kind == STMT_RETURN;
    AstExpr *value = pred_body(p, body, e->as.closure.body_count, e->loc);
    out->as.closure.body = ARENA_ALLOC(c->arena, AstStmt *);
    out->as.closure.body[0] = returns ? ds_return(c, value, e->loc) : ds_expr_stmt(c, value);
    out->as.closure.body_count = 1;
    return out;
}

AstExpr *mac_predicate_closure(Mac *m, AstExpr *closure) {
    Pred p = { .m = m, .ok = true };
    AstExpr *out = pred_closure(&p, closure);
    return p.ok ? out : NULL;
}

/* ---- `#name` ---- */

/* The parser drops the types of `#name<A, B>`, so they are read from the source, where the closure or the arguments of
 * the use follow. False if they do not parse. */
static bool pound_type_args(Mac *m, StrView name, AstType ***args, uint32_t *count) {
    const char *from = name.ptr + name.len, *p = from;
    *args = NULL;
    *count = 0;
    while (*p == ' ' || *p == '\t' || *p == '\n') p++;
    if (*p != '<') return true;
    int depth = 0;
    const char *start = p;
    for (; *p && *p != '{'; p++) {
        if (*p == '<') depth++;
        else if (*p == '>' && p[-1] != '-' && --depth == 0) break;
    }
    if (*p != '>') return false;
    Text t = { .c = m->c };
    mac_put(&t, "typealias A = X%v\n", sv_make(start, (uint32_t)(p + 1 - start)));
    ParseResult result;
    SourceFile *sf = parse_source_file(m->c->arena, t.ptr, (uint32_t)t.len, &result);
    if (!sf || !result.ok || sf->decl_count != 1 || sf->decls[0]->kind != DECL_TYPEALIAS) return false;
    const AstType *x = sf->decls[0]->as.alias_decl.aliased_type;
    if (!x || x->kind != TYPE_NAMED || x->as.named.base) return false;
    *args = x->as.named.generic_args;
    *count = x->as.named.generic_arg_count;
    return true;
}

/* `Foundation.Predicate<T>({ ... })` */
static bool expand_predicate(Mac *m, AstExpr **slot, const char *type) {
    AstExpr *e = *slot;
    AstType **types;
    uint32_t count;
    if (e->as.pound.arg_count > 0 || e->as.pound.trailer_count != 1 ||
        e->as.pound.trailers[0].closure->kind != EXPR_CLOSURE) {
        return mac_refuse(m, e->loc, "a predicate needs a trailing closure");
    }
    if (!pound_type_args(m, e->as.pound.name, &types, &count)) {
        return mac_refuse(m, e->loc, "the generic arguments of a predicate cannot be parsed");
    }
    if (find_decls(m, sv_from_cstr("Foundation")).types || find_decls(m, sv_from_cstr("PredicateExpressions")).types) {
        return mac_refuse(m, e->loc, "a predicate in a file that declares a type 'Foundation' or 'PredicateExpressions'");
    }
    AstExpr *closure = mac_predicate_closure(m, ds_clone_expr(m->c, e->as.pound.trailers[0].closure));
    if (!closure) return false;
    AstExpr *callee = ds_member(m->c, ds_ident(m->c, sv_from_cstr("Foundation"), e->loc), type, e->loc);
    if (count > 0) {
        AstExpr *s = ds_expr(m->c, EXPR_SPECIALIZE, e->loc);
        s->as.specialize.base = callee;
        s->as.specialize.type_args = types;
        s->as.specialize.type_arg_count = count;
        callee = s;
    }
    *slot = ds_call1(m->c, callee, NULL, closure, e->loc);
    m->c->rewrites++;
    return true;
}

/* ---- What a name refers to ---- */

typedef struct Found {
    MacroId id;
    const char *why;
} Found;

static bool sv_among(StrView s, const char *const *names) {
    for (; *names; names++) {
        if (sv_eq_cstr(s, *names)) return true;
    }
    return false;
}

static const struct MacroImpl *impl_named(const char *type) {
    for (size_t i = 0; i < sizeof(k_impls) / sizeof(k_impls[0]); i++) {
        if (strcmp(k_impls[i].type, type) == 0) return &k_impls[i];
    }
    return NULL;
}

bool ds_expands_itself(const char *type) {
    /* The three that macro_expand.c expands; they are refused here only if it has left one. */
    static const char *const k_before[] = {"ObservationMacros.ObservableMacro", "SwiftUIMacros.EntryMacro", "SwiftMacros.OptionSetMacro"};
    for (size_t i = 0; i < sizeof(k_before) / sizeof(k_before[0]); i++) {
        if (strcmp(type, k_before[i]) == 0) return true;
    }
    const struct MacroImpl *k = impl_named(type);
    return k && k->id != MAC_REFUSED;
}

/* Overloads may have different implementations, as long as all of them are the same to this pass. */
static Found found_impls(Mac *m, const DsMacroImpls *impls) {
    Found found = {0};
    const Found missing = { MAC_REFUSED, "the declaration of the macro has no known implementation" };
    if (!impls->types || !impls->count) return missing;
    for (uint32_t i = 0; i < impls->count; i++) {
        if (!impls->types[i]) return missing;
        const struct MacroImpl *k = impl_named(impls->types[i]);
        if (!k) return (Found){ MAC_REFUSED, mac_format(m, "the macro implemented by '%s' is not known", impls->types[i]) };
        if (i > 0 && k->id != found.id) {
            return (Found){ MAC_REFUSED, "which one of several macros is meant depends on types, which are not known here" };
        }
        found = (Found){ k->id, k->why };
    }
    return found;
}

/* *none is set if no macro is found. */
static Found find_macro(Mac *m, const DsMacroUse *use, bool *none) {
    const DsFacts *f = m->c->facts;
    DsMacroImpls impls = {0};
    *none = false;
    if (f->macro_impl) {
        switch (f->macro_impl(f->ctx, use, &impls)) {
            case DS_MACRO_NONE: break;
            case DS_MACRO_UNKNOWN: return (Found){ MAC_REFUSED, impls.why ? impls.why : "which macro is meant is not known" };
            case DS_MACRO_KNOWN: return found_impls(m, &impls);
        }
    } else if (find_decls(m, use->name).macros > 0) {
        return (Found){ MAC_REFUSED, mac_format(m, "the program's own macro '%.*s' is not expanded", (int)use->name.len,
                                                 use->name.ptr) };
    }
    *none = true;
    return (Found){0};
}

/* The attribute's macro. MAC_NONE if it is known to be something else. */
static Found attr_macro(Mac *m, const AstAttr *attr) {
    const DsFacts *f = m->c->facts;
    const bool plain = f->plain_attr && f->plain_attr(f->ctx, attr);
    const AstType *t = ds_attr_type(m->c, attr);
    bool none = true;
    Found found = {0};
    const bool own_builder = (f->is_builder && f->is_builder(f->ctx, attr)) || (f->builder && f->builder(f->ctx, attr));
    if (plain || own_builder) return found;
    if (t) {
        const AstType *base = t->as.named.base;
        const bool simple = !base || (base->kind == TYPE_NAMED && !base->as.named.base);
        const StrView module = base && simple ? base->as.named.name.name : (StrView){0};
        const DsMacroUse use = { module, t->as.named.name.name, NULL, attr };
        if (simple) found = find_macro(m, &use, &none);
    }
    if (!none) return found; /* also if there is a wrapper of that name */
    if (f->wrapper && f->wrapper(f->ctx, attr)) return (Found){0};
    return (Found){ MAC_REFUSED, mac_format(m, "'%.*s' may be a macro: what it refers to is not known",
                                             (int)attr->name.len, attr->name.ptr) };
}

static bool is_language_pound(StrView name) {
    for (size_t i = 0; i < sizeof(k_language_pounds) / sizeof(k_language_pounds[0]); i++) {
        if (sv_eq_cstr(name, k_language_pounds[i])) return true;
    }
    return false;
}

DsMacroUse ds_macro_use(const AstExpr *pound) {
    StrView name = pound->as.pound.name, module = {0};
    if (name.len > 0 && name.ptr[0] == '#') name = sv_make(name.ptr + 1, name.len - 1);
    for (uint32_t i = 0; i + 1 < name.len; i++) {
        if (name.ptr[i] != ':' || name.ptr[i + 1] != ':') continue;
        module = sv_make(name.ptr, i);
        name = sv_make(name.ptr + i + 2, name.len - i - 2);
        break;
    }
    return (DsMacroUse){ module, name, pound, NULL };
}

static Found pound_macro(Mac *m, const AstExpr *e) {
    if (is_language_pound(e->as.pound.name)) return (Found){0};
    const DsMacroUse use = ds_macro_use(e);
    bool none;
    Found found = find_macro(m, &use, &none);
    if (!none) return found;
    return (Found){ MAC_REFUSED, mac_format(m, "'#%.*s' is not a macro that is known here", (int)use.name.len,
                                             use.name.ptr) };
}

/* `#bundle`. macro_expand.c, which has already run, writes `__dso_handle` for the `#dsohandle` in it. */
static bool expand_bundle(Mac *m, AstExpr **slot) {
    if ((*slot)->as.pound.arg_count > 0 || (*slot)->as.pound.trailer_count > 0) {
        return mac_refuse(m, (*slot)->loc, "'#bundle' has no arguments");
    }
    if (m->c->no_image_handle) {
        return mac_refuse(m, (*slot)->loc, "a macro that needs the handle of the image, #dsohandle, which has no declaration");
    }
    Text t = { .c = m->c };
    mac_put(&t, "let x = unsafe Bundle(_dsoHandle: __dso_handle) ?? .main\n");
    AstDecl **decls;
    uint32_t count;
    if (find_decls(m, sv_from_cstr("Bundle")).types > 0) {
        return mac_refuse(m, (*slot)->loc, "'#bundle' in a file that declares a type 'Bundle'");
    }
    if (!mac_parse(m, &t, (*slot)->loc, &decls, &count)) return false;
    AstExpr *paren = ds_expr(m->c, EXPR_TUPLE, (*slot)->loc); /* the use may be an operand */
    paren->as.tuple.elems = ARENA_ALLOC(m->c->arena, AstCallArg);
    paren->as.tuple.elems[0] = (AstCallArg){ .value = decls[0]->as.var_decl.bindings[0].init, .loc = (*slot)->loc };
    paren->as.tuple.elem_count = 1;
    *slot = paren;
    m->c->rewrites++;
    return true;
}

/* ---- Macros on types ---- */

/* The type as an extension at file scope names it, `Outer.Inner`, or NULL if it is local. `scope` is around it. */
AstType *mac_qualified_type(Mac *m, const AstDecl *d, const DsScope *scope) {
    const AstIdent name = d->as.type_decl.name;
    AstType *t = ds_named_type(m->c, name.name, NULL, 0, d->loc);
    t->as.named.name.backticked = name.backticked;
    if (!scope) {
        for (uint32_t i = 0; i < m->sf->decl_count; i++) {
            if (m->sf->decls[i] == d) return t;
        }
        return NULL;
    }
    if (!is_type_decl(scope->decl) || scope->accessor || scope->closure) return NULL;
    if (scope->decl->kind == DECL_EXTENSION) {
        if (scope->decl->as.type_decl.where_clause.req_count > 0) return NULL;
        t->as.named.base = ds_clone_type(m->c, scope->decl->as.type_decl.ext_type);
    } else {
        t->as.named.base = mac_qualified_type(m, scope->decl, scope->parent);
    }
    const AstType *base = t->as.named.base;
    if (!base || base->kind != TYPE_NAMED) return NULL;
    /* One place for the whole name: a gap between its parts would look like text that the parser left out. */
    t->loc = t->as.named.name.loc = base->as.named.name.loc;
    return t;
}

static void put_type_name(Text *t, const AstType *type) {
    if (type->as.named.base) {
        put_type_name(t, type->as.named.base);
        mac_put(t, ".");
    }
    mac_put(t, "%v", type->as.named.name.name);
}

/* Parses declarations of file scope and keeps them for the end of the file. */
static bool add_to_file(Mac *m, const Text *t, SrcLoc loc) {
    AstDecl **decls;
    uint32_t count;
    if (!mac_parse(m, t, loc, &decls, &count)) return false;
    for (uint32_t i = 0; i < count; i++) ds_push(m->c, &m->added, decls[i]);
    return true;
}

/* The first attribute of `d` whose macro is `id`. */
static const AstAttr *find_macro_attr(Mac *m, const AstDecl *d, MacroId id, const char *last_name) {
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        const AstAttr *a = &d->attrs.items[i];
        if (attr_macro(m, a).id != id) continue;
        const AstType *t = ds_attr_type(m->c, a);
        if (!last_name || (t && sv_eq_cstr(t->as.named.name.name, last_name))) return a;
    }
    return NULL;
}

static bool is_computed(const AstPatternBinding *b) {
    for (uint32_t i = 0; i < b->accessor_count; i++) {
        StrView k = b->accessors[i].kind;
        if (!sv_eq_cstr(k, "willSet") && !sv_eq_cstr(k, "didSet")) return true;
    }
    return b->has_accessor_block && b->accessor_count == 0;
}

/* Protocols without a member that a macro here adds as well. */
static bool inherits_only_harmless(Mac *m, const AstDecl *d, const char *const *more) {
    static const char *const k_harmless[] = {
        "Codable", "Encodable", "Decodable", "Hashable", "Equatable", "Comparable", "Identifiable", "CaseIterable",
        "CustomStringConvertible", "CustomDebugStringConvertible", NULL,
    };
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++) {
        const AstType *t = d->as.type_decl.inherits[i];
        if (t->kind != TYPE_NAMED || t->as.named.base) return false;
        const DeclSearch s = find_decls(m, t->as.named.name.name);
        const bool own = s.types == 1 && s.type->kind == DECL_PROTOCOL && s.type->as.type_decl.inherit_count == 0;
        const bool library = s.types == 0 && (sv_among(t->as.named.name.name, k_harmless) ||
                                              (more && sv_among(t->as.named.name.name, more)));
        if (!own && !library) return false;
    }
    return true;
}

/* A member that has the name of one that the macro adds, or NULL. */
static const char *clashing_member(const AstDecl *d, const char *const *names) {
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *x = d->as.type_decl.members[i];
        if (!x) continue;
        StrView name = {0};
        if (x->kind == DECL_FUNC) name = x->as.func_decl.name.name;
        if (is_nominal(x)) name = x->as.type_decl.name.name;
        if (x->kind == DECL_VAR || x->kind == DECL_LET) {
            const AstPattern *pat = x->as.var_decl.bindings[0].pattern;
            if (pat && pat->kind == PAT_IDENT) name = pat->as.ident.name;
        }
        for (const char *const *n = names; *n; n++) {
            if (sv_eq_cstr(name, *n)) return *n;
        }
    }
    return NULL;
}

/* ---- @Model ---- */

typedef struct Model {
    Mac *m;
    AstDecl *decl;
    SrcLoc loc;
    Text metadata, inits, schema;
    uint32_t schema_count[2];   /* `#Index` and `#Unique` */
    Text index, unique;
    DsVec members;
    uint32_t props;
} Model;

/* The property's metadata, `Schema.Attribute(...)`, `Schema.Relationship(...)` or nil. */
static bool put_model_mark(Model *k, const AstAttr *attr, bool *transformable) {
    Text *t = &k->metadata;
    if (!attr) {
        mac_put(t, "nil");
        return true;
    }
    AstCallArg *args;
    uint32_t count;
    if (!attr_args(k->m, attr, &args, &count)) return false;
    const AstType *type = ds_attr_type(k->m->c, attr);
    mac_put(t, "SwiftData.Schema.%v(", type->as.named.name.name);
    put_args(t, args, count);
    mac_put(t, ")");
    for (uint32_t i = 0; i < count; i++) {
        const AstExpr *v = args[i].value;
        if (v->kind == EXPR_CALL) v = v->as.call.callee;
        StrView name = {0};
        if (v->kind == EXPR_MEMBER) name = v->as.member.member.name;
        if (v->kind == EXPR_IMPLICIT_MEMBER) name = v->as.ident.name;
        *transformable |= sv_eq_cstr(name, "transformable");
    }
    return true;
}

static AstAttrList without_model_marks(Mac *m, const AstDecl *d) {
    AstAttrList out = { ARENA_ALLOC_N(m->c->arena, AstAttr, d->attrs.count + 1), 0 };
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        if (attr_macro(m, &d->attrs.items[i]).id != MAC_MODEL_MARK) out.items[out.count++] = d->attrs.items[i];
    }
    return out;
}

static bool expand_model_property(Model *k, AstDecl *d, const AstAttr *mark) {
    Mac *m = k->m;
    const AstPatternBinding *b = &d->as.var_decl.bindings[0];
    const AstIdent *name = &b->pattern->as.ident;
    AstType *type;
    if (!property_type(m, b->type, b->init, d->loc, &type)) return false;
    const char *optional = !is_optional_type(b->type) ? "" : b->type->kind == TYPE_IUO ? "!" : "?";
    bool transformable = false;
    mac_put(&k->metadata, "%sSwiftData.Schema.PropertyMetadata(name: \"%v\", keypath: \\%n.%n, defaultValue: ",
        k->props++ > 0 ? ",\n" : "", name->name, &k->decl->as.type_decl.name, name);
    if (b->init) mac_put(&k->metadata, "%e", b->init);
    else mac_put(&k->metadata, "nil");
    mac_put(&k->metadata, ", metadata: ");
    if (!put_model_mark(k, mark, &transformable)) return false;
    mac_put(&k->metadata, ")");
    mac_put(&k->inits, "_%v = _SwiftDataNoType()\n", name->name);

    Text t = { .c = m->c };
    mac_begin_members(&t, DECL_CLASS);
    mac_put(&t, "private var _%v: _SwiftDataNoType%s%s", name->name, optional, b->init ? " = _SwiftDataNoType()" : "");
    if (!mac_end_members(m, &t, k->loc, &k->members)) return false;
    const char *what = transformable ? "TransformableValue" : "Value";
    Text a = { .c = m->c };
    mac_put(&a, "@storageRestrictions(accesses: _$backingData, initializes: _%v) init(initialValue) {\n"
            "_$backingData.set%s(forKey: \\.%n, to: initialValue)\n_%v = _SwiftDataNoType()\n}\n",
        name->name, what, name, name->name);
    mac_put(&a, "get {\n_$observationRegistrar.access(self, keyPath: \\.%n)\n"
            "return self.get%s(forKey: \\.%n)\n}\n", name, what, name);
    mac_put(&a, "set {\n_$observationRegistrar.withMutation(of: self, keyPath: \\.%n) {\n"
            "self.set%s(forKey: \\.%n, to: newValue)\n}\n}", name, what, name);
    AstDecl *copy = ARENA_ALLOC(m->c->arena, AstDecl);
    *copy = *d;
    copy->attrs = without_model_marks(m, d);
    AstPatternBinding *own = ARENA_ALLOC(m->c->arena, AstPatternBinding);
    *own = *b;
    own->type = type;
    copy->as.var_decl.bindings = own;
    if (!mac_set_accessors(m, own, &a, k->loc)) return false;
    ds_push(m->c, &k->members, copy);
    return true;
}

static bool is_unique_macro(const AstExpr *e) {
    const StrView name = e->as.pound.name;
    static const char k_unique[] = "Unique";
    const uint32_t len = sizeof(k_unique) - 1;
    return name.len >= len && sv_eq_cstr(sv_make(name.ptr + name.len - len, len), k_unique);
}

/* `#Index<A>([\.x])` in the class */
static bool take_model_schema(Model *k, AstExpr *e) {
    Mac *m = k->m;
    AstType **types;
    uint32_t count;
    const bool unique = is_unique_macro(e);
    if (k->schema_count[unique]++ > 0) return mac_refuse(m, e->loc, "more than one '#Index' or '#Unique' in a model");
    if (!pound_type_args(m, e->as.pound.name, &types, &count) || count != 1 || e->as.pound.trailer_count > 0) {
        return mac_refuse(m, e->loc, "'#Index' or '#Unique' needs one type argument");
    }
    Text *t = unique ? &k->unique : &k->index;
    const char *what = unique ? "Unique" : "Index";
    mac_put(t, "if #available(macOS 15, iOS 18, tvOS 18, watchOS 11, visionOS 2, *) {\n"
           "otherProperties.append(SwiftData.Schema.PropertyMetadata(name: \"SwiftData.Schema.%s\", "
           "keypath: \\SwiftData.Schema.encodingVersion, defaultValue: nil, metadata: SwiftData.Schema.%s<%t>(",
        what, what, types[0]);
    put_args(t, e->as.pound.args, e->as.pound.arg_count);
    mac_put(t, ")))\n}\n");
    return true;
}

static bool take_model_member(Model *k, AstDecl *d) {
    Mac *m = k->m;
    if (d->kind == DECL_IF_CONFIG) return mac_refuse(m, d->loc, "'#if' in a model");
    if (d->kind == DECL_POUND_EXPR && d->as.pound_decl.expr->kind == EXPR_POUND_EXPR &&
        pound_macro(m, d->as.pound_decl.expr).id == MAC_MODEL_SCHEMA) {
        return take_model_schema(k, d->as.pound_decl.expr);
    }
    const bool is_static = d->mods & (MOD_STATIC | MOD_CLASS);
    if ((d->kind != DECL_VAR && d->kind != DECL_LET) || is_static) {
        ds_push(m->c, &k->members, d);
        return true;
    }
    const AstAttr *attribute = find_macro_attr(m, d, MAC_MODEL_MARK, "Attribute");
    const AstAttr *relationship = find_macro_attr(m, d, MAC_MODEL_MARK, "Relationship");
    if (find_macro_attr(m, d, MAC_MODEL_MARK, "Transient") || is_computed(&d->as.var_decl.bindings[0])) {
        if (attribute || relationship) return mac_refuse(m, d->loc, "a model's attribute on a property that is not stored");
        AstDecl *copy = ARENA_ALLOC(m->c->arena, AstDecl);
        *copy = *d;
        copy->attrs = without_model_marks(m, d);
        ds_push(m->c, &k->members, copy);
        return true;
    }
    if (attribute && relationship) return mac_refuse(m, d->loc, "'@Attribute' and '@Relationship' on one property");
    Prop p;
    const AstAttr stand_in = { .name = sv_from_cstr("@Model"), .loc = d->loc };
    if (!simple_property(m, d, &stand_in, &p)) return false;
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        const DsFacts *f = m->c->facts;
        const AstAttr *a = &d->attrs.items[i];
        if (a == attribute || a == relationship || (f->plain_attr && f->plain_attr(f->ctx, a))) continue;
        return mac_refuse_name(m, a->loc, "a model's property with", a->name);
    }
    return expand_model_property(k, d, attribute ? attribute : relationship);
}

/* The members that are added at the end of the class, in the order of the reference compiler. */
static bool add_model_members(Model *k) {
    const AstIdent *n = &k->decl->as.type_decl.name;
    const char *access = k->decl->mods & (MOD_PUBLIC | MOD_OPEN) ? "public " : "";
    Text t = { .c = k->m->c };
    mac_begin_members(&t, DECL_CLASS);
    mac_put(&t, "private var _$backingData: any SwiftData.BackingData<%n> = %n.createBackingData()\n"
            "public var persistentBackingData: any SwiftData.BackingData<%n> {\n"
            "get { return _$backingData }\nset { _$backingData = newValue }\n}\n", n, n, n);
    mac_put(&t, "%sclass var schemaMetadata: [SwiftData.Schema.PropertyMetadata] {\n", access);
    const char *list = k->props > 0 ? k->metadata.ptr : "";
    const bool schema = k->schema_count[0] + k->schema_count[1] > 0;
    mac_put(&t, schema ? "let storedProperties = [\n%s\n]\n" : "return [\n%s\n]\n", list);
    if (schema) {
        mac_put(&t, "var otherProperties = [SwiftData.Schema.PropertyMetadata]()\n%s%s"
                "return storedProperties + otherProperties\n",
            k->schema_count[0] ? k->index.ptr : "", k->schema_count[1] ? k->unique.ptr : "");
    }
    mac_put(&t, "}\n%s%sinit(backingData: any SwiftData.BackingData<%n>) {\n%s"
            "self.persistentBackingData = backingData\n}\n",
        k->decl->mods & MOD_FINAL ? "" : "required ", access, n, k->props > 0 ? k->inits.ptr : "");
    mac_put(&t, "private let _$observationRegistrar = Observation.ObservationRegistrar()\n"
            "internal nonisolated func access<_M>(keyPath: KeyPath<%n, _M>) {\n"
            "_$observationRegistrar.access(self, keyPath: keyPath)\n}\n"
            "internal nonisolated func withMutation<_M, _MR>(keyPath: KeyPath<%n, _M>, "
            "_ mutation: () throws -> _MR) rethrows -> _MR {\n"
            "try _$observationRegistrar.withMutation(of: self, keyPath: keyPath, mutation)\n}\n"
            "struct _SwiftDataNoType {\n}\n", n, n);
    /* The texts that were put in here share one numbering of their holes. */
    t.exprs = k->schema.exprs;
    t.types = k->schema.types;
    return mac_end_members(k->m, &t, k->loc, &k->members);
}

static bool add_model_extensions(Mac *m, AstType *type, SrcLoc loc) {
    Text name = { .c = m->c }, t = { .c = m->c };
    put_type_name(&name, type);
    const char *format = "message: \"PersistentModels are not Sendable, consider utilizing a ModelActor or use ";
    mac_put(&t, "extension %t: nonisolated SwiftData.PersistentModel {\n}\n"
            "extension %t: nonisolated Observation.Observable {\n}\n", type, type);
    mac_put(&t, "@available(swift, deprecated: 5.9, %s%s's persistentModelID instead\")\n"
            "@available(*, unavailable, %s%s's persistentModelID instead\")\nextension %t: Sendable {\n}\n",
        format, name.ptr, format, name.ptr, type);
    return add_to_file(m, &t, loc);
}

/* Holes are numbered per text, but these texts end up in one: let them count together. */
static void share_holes(Text *to, const Text *from) {
    to->exprs = from->exprs;
    to->types = from->types;
}

static bool expand_model(Mac *m, AstDecl *d, const DsScope *scope, const AstAttr *attr) {
    static const char *const k_added[] = { "access", "withMutation", "schemaMetadata", "persistentBackingData",
                                           "_SwiftDataNoType", NULL };
    if (d->kind != DECL_CLASS) return mac_refuse(m, attr->loc, "'@Model' needs a class");
    if (d->as.type_decl.generics.param_count > 0) return mac_refuse(m, attr->loc, "'@Model' on a generic class");
    if (!inherits_only_harmless(m, d, NULL)) {
        return mac_refuse(m, attr->loc, "'@Model' on a class that may inherit from another model or conform by itself");
    }
    const char *clash = clashing_member(d, k_added);
    if (clash) return mac_refuse(m, attr->loc, mac_format(m, "'@Model' on a class with its own member '%s'", clash));
    AstType *type = mac_qualified_type(m, d, scope);
    if (!type) return mac_refuse(m, attr->loc, "'@Model' on a local class or in an extension with conditions");
    Model k = { .m = m, .decl = d, .loc = attr->loc };
    k.metadata.c = k.inits.c = k.index.c = k.unique.c = k.schema.c = m->c;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        AstDecl *x = d->as.type_decl.members[i];
        const bool pound = x->kind == DECL_POUND_EXPR;
        Text *writes = pound && is_unique_macro(x->as.pound_decl.expr) ? &k.unique
                       : pound ? &k.index : &k.metadata;
        share_holes(writes, &k.schema);
        if (!take_model_member(&k, x)) return false;
        share_holes(&k.schema, writes);
    }
    if (!add_model_members(&k) || !add_model_extensions(m, type, attr->loc)) return false;
    d->as.type_decl.members = (AstDecl **)k.members.items;
    d->as.type_decl.member_count = k.members.count;
    d->attrs = mac_without_attr(m, d->attrs, attr);
    return true;
}

/* ---- @ModelActor ---- */

static bool expand_model_actor(Mac *m, AstDecl *d, const DsScope *scope, const AstAttr *attr) {
    static const char *const k_added[] = { "modelExecutor", "modelContainer", NULL };
    if (d->kind != DECL_ACTOR) return mac_refuse(m, attr->loc, "'@ModelActor' needs an actor");
    const char *clash = clashing_member(d, k_added);
    if (clash) return mac_refuse(m, attr->loc, mac_format(m, "'@ModelActor' on an actor with its own member '%s'", clash));
    if (!inherits_only_harmless(m, d, NULL)) {
        return mac_refuse(m, attr->loc, "'@ModelActor' on an actor with a conformance that is not known here");
    }
    if (find_decls(m, sv_from_cstr("ModelContext")).types > 0 ||
        find_decls(m, sv_from_cstr("DefaultSerialModelExecutor")).types > 0) {
        return mac_refuse(m, attr->loc, "'@ModelActor' in a file that declares a type with the name of one it uses");
    }
    AstType *type = mac_qualified_type(m, d, scope);
    if (!type) return mac_refuse(m, attr->loc, "'@ModelActor' on a local actor or in an extension with conditions");
    const char *access = d->mods & MOD_PUBLIC ? "public " : "";
    Text t = { .c = m->c }, ext = { .c = m->c };
    mac_begin_members(&t, DECL_ACTOR);
    mac_put(&t, "%snonisolated let modelExecutor: any SwiftData.ModelExecutor\n"
            "%snonisolated let modelContainer: SwiftData.ModelContainer\n", access, access);
    mac_put(&t, "%sinit(modelContainer: SwiftData.ModelContainer) {\nlet modelContext = ModelContext(modelContainer)\n"
            "self.modelExecutor = DefaultSerialModelExecutor(modelContext: modelContext)\n"
            "self.modelContainer = modelContainer\n}", access);
    DsVec members = {0};
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) ds_push(m->c, &members, d->as.type_decl.members[i]);
    mac_put(&ext, "extension %t: SwiftData.ModelActor {\n}\n", type);
    if (!mac_end_members(m, &t, attr->loc, &members) || !add_to_file(m, &ext, attr->loc)) return false;
    d->as.type_decl.members = (AstDecl **)members.items;
    d->as.type_decl.member_count = members.count;
    d->attrs = mac_without_attr(m, d->attrs, attr);
    return true;
}

/* ---- @Generable ---- */

#define GENERATED "FoundationModels.GeneratedContent"

typedef struct Generable {
    Mac *m;
    AstDecl *decl;
    SrcLoc loc;
    const char *access;         /* "public ", "package " or "" */
    AstExpr *description;       /* or NULL */
    AstExpr *explicit_nil;      /* or NULL */
} Generable;

/* `throw` for content that does not fit, whose text for the user is `what` */
static void put_generated_error(Text *t, const char *what) {
    mac_put(t, "if #available(iOS 27.0, macOS 27.0, visionOS 27.0, *) {\n"
           "throw FoundationModels.GeneratedContent.ParsingError(rawContent: content.jsonString, "
           "debugDescription: \"%s for \\(Self.self)\")\n} else {\n"
           "throw FoundationModels.LanguageModelSession.GenerationError.decodingFailure("
           "FoundationModels.LanguageModelSession.GenerationError.Context("
           "debugDescription: \"%s for \\(Self.self)\"))\n}\n",
        what, what);
}

static bool generable_args(Generable *g, const AstAttr *attr) {
    AstCallArg *args;
    uint32_t count;
    if (!attr_args(g->m, attr, &args, &count)) return false;
    for (uint32_t i = 0; i < count; i++) {
        if (sv_eq_cstr(args[i].label, "description")) g->description = args[i].value;
        else if (sv_eq_cstr(args[i].label, "representNilExplicitlyInGeneratedContent")) g->explicit_nil = args[i].value;
        else return mac_refuse(g->m, attr->loc, "'@Generable' with an argument that is not known here");
    }
    return true;
}

typedef struct GenerableProp {
    const AstIdent *name;
    AstType *type;
    const char *access;
    StrView key;                /* as in a string literal, without the quotes */
} GenerableProp;

/* `Property(name: "a", description: d, type: T.self, guides: [g])` */
static bool put_generable_schema(Generable *g, Text *t, GenerableProp *p, const AstAttr *guide) {
    AstCallArg *args = NULL;
    uint32_t count = 0, guides = 0;
    AstExpr *description = NULL;
    if (guide && !attr_args(g->m, guide, &args, &count)) return false;
    for (uint32_t i = 0; i < count; i++) {
        if (sv_eq_cstr(args[i].label, "description")) description = args[i].value;
        else if (args[i].label.len == 0) guides++;
        else return mac_refuse(g->m, guide->loc, "'@Guide' with an argument that is not known here");
    }
    mac_put(t, "FoundationModels.GenerationSchema.Property(name: \"%v\"", p->key);
    if (description) mac_put(t, ", description: %e", description);
    mac_put(t, ", type: %t.self", p->type);
    if (guides > 0) mac_put(t, ", guides: [");
    for (uint32_t i = 0, n = 0; i < count; i++) {
        if (args[i].label.len == 0) mac_put(t, "%s%e", n++ > 0 ? ", " : "", args[i].value);
    }
    mac_put(t, "%s)", guides > 0 ? "]" : "");
    return true;
}

/* One stored property. It is no part of the schema if it is a constant with a value; without an annotation the
 * reference compiler leaves it out as well. */
static bool take_generable_member(Generable *g, AstDecl *d, DsVec *props, Text *schema) {
    Mac *m = g->m;
    const AstAttr *guide = find_macro_attr(m, d, MAC_GUIDE, NULL);
    if (d->kind == DECL_IF_CONFIG) return mac_refuse(m, d->loc, "'#if' in a type with '@Generable'");
    if ((d->kind != DECL_VAR && d->kind != DECL_LET) || (d->mods & (MOD_STATIC | MOD_CLASS))) {
        return !guide || mac_refuse(m, d->loc, "'@Guide' on something else than a stored property");
    }
    const AstPatternBinding *b = &d->as.var_decl.bindings[0];
    if (is_computed(b)) return !guide || mac_refuse(m, d->loc, "'@Guide' on something else than a stored property");
    if (d->as.var_decl.binding_count != 1 || b->pattern->kind != PAT_IDENT || b->accessor_count > 0 ||
        b->pattern->as.ident.backticked || (d->mods & (MOD_LAZY | MOD_WEAK | MOD_UNOWNED))) {
        return mac_refuse(m, d->loc, "'@Generable' with a property that is not a plain 'name: Type'");
    }
    if (b->init && (!b->type || d->kind == DECL_LET)) {
        if (sv_eq_cstr(b->pattern->as.ident.name, "id")) {
            return mac_refuse(m, d->loc, "'@Generable' with a stored property 'id' that is not generated");
        }
        return !guide || mac_refuse(m, d->loc, "'@Guide' on a property that is no part of the generated content");
    }
    if (!b->type || b->type->kind == TYPE_IUO || !is_complete_type(m, b->type)) {
        return mac_refuse(m, d->loc, "'@Generable' with a property whose annotation is not a complete type");
    }
    GenerableProp *p = ARENA_ALLOC(m->c->arena, GenerableProp);
    *p = (GenerableProp){ .name = &b->pattern->as.ident, .type = b->type, .access = access_text(d->mods),
                          .key = b->pattern->as.ident.name };
    if (props->count > 0) mac_put(schema, ",\n");
    ds_push(m->c, props, p);
    if (!put_generable_schema(g, schema, p, guide)) return false;
    if (guide) d->attrs = mac_without_attr(m, d->attrs, guide);
    return true;
}

static void put_schema_head(const Generable *g, Text *t) {
    mac_put(t, "nonisolated %sstatic var generationSchema: FoundationModels.GenerationSchema {\n"
           "FoundationModels.GenerationSchema(type: Self.self", g->access);
    if (g->description) mac_put(t, ", description: %e", g->description);
}

static void put_generated_content(const Generable *g, Text *t, const DsVec *props) {
    mac_put(t, "nonisolated %svar generatedContent: GeneratedContent {\nlet explicitNil = ", g->access);
    if (g->explicit_nil) mac_put(t, "%e\n", g->explicit_nil);
    else mac_put(t, "false\n");
    mac_put(t, "var properties = [(name: String, value: any ConvertibleToGeneratedContent)]()\n");
    for (uint32_t i = 0; i < props->count; i++) {
        const GenerableProp *p = (const GenerableProp *)props->items[i];
        mac_put(t, "addProperty(name: \"%v\", value: self.%n)\n", p->key, p->name);
    }
    mac_put(t, "return GeneratedContent(properties: properties, uniquingKeysWith: { _, second in\nsecond\n})\n"
           "func addProperty(name: String, value: some Generable) {\n"
           "properties.append((name: name, value: value))\n}\n"
           "func addProperty(name: String, value: (some Generable)?) {\nif explicitNil || value != nil {\n"
           "properties.append((name: name, value: value))\n}\n}\n}\n");
}

static bool has_generated_id(const DsVec *props) {
    for (uint32_t i = 0; i < props->count; i++) {
        if (sv_eq_cstr(((const GenerableProp *)props->items[i])->key, "id")) return true;
    }
    return false;
}

/* The macro looks only at the text of the inheritance clause: `Swift.Equatable` or a protocol that inherits from
 * Equatable is not passed on. A property `id` of the type itself takes the place of the generated one. */
static void put_partially_generated(const Generable *g, Text *t, const DsVec *props) {
    const bool own_id = has_generated_id(props);
    mac_put(t, "nonisolated %sstruct PartiallyGenerated: %snonisolated FoundationModels.ConvertibleFromGeneratedContent",
        g->access, own_id ? "" : "Identifiable, ");
    for (uint32_t i = 0; i < g->decl->as.type_decl.inherit_count; i++) {
        const AstType *p = g->decl->as.type_decl.inherits[i];
        if (p->kind != TYPE_NAMED || p->as.named.base) continue;
        const StrView name = p->as.named.name.name;
        if (sv_eq_cstr(name, "Equatable") || sv_eq_cstr(name, "Hashable")) mac_put(t, ", %v", name);
    }
    mac_put(t, " {\n");
    if (!own_id) mac_put(t, "%svar id: GenerationID\n", g->access);
    for (uint32_t i = 0; i < props->count; i++) {
        const GenerableProp *p = (const GenerableProp *)props->items[i];
        mac_put(t, "%svar %n: %t.PartiallyGenerated?\n", p->access, p->name, p->type);
    }
    mac_put(t, "nonisolated %sinit(_ content: " GENERATED ") throws {\n", g->access);
    if (!own_id) mac_put(t, "self.id = content.id ?? GenerationID()\n");
    for (uint32_t i = 0; i < props->count; i++) {
        const GenerableProp *p = (const GenerableProp *)props->items[i];
        mac_put(t, "self.%n = try content.value(forProperty: \"%v\")\n", p->name, p->key);
    }
    mac_put(t, "}\n}\n");
}

static bool expand_generable_struct(Generable *g, Text *t, Text *ext) {
    DsVec props = {0};
    put_schema_head(g, t);
    if (g->explicit_nil) mac_put(t, ", representNilExplicitlyInGeneratedContent: %e", g->explicit_nil);
    mac_put(t, ", properties: [\n");
    for (uint32_t i = 0; i < g->decl->as.type_decl.member_count; i++) {
        if (!take_generable_member(g, g->decl->as.type_decl.members[i], &props, t)) return false;
    }
    mac_put(t, "\n])\n}\n");
    put_generated_content(g, t, &props);
    put_partially_generated(g, t, &props);
    for (uint32_t i = 0; i < props.count; i++) {
        const GenerableProp *p = (const GenerableProp *)props.items[i];
        mac_put(ext, "self.%n = try content.value(forProperty: \"%v\")\n", p->name, p->key);
    }
    return true;
}

/* The names of the cases of an enum without payloads. */
static bool generable_cases(Generable *g, DsVec *names, bool *raw) {
    for (uint32_t i = 0; i < g->decl->as.type_decl.member_count; i++) {
        const AstDecl *d = g->decl->as.type_decl.members[i];
        if (d->kind == DECL_IF_CONFIG) return mac_refuse(g->m, d->loc, "'#if' in a type with '@Generable'");
        if (d->kind != DECL_ENUM_CASE) continue;
        for (uint32_t j = 0; j < d->as.enum_case.elem_count; j++) {
            const AstEnumCaseElem *e = &d->as.enum_case.elems[j];
            if (e->has_assoc_params) return mac_refuse(g->m, d->loc, "'@Generable' on an enum with associated values");
            if (e->name.backticked) return mac_refuse(g->m, d->loc, "'@Generable' on an enum with a case in backticks");
            ds_push(g->m->c, names, (void *)(uintptr_t)&e->name);
        }
    }
    const uint32_t inherits = g->decl->as.type_decl.inherit_count;
    *raw = inherits > 0 && is_named(g->decl->as.type_decl.inherits[0], "String");
    if (names->count == 0) return mac_refuse(g->m, g->loc, "'@Generable' on an enum without cases");
    return true;
}

static bool expand_generable_enum(Generable *g, Text *t, Text *ext) {
    static const char *const k_raw[] = { "String", NULL };
    DsVec names = {0};
    bool raw;
    if (g->explicit_nil) return mac_refuse(g->m, g->loc, "'@Generable' with this argument on an enum");
    if (!generable_cases(g, &names, &raw)) return false;
    if (!inherits_only_harmless(g->m, g->decl, k_raw)) {
        return mac_refuse(g->m, g->loc, "'@Generable' on an enum with a raw type or conformance that is not known here");
    }
    put_schema_head(g, t);
    mac_put(t, ", anyOf: [");
    for (uint32_t i = 0; i < names.count; i++) {
        const StrView n = ((const AstIdent *)names.items[i])->name;
        mac_put(t, raw ? "%s%v.rawValue" : "%s\"%v\"", i > 0 ? ", " : "", n);
    }
    mac_put(t, "])\n}\nnonisolated %svar generatedContent: GeneratedContent {\n", g->access);
    mac_put(t, raw ? "rawValue.generatedContent\n" : "switch self {\n");
    for (uint32_t i = 0; !raw && i < names.count; i++) {
        const StrView n = ((const AstIdent *)names.items[i])->name;
        mac_put(t, "case .%v:\n\"%v\".generatedContent\n", n, n);
    }
    mac_put(t, raw ? "}\n" : "}\n}\n");
    mac_put(ext, "let rawValue = try content.value(String.self)\n");
    if (raw) {
        mac_put(ext, "if let value = Self(rawValue: rawValue) {\nself = value\n} else {\n");
        put_generated_error(ext, "Unexpected rawValue \\\"\\(rawValue)\\\"");
        mac_put(ext, "}\n");
        return true;
    }
    mac_put(ext, "switch rawValue {\n");
    for (uint32_t i = 0; i < names.count; i++) {
        const StrView n = ((const AstIdent *)names.items[i])->name;
        mac_put(ext, "case \"%v\":\nself = .%v\n", n, n);
    }
    mac_put(ext, "default:\n");
    put_generated_error(ext, "Unexpected value \\\"\\(rawValue)\\\"");
    mac_put(ext, "}\n");
    return true;
}

static bool expand_generable(Mac *m, AstDecl *d, const DsScope *scope, const AstAttr *attr) {
    static const char *const k_added[] = { "generationSchema", "generatedContent", "PartiallyGenerated", NULL };
    static const char *const k_used[] = { "GeneratedContent", "GenerationID", "ConvertibleToGeneratedContent",
                                          "Identifiable", "String", "FoundationModels", NULL };
    Generable g = { .m = m, .decl = d, .loc = attr->loc, .access = d->mods & MOD_PUBLIC ? "public " : "" };
    if (d->mods & MOD_PACKAGE) g.access = "package ";
    if (d->kind != DECL_STRUCT && d->kind != DECL_ENUM) {
        return mac_refuse(m, attr->loc, "'@Generable' needs a struct or enum");
    }
    const char *clash = clashing_member(d, k_added);
    if (clash) return mac_refuse(m, attr->loc, mac_format(m, "'@Generable' on a type with its own member '%s'", clash));
    for (const char *const *n = k_used; *n; n++) {
        if (find_decls(m, sv_from_cstr(*n)).types == 0) continue;
        return mac_refuse(m, attr->loc, mac_format(m, "'@Generable' in a file that declares a type '%s'", *n));
    }
    static const char *const k_more[] = { "Sendable", NULL };
    if (d->kind == DECL_STRUCT && !inherits_only_harmless(m, d, k_more)) {
        return mac_refuse(m, attr->loc, "'@Generable' on a struct with a conformance that is not known here");
    }
    AstType *type = mac_qualified_type(m, d, scope);
    if (!type) return mac_refuse(m, attr->loc, "'@Generable' on a local type or in an extension with conditions");
    if (!generable_args(&g, attr)) return false;
    Text t = { .c = m->c }, ext = { .c = m->c };
    mac_begin_members(&t, d->kind);
    mac_put(&ext, "extension %t: nonisolated FoundationModels.Generable {\n"
              "nonisolated %sinit(_ content: " GENERATED ") throws {\n", type, g.access);
    const bool ok = d->kind == DECL_STRUCT ? expand_generable_struct(&g, &t, &ext)
                                           : expand_generable_enum(&g, &t, &ext);
    if (!ok) return false;
    mac_put(&ext, "}\n}\n");
    DsVec members = {0};
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) ds_push(m->c, &members, d->as.type_decl.members[i]);
    if (!mac_end_members(m, &t, attr->loc, &members) || !add_to_file(m, &ext, attr->loc)) return false;
    d->as.type_decl.members = (AstDecl **)members.items;
    d->as.type_decl.member_count = members.count;
    d->attrs = mac_without_attr(m, d->attrs, attr);
    return true;
}

/* ---- The walk ---- */

/* The macro among the attributes of `d` that this pass has to expand or refuse. */
/* The macros of a type are expanded when the walk leaves it, but `@Suite` and `@Resolvable` add something next to the type:
 * that is done with the list that the type is in (`in_list`). */
static const AstAttr *next_macro(Mac *m, const AstDecl *d, bool in_list, Found *found) {
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        *found = attr_macro(m, &d->attrs.items[i]);
        if (found->id == MAC_NONE || found->id == MAC_NOTHING) continue;
        if (!is_type_decl(d) || (found->id == MAC_SUITE || found->id == MAC_RESOLVABLE) == in_list) return &d->attrs.items[i];
    }
    return NULL;
}

/* A member of `owner`, or of the file if that is NULL: what it becomes is added to `out`. */
static bool expand_member(Mac *m, const AstDecl *owner, AstDecl *d, DsVec *out) {
    Found found;
    const AstAttr *attr = next_macro(m, d, true, &found);
    if (!owner && d->kind == DECL_POUND_EXPR && pound_macro(m, d->as.pound_decl.expr).id == MAC_PLAYGROUND) {
        const bool done = mac_expand_playground(m, d, out);
        m->c->rewrites += done;
        return done;
    }
    if (!attr) {
        ds_push(m->c, out, d);
        return true;
    }
    bool ok = false;
    switch (found.id) {
        case MAC_REFUSED: ok = mac_refuse(m, attr->loc, found.why); break;
        case MAC_STATE: ok = expand_state(m, owner, d, attr, out); break;
        case MAC_QUERY: ok = expand_query(m, owner, d, attr, out); break;
        case MAC_TASK_LOCAL: ok = expand_task_local(m, owner, d, attr, out); break;
        case MAC_TEST: ok = mac_expand_test(m, owner, d, attr, out); break;
        case MAC_SUITE: ok = mac_expand_suite(m, owner, d, attr, out); break;
        case MAC_TAG: ok = mac_expand_tag(m, owner, d, attr, out); break;
        case MAC_RESOLVABLE: ok = mac_expand_resolvable(m, owner, d, attr, out); break;
        case MAC_SESSION_ENTRY: ok = mac_expand_session_entry(m, owner, d, attr, out); break;
        case MAC_TIP_PARAMETER: ok = mac_expand_tip_parameter(m, owner, d, attr, out); break;
        case MAC_MODEL_MARK: ok = mac_refuse_name(m, attr->loc, "outside of a model:", attr->name); break;
        case MAC_GUIDE: ok = mac_refuse(m, attr->loc, "'@Guide' outside of a type with '@Generable'"); break;
        default: ok = mac_refuse_name(m, attr->loc, "this declaration cannot have", attr->name); break;
    }
    m->c->rewrites += ok;
    return ok;
}

/* The expansion of @Observable makes `x` computed and `_x` stored. Without an annotation neither has a type written,
 * which only the stored one can do without, unless later stages find it. */
static bool type_tracked(Mac *m, AstDecl *const *list, uint32_t count, AstDecl *d) {
    if (m->c->facts->infers_types) return true;
    AstPatternBinding *b = &d->as.var_decl.bindings[0];
    if (d->kind != DECL_VAR || b->type || !is_computed(b) || b->pattern->kind != PAT_IDENT) return true;
    const StrView name = b->pattern->as.ident.name;
    for (uint32_t i = 0; i < count; i++) {
        const AstPatternBinding *s = list[i]->kind == DECL_VAR ? &list[i]->as.var_decl.bindings[0] : NULL;
        if (!s || s->pattern->kind != PAT_IDENT || is_computed(s)) continue;
        const StrView storage = s->pattern->as.ident.name;
        if (storage.len != name.len + 1 || storage.ptr[0] != '_' || memcmp(storage.ptr + 1, name.ptr, name.len) != 0) continue;
        AstType *t;
        if (!property_type(m, s->type, s->init, d->loc, &t)) return false;
        if (t) b->type = ds_clone_type(m->c, t);
        return true;
    }
    /* That of @Entry has its value in another type. */
    return m->c->facts->infers_types || mac_refuse(m, d->loc, "a macro made this property, and its type is not known");
}

static bool expand_members(Mac *m, const AstDecl *owner, AstDecl ***list, uint32_t *count) {
    DsVec out = {0};
    bool ok = true;
    for (uint32_t i = 0; i < *count; i++) {
        AstDecl *d = (*list)[i];
        if (!d) continue;
        if (d->kind == DECL_IF_CONFIG) {
            ds_push(m->c, &out, d);
            for (uint32_t j = 0; j < d->as.if_config.clause_count; j++) {
                AstIfConfigClause *c = &d->as.if_config.clauses[j];
                ok &= expand_members(m, owner, &c->decls, &c->decl_count);
            }
            continue;
        }
        const uint32_t before = out.count;
        if (type_tracked(m, *list, *count, d) && expand_member(m, owner, d, &out)) continue;
        /* refused: nothing of it is left half done */
        out.count = before;
        ds_push(m->c, &out, d);
        ok = false;
    }
    *list = (AstDecl **)out.items;
    *count = out.count;
    return ok;
}

static void refuse_param_macros(Mac *m, const AstParam *params, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        for (uint32_t j = 0; j < params[i].attrs.count; j++) {
            const AstAttr *a = &params[i].attrs.items[j];
            if (attr_macro(m, a).id != MAC_NONE) mac_refuse_name(m, a->loc, "not known on a parameter:", a->name);
        }
    }
}

/* Is the macro of `attr` attached to `d` once more, behind `attr`? */
static bool is_twice(Mac *m, const AstDecl *d, const AstAttr *attr, MacroId id) {
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        if (&d->attrs.items[i] > attr && attr_macro(m, &d->attrs.items[i]).id == id) {
            return !mac_refuse_name(m, attr->loc, "attached twice:", attr->name);
        }
    }
    return false;
}

/* The attributes `@available` of the type, or of the declaration around it that has some. The extensions that a macro
 * adds get them: the reference compiler does not write them, there an extension is as available as the type it is for. */
static bool availability_of(Mac *m, const AstDecl *d, const DsScope *scope, SrcLoc loc, AstAttrList *out) {
    *out = (AstAttrList){ NULL, 0 };
    for (;; d = scope->decl, scope = scope->parent) {
        AstAttrList own = { ARENA_ALLOC_N(m->c->arena, AstAttr, d ? d->attrs.count + 1 : 1), 0 };
        for (uint32_t i = 0; d && i < d->attrs.count; i++) {
            if (sv_eq_cstr(d->attrs.items[i].name, "@available")) own.items[own.count++] = d->attrs.items[i];
        }
        if (own.count > 0 && out->count > 0) {
            return mac_refuse(m, loc, "a macro that adds an extension, with '@available' both on the type and around it");
        }
        if (own.count > 0) *out = own;
        if (!scope) return true;
    }
}

static void add_attrs(Mac *m, AstDecl *d, AstAttrList more) {
    if (more.count == 0) return;
    AstAttrList all = { ARENA_ALLOC_N(m->c->arena, AstAttr, more.count + d->attrs.count), 0 };
    for (uint32_t i = 0; i < more.count; i++) all.items[all.count++] = more.items[i];
    for (uint32_t i = 0; i < d->attrs.count; i++) all.items[all.count++] = d->attrs.items[i];
    d->attrs = all;
}

static void leave_type(Mac *m, AstDecl *d, const DsScope *scope) {
    Found found;
    const AstAttr *suite = next_macro(m, d, true, &found);
    if (suite && !mac_qualified_type(m, d, scope)) {
        mac_refuse(m, suite->loc, found.id == MAC_SUITE ? "'@Suite' on a type that cannot be named"
                                                        : "'@Resolvable' on a local protocol");
    }
    for (const AstAttr *attr; (attr = next_macro(m, d, false, &found));) {
        const uint32_t before = m->added.count;
        const bool own = found.id == MAC_UNION_VALUE || found.id == MAC_APP_INTENT || found.id == MAC_APP_ENTITY;
        AstAttrList available = { NULL, 0 };
        bool ok = false;
        if (found.id != MAC_REFUSED && !own && !availability_of(m, d, scope, attr->loc, &available)) return;
        switch (found.id) {
            case MAC_REFUSED: ok = mac_refuse(m, attr->loc, found.why); break;
            case MAC_MODEL: ok = expand_model(m, d, scope, attr); break;
            case MAC_MODEL_ACTOR: ok = expand_model_actor(m, d, scope, attr); break;
            case MAC_GENERABLE: ok = expand_generable(m, d, scope, attr); break;
            case MAC_UNION_VALUE: ok = !is_twice(m, d, attr, found.id) && mac_expand_union_value(m, d, scope, attr); break;
            case MAC_APP_INTENT: case MAC_APP_ENTITY:
                ok = !is_twice(m, d, attr, found.id) && mac_expand_trait(m, d, scope, attr, found.id == MAC_APP_ENTITY);
                break;
            case MAC_REPORTABLE: ok = mac_expand_reportable(m, d, scope, attr); break;
            default: ok = mac_refuse_name(m, attr->loc, "a type cannot have", attr->name); break;
        }
        if (!ok) return;
        for (uint32_t i = before; i < m->added.count; i++) add_attrs(m, (AstDecl *)m->added.items[i], available);
        m->c->rewrites++;
    }
    m->owner_scope = scope;
    expand_members(m, d, &d->as.type_decl.members, &d->as.type_decl.member_count);
}

/* An expression that stands alone at the top of a script: the parser cannot tell it from a declaration. */
static void leave_statement(Mac *m, AstDecl *d, const DsScope *scope) {
    AstExpr *e = d->as.pound_decl.expr;
    if (scope || d->attrs.count > 0 || d->mods != 0) {
        mac_refuse(m, d->loc, "a macro that stands for an expression where a declaration is expected");
        return;
    }
    d->kind = DECL_STMT;
    d->as.stmt_decl.stmt = ds_expr_stmt(m->c, e);
}

static void leave_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    Mac *m = (Mac *)ctx;
    AstDecl *d = *slot;
    if (is_type_decl(d)) leave_type(m, d, scope);
    if (d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT) {
        refuse_param_macros(m, d->as.func_decl.params, d->as.func_decl.param_count);
    }
    if (d->kind == DECL_POUND_EXPR && d->as.pound_decl.expr->kind == EXPR_POUND_EXPR &&
        pound_macro(m, d->as.pound_decl.expr).id == MAC_MODEL_SCHEMA) {
        const bool in_class = scope && scope->decl && scope->decl->kind == DECL_CLASS && !scope->accessor;
        if (!in_class || !find_macro_attr(m, scope->decl, MAC_MODEL, NULL)) {
            mac_refuse(m, d->loc, "'#Index' or '#Unique' outside of a model");
        }
    }
    if (d->kind == DECL_POUND_EXPR && d->as.pound_decl.expr->kind != EXPR_POUND_EXPR) leave_statement(m, d, scope);
}

/* The macro whose value the statement throws away, or NULL. A statement of a closure may be its result. */
static const AstExpr *unused_macro(const Mac *m, const AstStmt *s, const DsScope *scope) {
    const AstExpr *e = s->as.expr;
    if (e->kind == EXPR_ASSIGN && e->as.op_expr.lhs->kind == EXPR_WILDCARD) e = e->as.op_expr.rhs;
    else if (m->value_depth > 0 || (scope && (scope->closure || scope->accessor || scope->decl->kind != DECL_FUNC ||
                                              scope->decl->as.func_decl.ret_type))) return NULL;
    while (e->kind == EXPR_TRY || e->kind == EXPR_AWAIT || e->kind == EXPR_UNSAFE) {
        e = e->kind == EXPR_TRY ? e->as.try_expr.expr : e->as.unary.inner;
    }
    return e->kind == EXPR_POUND_EXPR ? e : NULL;
}

/* Declarations in a function: there a wrapper macro is not used, but the wrapper type of the same name. */
static DsWalk enter_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    Mac *m = (Mac *)ctx;
    const AstStmt *s = *slot;
    if (s->kind == STMT_EXPR && s->as.expr) m->unused = unused_macro(m, s, scope);
    if (s->kind != STMT_DECL || !s->as.decl || is_type_decl(s->as.decl)) return DS_GO;
    Found found;
    const AstAttr *attr = next_macro(m, s->as.decl, true, &found);
    if (attr && found.id == MAC_REFUSED) mac_refuse(m, attr->loc, found.why);
    else if (attr && found.id != MAC_STATE) mac_refuse_name(m, attr->loc, "not on a local declaration:", attr->name);
    return DS_GO;
}

/* Nothing in the declaration of a macro is a use. */
static DsWalk enter_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)ctx;
    (void)scope;
    return (*slot)->kind == DECL_MACRO ? DS_SKIP : DS_GO;
}

/* Macros are noted too: what is around one does not count for a check in its arguments. */
static bool is_effect(const AstExpr *e) {
    return e->kind == EXPR_TRY || e->kind == EXPR_AWAIT || e->kind == EXPR_UNSAFE || e->kind == EXPR_POUND_EXPR;
}

/* The last statements in its branches are its value. */
static bool has_value_blocks(const AstExpr *e) {
    return e->kind == EXPR_IF || e->kind == EXPR_SWITCH || e->kind == EXPR_DO;
}

static DsWalk enter_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    Mac *m = (Mac *)ctx;
    m->value_depth += has_value_blocks(*slot);
    if (!is_effect(*slot)) return DS_GO;
    if (m->effect_count == m->effect_cap) {
        MacEffect *more = ARENA_ALLOC_N(m->c->arena, MacEffect, m->effect_cap * 2 + 8);
        if (m->effect_count) memcpy(more, m->effects, m->effect_count * sizeof(MacEffect));
        m->effects = more;
        m->effect_cap = m->effect_cap * 2 + 8;
    }
    m->effects[m->effect_count++] = (MacEffect){ *slot, scope, m->unused == *slot };
    return DS_GO;
}

/* All of a default argument stays what it is, for each call to read: what it stands for goes beside it. */
static void expand_beside(Mac *m, AstExpr *e) {
    AstExpr *use = ds_expr(m->c, EXPR_POUND_EXPR, e->loc);
    use->as.pound = e->as.pound;
    use->as.pound.is_default = false;
    if (expand_pounds(m, &use) && use->kind != EXPR_POUND_EXPR) e->as.pound.expansion = use;
}

bool ds_default_macro(DsCtx *c, AstExpr *e) {
    SourceFile none = {0};
    Mac m = { .c = c, .sf = &none };
    index_names(&m);
    expand_beside(&m, e);
    return e->as.pound.expansion != NULL;
}

static void leave_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    Mac *m = (Mac *)ctx;
    bool unused = false;
    if (m->effect_count > 0 && m->effects[m->effect_count - 1].expr == *slot) unused = m->effects[--m->effect_count].unused;
    m->value_depth -= has_value_blocks(*slot);
    if ((*slot)->kind != EXPR_POUND_EXPR || ast_is_expanded(*slot) || (*slot)->as.pound.choice_count) return;
    if ((*slot)->as.pound.is_default && !is_language_pound((*slot)->as.pound.name)) {
        expand_beside(m, *slot);
        return;
    }
    const Found found = pound_macro(m, *slot);
    switch (found.id) {
        case MAC_NONE: case MAC_MODEL_SCHEMA: break;
        case MAC_REFUSED: mac_refuse(m, (*slot)->loc, found.why); break;
        case MAC_PREDICATE: expand_predicate(m, slot, "Predicate"); break;
        case MAC_EXPRESSION: expand_predicate(m, slot, "Expression"); break;
        case MAC_BUNDLE: expand_bundle(m, slot); break;
        case MAC_EXPECT: case MAC_REQUIRE: mac_expand_check(m, slot, scope, found.id == MAC_REQUIRE, unused); break;
        case MAC_SOURCE_LOCATION: mac_expand_source_location(m, slot); break;
        case MAC_TIP_RULE: mac_expand_tip_rule(m, slot); break;
        case MAC_PLAYGROUND:
            if (!mac_is_file_member(m, *slot)) mac_refuse(m, (*slot)->loc, "'#Playground' that is not at file scope");
            break;
        default: mac_refuse_name(m, (*slot)->loc, "this macro cannot be used here:", (*slot)->as.pound.name); break;
    }
}

/* For expressions that are only now parsed: the arguments of attributes. */
static bool expand_pounds(Mac *m, AstExpr **slot) {
    const uint32_t before = m->c->refusal_count;
    DsVisitor v = { .ctx = m, .stmt = enter_stmt, .expr = enter_expr, .leave_expr = leave_expr };
    ds_walk_expr(&v, slot, NULL);
    return m->c->refusal_count == before;
}

bool ds_macros(DsCtx *c, SourceFile *sf) {
    const uint32_t before = c->refusal_count;
    Mac m = { .c = c, .sf = sf };
    index_names(&m);
    DsVisitor v = { .ctx = &m, .decl = enter_decl, .stmt = enter_stmt, .expr = enter_expr, .leave_decl = leave_decl,
                    .leave_expr = leave_expr };
    ds_walk_file(&v, sf);
    expand_members(&m, NULL, &sf->decls, &sf->decl_count);
    if (m.added.count > 0) {
        AstDecl **all = ARENA_ALLOC_N(c->arena, AstDecl *, sf->decl_count + m.added.count);
        for (uint32_t i = 0; i < sf->decl_count; i++) all[i] = sf->decls[i];
        for (uint32_t i = 0; i < m.added.count; i++) all[sf->decl_count + i] = (AstDecl *)m.added.items[i];
        sf->decls = all;
        sf->decl_count += m.added.count;
    }
    return c->refusal_count == before;
}
