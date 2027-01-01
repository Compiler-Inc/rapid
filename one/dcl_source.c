/* dcl_source.c: from a syntax tree to records: names first, members second, then the members that nobody wrote, and the
 * declarations inside bodies. */
#include "dcl_image.h"
#include "dcl_in.h"
#include "module_image.h"
#include "parser.h"
#include "spi_words.h"
#include "../sdk/target.h"

#include "desugar.h"
#include "tq.h"

#include <string.h>

/* ---- Reading the syntax tree ---- */

const AstAttr *dcl_get_attr(AstAttrList attrs, const char *name) {
    for (uint32_t i = 0; i < attrs.count; i++) {
        if (sv_eq_cstr(attrs.items[i].name, name)) return &attrs.items[i];
    }
    return NULL;
}

bool dcl_has_attr(AstAttrList attrs, const char *name) {
    return dcl_get_attr(attrs, name) != NULL;
}

AstAttrList dcl_attrs(const Dcl *d) {
    if (d->kind == DCL_ACCESSOR) return d->acc_ast ? d->acc_ast->attrs : (AstAttrList){0};
    return d->ast ? d->ast->attrs : (AstAttrList){0};
}

bool dcl_is_transparent(const Dcl *d) {
    if (!d || !d->image) return false;
    if ((d->flags & DCL_F_TRANSPARENT) || dcl_has_attr(dcl_attrs(d), "@_transparent")) return true;
    return d->kind == DCL_ACCESSOR && d->parent && dcl_has_attr(dcl_attrs(d->parent), "@_transparent");
}

uint64_t dcl_mods(const Dcl *d) {
    if (d->kind == DCL_ACCESSOR) return d->acc_ast ? d->acc_ast->mods : 0;
    return d->ast ? d->ast->mods : 0;
}

/* The name number *skip in `p`, counted down from there. */
static const AstPattern *pattern_name(const AstPattern *p, uint32_t *skip) {
    if (!p) return NULL;
    switch (p->kind) {
        case PAT_IDENT: return (*skip)-- == 0 ? p : NULL;
        case PAT_VALUE_BINDING: return pattern_name(p->as.binding.inner, skip);
        case PAT_OPTIONAL: return pattern_name(p->as.optional.inner, skip);
        case PAT_ENUM_CASE: return pattern_name(p->as.enum_case.sub_pat, skip);
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) {
                const AstPattern *found = pattern_name(p->as.tuple.elems[i].pat, skip);
                if (found) return found;
            }
            return NULL;
        default: return NULL;
    }
}

const AstIdent *dcl_name_at(const AstDecl *decl, uint32_t sub, uint32_t *binding, const AstPattern **pattern) {
    for (uint32_t i = 0; i < decl->as.var_decl.binding_count; i++) {
        const AstPattern *p = pattern_name(decl->as.var_decl.bindings[i].pattern, &sub);
        if (!p) continue;
        if (binding) *binding = i;
        if (pattern) *pattern = p;
        return &p->as.ident;
    }
    return NULL;
}

static uint32_t count_pattern_names(const AstPattern *p) {
    uint32_t skip = UINT32_MAX;
    (void)pattern_name(p, &skip);
    return UINT32_MAX - skip;
}

uint32_t dcl_name_count(const AstDecl *decl) {
    if (decl->kind == DECL_ENUM_CASE) return decl->as.enum_case.elem_count;
    if (decl->kind != DECL_VAR && decl->kind != DECL_LET) return 1;
    uint32_t count = 0;
    for (uint32_t i = 0; i < decl->as.var_decl.binding_count; i++) {
        count += count_pattern_names(decl->as.var_decl.bindings[i].pattern);
    }
    return count;
}

typedef enum Group { GROUP_NONE = 0, GROUP_NAME, GROUP_MEMBER, GROUP_BROKEN } Group;

/* Which of the two steps enters it, and as what. */
static Group group_of(const AstDecl *a, DclKind *kind) {
    switch (a->kind) {
        case DECL_STRUCT: *kind = DCL_STRUCT; return GROUP_NAME;
        case DECL_CLASS: *kind = DCL_CLASS; return GROUP_NAME;
        case DECL_ACTOR: *kind = DCL_ACTOR; return GROUP_NAME;
        case DECL_ENUM: *kind = DCL_ENUM; return GROUP_NAME;
        case DECL_PROTOCOL: *kind = DCL_PROTOCOL; return GROUP_NAME;
        case DECL_EXTENSION: *kind = DCL_EXTENSION; return GROUP_NAME;
        case DECL_TYPEALIAS: *kind = DCL_TYPEALIAS; return GROUP_NAME;
        case DECL_ASSOCIATEDTYPE: *kind = DCL_ASSOC; return GROUP_NAME;
        case DECL_PRECEDENCEGROUP: *kind = DCL_PRECEDENCE; return GROUP_NAME;
        case DECL_OPERATOR: *kind = DCL_OPERATOR; return GROUP_NAME;
        case DECL_MACRO: *kind = DCL_MACRO; return GROUP_NAME;
        case DECL_FUNC: *kind = DCL_FUNC; return GROUP_MEMBER;
        case DECL_INIT: *kind = DCL_INIT; return GROUP_MEMBER;
        case DECL_DEINIT: *kind = DCL_DEINIT; return GROUP_MEMBER;
        case DECL_SUBSCRIPT: *kind = DCL_SUBSCRIPT; return GROUP_MEMBER;
        case DECL_ENUM_CASE: *kind = DCL_CASE; return GROUP_MEMBER;
        case DECL_VAR: case DECL_LET: *kind = DCL_VAR; return GROUP_MEMBER;
        case DECL_IMPORT: case DECL_STMT: return GROUP_NONE;
        case DECL_POUND_EXPR:                                                   /* expanded: only its arguments are still checked */
            if (a->as.pound_decl.expr->kind == EXPR_POUND_EXPR && a->as.pound_decl.expr->as.pound.choice_count) return GROUP_NONE;
            return GROUP_BROKEN;
        case DECL_IF_CONFIG: case DECL_ERROR: return GROUP_BROKEN;
    }
    return GROUP_BROKEN;
}

static const AstIdent *name_of(const AstDecl *a, uint32_t sub) {
    switch (a->kind) {
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL:
            return &a->as.type_decl.name;
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE: return &a->as.alias_decl.name;
        case DECL_PRECEDENCEGROUP: return &a->as.precedence_decl.name;
        case DECL_MACRO: return &a->as.macro_decl.name;
        case DECL_FUNC: return &a->as.func_decl.name;
        case DECL_ENUM_CASE: return &a->as.enum_case.elems[sub].name;
        case DECL_VAR: case DECL_LET: return dcl_name_at(a, sub, NULL, NULL);
        default: return NULL;
    }
}

/* ---- Access ---- */

static bool access_of_mods(uint64_t mods, DclAccess *out) {
    static const struct { uint64_t mod; DclAccess access; } table[] = {
        {MOD_PRIVATE, DCL_PRIVATE}, {MOD_FILEPRIVATE, DCL_FILEPRIVATE}, {MOD_INTERNAL, DCL_INTERNAL},
        {MOD_PACKAGE, DCL_PACKAGE}, {MOD_PUBLIC, DCL_PUBLIC}, {MOD_OPEN, DCL_OPEN},
    };
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++) {
        if (mods & table[i].mod) {
            *out = table[i].access;
            return true;
        }
    }
    return false;
}

DclAccess dcl_formal_access(const Dcl *d) {
    return dcl_rec(d)->formal;
}

static DclAccess at_most(DclAccess a, DclAccess b) {
    return a < b ? a : b;
}

/* Without a modifier: that of the protocol or enum around it, what the extension says, else internal. */
static DclAccess default_access(const Dcl *parent, DclKind kind) {
    if (parent->kind == DCL_PROTOCOL || kind == DCL_CASE) return dcl_rec(parent)->formal;
    DclAccess access;
    if (parent->kind == DCL_EXTENSION && access_of_mods(dcl_mods(parent), &access)) {
        return access == DCL_PRIVATE ? DCL_FILEPRIVATE : access;
    }
    return DCL_INTERNAL;
}

static void set_access(DclRec *r) {
    const Dcl *parent = r->d.parent;
    DclAccess formal;
    if (r->local) formal = DCL_FILEPRIVATE;
    else if (r->d.kind == DCL_DEINIT) formal = dcl_rec(parent)->formal;
    else if (!access_of_mods(dcl_mods(&r->d), &formal)) formal = default_access(parent, r->d.kind);
    r->formal = formal;
    if (formal == DCL_PRIVATE && parent->kind == DCL_MODULE) formal = DCL_FILEPRIVATE;
    if (parent->kind != DCL_MODULE && parent->access < formal) formal = parent->access;
    r->d.access = formal;
}

/* ---- Flags ---- */

/* The end of the text literal that starts at `i`, behind its closing quotes. */
static uint32_t end_of_text(StrView s, uint32_t i) {
    const bool lines = i + 2 < s.len && s.ptr[i + 1] == '"' && s.ptr[i + 2] == '"';
    const uint32_t quotes = lines ? 3 : 1;
    for (i += quotes; i < s.len; i++) {
        if (s.ptr[i] == '\\') i++;
        else if (s.ptr[i] == '"' && (!lines || (i + 2 < s.len && s.ptr[i + 1] == '"' && s.ptr[i + 2] == '"'))) return i + quotes;
    }
    return s.len;
}

/* The next word, sign or text literal of an attribute's arguments, from *at on. Empty: the end. */
static StrView next_piece(StrView s, uint32_t *at) {
    uint32_t i = *at;
    while (i < s.len) {
        const bool comment = i + 1 < s.len && s.ptr[i] == '/' && (s.ptr[i + 1] == '*' || s.ptr[i + 1] == '/');
        if (!comment && !strchr(" \t\r\n", s.ptr[i])) break;
        if (comment && s.ptr[i + 1] == '/') {
            while (i < s.len && s.ptr[i] != '\n') i++;
        } else if (comment) {
            for (i += 2; i < s.len && !(s.ptr[i] == '/' && s.ptr[i - 1] == '*'); i++) {}
        }
        i++;
    }
    const uint32_t start = i < s.len ? i : s.len;
    if (start == s.len) i = s.len;
    else if (s.ptr[i] == '"') i = end_of_text(s, i);
    else if (!dcl_is_word_char(s.ptr[i])) i++;
    else while (i < s.len && dcl_is_word_char(s.ptr[i])) i++;
    *at = i < s.len ? i : s.len;
    return sv_make(s.ptr + start, *at - start);
}

bool dcl_is_readonly_import(const Dcl *d) {
    if (!d || !d->image || d->kind != DCL_FUNC || (d->flags & DCL_F_DYNAMIC)) return false;
    const AstAttr *attr = dcl_get_attr(dcl_attrs(d), "@_effects");
    if (!attr) return false;
    uint32_t at = 0;
    if (!sv_eq_cstr(next_piece(attr->raw_args, &at), "(")) return false;
    StrView kind = next_piece(attr->raw_args, &at);
    return (sv_eq_cstr(kind, "readnone") || sv_eq_cstr(kind, "readonly")) &&
           sv_eq_cstr(next_piece(attr->raw_args, &at), ")") && !next_piece(attr->raw_args, &at).len;
}

DclInline dcl_inline_hint(const Dcl *d) {
    if (!d) return DCL_INLINE_DEFAULT;
    const AstAttr *attr = dcl_get_attr(dcl_attrs(d), "@inline");
    if (!attr && d->kind == DCL_ACCESSOR && d->parent)
        attr = dcl_get_attr(dcl_attrs(d->parent), "@inline");
    if (!attr) return DCL_INLINE_DEFAULT;
    uint32_t at = 0;
    if (!sv_eq_cstr(next_piece(attr->raw_args, &at), "(")) return DCL_INLINE_DEFAULT;
    StrView kind = next_piece(attr->raw_args, &at);
    if (!sv_eq_cstr(next_piece(attr->raw_args, &at), ")")) return DCL_INLINE_DEFAULT;
    if (sv_eq_cstr(kind, "never")) return DCL_INLINE_NEVER;
    if (sv_eq_cstr(kind, "__always") || sv_eq_cstr(kind, "always")) return DCL_INLINE_ALWAYS;
    return DCL_INLINE_DEFAULT;
}

/* `13.4.1` as major << 16 | minor << 8 | patch; *at moves behind it. */
static uint32_t version_at(StrView args, uint32_t *at) {
    uint32_t parts[3] = {0}, count = 0;
    for (StrView piece = next_piece(args, at); count < 3; piece = next_piece(args, at)) {
        for (uint32_t i = 0; i < piece.len && piece.ptr[i] >= '0' && piece.ptr[i] <= '9'; i++) {
            parts[count] = parts[count] * 10u + (uint32_t)(piece.ptr[i] - '0');
        }
        count++;
        uint32_t next = *at;
        if (!sv_eq_cstr(next_piece(args, &next), ".")) break;
        *at = next;
    }
    return parts[0] << 16 | parts[1] << 8 | parts[2];
}

const char *dcl_system_name(const OneCx *cx) {
    const SdkPlatform *platform = sdk_platform(cx->options->platform);
    return platform ? platform->name : "iOS";
}

static bool names_system(const OneCx *cx, StrView word) {
    return sv_eq_cstr(word, dcl_system_name(cx)) || (cx->options->platform == SDK_MACOS && sv_eq_cstr(word, "OSX"));
}

/* Effective Swift version for `@available(swift ...)`: 4.1.50 in mode 4, 4.2 in mode 4.2, 5.10 in mode 5, 6.4 in mode 6. */
static uint32_t swift_version_of(const OneCx *cx) {
    const uint32_t mode = cx->options->language_mode ? cx->options->language_mode : 6u;
    if (mode == 4u)
        return cx->options->language_mode_minor == 2u ? (4u << 16 | 2u << 8) : (4u << 16 | 1u << 8 | 50u);
    return mode <= 5u ? (5u << 16 | 10u << 8) : (mode << 16 | 4u << 8);
}

/* `@available(iOS, unavailable, ...)`, `@available(macOS, obsoleted: 12)`, `@available(swift 9)`, `@available(swift, obsoleted: 5)`. */
static bool says_unavailable(const OneCx *cx, StrView args) {
    uint32_t at = 0;
    StrView piece = next_piece(args, &at);
    if (sv_eq_cstr(piece, "(")) piece = next_piece(args, &at);
    const bool ours = names_system(cx, piece);
    const bool is_swift = sv_eq_cstr(piece, "swift");
    const bool any_os = sv_eq_cstr(piece, "anyAppleOS");
    const bool star = sv_eq_cstr(piece, "*");
    if (!ours && !is_swift && !any_os && !star) return false;
    const uint32_t current = is_swift ? swift_version_of(cx) : cx->options->min_os;
    /* Shorthand `@available(swift 9)` (no comma before the version). */
    if (is_swift) {
        uint32_t peek = at;
        const StrView next = next_piece(args, &peek);
        if (next.len && next.ptr[0] >= '0' && next.ptr[0] <= '9') {
            const uint32_t introduced = version_at(args, &at);
            return introduced > current;
        }
    }
    bool starts = false, inside = false;                                     /* behind a comma; that is all of it so far */
    while ((piece = next_piece(args, &at)).len) {
        const bool ends = sv_eq_cstr(piece, ",") || sv_eq_cstr(piece, ")");
        if (ends && inside) return true;
        if (starts && (sv_eq_cstr(piece, "obsoleted") || (is_swift && sv_eq_cstr(piece, "introduced")))) {
            const bool is_obsoleted = sv_eq_cstr(piece, "obsoleted");
            uint32_t peek = at;
            if (sv_eq_cstr(next_piece(args, &peek), ":")) {
                at = peek;
                const uint32_t ver = version_at(args, &at);
                if (is_obsoleted && current && current >= ver) return true;
                if (!is_obsoleted && is_swift && ver > current) return true;
            }
            inside = false;
            starts = false;
            continue;
        }
        inside = starts && sv_eq_cstr(piece, "unavailable");
        starts = ends;
    }
    return inside;
}

static bool is_unavailable(const OneCx *cx, AstAttrList attrs) {
    for (uint32_t i = 0; i < attrs.count; i++) {
        if (!sv_eq_cstr(attrs.items[i].name, "@available")) continue;
        if (says_unavailable(cx, attrs.items[i].raw_args)) return true;
    }
    return false;
}

/* `(macOS 13, iOS 16, *)` or `(macOS, introduced: 13)`: the newest version for our system by name in *own, for all of them
 * in *all. */
static void introduced_in(const OneCx *cx, StrView args, uint32_t *own, uint32_t *all) {
    uint32_t at = 0;
    StrView first = {0}, word = {0};                                         /* the word that the next version is for */
    for (StrView piece = next_piece(args, &at); piece.len; piece = next_piece(args, &at)) {
        if (piece.ptr[0] >= '0' && piece.ptr[0] <= '9') {
            const bool ours = names_system(cx, word);
            uint32_t *to = ours ? own : sv_eq_cstr(word, "anyAppleOS") ? all : NULL;
            at = (uint32_t)(piece.ptr - args.ptr);
            const uint32_t version = version_at(args, &at);
            if (to && version > *to) *to = version;
        } else if (dcl_is_word_char(piece.ptr[0])) {
            if (!first.len) first = piece;
            word = sv_eq_cstr(piece, "introduced") ? first : piece;
        }
    }
}

bool dcl_says_unavailable(const OneCx *cx, const Dcl *d) { return is_unavailable(cx, dcl_attrs(d)); }

uint32_t dcl_version_in(const OneCx *cx, StrView args) {
    uint32_t own = 0, all = 0;
    introduced_in(cx, args, &own, &all);
    return own ? own : all;
}

uint32_t dcl_written_system(const OneCx *cx, const Dcl *d) {
    const AstAttrList attrs = dcl_attrs(d);
    uint32_t own = 0, all = 0;
    for (uint32_t i = 0; i < attrs.count; i++) {
        if (sv_eq_cstr(attrs.items[i].name, "@available")) introduced_in(cx, attrs.items[i].raw_args, &own, &all);
    }
    return own ? own : all;
}

bool dcl_needs_newer(const OneCx *cx, const Dcl *d) { return dcl_written_system(cx, d) > cx->options->min_os; }

static bool makes_objc(AstAttrList attrs) {
    static const char *const names[] = {"@objc", "@IBAction", "@IBOutlet", "@IBInspectable", "@IBSegueAction",
                                        "@GKInspectable", "@NSManaged"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (dcl_has_attr(attrs, names[i])) return true;
    }
    return false;
}

/* What the words in front of a declaration say. */
static uint32_t written_flags(const OneCx *cx, const AstDecl *a, DclKind kind) {
    static const struct { uint64_t mod; uint32_t flag; } table[] = {
        {MOD_STATIC | MOD_CLASS, DCL_F_STATIC}, {MOD_FINAL, DCL_F_FINAL}, {MOD_OVERRIDE, DCL_F_OVERRIDE},
        {MOD_MUTATING, DCL_F_MUTATING}, {MOD_CONSUMING, DCL_F_CONSUMING}, {MOD_BORROWING, DCL_F_BORROWING},
        {MOD_DYNAMIC, DCL_F_DYNAMIC}, {MOD_OPTIONAL, DCL_F_OPTIONAL}, {MOD_REQUIRED, DCL_F_REQUIRED},
        {MOD_CONVENIENCE, DCL_F_CONVENIENCE}, {MOD_INDIRECT, DCL_F_INDIRECT}, {MOD_LAZY, DCL_F_LAZY},
        {MOD_ASYNC, DCL_F_ASYNC}, {MOD_THROWS | MOD_RETHROWS, DCL_F_THROWS},
    };
    uint32_t flags = 0;
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++) {
        if (a->mods & table[i].mod) flags |= table[i].flag;
    }
    if (kind == DCL_DEINIT && (a->mods & MOD_ISOLATED)) flags |= DCL_F_ISOLATED_DEINIT;
    if (a->attrs.count == 0) return flags;
    if (makes_objc(a->attrs)) flags |= DCL_F_OBJC;
    if (dcl_has_attr(a->attrs, "@NSManaged")) flags |= DCL_F_DYNAMIC;
    /* Names are registered before expansion normalizes the legacy spelling. */
    if (dcl_has_attr(a->attrs, "@frozen") || dcl_has_attr(a->attrs, "@_frozen")) flags |= DCL_F_FROZEN;
    if (dcl_has_attr(a->attrs, "@_transparent")) flags |= DCL_F_TRANSPARENT | DCL_F_INLINABLE;
    if (dcl_has_attr(a->attrs, "@inlinable") || dcl_has_attr(a->attrs, "@_alwaysEmitIntoClient") ||
        dcl_has_attr(a->attrs, "@backDeployed")) flags |= DCL_F_INLINABLE;
    if (dcl_has_attr(a->attrs, "@_marker")) flags |= DCL_F_MARKER;
    if (dcl_has_attr(a->attrs, "@main") || dcl_has_attr(a->attrs, "@UIApplicationMain") ||
        dcl_has_attr(a->attrs, "@NSApplicationMain")) flags |= DCL_F_MAIN;
    if (dcl_has_attr(a->attrs, "@_rawLayout")) flags |= DCL_F_RAW_LAYOUT;
    if (dcl_has_attr(a->attrs, "@_moveOnly")) flags |= DCL_F_NONCOPYABLE;
    if (is_unavailable(cx, a->attrs)) flags |= DCL_F_UNAVAILABLE;
    return flags;
}

static bool is_class_like(const Dcl *d) {
    return d && (d->kind == DCL_CLASS || d->kind == DCL_ACTOR);
}

/* Declared in the class itself or in an extension of it. */
const Dcl *dcl_class_around(const Dcl *d) {
    const Dcl *p = d->parent;
    if (p && p->kind == DCL_EXTENSION) p = dcl_rec(p)->body->nominal;
    return is_class_like(p) ? p : NULL;
}

static DsWalk look_for_self_init(void *found, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    const AstExpr *e = *slot;
    if (e->kind == EXPR_CLOSURE) return DS_SKIP;
    const AstExpr *base = e->kind == EXPR_MEMBER ? e->as.member.base : NULL;
    if (!base || base->kind != EXPR_SELF || !sv_eq_cstr(e->as.member.member.name, "init")) return DS_GO;
    *(bool *)found = true;
    return DS_STOP;
}

static DsWalk leave_out(void *found, AstDecl **slot, const DsScope *scope) {
    (void)found, (void)scope;
    return (*slot)->kind == DECL_VAR || (*slot)->kind == DECL_LET ? DS_GO : DS_SKIP;
}

/* Nobody writes `convenience` in an actor: an init is that if it calls another one on self. */
static bool hands_over(const AstDecl *init) {
    bool found = false;
    const DsVisitor v = {.ctx = &found, .expr = look_for_self_init, .decl = leave_out};
    for (uint32_t i = 0; i < init->as.func_decl.body_count && !found; i++) ds_walk_stmt(&v, &init->as.func_decl.body[i], NULL);
    return found;
}

/* What follows from where a member stands. Needs the settled record of what is around it. */
static uint32_t flags_from_place(const DclRec *r, uint32_t flags) {
    const Dcl *parent = r->d.parent, *cls = dcl_class_around(&r->d);
    if (parent->kind == DCL_PROTOCOL && (parent->flags & DCL_F_OBJC) && r->d.kind != DCL_ASSOC) flags |= DCL_F_OBJC;
    if (parent->kind == DCL_EXTENSION && dcl_has_attr(dcl_attrs(parent), "@objc")) flags |= DCL_F_OBJC;
    if (parent->kind == DCL_CASE || r->d.kind == DCL_CASE) flags |= parent->flags & DCL_F_INDIRECT;
    if (cls && r->d.kind != DCL_DEINIT && !dcl_is_type(&r->d)) {     /* a class in a final class can have subclasses */
        const bool written_static = r->d.ast && (r->d.ast->mods & MOD_STATIC);
        const bool in_extension = parent->kind == DCL_EXTENSION && !(flags & (DCL_F_OBJC | DCL_F_DYNAMIC));
        const bool in_final = (cls->flags & DCL_F_FINAL) && r->d.kind != DCL_INIT;
        if (written_static || in_extension || in_final || (flags & DCL_F_LET)) flags |= DCL_F_FINAL;
        if (cls->kind == DCL_ACTOR && r->d.kind == DCL_INIT && r->d.ast && hands_over(r->d.ast)) flags |= DCL_F_CONVENIENCE;
    }
    if (parent->flags & DCL_F_UNAVAILABLE) flags |= DCL_F_UNAVAILABLE;
    if (dcl_has_attr(dcl_attrs(&r->d), "@nonobjc")) flags &= ~(uint32_t)DCL_F_OBJC;
    return flags;
}

static bool is_iuo(const AstType *t) {
    t = dcl_plain_type(t);
    return t && t->kind == TYPE_IUO;
}

static uint32_t member_flags(const OneCx *cx, const DclRec *r) {
    const AstDecl *a = r->d.ast;
    uint32_t flags = written_flags(cx, a, r->d.kind);
    if (r->d.kind == DCL_VAR) {
        uint32_t binding = 0;
        (void)dcl_name_at(a, r->d.sub, &binding, NULL);
        const AstPatternBinding *b = &a->as.var_decl.bindings[binding];
        if (a->kind == DECL_LET) flags |= DCL_F_LET;
        if (is_iuo(b->type)) flags |= DCL_F_IUO;
        for (uint32_t i = 0; i < b->accessor_count; i++) {
            if (b->accessors[i].is_async) flags |= DCL_F_ASYNC;
            if (b->accessors[i].is_throws) flags |= DCL_F_THROWS;
        }
    } else if (r->d.kind == DCL_CASE) {
        if (a->as.enum_case.is_indirect) flags |= DCL_F_INDIRECT;
    } else if (r->d.kind != DCL_DEINIT) {
        if (a->as.func_decl.failable.len) flags |= DCL_F_FAILABLE;
        if (sv_eq_cstr(a->as.func_decl.failable, "!")) flags |= DCL_F_IUO;
        if (is_iuo(a->as.func_decl.ret_type)) flags |= DCL_F_IUO;
        for (uint32_t i = 0; i < a->as.func_decl.accessor_count; i++) {
            if (a->as.func_decl.accessors[i].is_async) flags |= DCL_F_ASYNC;
            if (a->as.func_decl.accessors[i].is_throws) flags |= DCL_F_THROWS;
        }
    }
    return flags_from_place(r, flags);
}

/* ---- Entering ---- */

/* A type knows which of its extensions have a name, so that a lookup leaves the others alone. */
static void name_in_extension(OneCx *cx, const Dcl *ext, StrView name) {
    const Dcl *type = dcl_rec(ext)->body->nominal;
    if (!type) return;                                                       /* add_extension does it */
    DclNames *names = &dcl_body_of(cx, type)->in_extensions;
    dcl_names_add(dcl_table(cx)->arena, names, name, ext);
}

static void enter_name(OneCx *cx, const Dcl *d, DclNames *names) {
    dcl_names_add(dcl_table(cx)->arena, names, d->name, d);
    if (d->parent && d->parent->kind == DCL_EXTENSION) name_in_extension(cx, d->parent, d->name);
}

static void enter(OneCx *cx, DclRec *r, DclVec *list, DclNames *names) {
    *ONE_PUSH(dcl_table(cx)->arena, list) = &r->d;
    if (r->d.kind != DCL_EXTENSION) enter_name(cx, &r->d, names);
}

static DclRec *make_from_ast(OneCx *cx, DclKind kind, const AstDecl *a, uint32_t sub, const Dcl *parent) {
    const AstIdent *id = name_of(a, sub);
    StrView name = id                         ? id->name
                   : kind == DCL_INIT         ? sv_from_cstr("init")
                   : kind == DCL_DEINIT       ? sv_from_cstr("deinit")
                   : kind == DCL_SUBSCRIPT    ? sv_from_cstr("subscript")
                   : kind == DCL_OPERATOR     ? a->as.operator_decl.op
                                              : sv_empty();
    DclRec *r = dcl_new(cx, kind, name, parent);
    r->d.ast = a;
    r->d.sub = sub;
    r->d.loc = id && id->loc.line ? id->loc : a->loc;
    if ((kind == DCL_INIT || kind == DCL_SUBSCRIPT) && a->as.func_decl.name.loc.line) r->d.loc = a->as.func_decl.name.loc;     /* behind the modifiers */
    dcl_put_ast(cx, a, sub, &r->d);
    return r;
}

/* A type with the types inside it, an extension, an alias. */
static DclRec *add_name(OneCx *cx, DclFile *file, const AstDecl *a, DclKind kind, const Dcl *parent) {
    DclTable *t = dcl_table(cx);
    DclRec *r = make_from_ast(cx, kind, a, 0, parent);
    r->in = file;
    r->mod = file->mod;
    r->d.image = file->mod->image;
    r->d.file = file->mod->image ? UINT32_MAX : file->index;
    r->d.flags = written_flags(cx, a, kind);
    set_access(r);                                                           /* again when it is settled */
    *ONE_PUSH(t->arena, &t->unsettled) = &r->d;
    if (kind == DCL_EXTENSION) *ONE_PUSH(t->arena, &t->loose_extensions) = &r->d;
    if (!dcl_is_type(&r->d) && kind != DCL_PROTOCOL && kind != DCL_EXTENSION) return r;
    if (dcl_has_attr(a->attrs, "@_implementationOnly")) file->mod->has_implementation_type = true;
    DclBody *body = dcl_body_of(cx, &r->d);
    for (uint32_t i = 0; i < a->as.type_decl.member_count; i++) {
        const AstDecl *m = a->as.type_decl.members[i];
        DclKind member_kind;
        if (group_of(m, &member_kind) != GROUP_NAME) continue;
        enter(cx, add_name(cx, file, m, member_kind, &r->d), &body->members, &body->names);
    }
    return r;
}

static const char *what_is_broken(const AstDecl *a) {
    if (a->kind == DECL_POUND_EXPR) {
        StrView name = a->as.pound_decl.expr && a->as.pound_decl.expr->kind == EXPR_POUND_EXPR
                           ? a->as.pound_decl.expr->as.pound.name : sv_empty();
        if (sv_eq_cstr(name, "#warning") || sv_eq_cstr(name, "#error") || sv_eq_cstr(name, "#sourceLocation")) return NULL;
        return "a macro is not expanded";
    }
    return a->kind == DECL_IF_CONFIG ? "a #if is left in the tree" : "a declaration that did not parse";
}

static bool refuse_broken(OneCx *cx, const AstDecl *a) {
    const bool macro = a->kind == DECL_POUND_EXPR;
    return one_refuse(cx, ONE_DECLS, a->kind == DECL_ERROR ? ONE_WHY_SOURCE : macro ? ONE_WHY_UNKNOWN : ONE_WHY_BUG,
                      macro ? ONE_CAP_MACROS : ONE_CAP_BASE, a->loc, "%s", what_is_broken(a));
}

/* All names of one AstDecl. */
static bool add_member(OneCx *cx, DclFile *file, const AstDecl *a, const Dcl *parent, DclVec *list, DclNames *names,
                       const char **open);

/* Second step for a type, once: a subclass may have asked for it already. The list is made anew, since expansion may have
 * changed the order. What nobody wrote comes later: a class may stand inside its own superclass, whose inits it needs. */
static bool fill_body(OneCx *cx, DclFile *file, const Dcl *type) {
    DclBody *body = dcl_body_of(cx, type);
    if (body->members_in) return !body->broken;
    body->members = (DclVec){0};
    body->names = (DclNames){0};
    body->open = NULL;
    bool ok = true;
    DclTable *t = dcl_table(cx);
    t->filling++;
    for (uint32_t i = 0; i < type->ast->as.type_decl.member_count; i++) {
        ok &= add_member(cx, file, type->ast->as.type_decl.members[i], type, &body->members, &body->names, &body->open);
    }
    body->members_in = true;
    body->broken = !ok;
    t->filling--;
    if (type->kind != DCL_PROTOCOL && type->kind != DCL_EXTENSION) *ONE_PUSH(t->arena, &t->incomplete) = type;
    if (type->kind == DCL_ENUM) dcl_lists_outdated(cx, type);
    return ok;
}

static void complete(OneCx *cx, const Dcl *type) {
    DclBody *body = dcl_body_of(cx, type);
    if (body->completed) return;
    body->completed = true;
    dcl_link_init_accessors(cx, type);
    dcl_add_unwritten(cx, type);
    if (dcl_table(cx)->complete && dcl_is_local(type) &&
        (type->kind == DCL_CLASS || type->kind == DCL_ACTOR)) {
        const uint32_t count = body->members.count;
        for (uint32_t i = 0; i < count; i++) dcl_infer_objc(cx, body->members.items[i]);
    }
}

static void complete_types(OneCx *cx) {
    DclTable *t = dcl_table(cx);
    if (t->filling) return;
    for (uint32_t i = 0; i < t->incomplete.count; i++) complete(cx, t->incomplete.items[i]);
    t->incomplete.count = 0;
}

static bool has_body(const Dcl *d) {
    return dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_EXTENSION;
}

static void wake_lost_extensions(DclTable *t) {
    for (uint32_t i = 0; i < t->lost_extensions.count; i++) {
        *ONE_PUSH(t->arena, &t->loose_extensions) = t->lost_extensions.items[i];
    }
    t->lost_extensions.count = 0;
}

static bool add_member(OneCx *cx, DclFile *file, const AstDecl *a, const Dcl *parent, DclVec *list, DclNames *names,
                       const char **open) {
    DclKind kind = DCL_VAR;
    switch (group_of(a, &kind)) {
        case GROUP_NONE: return true;
        case GROUP_BROKEN:
            if (!what_is_broken(a)) return true;
            *open = what_is_broken(a);
            return refuse_broken(cx, a);
        case GROUP_NAME: {
            const Dcl *d = dcl_of_ast(cx, a, 0);
            if (!d) {                                    /* made by expansion */
                d = &add_name(cx, file, a, kind, parent)->d;
                wake_lost_extensions(dcl_table(cx));
                dcl_settle(cx);
            }
            enter(cx, dcl_rec(d), list, names);
            return has_body(d) ? fill_body(cx, file, d) : true;
        }
        case GROUP_MEMBER: break;
    }
    const uint32_t count = dcl_name_count(a);
    const bool derived = dcl_of_ast(cx, a, UINT32_MAX) != NULL;
    for (uint32_t i = 0; i < count; i++) {
        const Dcl *known = dcl_of_ast(cx, a, i);
        DclRec *r = known ? dcl_rec(known) : make_from_ast(cx, kind, a, i, parent);
        if (!known) {
            r->in = file;
            r->mod = file->mod;
            r->d.image = file->mod->image;
            r->d.file = file->mod->image ? UINT32_MAX : file->index;
            set_access(r);
            r->d.flags = member_flags(cx, r);
            if (derived) r->d.flags |= DCL_F_IMPLICIT;
            r->settled = true;
        }
        enter(cx, r, list, names);
    }
    return true;
}

/* ---- @abi ---- */

/* `@abi(func old(_ x: Int))` holds a whole declaration without a body, for the place that the attribute is written in. It is
 * parsed as a member of a type, since an init or a subscript is allowed only there, and as in an interface, where functions
 * have no bodies. */
const Dcl *dcl_abi_decl(OneCx *cx, const Dcl *d) {
    const DclRec *of = dcl_rec(d);
    StrView text = sv_empty();
    for (uint32_t i = 0; d->ast && i < d->ast->attrs.count; i++) {
        if (sv_eq_cstr(d->ast->attrs.items[i].name, "@abi")) text = d->ast->attrs.items[i].raw_args;
    }
    if (!text.len || of->local || (!of->in && !dcl_from_image(d))) return NULL;
    if (text.ptr[0] == '(' && text.ptr[text.len - 1] == ')') text = sv_make(text.ptr + 1, text.len - 2);
    Arena *arena = dcl_table(cx)->arena;
    const char *source = one_printf(arena, "// swift-interface-format-version: 1.0\nstruct T {\n%.*s\n}\n", (int)text.len, text.ptr);
    ParseResult result = {0};
    const SourceFile *file = parse_source_file(arena, source, (uint32_t)strlen(source), &result);
    if (!file || !result.ok || file->decl_count != 1 || file->decls[0]->kind != DECL_STRUCT) return NULL;
    const AstDecl *around = file->decls[0], *a = around->as.type_decl.member_count == 1 ? around->as.type_decl.members[0] : NULL;
    DclKind kind = DCL_VAR;
    if (!a || group_of(a, &kind) != GROUP_MEMBER || kind != d->kind || dcl_name_count(a) != 1) return NULL;
    DclRec *r = make_from_ast(cx, kind, a, 0, d->parent);
    r->in = of->in;
    r->mod = of->mod;
    if (dcl_from_image(d)) {                                                  /* the image has no record of this one: ask its tree */
        DclMod *mod = ONE_NEW(arena, DclMod);
        *mod = *of->mod;
        mod->ops = NULL;
        r->mod = mod;
    }
    r->formal = of->formal;
    r->d.access = d->access;
    r->d.image = d->image;
    r->d.file = d->file;
    r->d.flags = member_flags(cx, r);
    r->settled = true;
    return (r->d.flags & DCL_F_STATIC) == (d->flags & DCL_F_STATIC) ? &r->d : NULL;
}

/* ---- Files ---- */

/* What a weakly linked module re-exports may be missing with it. */
static void mark_weak(DclMod *mod) {
    if (!mod || mod->weakly_imported) return;
    mod->weakly_imported = true;
    for (uint32_t i = 0; i < mod->files.count; i++) {
        const DclFile *file = mod->files.items[i];
        for (uint32_t k = 0; k < file->imports.count; k++)
            if (file->imports.items[k].exported) mark_weak(file->imports.items[k].mod);
    }
}

static bool is_builtin_module(StrView name) {
    return sv_eq_cstr(name, "Builtin");
}

/* NULL: the module imports itself. */
static const DclImport *add_import(OneCx *cx, DclFile *file, const AstDecl *a) {
    StrView path = a->as.import_decl.path;
    uint32_t dot = 0;
    while (dot < path.len && path.ptr[dot] != '.') dot++;
    DclAccess access = DCL_PUBLIC;
    if (!dcl_has_attr(a->attrs, "@_exported")) {
        if (!access_of_mods(a->mods, &access))
            access = one_feature(cx->options, "InternalImportsByDefault") ? DCL_INTERNAL : DCL_PUBLIC;
    }
    DclImport import = {.module = sv_make(path.ptr, dot),
                        .exported = dcl_has_attr(a->attrs, "@_exported"),      /* `public import` hands nothing on */
                        .testable = dcl_has_attr(a->attrs, "@testable"),
                        .implementation_only = dcl_has_attr(a->attrs, "@_implementationOnly"),
                        .weak = dcl_has_attr(a->attrs, "@_weakLinked"),
                        .access = access,
                        .spi = spi_has_group(&a->attrs) ? &a->attrs : NULL,
                        .preconcurrency = dcl_has_attr(a->attrs, "@preconcurrency")};
    if (a->as.import_decl.import_kind.len && dot < path.len) {
        uint32_t last = path.len;
        while (last > dot && path.ptr[last - 1] != '.') last--;
        import.member = sv_make(path.ptr + last, path.len - last);
        import.submodule = last - 1 > dot;
    } else {
        import.submodule = dot < path.len;
    }
    import.mod = dcl_mod_named(cx, import.module, false);
    if (import.mod && import.mod->image == 0 && file->mod->image == 0) return NULL;
    if (import.weak && !file->mod->image) mark_weak(import.mod);
    *ONE_PUSH(dcl_table(cx)->arena, &file->imports) = import;
    dcl_table(cx)->import_gen++;
    if (import.exported) file->has_exported = true;
    if (import.implementation_only) file->has_implementation_only = true;
    return &file->imports.items[file->imports.count - 1];
}

/* Whether @testable may be said of an import. A module of headers alone has nothing that is internal, and those of the SDK
 * were not built for tests. */
static bool is_testable(OneCx *cx, const DclImport *import) {
    if (import->mod->built_here) return import->mod->testable;
    const SdkImage *sdk = dcl_sdk_image(cx);
    const SdkModuleId id = sdk ? sdk_find_module(sdk, import->module) : 0;
    SdkModule module;
    return !id || !sdk_module(sdk, id, &module) || !(module.flags & SDK_MOD_SWIFT);
}

/* The path can stand behind attributes and comments. A generated path can have no source range. */
static SrcLoc import_location(const OneCx *cx, const DclFile *file, const AstDecl *a) {
    SrcLoc loc = a->loc;
    if (file->index >= cx->module->file_count) return loc;
    const StrView source = cx->module->files[file->index].text, path = a->as.import_decl.path;
    const uintptr_t start = (uintptr_t)path.ptr - (uintptr_t)source.ptr;
    if (start < loc.offset || start > source.len || path.len > source.len - start) return loc;
    while (loc.offset < start) {
        const bool newline = source.ptr[loc.offset++] == '\n';
        loc.line += newline;
        loc.col = newline ? 1 : loc.col + 1;
    }
    loc.len = path.len;
    return loc;
}

static bool take_import(OneCx *cx, DclFile *file, const AstDecl *a) {
    const DclImport *import = add_import(cx, file, a);
    if (!import) return true;
    if (!import->mod && is_builtin_module(import->module)) {
        const SrcLoc loc = import_location(cx, file, a);
        if (!one_feature(cx->options, "BuiltinModule"))
            return one_refuse(cx, ONE_DECLS, ONE_WHY_SOURCE, ONE_CAP_BASE, loc, "no such module 'Builtin'");
        if (import->testable)
            return one_refuse(cx, ONE_DECLS, ONE_WHY_SOURCE, ONE_CAP_BASE, loc, "module 'Builtin' was not compiled for testing");
        if (a->as.import_decl.import_kind.len || import->submodule || import->exported || import->weak || import->spi)
            return one_refuse(cx, ONE_DECLS, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, loc, "only a direct import of Builtin is supported");
        return true;
    }
    if (!import->mod) return one_refuse(cx, ONE_DECLS, ONE_WHY_UNKNOWN, ONE_CAP_BASE, a->loc,
                                          "an imported module is not available: '%.*s'",
                                          (int)import->module.len, import->module.ptr);
    if (import->implementation_only && cx->options->warnings_as_errors && !cx->options->suppress_warnings &&
        (cx->options->evolution || !one_feature(cx->options, "CheckImplementationOnly")))
        return one_refuse(cx, ONE_DECLS, ONE_WHY_SOURCE, ONE_CAP_BASE, import_location(cx, file, a),
                          cx->options->evolution ? "'@_implementationOnly' is deprecated, use 'internal import' instead" :
                          "'@_implementationOnly' without library evolution requires the CheckImplementationOnly feature");
    if (!import->testable || is_testable(cx, import)) return true;
    return one_refuse(cx, ONE_DECLS, ONE_WHY_SOURCE, ONE_CAP_BASE, a->loc, "module '%.*s' was not compiled for testing",
                      (int)import->module.len, import->module.ptr);
}

static DclFile *find_file(OneCx *cx, const SourceFile *source, uint32_t index) {
    const DclTable *t = dcl_table(cx);
    const uint32_t mod = UINT32_MAX - index < t->mods.count ? UINT32_MAX - index : 0;
    const DclMod *m = t->mods.items[mod];
    for (uint32_t i = m->files.count; i-- > 0;) {
        if (m->files.items[i]->source == source) return m->files.items[i];
    }
    return NULL;
}

/* `index` of a library file is UINT32_MAX minus the number of its module: see dcl_add_library. */
bool dcl_add_underlying_module(OneCx *cx) {
    return !cx->options->import_underlying_module || dcl_load_underlying(cx, dcl_rec(dcl_this_module(cx))->mod);
}

bool dcl_load_underlying(OneCx *cx, DclMod *own) {
    const StrView name = own->name;
    DclTable *t = dcl_table(cx);
    if (own->bridging) {
        return one_refuse(cx, ONE_DECLS, ONE_WHY_SOURCE, ONE_CAP_BASE, one_no_loc(),
                          "using bridging headers with framework targets is unsupported");
    }
    const uint32_t mods_before = t->mods.count;
    t->hidden_module = own;
    const bool loaded = dcl_add_map_module(cx, name);
    t->hidden_module = NULL;
    if (!loaded) return false;
    DclMod *underlying = NULL;
    for (uint32_t i = mods_before; i < t->mods.count; i++) {
        if (sv_eq(t->mods.items[i]->name, name) && t->mods.items[i]->over) {
            underlying = t->mods.items[i];
            break;
        }
    }
    if (!underlying) {
        return one_refuse(cx, ONE_DECLS, ONE_WHY_SOURCE, ONE_CAP_BASE, one_no_loc(),
                          "underlying Objective-C module '%.*s' not found", (int)name.len, name.ptr);
    }
    own->bridging = underlying;
    if (!own->image && !dcl_mod_named(cx, sv_from_cstr("__ObjC"), false))
        dcl_names_add(t->arena, &t->mod_names, sv_from_cstr("__ObjC"), underlying->dcl);
    t->import_gen++;
    return true;
}

bool dcl_add_names(OneCx *cx, SourceFile *source, uint32_t index) {
    DclTable *t = dcl_table(cx);
    (void)dcl_this_module(cx);
    const bool library = UINT32_MAX - index < t->mods.count && index != ONE_NO_FILE;
    DclMod *mod = t->mods.items[library ? UINT32_MAX - index : 0];
    DclFile *file = ONE_NEW(t->arena, DclFile);
    file->source = source;
    file->mod = mod;
    file->index = index;
    *ONE_PUSH(t->arena, &mod->files) = file;
    mod->files_to_fill++;
    wake_lost_extensions(t);
    bool ok = true;
    for (uint32_t i = 0; i < source->decl_count; i++) {
        const AstDecl *a = source->decls[i];
        if (!library && !dcl_expand_distributed(cx, source->decls[i])) return false;
        DclKind kind;
        if (a->kind == DECL_IMPORT) {
            if (library) (void)add_import(cx, file, a);
            else ok = take_import(cx, file, a) && ok;
        } else if (group_of(a, &kind) == GROUP_NAME) {
            enter(cx, add_name(cx, file, a, kind, mod->dcl), &file->top, &mod->names);
        }
    }
    return ok;
}

bool dcl_add_members(OneCx *cx, SourceFile *source, uint32_t index) {
    DclFile *file = find_file(cx, source, index);
    if (!file) return one_refuse(cx, ONE_DECLS, ONE_WHY_BUG, ONE_CAP_BASE, one_no_loc(), "members before names");
    dcl_settle(cx);
    DclVec names_before = file->top;
    file->top = (DclVec){0};
    DclNames scratch = {0};
    bool ok = true;
    for (uint32_t i = 0; i < source->decl_count; i++) {
        const AstDecl *a = source->decls[i];
        DclKind kind;
        const bool new_name = group_of(a, &kind) == GROUP_NAME && !dcl_of_ast(cx, a, 0);
        ok &= add_member(cx, file, a, file->mod->dcl, &file->top, &scratch, &file->open);
        if (group_of(a, &kind) == GROUP_NAME && !new_name) continue;         /* found by name since the first step */
        for (uint32_t s = 0, n = dcl_name_count(a); s < n; s++) {
            const Dcl *d = dcl_of_ast(cx, a, s);
            if (d && d->kind != DCL_EXTENSION) dcl_names_add(dcl_table(cx)->arena, &file->mod->names, d->name, d);
        }
    }
    (void)names_before;
    if (!file->members_in) file->mod->files_to_fill--;
    file->members_in = true;
    complete_types(cx);
    return ok;
}

void dcl_forget(OneCx *cx, const AstDecl *decl) {
    const Dcl *first = dcl_of_ast(cx, decl, 0);
    if (!first) return;
    DclVec *top = &dcl_rec(first)->in->top;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < top->count; i++) if (top->items[i]->ast != decl) top->items[kept++] = top->items[i];
    top->count = kept;
}

bool dcl_add_source(OneCx *cx, SourceFile *source, uint32_t index) {
    bool names = dcl_add_names(cx, source, index);
    return dcl_add_members(cx, source, index) && names;
}

/* ---- What waits for the names of all files ---- */

static void add_extension(OneCx *cx, const Dcl *type, const Dcl *ext) {
    DclVec *list = &dcl_body_of(cx, type)->extensions;
    *ONE_PUSH(dcl_table(cx)->arena, list) = ext;
    dcl_lists_outdated(cx, type);
    for (uint32_t i = list->count - 1; i > 0 && list->items[i - 1]->id > ext->id; i--) {
        list->items[i] = list->items[i - 1];
        list->items[i - 1] = ext;
    }
    const DclNames *names = &dcl_rec(ext)->body->names;
    for (uint32_t i = 0; i < names->entries.count; i++) name_in_extension(cx, ext, names->entries.items[i].d->name);
}

/* Binding an extension can raise its access from the provisional internal value set before binding; pass that increase down
 * to nested declarations and already-bound extensions so later extensions in the same settle pass see their real access. */
static void promote_access(const Dcl *d) {
    DclRec *r = dcl_rec(d);
    bool changed = false;
    if (d->kind == DCL_EXTENSION) {
        const Dcl *type = r->body->nominal;
        if (!type) return;
        if (type->access > r->d.access) {
            r->d.access = type->access;
            changed = true;
        }
    } else if (d->parent && d->parent->kind != DCL_MODULE) {
        DclAccess want = r->formal;
        if (d->parent->access < want) want = d->parent->access;
        if (want > r->d.access) {
            r->d.access = want;
            changed = true;
        }
    }
    if (!changed || !r->body) return;
    if (d->kind != DCL_EXTENSION && !dcl_is_type(d) && d->kind != DCL_PROTOCOL) return;
    for (uint32_t i = 0; i < r->body->members.count; i++) promote_access(r->body->members.items[i]);
    for (uint32_t i = 0; i < r->body->extensions.count; i++) promote_access(r->body->extensions.items[i]);
}

/* `extension A.B` may need another extension in which B is declared, so this goes on as long as it finds something. */
static void bind_extensions(OneCx *cx) {
    DclTable *t = dcl_table(cx);
    for (bool found = true; found && t->loose_extensions.count;) {
        found = false;
        DclVec left = {0};
        for (uint32_t i = 0; i < t->loose_extensions.count; i++) {
            const Dcl *ext = t->loose_extensions.items[i];
            const Dcl *type = dcl_nominal_named(cx, ext->ast->as.type_decl.ext_type, ext->parent, dcl_rec(ext)->in);
            if (!type) {
                *ONE_PUSH(t->arena, &left) = ext;
                continue;
            }
            found = true;
            dcl_body_of(cx, ext)->nominal = type;
            dcl_rec(ext)->why = NULL;
            add_extension(cx, type, ext);
            promote_access(ext);
        }
        t->loose_extensions = left;
    }
    for (uint32_t i = 0; i < t->loose_extensions.count; i++) {
        dcl_unknown(cx, t->loose_extensions.items[i], "the extended type is not found");
        *ONE_PUSH(t->arena, &t->lost_extensions) = t->loose_extensions.items[i];
    }
    t->loose_extensions = (DclVec){0};
}

static bool suppresses(AstType *const *types, uint32_t count, const char *name) {
    for (uint32_t i = 0; i < count; i++) {
        const AstType *x = dcl_plain_type(types[i]);
        if (x->kind == TYPE_COMPOSITION && suppresses(x->as.comp.types, x->as.comp.type_count, name)) return true;
        if (x->kind != TYPE_SUPPRESSED) continue;
        const AstType *inner = dcl_plain_type(x->as.unary.inner);
        if (inner && inner->kind == TYPE_NAMED && sv_eq_cstr(inner->as.named.name.name, name)) return true;
    }
    return false;
}

/* What a type inherits from the types in its clause. */
static uint32_t flags_from_heritage(OneCx *cx, const DclRec *r) {
    const Dcl *d = &r->d;
    const DclVec *protocols;
    const Ty *superclass;
    uint32_t flags = 0;
    if (!dcl_heritage(cx, d, &protocols, &superclass)) return 0;
    const Dcl *base = superclass ? ty_decl(superclass) : NULL;
    if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) {
        const bool generic = d->ast->as.type_decl.generics.param_count > 0;
        if (base && (base->flags & DCL_F_OBJC) && !generic) flags |= DCL_F_OBJC;
        return flags;
    }
    if (d->kind != DCL_PROTOCOL) return 0;
    if (r->body->any_object || base || (d->flags & DCL_F_OBJC)) flags |= DCL_F_CLASS_BOUND;
    for (uint32_t i = 0; i < protocols->count; i++) flags |= protocols->items[i]->flags & DCL_F_CLASS_BOUND;
    return flags;
}

static void settle_one(OneCx *cx, const Dcl *d);

/* `class A: B`, `class B: A`: one of a circle loses its superclass, so that every walk up the classes ends. */
static void settle_superclass(OneCx *cx, DclRec *r, const Dcl *base) {
    if (r->d.kind == DCL_PROTOCOL || !dcl_rec(base)->settling) {
        settle_one(cx, base);
        return;
    }
    r->body->superclass = NULL;
    r->body->heritage_known = false;
    r->body->heritage.state = DCL_ASK_DONE;
    dcl_unknown(cx, &r->d, "a class that is its own ancestor");
}

static void settle_one(OneCx *cx, const Dcl *d) {
    DclRec *r = dcl_rec(d);
    if (r->settled || !d->ast) return;
    if (d->parent->kind != DCL_MODULE) settle_one(cx, d->parent);
    if (r->settled) return;                                                  /* the type around it is a subclass of it */
    r->settled = true;                                                       /* also ends a circle of protocols */
    set_access(r);
    if (d->kind == DCL_EXTENSION) {
        const Dcl *type = r->body->nominal;
        r->d.access = DCL_INTERNAL;
        if (!type) return;
        settle_one(cx, type);
        r->d.access = type->access;
        return;
    }
    r->d.flags = flags_from_place(r, r->d.flags);
    if (!has_body(d)) return;
    AstType *const *inherits = d->ast->as.type_decl.inherits;
    const uint32_t count = d->ast->as.type_decl.inherit_count;
    if (suppresses(inherits, count, "Copyable")) r->d.flags |= DCL_F_NONCOPYABLE;
    if (suppresses(inherits, count, "Escapable")) r->d.flags |= DCL_F_NONESCAPABLE;
    if (d->kind == DCL_CLASS || d->kind == DCL_PROTOCOL || d->kind == DCL_ACTOR) {
        const DclVec *protocols;
        const Ty *superclass;
        r->settling = true;
        (void)dcl_heritage(cx, d, &protocols, &superclass);
        for (uint32_t i = 0; i < protocols->count; i++) settle_one(cx, protocols->items[i]);
        if (superclass && ty_decl(superclass)) settle_superclass(cx, r, ty_decl(superclass));
        r->settling = false;
        r->d.flags |= flags_from_heritage(cx, r);
    }
    if (r->mod->image && r->mod->evolution && !dcl_promises_layout(d)) r->d.flags |= DCL_F_RESILIENT;
}

void dcl_settle_imported(OneCx *cx, DclRec *r) {
    if (!r->d.ast || !r->d.parent) return;
    DclKind kind;
    if (group_of(r->d.ast, &kind) == GROUP_MEMBER) {
        set_access(r);
        r->d.flags |= member_flags(cx, r);
        r->settled = true;
        return;
    }
    r->d.flags |= written_flags(cx, r->d.ast, r->d.kind);
    settle_one(cx, &r->d);
}

static void add_executor(OneCx *cx, const Dcl *type);

void dcl_settle(OneCx *cx) {
    DclTable *t = dcl_table(cx);
    if (t->settling || (!t->loose_extensions.count && !t->unsettled.count && !t->new_actors.count)) return;
    t->settling = true;
    for (;;) {
        bind_extensions(cx);
        bool promoted = false;
        for (uint32_t i = 0; i < t->unsettled.count; i++) {
            const Dcl *d = t->unsettled.items[i];
            const DclAccess before = d->access;
            settle_one(cx, d);
            promoted |= d->access > before;
        }
        t->unsettled.count = 0;
        if (!promoted || !t->lost_extensions.count) break;
        wake_lost_extensions(t);
    }
    uint32_t waiting = 0;
    for (uint32_t i = 0; i < t->new_actors.count; i++) {
        const Dcl *type = t->new_actors.items[i];
        if (dcl_rec(type)->mod->files_to_fill) t->new_actors.items[waiting++] = type;
        else add_executor(cx, type);
    }
    t->new_actors.count = waiting;
    t->settling = false;
}

/* ---- Members that nobody wrote ---- */

static DclRec *add_unwritten(OneCx *cx, const Dcl *type, DclKind kind, const char *name, DclAccess access) {
    DclRec *r = dcl_new(cx, kind, sv_from_cstr(name), type);
    r->d.flags = DCL_F_IMPLICIT;
    r->d.loc = type->loc;
    r->formal = access;
    r->d.access = access < type->access ? access : type->access;
    r->settled = true;
    DclBody *body = dcl_body_of(cx, type);
    enter(cx, r, &body->members, &body->names);
    return r;
}

static bool type_starts_out_set(const AstType *type) {
    type = dcl_plain_type(type);
    if (!type) return false;
    if (type->kind == TYPE_OPTIONAL || type->kind == TYPE_IUO) return true;
    if (type->kind != TYPE_TUPLE) return false;
    for (uint32_t i = 0; i < type->as.tuple.elem_count; i++) {
        if (!type_starts_out_set(type->as.tuple.elems[i].type)) return false;
    }
    return true;
}

/* `T?`/`T!` and tuples (including `()`) of such types start out initialized to nil(s). */
bool dcl_starts_out_set(const Dcl *var, bool *by_nil) {
    *by_nil = false;
    const AstExpr *init;
    if (!dcl_storage_ast(var, NULL, NULL, &init, NULL)) return false;
    if (init) return true;
    if (var->flags & DCL_F_LET) return false;
    uint32_t binding = 0;
    const AstPattern *pattern;
    (void)dcl_name_at(var->ast, var->sub, &binding, &pattern);
    const AstPatternBinding *b = &var->ast->as.var_decl.bindings[binding];
    if (b->pattern != pattern || !b->type || b->init_is_moved) return false;
    *by_nil = type_starts_out_set(b->type);
    return *by_nil;
}

bool dcl_is_lazy_storage(const Dcl *field) {
    return field->ast && sv_starts_with_cstr(field->name, DS_LAZY_STORAGE);
}

StrView dcl_member_label(const Dcl *field) {
    const uint32_t before = dcl_is_lazy_storage(field) ? (uint32_t)(sizeof DS_LAZY_STORAGE - 1) : 0;
    return sv_make(field->name.ptr + before, field->name.len - before);
}

/* Who may see it: the storage of a lazy property is private, but the memberwise init speaks of the property. */
static DclAccess member_access(const DclBody *body, const Dcl *field) {
    const uint32_t at = dcl_is_lazy_storage(field) ? dcl_names_first(&body->names, dcl_member_label(field)) : 0;
    return dcl_formal_access(at ? body->names.entries.items[at - 1].d : field);
}

static bool is_stored_member(const Dcl *d) {
    const AstAccessor *accs;
    uint32_t count;
    bool block;
    if (d->kind != DCL_VAR || (d->flags & (DCL_F_STATIC | DCL_F_LAZY | DCL_F_OVERRIDE)) || !d->ast) return false;
    if (dcl_has_attr(dcl_attrs(d), "@NSManaged")) return false;
    if (!dcl_storage_ast(d, &accs, &count, NULL, &block)) return false;
    if (!block) return true;
    for (uint32_t i = 0; i < count; i++) {
        DclAcc acc;
        if (!dcl_acc_of_word(accs[i].kind, &acc) || (acc != DCL_WILL_SET && acc != DCL_DID_SET)) return false;
    }
    return count > 0;
}

static void add_memberwise(OneCx *cx, const Dcl *type, const DclVec *fields, DclAccess access) {
    DclFacts *f = dcl_facts_of(cx, &add_unwritten(cx, type, DCL_INIT, "init", access)->d);
    f->memberwise = true;
    f->fields = *fields;
}

/* The memberwise init leaves out initialized properties that fewer may see than those that have to be given. If that
 * leaves out any, a second one takes them all. */
static void add_struct_inits(OneCx *cx, const Dcl *type) {
    Arena *arena = dcl_table(cx)->arena;
    const DclBody *body = dcl_body_of(cx, type);
    DclVec all = {0}, seen = {0};
    DclAccess access = DCL_INTERNAL, lowest = DCL_INTERNAL;
    bool can_default = true, nil;
    for (uint32_t i = 0; i < body->members.count; i++) {
        const Dcl *d = body->members.items[i];
        if (d->kind == DCL_INIT && !(d->flags & DCL_F_IMPLICIT)) return;
        if (is_stored_member(d) ? dcl_set_through(d) != NULL : !dcl_has_init_accessor(d)) continue;
        const bool set = dcl_starts_out_set(d, &nil);
        if (set && (d->flags & DCL_F_LET)) continue;
        *ONE_PUSH(arena, &all) = d;
        lowest = at_most(lowest, member_access(body, d));
        if (set) continue;
        can_default = false;
        access = at_most(access, member_access(body, d));
    }
    for (uint32_t i = 0; i < all.count; i++) {
        if (member_access(body, all.items[i]) >= access) *ONE_PUSH(arena, &seen) = all.items[i];
    }
    if (can_default) add_unwritten(cx, type, DCL_INIT, "init", DCL_INTERNAL);
    if (all.count > seen.count) add_memberwise(cx, type, &all, lowest);
    if (seen.count) add_memberwise(cx, type, &seen, access);
}

typedef struct Labels {
    const Dcl *d;
    const AstParam *params;         /* NULL: the names of `fields` */
    const DclVec *fields;
    uint32_t count;
} Labels;

/* An init that nobody wrote has the labels of the one that it inherits, those of the properties it sets, or none.
 * False: it takes no arguments at all, as a variable. */
static bool labels_of(const Dcl *d, Labels *out) {
    while (d->kind == DCL_INIT && !d->ast && dcl_rec(d)->facts && dcl_rec(d)->facts->base_init) d = dcl_rec(d)->facts->base_init;
    *out = (Labels){.d = d};
    if (dcl_param_list(d, &out->params, &out->count)) return true;
    if (d->kind != DCL_INIT) return false;
    out->params = NULL;
    out->count = 0;
    if (dcl_rec(d)->facts && dcl_rec(d)->facts->memberwise) {
        out->fields = &dcl_rec(d)->facts->fields;
        out->count = out->fields->count;
    }
    return true;
}

static StrView label_at(const Labels *l, uint32_t i) {
    return l->params ? dcl_label(l->d, &l->params[i]) : dcl_member_label(l->fields->items[i]);
}

static bool same_name_and_labels(const Dcl *a, const Dcl *b) {
    Labels la, lb;
    if (a->kind != b->kind || !sv_eq(a->name, b->name) || ((a->flags ^ b->flags) & DCL_F_STATIC)) return false;
    if (ast_fixity(a->ast) != ast_fixity(b->ast)) return false;
    const bool has_a = labels_of(a, &la), has_b = labels_of(b, &lb);
    if (!has_a || !has_b) return has_a == has_b;
    if (la.count != lb.count) return false;
    for (uint32_t i = 0; i < la.count; i++) {
        if (!sv_eq(label_at(&la, i), label_at(&lb, i))) return false;
    }
    return true;
}

/* Written alike. Types cannot be compared yet, other files may still be missing. */
static bool same_spelling(const AstType *a, const AstType *b) {
    if (!a || !b || a->kind != b->kind) return a == b;
    if (a->is_variadic != b->is_variadic) return false;
    if (a->kind == TYPE_ANY) return true;
    if (a->kind == TYPE_ATTRIBUTED) {
        const AstAttrList x = a->as.attributed.attrs, y = b->as.attributed.attrs;
        if (x.count != y.count || a->as.attributed.specifier_count != b->as.attributed.specifier_count ||
            !sv_eq(a->as.attributed.specifier, b->as.attributed.specifier)) return false;
        for (uint32_t i = 0; i < x.count; i++) {
            if (!sv_eq(x.items[i].name, y.items[i].name) || x.items[i].has_args != y.items[i].has_args ||
                !sv_eq(x.items[i].raw_args, y.items[i].raw_args)) return false;
        }
        for (uint32_t i = 0; i < a->as.attributed.specifier_count; i++) {
            if (!sv_eq(a->as.attributed.specifiers[i], b->as.attributed.specifiers[i])) return false;
        }
        return same_spelling(a->as.attributed.inner, b->as.attributed.inner);
    }
    if (a->kind == TYPE_FUNC) {
        if (a->as.func.param_count != b->as.func.param_count || a->as.func.is_async != b->as.func.is_async ||
            a->as.func.is_throws != b->as.func.is_throws || !same_spelling(a->as.func.throws_type, b->as.func.throws_type))
            return false;
        for (uint32_t i = 0; i < a->as.func.param_count; i++) {
            if (!same_spelling(a->as.func.params[i], b->as.func.params[i])) return false;
        }
        return same_spelling(a->as.func.ret_type, b->as.func.ret_type);
    }
    if (a->kind == TYPE_TUPLE) {
        if (a->as.tuple.elem_count != b->as.tuple.elem_count) return false;
        for (uint32_t i = 0; i < a->as.tuple.elem_count; i++) {
            const AstTupleTypeElem x = a->as.tuple.elems[i], y = b->as.tuple.elems[i];
            if (!sv_eq(x.label, y.label) || !same_spelling(x.type, y.type)) return false;
        }
        return true;
    }
    if (a->kind == TYPE_METATYPE)
        return a->as.metatype.is_protocol == b->as.metatype.is_protocol &&
               same_spelling(a->as.metatype.base, b->as.metatype.base);
    if (a->kind == TYPE_NAMED) {
        if (!sv_eq(a->as.named.name.name, b->as.named.name.name)) return false;
        if (a->as.named.generic_arg_count != b->as.named.generic_arg_count) return false;
        for (uint32_t i = 0; i < a->as.named.generic_arg_count; i++) {
            if (!same_spelling(a->as.named.generic_args[i], b->as.named.generic_args[i])) return false;
        }
        return same_spelling(a->as.named.base, b->as.named.base);
    }
    if (a->kind == TYPE_OPTIONAL || a->kind == TYPE_ARRAY) return same_spelling(a->as.unary.inner, b->as.unary.inner);
    if (a->kind != TYPE_DICT) return false;
    return same_spelling(a->as.dict.key, b->as.dict.key) && same_spelling(a->as.dict.value, b->as.dict.value);
}

/* Only count the parameters of the initializer itself. Its class can specialize the base. */
static bool same_init_generic_count(const Labels *a, const Labels *b) {
    const AstDecl *x = a->d->ast, *y = b->d->ast;
    return !x || !y || x->kind != DECL_INIT || y->kind != DECL_INIT ||
           x->as.func_decl.generics.param_count == y->as.func_decl.generics.param_count;
}

static bool same_written_params(const Dcl *a, const Dcl *b) {
    Labels la, lb;
    if (!labels_of(a, &la) || !labels_of(b, &lb) || la.count != lb.count) return false;
    if (!same_init_generic_count(&la, &lb)) return false;
    for (uint32_t i = 0; i < la.count; i++) {
        if (!la.params || !lb.params || la.params[i].is_variadic != lb.params[i].is_variadic ||
            !same_spelling(la.params[i].type, lb.params[i].type)) return false;
    }
    return true;
}

static bool overrides_exactly(OneCx *cx, const Dcl *own, DclList inits) {
    for (uint32_t i = 0; i < inits.count; i++) {
        if (dcl_same_shape(cx, own, inits.items[i]) && same_written_params(own, inits.items[i])) return true;
    }
    return false;
}

/* The input of a callback may narrow to the subclass in an override. Its arity stays fixed.
 * During member collection we can also see one unambiguous alias written in the same class. */
static const AstType *init_callback(const Labels *l, uint32_t i) {
    const AstType *t = l->params[i].type;
    while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    if (t && t->kind == TYPE_NAMED && !t->as.named.base && !t->as.named.generic_args && l->d->parent &&
        l->d->parent->kind == DCL_CLASS && l->d->ast && l->d->ast->kind == DECL_INIT &&
        !l->d->ast->as.func_decl.generics.param_count) {
        const DclBody *body = dcl_rec(l->d->parent)->body;
        const StrView name = t->as.named.name.name;
        t = NULL;
        if (!body) return NULL;
        for (uint32_t k = dcl_names_first(&body->names, name); k; k = body->names.entries.items[k - 1].next) {
            const Dcl *d = body->names.entries.items[k - 1].d;
            if (d->kind != DCL_TYPEALIAS) continue;
            if (t || !d->ast || d->ast->kind != DECL_TYPEALIAS || d->ast->as.alias_decl.generics.param_count) return NULL;
            t = d->ast->as.alias_decl.aliased_type;
        }
        while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    }
    if (!t || t->kind != TYPE_FUNC) return NULL;
    for (uint32_t k = 0; k < t->as.func.param_count; k++) {
        if (!t->as.func.params[k] || t->as.func.params[k]->kind == TYPE_PACK_EXPANSION) return NULL;
    }
    return t;
}

static bool possible_override(OneCx *cx, const Dcl *a, const Dcl *b) {
    Labels la, lb;
    if (!dcl_same_shape(cx, a, b)) return false;
    if (!labels_of(a, &la) || !labels_of(b, &lb)) return true;
    if (!same_init_generic_count(&la, &lb)) return false;
    if (!la.params || !lb.params || la.count != lb.count) return true;
    for (uint32_t i = 0; i < la.count; i++) {
        const AstType *x = init_callback(&la, i), *y = init_callback(&lb, i);
        if (x && y && x->as.func.param_count != y->as.func.param_count) return false;
    }
    return true;
}

/* Whether an init that the class writes overrides `of_base`, one of `inits`. False with *known false: cannot be told. */
static bool is_overridden(OneCx *cx, const DclBody *body, uint32_t written, const Dcl *of_base, DclList inits, bool *known) {
    const Dcl *own = NULL;
    uint32_t alike = 0;
    for (uint32_t i = 0; i < written; i++) {
        const Dcl *d = body->members.items[i];
        if (d->kind != DCL_INIT || !(d->flags & (DCL_F_OVERRIDE | DCL_F_REQUIRED))) continue;
        if (!possible_override(cx, d, of_base)) continue;
        if (same_written_params(d, of_base)) return true;
        if (!overrides_exactly(cx, d, inits)) own = d;
    }
    for (uint32_t i = 0; own && i < inits.count; i++) alike += possible_override(cx, own, inits.items[i]);
    if (alike > 1) *known = false;
    return alike == 1;
}

/* Implicit, override, unavailable: nobody can call it, and the body only traps. */
bool dcl_init_traps(const Dcl *d) {
    const uint32_t all = DCL_F_IMPLICIT | DCL_F_OVERRIDE | DCL_F_UNAVAILABLE;
    return d->kind == DCL_INIT && (d->flags & all) == all;
}

/* An init that is unavailable only because its class is still goes to the subclasses. */
bool dcl_init_ends_here(OneCx *cx, const Dcl *d) {
    if (!(d->flags & DCL_F_UNAVAILABLE)) return false;
    return dcl_init_traps(d) || !(d->parent->flags & DCL_F_UNAVAILABLE) || is_unavailable(cx, dcl_attrs(d));
}

static void add_base_init(OneCx *cx, const Dcl *type, const Dcl *of_base, uint32_t extra) {
    const DclAccess of_type = dcl_formal_access(type);
    const DclAccess most = of_type < DCL_INTERNAL ? DCL_INTERNAL : at_most(of_type, DCL_PUBLIC);
    DclRec *r = add_unwritten(cx, type, DCL_INIT, "init", at_most(most, dcl_formal_access(of_base)));
    r->d.flags |= DCL_F_OVERRIDE | extra | (of_base->flags & (DCL_F_REQUIRED | DCL_F_FAILABLE | DCL_F_THROWS | DCL_F_ASYNC |
                                                             DCL_F_OBJC | DCL_F_IUO));
    dcl_facts_of(cx, &r->d)->base_init = of_base;
}

/* A class of a header has its own copy of every init that it inherits, so one below another class has at least one. */
static bool lists_inits(OneCx *cx, const Dcl *cls, DclList inits) {
    const DclVec *protocols;
    const Ty *superclass;
    if (!dcl_foreign(cx, cls)) return true;
    for (uint32_t i = 0; i < inits.count; i++) if (inits.items[i]->parent == cls) return true;
    return dcl_heritage(cx, cls, &protocols, &superclass) && !superclass;
}

/* A class whose properties all have values and that writes no designated init gets those of its superclass. Any other
 * still answers for them in the vtable, with inits that trap. */
static void add_class_inits(OneCx *cx, const Dcl *type) {
    DclBody *body = dcl_body_of(cx, type);
    const uint32_t written = body->members.count;
    bool nil, has_deinit = false, designated = false, all_set = true;
    for (uint32_t i = 0; i < body->members.count; i++) {
        const Dcl *d = body->members.items[i];
        has_deinit |= d->kind == DCL_DEINIT;
        designated |= d->kind == DCL_INIT && !(d->flags & (DCL_F_CONVENIENCE | DCL_F_IMPLICIT));
        if (is_stored_member(d) && !dcl_starts_out_set(d, &nil) && !dcl_value_replaced(d)) all_set = false;
    }
    if (!has_deinit) add_unwritten(cx, type, DCL_DEINIT, "deinit", dcl_formal_access(type));
    if (!designated && !all_set) {                                           /* only the derived `init(from:)` makes one */
        body->leaves_base_inits = dcl_names_first(&body->names, sv_from_cstr("init")) != 0;
        return;
    }
    const DclVec *protocols;
    const Ty *superclass;
    if (!dcl_heritage(cx, type, &protocols, &superclass)) {
        body->open = "the inits of the superclass are not known";
        return;
    }
    if (!superclass) {
        if (designated) return;
        if (type->kind == DCL_CLASS || !dcl_names_first(&body->names, sv_from_cstr("init"))) {
            add_unwritten(cx, type, DCL_INIT, "init", DCL_INTERNAL);
        }
        return;
    }
    const Dcl *base = ty_decl(superclass);
    DclList inits;
    if (base && dcl_rec(base)->body && dcl_rec(base)->in && (!base->image || dcl_rec(base)->mod->built_here)) {
        fill_body(cx, dcl_rec(base)->in, base);                              /* it may stand in a later file */
        complete(cx, base);
    }
    if (!base || !dcl_lookup(cx, base, sv_from_cstr("init"), &inits) || !lists_inits(cx, base, inits)) {
        body->open = "the inits of the superclass are not known";
        return;
    }
    for (uint32_t i = 0; i < inits.count; i++) {
        const Dcl *of_base = inits.items[i];
        if ((of_base->flags & DCL_F_CONVENIENCE) || dcl_init_ends_here(cx, of_base)) continue;
        /* A subclass nested in the base can also see its private initializers. */
        if (!dl_can_see(cx, of_base, type)) continue;
        bool known = true;
        if (is_overridden(cx, body, written, of_base, inits, &known)) continue;
        if (!known) body->open = "which init of the superclass it overrides is not known";
        else add_base_init(cx, type, of_base, designated ? DCL_F_UNAVAILABLE : 0);
    }
}

static bool has_property(const DclNames *names, StrView name) {
    for (uint32_t i = dcl_names_first(names, name); i; i = names->entries.items[i - 1].next) {
        const Dcl *d = names->entries.items[i - 1].d;
        if (d->kind == DCL_EXTENSION ? has_property(&dcl_rec(d)->body->names, name)
                                     : d->kind == DCL_VAR && !(d->flags & DCL_F_STATIC)) return true;
    }
    return false;
}

/* An actor that does not choose its executor, in its body or in an extension, gets one from the runtime. */
static void add_executor(OneCx *cx, const Dcl *type) {
    static const char name[] = "unownedExecutor";
    DclBody *body = dcl_body_of(cx, type);
    if (has_property(&body->names, sv_from_cstr(name)) || has_property(&body->in_extensions, sv_from_cstr(name))) return;
    dcl_rec(type)->d.flags |= DCL_F_DEFAULT_ACTOR;
    DclRec *r = add_unwritten(cx, type, DCL_VAR, name, type->access);
    r->d.flags |= DCL_F_FINAL;
    DclFacts *f = dcl_facts_of(cx, &r->d);
    const Dcl *executor = dcl_known(cx, DCL_K_UNOWNED_EXECUTOR);
    f->type_answer = executor ? ty_nominal(cx, executor, NULL, 0) : ty_unknown(cx);
    f->type.state = f->iso.state = f->storage.state = DCL_ASK_DONE;
    f->iso_answer = (DclIso){.kind = DCL_ISO_NONE};
    f->storage_known = true;
    f->storage_answer.entry_points = 1u << DCL_GET;
}

void dcl_add_unwritten(OneCx *cx, const Dcl *type) {
    if (dcl_body_of(cx, type)->open || (type->image && !dcl_rec(type)->mod->built_here)) return;   /* a library says everything */
    if (type->kind == DCL_STRUCT) add_struct_inits(cx, type);
    if (type->kind == DCL_CLASS || type->kind == DCL_ACTOR) add_class_inits(cx, type);
    if (type->kind == DCL_ACTOR && type->image) add_executor(cx, type);
    else if (type->kind == DCL_ACTOR) *ONE_PUSH(dcl_table(cx)->arena, &dcl_table(cx)->new_actors) = type;
}

/* ---- Added later ---- */

const Dcl *dcl_add_member(OneCx *cx, const Dcl *type_or_ext, const AstDecl *member, uint32_t sub) {
    DclBody *body = dcl_body_of(cx, type_or_ext);
    if (!dcl_of_ast(cx, member, sub) &&
        !add_member(cx, dcl_rec(type_or_ext)->in, member, type_or_ext, &body->members, &body->names, &body->open)) {
        return NULL;
    }
    complete_types(cx);
    return dcl_of_ast(cx, member, sub);
}

static void set_given(OneCx *cx, DclRec *r, const Ty *type) {
    DclFacts *f = dcl_facts_of(cx, &r->d);
    f->given = true;
    f->type_answer = type;
    f->type.state = DCL_ASK_DONE;
    r->settled = true;
}

const Dcl *dcl_add_implicit(OneCx *cx, const Dcl *like, const Ty *type) {
    DclRec *r = add_unwritten(cx, like->parent, like->kind, "", like->access);
    DclBody *body = dcl_body_of(cx, like->parent);
    const uint32_t id = r->d.id, file = r->d.file, image = r->d.image;
    r->d = *like;
    r->d.id = id;
    r->d.file = file;
    r->d.image = image;
    r->d.flags |= DCL_F_IMPLICIT;
    enter_name(cx, &r->d, &body->names);
    set_given(cx, r, type);
    return &r->d;
}

const Dcl *dcl_add_fact(OneCx *cx, const Dcl *like, const Ty *type, const GenSig *sig, const DclParam *params,
                        uint32_t param_count, const TyRefKind *ref, DclIso iso) {
    DclRec *r = dcl_new(cx, like->kind, like->name, like->parent);
    const uint32_t id = r->d.id;
    r->d = *like;
    r->d.id = id;
    r->local = !(like->parent && dcl_is_type(like->parent));
    set_given(cx, r, type);
    DclFacts *f = r->facts;
    f->sig.state = f->params.state = f->iso.state = f->storage.state = DCL_ASK_DONE;
    f->sig_known = sig ? true : dcl_sig(cx, like->parent, &sig);
    f->sig_answer = sig;
    DclParam *copy = ONE_NEW_N(dcl_table(cx)->arena, DclParam, param_count);
    if (param_count) memcpy(copy, params, sizeof *copy * param_count);
    f->param_items = copy;
    f->param_count = param_count;
    f->params_known = true;
    f->iso_answer = iso;
    f->storage_known = like->kind == DCL_VAR || like->kind == DCL_PARAM;
    f->storage_answer = (DclStorage){.stored = true, .settable = !(like->flags & DCL_F_LET), .direct_here = true,
                                     .is_ref = ref != NULL, .ref = ref ? *ref : TY_REF_WEAK};
    return &r->d;
}

/* A local type brings its members along at once. */
static DclRec *add_local(OneCx *cx, const AstDecl *a, DclKind kind, uint32_t sub, const Dcl *parent) {
    DclRec *r = make_from_ast(cx, kind, a, sub, parent);
    if (!r->in && !(kind == DCL_TYPEALIAS && parent && dcl_from_image(parent))) { /* top-level code of the current file */
        const DclMod *m = dcl_table(cx)->mods.items[0];
        for (uint32_t i = 0; i < m->files.count; i++) {
            if (m->files.items[i]->index == cx->file) r->in = m->files.items[i];
        }
        r->mod = dcl_table(cx)->mods.items[0];
        r->d.file = cx->file;
    }
    r->local = true;
    return r;
}

const Dcl *dcl_add_local(OneCx *cx, const AstDecl *decl, uint32_t sub, const Dcl *parent) {
    const Dcl *known = dcl_of_ast(cx, decl, sub);
    DclKind kind = DCL_VAR;
    const Group group = group_of(decl, &kind);
    if (known || group == GROUP_NONE || group == GROUP_BROKEN || sub >= dcl_name_count(decl)) return known;
    DclRec *r = add_local(cx, decl, kind, sub, parent);
    if (group == GROUP_MEMBER) {
        set_access(r);
        r->d.flags = member_flags(cx, r);
        r->settled = true;
        return &r->d;
    }
    DclTable *t = dcl_table(cx);
    r->d.flags = written_flags(cx, decl, kind);
    if (has_body(&r->d) && r->in) {
        DclBody *body = dcl_body_of(cx, &r->d);
        for (uint32_t i = 0; i < decl->as.type_decl.member_count; i++) {
            DclKind member_kind;
            const AstDecl *m = decl->as.type_decl.members[i];
            if (group_of(m, &member_kind) != GROUP_NAME) continue;
            enter(cx, add_name(cx, r->in, m, member_kind, &r->d), &body->members, &body->names);
        }
    }
    *ONE_PUSH(t->arena, &t->unsettled) = &r->d;
    dcl_settle(cx);
    if (has_body(&r->d) && r->in) fill_body(cx, r->in, &r->d);
    complete_types(cx);
    if (kind == DCL_TYPEALIAS && parent && dcl_from_image(parent) && !decl->as.alias_decl.generics.param_count &&
        decl->as.alias_decl.aliased_type) {
        const Ty *aliased = dcl_resolve_open(cx, decl->as.alias_decl.aliased_type, parent, NULL);
        if (ty_known(aliased)) set_given(cx, r, aliased);
    }
    return &r->d;
}

void dcl_give_local_type(OneCx *cx, const Dcl *d, const Ty *type) {
    DclRec *r = dcl_rec(d);
    if (r->local && d->kind == DCL_VAR && dcl_facts_of(cx, d)->type.state != DCL_ASK_DONE) set_given(cx, r, type);
}

/* ---- Lists ---- */

static bool only_language_attrs(OneCx *cx, const AstAttrList *attrs, const Dcl *scope) {
    const Dcl *found;
    for (uint32_t i = 0; i < attrs->count; i++) {
        const DclAttr role = dcl_attr(cx, &attrs->items[i], scope, scope->file, &found);
        if (role != DCL_ATTR_BUILT_IN && role != DCL_ATTR_GLOBAL_ACTOR) return false;
    }
    return true;
}

/* Expansion asks what a type conforms to, and so what a protocol demands, before the second step. The members of a
 * protocol without macros are the same then: only a macro can add to them. */
static bool stays_as_written(OneCx *cx, const Dcl *proto) {
    const AstDecl *t = proto->ast;
    if (!only_language_attrs(cx, &t->attrs, proto)) return false;
    for (uint32_t i = 0; i < t->as.type_decl.member_count; i++) {
        const AstDecl *m = t->as.type_decl.members[i];
        DclKind kind;
        const int group = group_of(m, &kind);
        if (group == GROUP_BROKEN || group == GROUP_NONE || !only_language_attrs(cx, &m->attrs, proto)) return false;
    }
    return true;
}

bool dcl_members(OneCx *cx, const Dcl *type_or_ext, DclList *out) {
    *out = (DclList){0};
    dcl_settle(cx);
    if (dcl_from_image(type_or_ext)) {
        const DclImageOps *ops = DCL_OPS(type_or_ext);
        return ops->members && ops->members(cx, DCL_OPS_CTX(type_or_ext), type_or_ext, out);
    }
    const DclBody *body = dcl_rec(type_or_ext)->body;
    if (body && !body->members_in && type_or_ext->kind == DCL_PROTOCOL && dcl_rec(type_or_ext)->in &&
        stays_as_written(cx, type_or_ext)) (void)fill_body(cx, dcl_rec(type_or_ext)->in, type_or_ext);
    if (!body || !body->members_in) return dcl_unknown(cx, type_or_ext, "its members are not entered yet");
    if (body->open) return dcl_unknown(cx, type_or_ext, "%s", body->open);
    *out = (DclList){body->members.items, body->members.count};
    return true;
}

/* Before the members are in: may expansion still add to what the type declares? */
static bool may_grow(OneCx *cx, const Dcl *proto) {
    const AstDecl *a = proto->ast;
    for (uint32_t i = 0; i < a->attrs.count; i++) {
        const Dcl *d;
        const DclAttr role = dcl_attr(cx, &a->attrs.items[i], proto->parent, proto->file, &d);
        if (role == DCL_ATTR_MACRO || role == DCL_ATTR_UNKNOWN) return true;
    }
    for (uint32_t i = 0; i < a->as.type_decl.member_count; i++) {
        const AstDecl *m = a->as.type_decl.members[i];
        DclKind kind;
        const Group group = group_of(m, &kind);
        if (group == GROUP_BROKEN ? what_is_broken(m) != NULL : group == GROUP_NAME && !dcl_of_ast(cx, m, 0)) return true;
    }
    return false;
}

bool dcl_member_types(OneCx *cx, const Dcl *type_or_ext, DclList *out) {
    *out = (DclList){0};
    dcl_settle(cx);
    const DclBody *body = dcl_from_image(type_or_ext) ? NULL : dcl_rec(type_or_ext)->body;
    if (!body || body->members_in || !type_or_ext->ast) return dcl_members(cx, type_or_ext, out);
    if (body->open) return dcl_unknown(cx, type_or_ext, "%s", body->open);
    if (may_grow(cx, type_or_ext)) return dcl_unknown(cx, type_or_ext, "a macro may add to it");
    *out = (DclList){body->members.items, body->members.count};
    return true;
}

bool dcl_assocs(OneCx *cx, const Dcl *proto, DclList *out) {
    DclList all;
    *out = (DclList){0};
    if (!dcl_member_types(cx, proto, &all)) return false;
    DclVec found = {0};
    for (uint32_t i = 0; i < all.count; i++) {
        if (all.items[i]->kind == DCL_ASSOC) *ONE_PUSH(dcl_table(cx)->arena, &found) = all.items[i];
    }
    *out = (DclList){found.items, found.count};
    return true;
}

bool dcl_extensions(OneCx *cx, const Dcl *type, DclList *out) {
    dcl_settle(cx);
    *out = (DclList){0};
    const DclBody *body = dcl_rec(type)->body;
    if (!body) return true;
    DclVec here = {0};
    for (uint32_t i = 0; i < body->extensions.count; i++) {
        if (!body->extensions.items[i]->image) *ONE_PUSH(dcl_table(cx)->arena, &here) = body->extensions.items[i];
    }
    *out = (DclList){here.items, here.count};
    return true;
}

bool dcl_top_level(OneCx *cx, uint32_t file, DclList *out) {
    *out = (DclList){0};
    dcl_settle(cx);
    const DclMod *m = dcl_rec(dcl_this_module(cx))->mod;
    for (uint32_t i = 0; i < m->files.count; i++) {
        const DclFile *f = m->files.items[i];
        if (f->index != file) continue;
        *out = (DclList){f->top.items, f->top.count};
        return f->members_in && !f->open;
    }
    return false;
}

/* ---- The last step before the workers ---- */

/* The members above that `d` may override, as far as names and labels tell. */
typedef struct Overridable {
    const Dcl *nearest;
    const Dcl *first;                   /* the nearest that overrides nothing itself */
    const Dcl *exact;                   /* of the same type as `d` */
    bool several;                       /* there are others like `first`, for other arguments */
} Overridable;

/* Without type parameters, so that the types of members of two classes can be compared as they stand. */
static bool is_plain(const Ty *t) {
    return ty_known(t) && !ty_is_dependent(t);
}

/* An init gives its own class, so only what it takes counts. */
static bool same_type(OneCx *cx, const Dcl *a, const Dcl *b) {
    const Ty *ta = dcl_type(cx, a), *tb = dcl_type(cx, b);
    if (!is_plain(ta) || !is_plain(tb)) return false;
    if (a->kind != DCL_INIT || ta->kind != TY_FUNC || tb->kind != TY_FUNC) return ta == tb;
    const TyFunc *fa = &ta->as.func, *fb = &tb->as.func;
    bool same = fa->param_count == fb->param_count;
    for (uint32_t i = 0; same && i < fa->param_count; i++) same = fa->params[i].type == fb->params[i].type;
    return same;
}

static void consider(OneCx *cx, Overridable *o, const Dcl *d, const Dcl *m) {
    if (!o->nearest) o->nearest = m;
    if (d->kind == DCL_VAR) return;                                          /* there is one of each name */
    if (!o->exact && same_type(cx, d, m)) o->exact = m;
    if (m->flags & DCL_F_OVERRIDE) return;
    if (!o->first) o->first = m;
    else if (!same_type(cx, o->first, m)) o->several = true;
}

/* By kind, name and labels. *known false: the labels of an imported one are not. */
static bool looks_alike(OneCx *cx, const Dcl *d, const Dcl *m, bool *known) {
    if (!dcl_from_image(m)) return same_name_and_labels(d, m);
    if (m->kind != d->kind || ((m->flags ^ d->flags) & DCL_F_STATIC)) return false;
    const DclParam *params;
    uint32_t count;
    if (d->kind != DCL_VAR && !dcl_params(cx, m, &params, &count)) *known = false;
    return *known && dcl_same_shape(cx, d, m);
}

/* False: something about a member of `owner` with that name is not known. */
static bool consider_members(OneCx *cx, Overridable *o, const Dcl *d, const Dcl *owner) {
    DclList found = {0};
    if (!dcl_lookup(cx, owner, d->name, &found)) return false;
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *m = found.items[i];
        bool clear = true;
        if (!dcl_sees(m, d)) continue;
        if (looks_alike(cx, d, m, &clear)) consider(cx, o, d, m);
        if (!clear) return false;
    }
    return true;
}

/* The member of a superclass that `d` overrides. *known false: that class or its member cannot be told. Overloads differ
 * only in their types, and the one that is meant need not stand in the nearest class that has the name. */
const Dcl *dcl_override_base(OneCx *cx, const Dcl *d, bool *known) {
    const DclVec *protocols;
    const Ty *superclass;
    const Dcl *cls = dcl_class_around(d);
    Overridable o = {0};
    while (cls && !o.exact && !(o.nearest && d->kind == DCL_VAR)) {
        *known = false;
        if (!dcl_heritage(cx, cls, &protocols, &superclass)) return NULL;
        cls = superclass ? ty_decl(superclass) : NULL;
        if (superclass && !cls) return NULL;
        if (!cls) break;
        if (!consider_members(cx, &o, d, cls)) return NULL;
        /* A class of a header has the methods and properties of the protocols that it adopts. */
        DclVec adopted = {0};
        if (d->kind == DCL_INIT || o.exact || !dcl_foreign(cx, cls)) continue;
        if (!dcl_image_protocols(cx, cls, &adopted)) return NULL;
        for (uint32_t i = 0; i < adopted.count && !o.exact; i++)
            if (adopted.items[i]->flags & DCL_F_OBJC && !consider_members(cx, &o, d, adopted.items[i])) return NULL;
    }
    *known = true;
    if (o.exact) return o.exact;
    if (!o.several) return o.nearest;
    const Dcl *base = NULL;
    *known = dcl_overridden(cx, d, &base);
    return base;
}

void dcl_ask_again(OneCx *cx, bool complete) {
    DclTable *t = dcl_table(cx);
    t->complete = complete;
    for (uint32_t i = 0; i < t->too_early.count; i++) t->too_early.items[i]->state = DCL_ASK_NEW;
    t->too_early.count = 0;
    dl_ask_again(cx, complete);
}

bool dcl_infer_all(OneCx *cx) {
    DclTable *t = dcl_table(cx);
    dcl_ask_again(cx, false);
    if (!dcl_derive_invocations(cx)) return false;
    dcl_ask_again(cx, true);
    dcl_settle(cx);
    const uint32_t count = t->all.count;                                     /* answers may add accessors */
    for (uint32_t i = 0; i < count; i++) {
        const DclRec *r = t->all.items[i];
        if (r->mod->ops || !r->d.parent || r->local) continue;                /* other modules of the build too */
        dcl_infer_objc(cx, &r->d);
    }
    for (uint32_t i = 0; i < count; i++) {
        DclRec *r = t->all.items[i];
        if (r->d.kind != DCL_DEINIT || r->d.ast || r->d.image || r->local) continue;
        if (dcl_deinit_is_isolated(cx, r->d.parent)) r->d.flags |= DCL_F_ISOLATED_DEINIT;
    }
    for (uint32_t i = 0; i < count; i++) {
        const Dcl *d = &t->all.items[i]->d;
        if (d->kind != DCL_VAR || d->image || d->access <= DCL_FILEPRIVATE || dcl_rec(d)->local) continue;
        (void)dcl_type(cx, d);
    }
    return true;
}

/* ---- Declarations inside bodies ---- */

typedef struct Walk {
    Arena *arena;
    DclLocals *out;                 /* NULL: only `mention` is looked for */
    bool awaits;                   /* look for something that waits here, not in functions, types and closures inside */
    StrView mention;                /* a name; looked for where it does not mean something declared inside */
    bool hidden;                    /* here `mention` is another declaration */
    bool found;
    uint32_t quiet;                 /* inside another function or type: only its extent counts */
    uint32_t closure, closures, block;
} Walk;

static void walk_stmts(Walk *w, AstStmt *const *stmts, uint32_t count);
static void walk_expr(Walk *w, const AstExpr *e);
static void walk_decl(Walk *w, const AstDecl *d);

static void at_loc(Walk *w, SrcLoc loc) {
    if (!w->out) return;
    if (!loc.line) {
        w->out->placed = false;
        return;
    }
    DclBlock *blocks = w->out->blocks.items;
    for (uint32_t b = w->block; b; b = blocks[b - 1].parent) {
        if (loc.offset < blocks[b - 1].first) blocks[b - 1].first = loc.offset;
        else if (loc.offset <= blocks[b - 1].last) break;
        if (loc.offset > blocks[b - 1].last) blocks[b - 1].last = loc.offset;
    }
}

typedef struct Block { uint32_t number; bool hidden; } Block;

static Block open_block(Walk *w) {
    const Block outer = {w->block, w->hidden};
    if (!w->out) return outer;
    *ONE_PUSH(w->arena, &w->out->blocks) = (DclBlock){outer.number, UINT32_MAX, 0};
    w->block = w->out->blocks.count;
    return outer;
}

static void close_block(Walk *w, Block outer) {
    w->block = outer.number;
    w->hidden = outer.hidden;
}

static uint32_t find_local(const DclLocals *l, StrView name) {
    if (!l->cap) return 0;
    uint32_t hash = sv_hash(name);
    for (uint32_t at = hash & (l->cap - 1); l->slots[at].first; at = (at + 1) & (l->cap - 1)) {
        if (l->slots[at].hash == hash && sv_eq(l->slots[at].name, name)) return at + 1;
    }
    return 0;
}

static void grow_locals(Arena *arena, DclLocals *l) {
    DclNameSlot *old = l->slots;
    const uint32_t old_cap = l->cap;
    l->cap = old_cap ? old_cap * 2 : 16;
    l->slots = ONE_NEW_N(arena, DclNameSlot, l->cap);
    for (uint32_t i = 0; i < old_cap; i++) {
        if (!old[i].first) continue;
        uint32_t at = old[i].hash & (l->cap - 1);
        while (l->slots[at].first) at = (at + 1) & (l->cap - 1);
        l->slots[at] = old[i];
    }
}

/* Every named declaration of a function takes a number, variables and parameters too: `do { let a = 1 }` before
 * `func a()` makes that one number 1. */
static void note_local(Walk *w, const AstDecl *decl, uint32_t sub, StrView name) {
    if (w->mention.len && sv_eq(name, w->mention)) w->hidden = true;
    if (!w->out || w->quiet || !name.len) return;
    DclLocals *l = w->out;
    if (l->used * 4 >= l->cap * 3) grow_locals(w->arena, l);
    uint32_t number = 0, at = find_local(l, name), index = l->items.count + 1;
    DclNameSlot *slot;
    if (at) {
        slot = &l->slots[at - 1];
        const DclLocal *last = &l->items.items[slot->last - 1];
        if (last->closure == w->closure) number = last->number + 1;
        for (uint32_t i = number ? 0 : slot->first; i; i = l->items.items[i - 1].next) {
            if (l->items.items[i - 1].closure == w->closure) number = l->items.items[i - 1].number + 1;
        }
        l->items.items[slot->last - 1].next = index;
    } else {
        const uint32_t hash = sv_hash(name);
        uint32_t free_at = hash & (l->cap - 1);
        while (l->slots[free_at].first) free_at = (free_at + 1) & (l->cap - 1);
        slot = &l->slots[free_at];
        *slot = (DclNameSlot){name, hash, index, index};
        l->used++;
    }
    slot->last = index;
    *ONE_PUSH(w->arena, &l->items) = (DclLocal){decl, sub, name, number, w->closure, w->block, 0};
}

static void walk_type(Walk *w, const AstType *t) {
    if (!t || !w->out) return;
    at_loc(w, t->loc);
    switch (t->kind) {
        case TYPE_NAMED:
            walk_type(w, t->as.named.base);
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) walk_type(w, t->as.named.generic_args[i]);
            break;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            walk_type(w, t->as.unary.inner);
            break;
        case TYPE_DICT:
            walk_type(w, t->as.dict.key);
            walk_type(w, t->as.dict.value);
            break;
        case TYPE_INLINE_ARRAY: walk_type(w, t->as.inline_array.elem_type); break;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) walk_type(w, t->as.tuple.elems[i].type);
            break;
        case TYPE_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; i++) walk_type(w, t->as.func.params[i]);
            walk_type(w, t->as.func.throws_type);
            walk_type(w, t->as.func.ret_type);
            break;
        case TYPE_COMPOSITION:
            for (uint32_t i = 0; i < t->as.comp.type_count; i++) walk_type(w, t->as.comp.types[i]);
            break;
        case TYPE_ATTRIBUTED: walk_type(w, t->as.attributed.inner); break;
        case TYPE_METATYPE: walk_type(w, t->as.metatype.base); break;
        case TYPE_ERROR: case TYPE_SELF: case TYPE_ANY: break;
    }
}

static void walk_pattern(Walk *w, const AstPattern *p) {
    if (!p) return;
    at_loc(w, p->loc);
    switch (p->kind) {
        case PAT_IDENT: note_local(w, NULL, 0, p->as.ident.name); break;
        case PAT_VALUE_BINDING: walk_pattern(w, p->as.binding.inner); break;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) walk_pattern(w, p->as.tuple.elems[i].pat);
            break;
        case PAT_ENUM_CASE:
            walk_type(w, p->as.enum_case.type);
            walk_pattern(w, p->as.enum_case.sub_pat);
            break;
        case PAT_OPTIONAL: walk_pattern(w, p->as.optional.inner); break;
        case PAT_IS: walk_pattern(w, p->as.is_pat.sub); walk_type(w, p->as.is_pat.type); break;
        case PAT_EXPR: walk_expr(w, p->as.expr_pat.expr); break;
        case PAT_ERROR: case PAT_WILDCARD: break;
    }
}

/* The names of a pattern once more: a `case` or `catch` has a copy of each for its body. */
static void note_again(Walk *w, const AstPattern *p) {
    for (uint32_t i = 0;; i++) {
        uint32_t skip = i;
        const AstPattern *name = pattern_name(p, &skip);
        if (!name) return;
        note_local(w, NULL, 0, name->as.ident.name);
    }
}

/* `if let x` and `[x]` without a value, as they are until expansion fills it in. */
static void walk_short(Walk *w, const AstExpr *value, StrView name) {
    if (value) walk_expr(w, value);
    else if (w->mention.len && !w->hidden && sv_eq(name, w->mention)) w->found = true;
}

static void walk_conds(Walk *w, const AstCondition *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        uint32_t first = 0;
        const AstPattern *name = conds[i].kind == COND_BINDING ? pattern_name(conds[i].pattern, &first) : NULL;
        walk_short(w, conds[i].expr, name ? name->as.ident.name : sv_empty());
        walk_type(w, conds[i].type);
        walk_pattern(w, conds[i].pattern);
    }
}

static void walk_args(Walk *w, const AstCallArg *args, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) walk_expr(w, args[i].value);
}

static void walk_trailers(Walk *w, const AstTrailingClosure *trailers, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) walk_expr(w, trailers[i].closure);
}

static void walk_closure(Walk *w, const AstExpr *e) {
    const uint32_t outer = w->closure;
    const Block outer_block = open_block(w);
    for (uint32_t i = 0; i < e->as.closure.capture_count; i++) {
        walk_short(w, e->as.closure.captures[i].init, e->as.closure.captures[i].name.name);
    }
    if (!w->quiet) w->closure = ++w->closures;
    for (uint32_t i = 0; i < e->as.closure.capture_count; i++) {
        note_local(w, NULL, 0, e->as.closure.captures[i].name.name);
    }
    for (uint32_t i = 0; i < e->as.closure.param_count; i++) {
        const AstClosureParam *p = &e->as.closure.params[i];
        walk_type(w, p->type);
        note_local(w, NULL, 0, p->second_name.name.len ? p->second_name.name : p->first_name.name);
    }
    walk_type(w, e->as.closure.ret_type);
    walk_stmts(w, e->as.closure.body, e->as.closure.body_count);
    w->closure = outer;
    close_block(w, outer_block);
}

static void walk_expr(Walk *w, const AstExpr *e) {
    if (!e || w->found) return;
    at_loc(w, e->loc);
    switch (e->kind) {
        case EXPR_IDENT:
            if (w->mention.len && !w->hidden && sv_eq(e->as.ident.name, w->mention)) w->found = true;
            break;
        case EXPR_STRING_INTERP:
            for (uint32_t i = 0; i < e->as.interp.part_count; i++) walk_expr(w, e->as.interp.parts[i]);
            break;
        case EXPR_MEMBER: walk_expr(w, e->as.member.base); break;
        case EXPR_AWAIT:
            w->found |= w->awaits;
            walk_expr(w, e->as.unary.inner);
            break;
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_UNSAFE: case EXPR_CONSUME:
        case EXPR_COPY: case EXPR_EACH: case EXPR_REPEAT: case EXPR_INOUT:
            walk_expr(w, e->as.unary.inner);
            break;
        case EXPR_CALL: case EXPR_SUBSCRIPT:
            walk_expr(w, e->as.call.callee);
            walk_args(w, e->as.call.args, e->as.call.arg_count);
            walk_trailers(w, e->as.call.trailers, e->as.call.trailer_count);
            break;
        case EXPR_SPECIALIZE:
            walk_expr(w, e->as.specialize.base);
            for (uint32_t i = 0; i < e->as.specialize.type_arg_count; i++) walk_type(w, e->as.specialize.type_args[i]);
            break;
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN:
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
        case EXPR_TRY: walk_expr(w, e->as.try_expr.expr); break;
        case EXPR_CLOSURE: if (!w->awaits) walk_closure(w, e); break;
        case EXPR_TUPLE: walk_args(w, e->as.tuple.elems, e->as.tuple.elem_count); break;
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
            for (uint32_t i = 0; i < e->as.keypath.comp_count; i++) {
                walk_args(w, e->as.keypath.comps[i].args, e->as.keypath.comps[i].arg_count);
            }
            break;
        case EXPR_POUND_EXPR:
            walk_args(w, e->as.pound.args, e->as.pound.arg_count);
            walk_trailers(w, e->as.pound.trailers, e->as.pound.trailer_count);
            walk_expr(w, e->as.pound.expansion);
            break;
        case EXPR_IF: case EXPR_SWITCH: case EXPR_DO: walk_stmts(w, &e->as.stmt_expr.stmt, 1); break;
        case EXPR_TYPE: walk_type(w, e->as.type_expr.type); break;
        case EXPR_IF_CONFIG: if (w->out) w->out->placed = false; break;
        case EXPR_ERROR: case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_REGEX: case EXPR_BOOL: case EXPR_NIL:
        case EXPR_IMPLICIT_MEMBER: case EXPR_SELF: case EXPR_SUPER: case EXPR_WILDCARD: break;
    }
}

static void walk_block(Walk *w, AstStmt *const *stmts, uint32_t count) {
    const Block outer = open_block(w);
    walk_stmts(w, stmts, count);
    close_block(w, outer);
}

/* What an accessor gets has the name that is written, or the usual one. */
static void hide_value(Walk *w, const AstAccessor *a) {
    DclAcc acc;
    if (!w->mention.len || !dcl_acc_of_word(a->kind, &acc)) return;
    const char *usual = dcl_usual_value(acc);
    if (usual) w->hidden |= a->param_name.name.len ? sv_eq(a->param_name.name, w->mention) : sv_eq_cstr(w->mention, usual);
}

static void walk_accessors(Walk *w, const AstAccessor *accs, uint32_t count) {
    w->quiet++;
    for (uint32_t i = 0; i < count; i++) {
        const Block outer = open_block(w);
        hide_value(w, &accs[i]);
        walk_stmts(w, accs[i].body, accs[i].body_count);
        close_block(w, outer);
    }
    w->quiet--;
}

static void walk_func(Walk *w, const AstDecl *d) {
    w->quiet++;
    const Block outer = open_block(w);
    for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) {
        walk_type(w, d->as.func_decl.params[i].type);
        walk_expr(w, d->as.func_decl.params[i].default_val);
    }
    for (uint32_t i = 0; w->mention.len && i < d->as.func_decl.param_count; i++) {
        const AstParam *p = &d->as.func_decl.params[i];
        w->hidden |= sv_eq(p->name.name.len ? p->name.name : p->label, w->mention);
    }
    walk_type(w, d->as.func_decl.ret_type);
    walk_stmts(w, d->as.func_decl.body, d->as.func_decl.body_count);
    walk_accessors(w, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
    close_block(w, outer);
    w->quiet--;
}

static void hide_names(Walk *w, const AstPattern *p) {
    for (uint32_t i = 0;; i++) {
        uint32_t skip = i;
        const AstPattern *name = pattern_name(p, &skip);
        if (!name) return;
        w->hidden |= sv_eq(name->as.ident.name, w->mention);
    }
}

static void walk_decl(Walk *w, const AstDecl *d) {
    if (!d) return;
    at_loc(w, d->loc);
    DclKind kind;
    const Group group = group_of(d, &kind);
    if (d->kind == DECL_VAR || d->kind == DECL_LET) {
        w->found |= w->awaits && (d->mods & MOD_ASYNC);
        for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
            const AstPatternBinding *b = &d->as.var_decl.bindings[i];
            at_loc(w, b->pattern ? b->pattern->loc : d->loc);
            walk_type(w, b->type);
            walk_expr(w, b->init);
            if (!w->awaits) walk_accessors(w, b->accessors, b->accessor_count);
            if (w->mention.len) hide_names(w, b->pattern);                   /* the next one sees them already */
        }
        for (uint32_t i = 0, n = dcl_name_count(d); i < n; i++) note_local(w, d, i, name_of(d, i)->name);
        return;
    }
    if (group == GROUP_BROKEN || group == GROUP_NONE) {
        if (d->kind == DECL_IF_CONFIG && w->out) w->out->placed = false;
        if (d->kind == DECL_STMT) walk_stmts(w, &d->as.stmt_decl.stmt, 1);
        return;
    }
    if (w->awaits) return;
    const AstIdent *name = name_of(d, 0);
    if (name) note_local(w, d, 0, name->name);
    if (d->kind == DECL_TYPEALIAS) walk_type(w, d->as.alias_decl.aliased_type);
    if (kind == DCL_FUNC || kind == DCL_INIT || kind == DCL_DEINIT || kind == DCL_SUBSCRIPT) walk_func(w, d);
    if (kind > DCL_EXTENSION || w->mention.len) return;             /* a type uses no variable of the code around it */
    w->quiet++;
    const Block outer = open_block(w);
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) walk_decl(w, d->as.type_decl.members[i]);
    close_block(w, outer);
    w->quiet--;
}

static void walk_case(Walk *w, AstPattern *const *patterns, AstExpr *const *wheres, uint32_t count,
                      AstStmt *const *body, uint32_t body_count) {
    const Block outer = open_block(w);
    for (uint32_t i = 0; i < count; i++) {
        walk_pattern(w, patterns[i]);
        if (wheres) walk_expr(w, wheres[i]);
    }
    if (count) note_again(w, patterns[0]);
    walk_stmts(w, body, body_count);
    close_block(w, outer);
}

static void walk_stmt(Walk *w, const AstStmt *s) {
    at_loc(w, s->loc);
    switch (s->kind) {
        case STMT_DECL: walk_decl(w, s->as.decl); break;
        case STMT_EXPR: case STMT_RETURN: case STMT_THROW: walk_expr(w, s->as.expr); break;
        case STMT_DEFER: walk_block(w, s->as.block.body, s->as.block.body_count); break;
        case STMT_IF: {
            const Block outer = open_block(w);
            walk_conds(w, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
            walk_block(w, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
            close_block(w, outer);
            if (s->as.if_stmt.else_if) walk_stmt(w, s->as.if_stmt.else_if);
            walk_block(w, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
            break;
        }
        case STMT_GUARD: {
            const bool before = w->hidden;
            walk_conds(w, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
            const bool hidden = w->hidden;
            w->hidden = before;                                              /* its names hold behind it, not in its body */
            walk_block(w, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
            walk_block(w, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
            w->hidden = hidden;
            break;
        }
        case STMT_SWITCH:
            walk_expr(w, s->as.switch_stmt.subject);
            for (uint32_t i = 0; i < s->as.switch_stmt.case_count; i++) {
                const AstSwitchCase *c = &s->as.switch_stmt.cases[i];
                walk_case(w, c->patterns, c->where_clauses, c->pattern_count, c->stmts, c->stmt_count);
            }
            break;
        case STMT_FOR_IN: {
            w->found |= w->awaits && s->as.for_in.is_await;
            walk_expr(w, s->as.for_in.sequence);
            const Block outer = open_block(w);
            walk_pattern(w, s->as.for_in.pattern);
            walk_type(w, s->as.for_in.type);
            walk_expr(w, s->as.for_in.where_expr);
            walk_block(w, s->as.for_in.body, s->as.for_in.body_count);
            close_block(w, outer);
            break;
        }
        case STMT_WHILE: {
            const Block outer = open_block(w);
            walk_conds(w, s->as.while_stmt.conds, s->as.while_stmt.cond_count);
            walk_block(w, s->as.while_stmt.body, s->as.while_stmt.body_count);
            close_block(w, outer);
            break;
        }
        case STMT_REPEAT_WHILE:
            walk_block(w, s->as.repeat_while.body, s->as.repeat_while.body_count);
            walk_expr(w, s->as.repeat_while.cond);
            break;
        case STMT_DO:
            walk_block(w, s->as.do_stmt.body, s->as.do_stmt.body_count);
            for (uint32_t i = 0; i < s->as.do_stmt.catch_count; i++) {
                const AstCatchClause *c = &s->as.do_stmt.catches[i];
                walk_case(w, c->patterns, c->where_clauses, c->pattern_count, c->body, c->body_count);
            }
            break;
        case STMT_LABELED: if (s->as.labeled.stmt) walk_stmt(w, s->as.labeled.stmt); break;
        case STMT_IF_CONFIG: if (w->out) w->out->placed = false; break;
        case STMT_ERROR: case STMT_BREAK: case STMT_CONTINUE: case STMT_FALLTHROUGH: break;
    }
}

static void walk_stmts(Walk *w, AstStmt *const *stmts, uint32_t count) {
    for (uint32_t i = 0; w->mention.len && i < count; i++) {                 /* a function has its name in the whole block */
        const AstDecl *d = stmts[i] && stmts[i]->kind == STMT_DECL ? stmts[i]->as.decl : NULL;
        if (d && d->kind == DECL_FUNC) w->hidden |= sv_eq(d->as.func_decl.name.name, w->mention);
    }
    for (uint32_t i = 0; i < count && !w->found; i++) {
        if (stmts[i]) walk_stmt(w, stmts[i]);
    }
}

bool dcl_body_mentions(OneCx *cx, AstStmt *const *body, uint32_t count, const char *name) {
    Walk w = {.arena = cx->scratch, .mention = sv_from_cstr(name)};
    walk_stmts(&w, body, count);
    return w.found;
}

/* Measured: `for await` and `async let` make the code of a main file async, as an `await` does. */
bool dcl_main_waits(const SourceFile *source) {
    Walk w = {.awaits = true};
    for (uint32_t i = 0; i < source->decl_count && !w.found; i++) walk_decl(&w, source->decls[i]);
    return w.found;
}

/* Asked for every name while the file is being entered, when nothing can be kept: most files have no such code. */
static void walk_top_level_code(Walk *w, DclFile *file) {
    const SourceFile *source = file->source;
    if (file->no_code_in == source->decls && file->no_code_count == source->decl_count) return;
    bool code = false;
    for (uint32_t i = 0; i < source->decl_count; i++) {
        if (source->decls[i]->kind != DECL_STMT) continue;
        walk_decl(w, source->decls[i]);
        code = true;
    }
    if (code) return;
    file->no_code_in = source->decls;
    file->no_code_count = source->decl_count;
}

/* Most files have no code at their top level. Every name is looked for there while the extensions are bound. */
static bool has_top_level_code(DclFile *file) {
    const SourceFile *s = file->source;
    if (file->plain_decls == (const void *)s->decls && file->plain_count == s->decl_count) return false;
    for (uint32_t i = 0; i < s->decl_count; i++) {
        if (s->decls[i]->kind == DECL_STMT) return true;
    }
    file->plain_decls = (const void *)s->decls;
    file->plain_count = s->decl_count;
    return false;
}

static const AstDecl *owner_body_ast(OneCx *cx, const Dcl *owner) {
    const Dcl *written = owner->kind == DCL_ACCESSOR ? owner->parent : owner;
    if (written && dcl_from_image(written) && written->image_id) {
        SdkImage *image = dcl_sdk_image(cx);
        const AstDecl *full = image ? sdk_ast_with_body(image, written->image_id) : NULL;
        if (full) return full;
    }
    return written ? written->ast : NULL;
}

static const AstAccessor *owner_body_accessor(const AstDecl *full, const AstAccessor *acc) {
    if (!full || !acc) return acc;
    const bool in_binding = full->kind == DECL_VAR || full->kind == DECL_LET;
    const AstPatternBinding *b = in_binding && full->as.var_decl.binding_count ? &full->as.var_decl.bindings[0] : NULL;
    const AstAccessor *all = b ? b->accessors : in_binding ? NULL : full->as.func_decl.accessors;
    const uint32_t count = b ? b->accessor_count : in_binding ? 0 : full->as.func_decl.accessor_count;
    for (uint32_t i = 0; i < count; ++i) {
        if (sv_eq(all[i].kind, acc->kind)) return &all[i];
    }
    return acc;
}

static void walk_owner(OneCx *cx, Walk *w, const Dcl *owner) {
    const AstParam *params;
    const AstExpr *init;
    uint32_t count;
    if (dcl_param_list(owner, &params, &count)) {
        for (uint32_t i = 0; i < count; i++) {
            note_local(w, NULL, 0, params[i].name.name.len ? params[i].name.name : params[i].label);
        }
    }
    if (owner->kind == DCL_ACCESSOR && owner->acc_ast) {
        const AstAccessor *acc = owner->parent && dcl_from_image(owner->parent)
                                     ? owner_body_accessor(owner_body_ast(cx, owner), owner->acc_ast)
                                     : owner->acc_ast;
        walk_stmts(w, acc->body, acc->body_count);
    } else if (owner->kind == DCL_FUNC || owner->kind == DCL_INIT || owner->kind == DCL_DEINIT) {
        const AstDecl *ast = owner_body_ast(cx, owner);
        if (ast) walk_stmts(w, ast->as.func_decl.body, ast->as.func_decl.body_count);
    } else if (owner->kind == DCL_VAR && owner->ast && dcl_storage_ast(owner, NULL, NULL, &init, NULL)) {
        walk_expr(w, init);
    }
}

/* Kept as soon as expansion can no longer change the bodies. */
const DclLocals *dcl_locals(OneCx *cx, const Dcl *owner, DclFile *file) {
    DclLocals **kept = owner->kind != DCL_MODULE ? &dcl_facts_of(cx, owner)->locals : file ? &file->locals : NULL;
    if (kept && *kept) return *kept;
    static const DclLocals none = {.placed = true};
    if (owner->kind == DCL_MODULE && (!file || !has_top_level_code(file))) return &none;
    Arena *arena = dcl_table(cx)->arena;
    DclLocals *l = ONE_NEW(arena, DclLocals);
    l->placed = true;
    Walk w = {.arena = arena, .out = l};
    (void)open_block(&w);
    if (owner->kind != DCL_MODULE) walk_owner(cx, &w, owner);
    else walk_top_level_code(&w, file);
    if (kept && ((file && file->members_in) || dcl_from_image(owner))) *kept = l;
    return l;
}

const DclLocal *dcl_local_of(const DclLocals *l, StrView name, const AstDecl *ast, uint32_t sub) {
    const uint32_t at = find_local(l, name);
    for (uint32_t i = at ? l->slots[at - 1].first : 0; i; i = l->items.items[i - 1].next) {
        if (l->items.items[i - 1].decl == ast && l->items.items[i - 1].sub == sub) return &l->items.items[i - 1];
    }
    return NULL;
}

DclFile *dcl_file_of(OneCx *cx, uint32_t index) {
    const DclMod *m = dcl_rec(dcl_this_module(cx))->mod;
    if (index < m->files.count && m->files.items[index]->index == index) return m->files.items[index];
    for (uint32_t i = 0; i < m->files.count; i++) {
        if (m->files.items[i]->index == index) return m->files.items[i];
    }
    return NULL;
}

bool dcl_same_shape(OneCx *cx, const Dcl *a, const Dcl *b) {
    if (!dcl_from_image(a) && !dcl_from_image(b)) return same_name_and_labels(a, b);
    const DclParam *pa, *pb;
    uint32_t na, nb;
    if (a->kind != b->kind || !sv_eq(a->name, b->name) || ((a->flags ^ b->flags) & DCL_F_STATIC)) return false;
    if (ast_fixity(a->ast) != ast_fixity(b->ast)) return false;
    if (a->kind == DCL_VAR) return true;
    if (!dcl_params(cx, a, &pa, &na) || !dcl_params(cx, b, &pb, &nb) || na != nb) return false;
    for (uint32_t i = 0; i < na; i++) {
        if (!sv_eq(pa[i].label, pb[i].label)) return false;
    }
    return true;
}
