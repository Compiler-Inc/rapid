/*
 * test_lists.c: prints the ordered lists of the fixtures and compares them with what the stock compiler made of the same
 * file (stock.sh writes the .expected files). A name on the command line prints the lists of that fixture instead,
 * a letter and a path those of any file.
 */
#include "check.h"

#include "dcl.h"
#include "one.h"
#include "parser.h"
#include "tq.h"
#include "ty.h"

#include <ctype.h>
#include <stdlib.h>

/* ---- In place of the checker: the initial values of the fixtures ---- */

const Ty *tq_infer_binding(OneCx *cx, const AstDecl *var, uint32_t sub, const Dcl *scope) {
    uint32_t at = 0;
    (void)scope;
    for (uint32_t i = 0; i < var->as.var_decl.binding_count; i++) {
        const AstPatternBinding *b = &var->as.var_decl.bindings[i];
        const Dcl *type = NULL;
        if (b->pattern->kind != PAT_IDENT) return ty_unknown(cx);
        if (at++ != sub) continue;
        if (!b->init) return ty_unknown(cx);
        if (b->init->kind == EXPR_INT) type = dcl_find_type(cx, "Swift", "Int");
        if (b->init->kind == EXPR_CALL && b->init->as.call.callee->kind == EXPR_IDENT) {
            const StrView name = b->init->as.call.callee->as.ident.name;
            type = dcl_find_type(cx, "M", one_printf(cx->arena, "%.*s", (int)name.len, name.ptr));
        }
        return type ? ty_nominal(cx, type, NULL, 0) : ty_unknown(cx);
    }
    return ty_unknown(cx);
}

typedef struct Out { OneCx *cx; OneText text; } Out;

static void put(Out *o, const char *s) { one_text(&o->text, "%s", s); }
static void put_sv(Out *o, StrView s) { one_text_sv(&o->text, s); }

/* ---- Names, as the stock demangler shortens them ---- */

/* The type or protocol around it, NULL: none. */
static const Dcl *around_of(Out *o, const Dcl *d) {
    const Dcl *p = d->parent;
    return p && (dcl_is_type(p) || p->kind == DCL_PROTOCOL) ? p : p && p->kind == DCL_EXTENSION ? dcl_nominal(o->cx, d) : NULL;
}

static void put_type_name(Out *o, const Dcl *type) {
    const Dcl *around = around_of(o, type);
    if (around) {
        put_type_name(o, around);
        put(o, ".");
    }
    put_sv(o, type->name);
}

/* Without the modules, as the stock compiler prints it here. */
static void put_type_text(Out *o, const Ty *t, const Dcl *scope) {
    const char *s = ty_str(o->cx, t);
    for (const char *start = s; *s; s++) {
        const bool begins = s == start || !(s[-1] == '.' || s[-1] == '_' || isalnum((unsigned char)s[-1]));
        if (begins && !strncmp(s, "Swift.", 6)) s += 6;
        else if (begins && !strncmp(s, "M.", 2)) s += 2;
        unsigned depth, index;
        int length = 0;
        if (sscanf(s, "$%u_%u%n", &depth, &index, &length) == 2) {
            put_sv(o, dcl_generic_name(o->cx, scope, depth, index));
            s += length - 1;
            continue;
        }
        put_sv(o, (StrView){s, 1});
    }
}

static void put_labels(Out *o, const Dcl *d) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(o->cx, d, &params, &count)) {
        put(o, "(not known)");
        return;
    }
    put(o, "(");
    if (d->kind == DCL_CASE && !count) put(o, "_:");                 /* the type, in its symbol */
    for (uint32_t i = 0; i < count; i++) {
        if (params[i].label.len) put_sv(o, params[i].label);
        else put(o, "_");
        put(o, ":");
    }
    put(o, ")");
}

static const char *accessor_word(DclAcc acc) {
    switch (acc) {
    case DCL_GET: return ".getter";
    case DCL_SET: return ".setter";
    case DCL_MODIFY: return ".modify";
    case DCL_READ: return ".read";
    default: return ".other";
    }
}

static bool is_operator(StrView name) {
    const char c = name.len ? name.ptr[0] : 'a';
    return !(c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'));
}

static bool takes_one(Out *o, const Dcl *d) {
    const DclParam *params;
    uint32_t count;
    return dcl_params(o->cx, d, &params, &count) && count == 1;
}

/* The demangler says `init` for the allocating one too if a parameter of the class need not be copyable. */
static bool is_allocated(Out *o, const Dcl *type) {
    const GenSig *sig;
    if (type->kind != DCL_CLASS && type->kind != DCL_ACTOR) return false;
    if (!dcl_sig(o->cx, type, &sig)) return true;
    for (uint32_t i = 0; sig && i < sig->param_count; i++) {
        if (sig->params[i].not_copyable) return false;
    }
    return true;
}

static void put_member(Out *o, const Dcl *d) {
    const Dcl *shown = d->kind == DCL_ACCESSOR ? d->parent : d;
    const Dcl *type = around_of(o, shown);
    if ((shown->flags & DCL_F_STATIC) && shown->kind != DCL_INIT) put(o, "static ");
    if (type) {
        put_type_name(o, type);
        put(o, ".");
    }
    if (d->kind == DCL_INIT) {
        put(o, type && is_allocated(o, type) ? "__allocating_init" : "init");
        put_labels(o, d);
        return;
    }
    put_sv(o, shown->name);
    if (d->kind == DCL_ACCESSOR) put(o, accessor_word(d->acc));
    if (d->kind == DCL_CASE) put_labels(o, d);
    if (d->kind != DCL_FUNC) return;
    if (is_operator(d->name)) put(o, ast_fixity(d->ast) == MOD_POSTFIX ? " postfix" : takes_one(o, d) ? " prefix" : " infix");
    put_labels(o, d);
}

/* ---- The lists ---- */

static void put_fields(Out *o, const Dcl *type) {
    DclList list;
    const bool is_enum = type->kind == DCL_ENUM;
    put_type_name(o, type);
    put(o, ":");
    if (!(is_enum ? dcl_cases : dcl_fields)(o->cx, type, &list)) {
        put(o, one_printf(o->cx->arena, " not known: %s\n", dcl_why(o->cx, type)));
        return;
    }
    for (uint32_t i = 0; i < list.count; i++) {
        put(o, " ");
        put_sv(o, list.items[i]->name);
    }
    put(o, "\n");
}

static void put_slots(Out *o, const Dcl *cls) {
    const DclSlot *slots;
    uint32_t count;
    if (cls->kind != DCL_CLASS && cls->kind != DCL_ACTOR) return;
    const bool known = dcl_vtable(o->cx, cls, &slots, &count);
    if (known && !count) return;                                    /* the stock tables leave it out */
    put(o, "class ");
    put_type_name(o, cls);
    if (!known) {
        const char *why = dcl_why(o->cx, cls);
        put(o, " not known: ");
        put(o, why ? why : "no reason");
        put(o, "\n");
        return;
    }
    put(o, "\n");
    for (uint32_t i = 0; i < count; i++) {
        put(o, slots[i].new_slot ? "  new " : "  for ");
        if (!slots[i].new_slot) {
            put_member(o, slots[i].base);
            put(o, " use ");
        }
        put_member(o, slots[i].func);
        put(o, "\n");
    }
}

static void put_requirements(Out *o, const Dcl *proto) {
    const DclReq *reqs;
    uint32_t count;
    if (proto->kind != DCL_PROTOCOL || (proto->flags & DCL_F_OBJC)) return;
    put(o, "protocol ");
    put_type_name(o, proto);
    if (!dcl_requirements(o->cx, proto, &reqs, &count)) {
        const char *why = dcl_why(o->cx, proto);
        put(o, " not known: ");
        put(o, why ? why : "no reason");
        put(o, "\n");
        return;
    }
    put(o, "\n");
    for (uint32_t i = 0; i < count; i++) {
        switch (reqs[i].kind) {
        case DCL_REQ_BASE:
            put(o, "  base ");
            put_type_name(o, reqs[i].proto);
            break;
        case DCL_REQ_ASSOC_TYPE:
            put(o, "  type ");
            put_sv(o, reqs[i].decl->name);
            break;
        case DCL_REQ_ASSOC_CONF: {
            /* Without Self; the demangler names the protocol of every further step. */
            const char *path = "";
            for (const Ty *t = reqs[i].subject; t->kind == TY_ASSOC; t = t->as.assoc.base) {
                const StrView name = t->as.assoc.assoc->name, home = t->as.assoc.assoc->parent->name;
                const bool first = t->as.assoc.base->kind != TY_ASSOC;
                path = one_printf(o->cx->arena, "%.*s%s%.*s%s%s", first ? 0 : (int)home.len, home.ptr, first ? "" : ".",
                                  (int)name.len, name.ptr, *path ? "." : "", path);
            }
            put(o, "  conformance ");
            put(o, path);
            put(o, ": ");
            put_type_name(o, reqs[i].proto);
            break;
        }
        case DCL_REQ_FUNC:
            put(o, "  func ");
            put_member(o, reqs[i].decl);
            break;
        }
        put(o, "\n");
    }
}

static void put_witnesses(Out *o, const DclConf *conf) {
    const DclReq *reqs;
    uint32_t count;
    if (!dcl_requirements(o->cx, conf->proto, &reqs, &count)) {
        put(o, "  the requirements are not known\n");
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        DclWitness w;
        if (reqs[i].kind == DCL_REQ_BASE || reqs[i].kind == DCL_REQ_ASSOC_CONF) continue;
        put(o, "  ");
        if (reqs[i].kind == DCL_REQ_ASSOC_TYPE) put_sv(o, reqs[i].decl->name);
        else put_member(o, reqs[i].decl);
        put(o, " = ");
        if (!dcl_witness(o->cx, conf, reqs[i].decl, &w)) put(o, "not known");
        else if (!w.decl) put(o, "nothing");
        else if (reqs[i].kind != DCL_REQ_ASSOC_TYPE) put_member(o, w.decl);
        else {
            const Ty *t = dcl_type(o->cx, w.decl);
            put_type_text(o, w.subs ? ty_subst(o->cx, t, w.subs, w.sig) : t, conf->where);
        }
        put(o, "\n");
    }
}

static void put_conformances(Out *o, const Dcl *type, bool witnesses) {
    const DclConf *const *confs;
    uint32_t count;
    if (!dcl_conformances(o->cx, type, &confs, &count)) {
        put(o, "conformances of ");
        put_type_name(o, type);
        put(o, one_printf(o->cx->arena, " not known: %s\n", dcl_why(o->cx, type)));
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        if (confs[i]->proto->flags & DCL_F_MARKER) continue;           /* no table */
        put_type_name(o, type);
        put(o, ": ");
        put_type_name(o, confs[i]->proto);
        put(o, "\n");
        if (witnesses) put_witnesses(o, confs[i]);
    }
}

/* One line each, sorted: the stock object has them in the order in which they are asked for. */
static void put_isolation(Out *o, const Dcl *type) {
    const DclConf *const *confs;
    uint32_t count;
    if (!dcl_conformances(o->cx, type, &confs, &count)) {
        put_type_name(o, type);
        put(o, ": not known\n");
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        if (confs[i]->proto->flags & DCL_F_MARKER) continue;
        put_type_name(o, type);
        put(o, ": ");
        put_type_name(o, confs[i]->proto);
        if (confs[i]->iso.kind == DCL_ISO_GLOBAL_ACTOR) {
            put(o, " ");
            put_type_name(o, ty_decl(confs[i]->iso.actor));
        } else if (confs[i]->iso.kind != DCL_ISO_NONE) {
            put(o, " not known");
        }
        put(o, "\n");
    }
}

static void put_opaque(Out *o, const Dcl *d) {
    const uint32_t count = dcl_opaque_count(o->cx, d);
    if (!count) return;
    const GenSig *sig = dcl_opaque_sig(o->cx, d);
    put_member(o, d);
    put(o, one_printf(o->cx->arena, " %u ", count));
    if (sig) ty_print_sig(&o->text, sig);
    else put(o, "not known");
    put(o, "\n");
}

static int compare_lines(const void *pa, const void *pb) {
    const StrView *a = pa, *b = pb;
    const int c = memcmp(a->ptr, b->ptr, a->len < b->len ? a->len : b->len);
    return c ? c : (a->len > b->len) - (a->len < b->len);
}

static const char *sorted(OneCx *cx, const char *text) {
    ONE_VEC(StrView) lines = {0};
    OneText out = {.arena = cx->arena};
    for (; *text; text += strcspn(text, "\n") + 1) {
        *ONE_PUSH(cx->arena, &lines) = (StrView){text, (uint32_t)strcspn(text, "\n")};
    }
    qsort(lines.items, lines.count, sizeof *lines.items, compare_lines);
    for (uint32_t i = 0; i < lines.count; i++) {
        one_text_sv(&out, lines.items[i]);
        one_text(&out, "\n");
    }
    return out.items;
}

/* ---- One fixture ---- */

/* `waits`: for what the lists are not known yet. Then they may say so, but nothing wrong. */
/* waits: for whose work, if some answers are "not known" until then. `!`: not run, the other package crashes or answers
 * wrongly; `test_lists slots8` runs it all the same. */
typedef struct Case { const char *name; char what; const char *waits; } Case;

static const Case cases[] = {
    {"fields", 'f', NULL}, {"fields2", 'f', "P03: names of a tuple pattern"},
    {"slots", 'v', NULL}, {"overrides", 'v', NULL}, {"overrides2", 'v', NULL}, {"inits", 'v', NULL},
    {"noncopyable", 'v', "P03: DCL_READ of a noncopyable property"}, {"requirements", 'r', NULL},
    {"requirements2", 'r', NULL}, {"requirements3", 'r', NULL},
    {"noncopyable2", 'r', "P03: DCL_READ where the type is an associated type or Self"},
    {"conformances", 'c', NULL}, {"conformances2", 'c', NULL}, {"witnesses", 'w', NULL},
    {"isolation", 'i', NULL}, {"isolation-infer", 'i', NULL}, {"isolation-main", 'i', NULL},
    {"isolation2-infer", 'i', "P03: isolation of witnesses for a nonisolated protocol; derived members"},
    {"isolation2-main", 'i', "P03: isolation of witnesses for a nonisolated protocol; derived members"},
    {"slots2", 'v', "P03: the inherited init of a generic superclass"},
    {"slots3", 'v', NULL}, {"slots4", 'v', NULL},
    {"slots5", 'v', NULL}, {"slots6", 'v', NULL}, {"slots7", 'v', NULL},
    {"slots8", 'v', "!P03: a nested class that inherits the one around it"},
    {"slots9", 'v', "!P03: a class in an extension of a class counts as final"},
    {"slots10", 'v', NULL}, {"slots11", 'v', NULL}, {"requirements4", 'r', NULL}, {"requirements5", 'r', NULL},
    {"requirements6", 'r', "P02: `Self == A.Element` in a protocol"}, {"requirements7", 'r', NULL},
    {"witnesses2", 'w', "P03: a class in the prelude"}, {"witnesses3", 'w', "expansion: derived members"},
    {"witnesses4", 'w', "expansion: derived members"},
    {"requirements8", 'r', NULL},
    {"requirements4-defaults", 'd', NULL}, {"requirements5-defaults", 'd', NULL}, {"requirements7-defaults", 'd', NULL},
    {"requirements8-defaults", 'd', NULL},
    {"slots12", 'v', NULL}, {"slots13", 'v', NULL}, {"slots14", 'v', NULL}, {"conformances3", 'c', NULL}, {"witnesses5", 'w', NULL}, {"witnesses6", 'w', NULL},
    {"requirements9-defaults", 'd', NULL}, {"derived", 'w', "expansion: derived members"},
    {"witnesses7", 'w', NULL},                  /* its .expected is written by hand: stock rejects A1 and B1 */
    {"opaque", 'o', NULL},                      /* its .expected is written by hand from the opaque type descriptors */
};

/* One word per entry: which ones a default stands behind. */
static void put_defaults(Out *o, const Dcl *proto) {
    const DclReq *reqs;
    uint32_t count;
    put_sv(o, proto->name);
    put(o, ":");
    if (!dcl_requirements(o->cx, proto, &reqs, &count)) put(o, " not known");
    else for (uint32_t i = 0; i < count; i++) {
        const char *yes = reqs[i].kind == DCL_REQ_FUNC ? " D" : reqs[i].kind == DCL_REQ_ASSOC_TYPE ? " associated_type" : " associated_conformance";
        put(o, reqs[i].has_default ? yes : " -");
    }
    put(o, "\n");
}

static void put_type(Out *o, const Dcl *d, char what) {
    DclList inner;
    const bool inner_first = what == 'c' || what == 'w';
    if (d->kind == DCL_PROTOCOL && what == 'r') put_requirements(o, d);
    if (d->kind == DCL_PROTOCOL && what == 'd' && !(d->flags & DCL_F_OBJC)) put_defaults(o, d);
    if (what == 'o') put_opaque(o, d);
    if (!dcl_is_type(d) && d->kind != DCL_EXTENSION) return;
    if (d->kind != DCL_EXTENSION) {
        if (what == (d->kind == DCL_ENUM ? 'e' : 'f')) put_fields(o, d);
        if (what == 'v') put_slots(o, d);
        if (what == 'i') put_isolation(o, d);
    }
    const bool known = dcl_members(o->cx, d, &inner);
    for (uint32_t i = 0; known && i < inner.count; i++) put_type(o, inner.items[i], what);
    if (inner_first && d->kind != DCL_EXTENSION) put_conformances(o, d, what == 'w');
}

static char *read_whole(OneCx *cx, const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f || fseek(f, 0, SEEK_END)) return NULL;
    const long length = ftell(f);
    rewind(f);
    char *text = one_alloc(cx->module->arena, (size_t)length + 1u);
    *size = fread(text, 1, (size_t)length, f);
    text[*size] = 0;
    fclose(f);
    return text;
}

/* The part of the concurrency library that the fixtures need, unless the prelude has it. */
static const char concurrency[] =
    "// module: _Concurrency\n"
    "@frozen public struct UnownedSerialExecutor {}\n"
    "public protocol Actor: AnyObject, Sendable { nonisolated var unownedExecutor: UnownedSerialExecutor { get } }\n"
    "public protocol GlobalActor { associatedtype ActorType: Actor\n  static var shared: ActorType { get } }\n"
    "@globalActor public final actor MainActor: GlobalActor { public static let shared: MainActor }\n";

static const char *add_library(OneCx *cx) {
    size_t size;
    const char *why = NULL;
    const char *prelude = read_whole(cx, "tests/one/prelude.swift", &size);
    if (!prelude) return "the prelude cannot be read";
    if (!dcl_add_prelude(cx, prelude, size, &why)) return why;
    if (!strstr(prelude, "\n// module: _Concurrency") &&
        !dcl_add_prelude(cx, concurrency, sizeof concurrency - 1, &why)) {
        return why;
    }
    return NULL;
}

static const char *lists_of(OneCx *cx, const char *path, char what) {
    size_t size;
    const char *why = add_library(cx);
    if (why) return why;
    const char *text = read_whole(cx, path, &size);
    if (!text) return "the fixture cannot be read";
    ParseResult result = {0};
    SourceFile *file = parse_source_file(cx->module->arena, text, size, &result);
    if (!file || !result.ok) return "the fixture cannot be parsed";
    if (!dcl_add_source(cx, file, 0)) return "the fixture cannot be entered";
    Out o = {.cx = cx, .text = {.arena = cx->arena}};
    DclList top;
    if (!dcl_top_level(cx, 0, &top)) return "its declarations are not known";
    for (uint32_t i = 0; i < top.count; i++) put_type(&o, top.items[i], what);
    for (uint32_t i = 0; what == 'f' && i < top.count; i++) put_type(&o, top.items[i], 'e');
    return !o.text.items ? "" : what == 'i' ? sorted(cx, o.text.items) : o.text.items;
}

/* What the stock tables cannot show. */
static const char by_hand[] =
    "struct De: Equatable { static func __derived_struct_equals(_ a: De, _ b: De) -> Bool { true } }\n"
    "enum Dl: Comparable { case a\n static func __derived_enum_equals(_ a: Dl, _ b: Dl) -> Bool { true }\n"
    "  static func __derived_enum_less_than(_ a: Dl, _ b: Dl) -> Bool { true } }\n"
    "class Oa { @objc dynamic func f() {}; @objc dynamic func f(_ x: Int) {} }\nclass Ob: Oa {}\n"
    "extension Ob { override func f(_ x: Int) {}; func g() {} }\n"
    "protocol Ra { associatedtype Y }\nprotocol Rb: Ra where Z: Rb, Y == String { associatedtype Z }\n"
    "protocol Rc: ~Copyable {}\n";

static const Dcl *named(OneCx *cx, const Dcl *in, const char *name, uint32_t at) {
    DclList found;
    if (!dcl_lookup(cx, in, sv_from_cstr(name), &found)) return NULL;
    return at < found.count ? found.items[at] : NULL;
}

static const Dcl *top_named(OneCx *cx, const char *name) {
    DclList top;
    if (!dcl_top_level(cx, 0, &top)) return NULL;
    for (uint32_t i = 0; i < top.count; i++) {
        if (sv_eq_cstr(top.items[i]->name, name)) return top.items[i];
    }
    return NULL;
}

static bool witness_is(OneCx *cx, const Dcl *t, DclKnown proto, const char *req, const char *name) {
    const DclConf *conf;
    const Dcl *p = dcl_known(cx, proto);
    const Dcl *r = p ? named(cx, p, req, 0) : NULL;
    DclWitness w;
    return r && t && dcl_find_conformance(cx, t, p, &conf) && conf && dcl_witness(cx, conf, r, &w) && w.decl &&
           sv_eq_cstr(w.decl->name, name);
}

/* 1: it conforms, 0: not, -1: not known. */
static int library_conforms(OneCx *cx, DclKnown type, DclKnown proto) {
    const DclConf *conf;
    const Dcl *t = dcl_known(cx, type), *p = dcl_known(cx, proto);
    return !t || !p || !dcl_find_conformance(cx, t, p, &conf) ? -1 : conf != NULL;
}

static bool demands(OneCx *cx, const char *proto, const char *text) {
    OneText out = {.arena = cx->arena};
    const Dcl *p = top_named(cx, proto);
    const GenSig *sig = p ? dcl_req_sig(cx, p) : NULL;
    if (sig) ty_print_sig(&out, sig);
    if (sig && strstr(out.items, text)) return true;
    fprintf(stderr, "%s: %s\n", proto, sig ? out.items : "not known");
    return false;
}

static void check_by_hand(void) {
    OneCx *cx = one_test_cx("M");
    ParseResult result = {0};
    const Dcl *base = NULL;
    CHECK(!add_library(cx));
    SourceFile *file = parse_source_file(cx->module->arena, by_hand, sizeof by_hand - 1, &result);
    if (!CHECK(file && result.ok && dcl_add_source(cx, file, 0))) return;
    CHECK(witness_is(cx, top_named(cx, "De"), DCL_K_EQUATABLE, "==", "__derived_struct_equals"));
    CHECK(witness_is(cx, top_named(cx, "Dl"), DCL_K_EQUATABLE, "==", "__derived_enum_equals"));
    CHECK(witness_is(cx, top_named(cx, "Dl"), DCL_K_COMPARABLE, "<", "__derived_enum_less_than"));
    const Dcl *oa = top_named(cx, "Oa"), *ob = top_named(cx, "Ob");
    DclList added;
    CHECK(oa && ob && dcl_extensions(cx, ob, &added) && added.count == 1 && dcl_members(cx, added.items[0], &added) &&
          added.count == 2);
    CHECK(added.count == 2 && dcl_overridden(cx, added.items[0], &base) && base && base == named(cx, oa, "f", 1));
    CHECK(added.count == 2 && dcl_overridden(cx, added.items[1], &base) && !base);
    CHECK(demands(cx, "Rb", "Y == Swift.String"));            /* follows from `Z: Rb`, and only because Rb says it */
    const Dcl *rc = top_named(cx, "Rc");
    const GenSig *of_rc = rc ? dcl_req_sig(cx, rc) : NULL;
    CHECK(of_rc && of_rc->param_count == 1 && of_rc->params[0].not_copyable);
    CHECK(library_conforms(cx, DCL_K_INT, DCL_K_HASHABLE) == 1);
    CHECK(library_conforms(cx, DCL_K_STRING, DCL_K_EQUATABLE) == 1);
    CHECK(library_conforms(cx, DCL_K_ARRAY, DCL_K_SEQUENCE) == 1);
    CHECK(library_conforms(cx, DCL_K_OPTIONAL, DCL_K_COPYABLE) == 1);
    CHECK(library_conforms(cx, DCL_K_INT, DCL_K_SEQUENCE) == 0);
    one_test_cx_free(cx);
}

/* Says which lines differ. */
static uint32_t compare(const char *name, const char *got, const char *want) {
    uint32_t different = 0;
    for (uint32_t line = 1; *got || *want; line++) {
        const size_t g = strcspn(got, "\n"), w = strcspn(want, "\n");
        if (g != w || memcmp(got, want, g)) {
            if (different++ < (getenv("ALL") ? 400u : 5u)) {
                fprintf(stderr, "%s:%u: got  %.*s\n%s:%u: want %.*s\n", name, line, (int)g, got, name, line, (int)w, want);
            }
        }
        got += g + (got[g] != 0);
        want += w + (want[w] != 0);
    }
    return different;
}

/* What is given beside "not known" has to be right: its lines are among the wanted ones, in that order. */
static uint32_t compare_known(const char *name, const char *got, const char *want) {
    uint32_t wrong = 0;
    for (uint32_t line = 1; *got; line++) {
        const size_t g = strcspn(got, "\n");
        const char *open = strstr(got, "not known"), *at = want;
        if (!open || open > got + g) {
            while (*at && (strcspn(at, "\n") != g || memcmp(got, at, g))) at += strcspn(at, "\n") + (at[strcspn(at, "\n")] != 0);
            if (*at) want = at + g + (at[g] != 0);
            else if (wrong++ < 5) fprintf(stderr, "%s:%u: wrong %.*s\n", name, line, (int)g, got);
        }
        got += g + (got[g] != 0);
    }
    return wrong;
}

/* Private members of another file are neither witnesses nor overridden. */
static void check_two_files(void) {
    static const char *const texts[] = {
        "protocol P { func f(); func g() }\nextension P { func f() {}; func g() {} }\n"
        "struct S {}\nextension S: P {}\nclass K: L { func f() {}; override func g() {} }\n",
        "extension S { private func f() {}; func g() {} }\nclass L { private func f() {}; func g() {} }\n"};
    OneCx *cx = one_test_cx("M");
    SourceFile *files[2];
    CHECK(!add_library(cx));
    for (uint32_t i = 0; i < 2; i++) {
        ParseResult result = {0};
        files[i] = parse_source_file(cx->module->arena, texts[i], strlen(texts[i]), &result);
        if (!CHECK(files[i] && result.ok && dcl_add_names(cx, files[i], i))) return;
    }
    for (uint32_t i = 0; i < 2; i++) CHECK(dcl_add_members(cx, files[i], i));
    Out o = {.cx = cx, .text = {.arena = cx->arena}};
    put_type(&o, top_named(cx, "S"), 'w');
    put_type(&o, top_named(cx, "K"), 'v');
    CHECK(!compare("two files", o.text.items, "S: P\n  P.f() = P.f()\n  P.g() = S.g()\n"
                   "class K\n  new K.f()\n  for L.g() use K.g()\n  for L.__allocating_init() use K.__allocating_init()\n"));
    one_test_cx_free(cx);
}

/* What needs a newer system than the requirement is an error, unless something else fits. The words are those of the stock
 * compiler, and the places too, but for a subscript, where only the line is right. */
static void check_late(void) {
    static const char text[] =
        "protocol P { func f(_ x: Int, by y: Int); init(n: Int); subscript(i: Int) -> Int { get }; var v: Int { get }\n"
        "  @available(iOS 99, *) func new(); func both() }\n"
        "extension P { func both() {} }\n"
        "struct S: P {\n"
        "  @available(iOS 99, *) func f(_ x: Int, by y: Int) {}\n"
        "  @available(iOS 99, *)\n  public init(n: Int) {}\n"
        "  @available(iOS 99, *)\n  subscript(i: Int) -> Int { 1 }\n"
        "  @available(iOS 99.1, *) func new() {}\n"
        "  @available(iOS 99, *) func both() {}\n"
        "  var v: Int { 1 } }\n";
    static const struct { const char *name, *says; uint32_t line, col; } wants[] = {
        {"f", "protocol 'P' requires 'f(_:by:)' to be available in iOS 26.0 and newer", 5, 30},
        {"init", "protocol 'P' requires 'init(n:)' to be available in iOS 26.0 and newer", 7, 10},
        {"subscript", "protocol 'P' requires 'subscript(_:)' to be available in iOS 26.0 and newer", 9, 0},
        {"new", "protocol 'P' requires 'new()' to be available in iOS 99 and newer", 10, 32},
        {"both", NULL, 0, 0}, {"v", NULL, 0, 0}};
    OneCx *cx = one_test_cx("M");
    ParseResult result = {0};
    CHECK(!add_library(cx));
    SourceFile *file = parse_source_file(cx->module->arena, text, strlen(text), &result);
    if (!CHECK(file && result.ok && dcl_add_names(cx, file, 0) && dcl_add_members(cx, file, 0))) return;
    const Dcl *type = top_named(cx, "S"), *proto = top_named(cx, "P");
    const DclConf *conf;
    if (!CHECK(type && proto && dcl_find_conformance(cx, type, proto, &conf) && conf)) return;
    for (size_t i = 0; i < sizeof wants / sizeof wants[0]; i++) {
        const Dcl *req = named(cx, proto, wants[i].name, 0);
        DclWitness w;
        SrcLoc at = {0};
        if (!CHECK(req)) continue;
        const bool known = dcl_witness(cx, conf, req, &w), late = dcl_late_witness(cx, conf, req, &at);
        CHECK(known == !wants[i].says && late == !known);
        if (!late || !wants[i].says) continue;
        CHECK_STR(dcl_why(cx, req), wants[i].says);
        CHECK(at.line == wants[i].line && (!wants[i].col || at.col == wants[i].col));
    }
    one_test_cx_free(cx);
}

/* Which members are derived is asked before the members are entered: the enums have to be known by then, and what a macro
 * adds afterwards still counts. */
static void check_asked_early(void) {
    static const char *const texts[2] = {
        "enum Plain { case a, b }\nenum Raw: Int { case one }\nenum None {}\n"
        "enum Holds: Equatable { case a(Missing), b }\nenum Bare { case a(Int) }\n",
        "protocol Marked {}\nextension Holds: Marked {}\nextension Plain: Marked {}\n",
    };
    enum { PLAIN, RAW, NONE, HOLDS, BARE };                                  /* the order in the text */
    static const struct { uint32_t type; DclKnown proto; bool conforms; } asked[] = {
        {PLAIN, DCL_K_EQUATABLE, true}, {PLAIN, DCL_K_HASHABLE, true}, {PLAIN, DCL_K_RAW_REPRESENTABLE, false},
        {RAW, DCL_K_RAW_REPRESENTABLE, true}, {NONE, DCL_K_EQUATABLE, false}, {HOLDS, DCL_K_EQUATABLE, true},
        {HOLDS, DCL_K_HASHABLE, false}, {BARE, DCL_K_EQUATABLE, false},
    };
    OneCx *cx = one_test_cx("M");
    SourceFile *files[2];
    if (!CHECK(!add_library(cx))) return;
    for (uint32_t i = 0; i < 2; i++) {
        ParseResult result = {0};
        files[i] = parse_source_file(cx->module->arena, texts[i], (uint32_t)strlen(texts[i]), &result);
        if (!CHECK(files[i] && result.ok)) return;
    }
    const DclConf *before[sizeof asked / sizeof asked[0]], *conf = NULL;
    CHECK(dcl_add_names(cx, files[0], 0));
    for (size_t i = 0; i < sizeof asked / sizeof asked[0]; i++) {
        CHECK(dcl_find_conformance(cx, dcl_of_ast(cx, files[0]->decls[asked[i].type], 0), dcl_known(cx, asked[i].proto), &before[i]));
        CHECK((before[i] != NULL) == asked[i].conforms);
    }
    CHECK(dcl_add_names(cx, files[1], 1));
    for (uint32_t i = 0; i < 2; i++) (void)dcl_add_members(cx, files[i], i);
    const Dcl *marked = dcl_of_ast(cx, files[1]->decls[0], 0);
    CHECK(dcl_find_conformance(cx, top_named(cx, "Holds"), marked, &conf) && conf);
    CHECK(dcl_find_conformance(cx, top_named(cx, "Plain"), marked, &conf) && conf);
    for (size_t i = 0; i < sizeof asked / sizeof asked[0]; i++) {            /* one record for a pair, whenever it is asked */
        CHECK(dcl_find_conformance(cx, dcl_of_ast(cx, files[0]->decls[asked[i].type], 0), dcl_known(cx, asked[i].proto), &conf) && conf == before[i]);
    }
    one_test_cx_free(cx);
}

/* Declarations that no compiler accepts: every list has to end, with an answer or without. */
static void check_broken(void) {
    static const char lists[] = "vrcwfio";
    for (const char *l = lists; *l; l++) {
        OneCx *cx = one_test_cx("M");
        const char *got = lists_of(cx, "tests/one/P04/broken.swift", *l);
        CHECK(strncmp(got, "the fixture", 11));
        if (*l == 'v') {
            static const char *const no[] = {"class A ", "class B ", "class D ", "class Below ", "class Circ ", "class Below2 "};
            for (size_t i = 0; i < sizeof no / sizeof no[0]; i++) CHECK(strstr(got, one_printf(cx->arena, "%snot known", no[i])));
        }
        if (*l == 'r') CHECK(strstr(got, "protocol U not known"));
        if (*l == 'w') CHECK(!strstr(got, "V: P\n  A = V"));
        one_test_cx_free(cx);
    }
}

/* `test_lists v file.swift`: the slots of any file; the letters are those of `cases`. */
static int print_file(char what, const char *path) {
    OneCx *cx = one_test_cx("M");
    printf("%s", lists_of(cx, path, what));
    one_test_cx_free(cx);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3) return print_file(argv[1][0], argv[2]);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        size_t size;
        if (argc > 1 && strcmp(argv[1], cases[i].name)) continue;
        if (argc == 1 && cases[i].waits && cases[i].waits[0] == '!') {
            printf("%s NOT RUN %s\n", cases[i].name, cases[i].waits + 1);
            continue;
        }
        OneCx *cx = one_test_cx("M");
        static const char *const infer = "InferIsolatedConformances";
        OneOptions options = *cx->options;
        options.default_main_actor = strstr(cases[i].name, "-main") != NULL;
        options.evolution = strstr(cases[i].name, "-defaults") != NULL;
        options.features = &infer;
        options.feature_count = strstr(cases[i].name, "-infer") != NULL;
        cx->options = cx->module->options = &options;
        const char *path = one_printf(cx->arena, "tests/one/P04/%.*s.swift", (int)strcspn(cases[i].name, "-"), cases[i].name);
        const char *got = lists_of(cx, path, cases[i].what);
        /* in derived.swift the stock compiler gives some names the one or the other type, depending on the order of its work */
        if (argc == 1 && !strcmp(cases[i].name, "derived")) CHECK(!dcl_names_hold(cx));
        if (argc == 1 && !strcmp(cases[i].name, "witnesses5")) CHECK(dcl_names_hold(cx));
        if (argc > 1) printf("%s", got);
        const char *want = read_whole(cx, one_printf(cx->arena, "tests/one/P04/%s.expected", cases[i].name), &size);
        if (argc == 1 && cases[i].waits && strstr(got, "not known")) {
            printf("%s waits for %s\n", cases[i].name, cases[i].waits);
            CHECK(want && *want && !compare_known(cases[i].name, got, want));
        }
        else if (argc == 1) CHECK(want && *want && !compare(cases[i].name, got, want));
        one_test_cx_free(cx);
    }
    if (argc == 1) check_by_hand();
    if (argc == 1) check_two_files();
    if (argc == 1) check_late();
    if (argc == 1) check_asked_early();
    if (argc == 1) check_broken();
    return argc > 1 ? 0 : check_done("lists");
}
