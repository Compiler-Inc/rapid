/* c_objc.c: classes, categories and protocols of Objective-C as headers declare them. See c_reader.h; the names that a
 * declaration makes are found by the splitter in c_reader.c. A member that is not understood carries its own reason. */
#include "c_reader_int.h"

#include <ctype.h>
#include <string.h>

typedef ONE_VEC(StrView) Names;

static const Tok *now(const Parse *p) { return &p->t[p->at]; }

/* `<A, B>`; the `<` is read. */
static Names name_list(Parse *p) {
    Names names = {0};
    do {
        if (now(p)->kind != 'i') { cp_fail(p, "a list of protocols that is not understood"); return names; }
        *ONE_PUSH(cp_arena(p->r), &names) = p->t[p->at++].s;
    } while (cp_accept(p, ","));
    cp_close_angle(p);
    return names;
}

/* Behind `<`: names of protocols and nothing else. Clang asks for protocols before it asks for types. */
static bool only_protocols(const Parse *p) {
    for (uint32_t i = p->at;; i += 2) {
        if (p->t[i].kind != 'i' || !cr_find_protocol(p->r, p->t[i].s)) return false;
        if (cp_is(&p->t[i + 1], ">") || cp_is(&p->t[i + 1], ">>")) return true;
        if (!cp_is(&p->t[i + 1], ",")) return false;
    }
}

static void type_arguments(Parse *p, CrType *t) {
    ONE_VEC(const CrType *) args = {0};
    do *ONE_PUSH(cp_arena(p->r), &args) = cp_type_name(p); while (!p->why && cp_accept(p, ","));
    cp_close_angle(p);
    t->args = args.items;
    t->arg_count = args.count;
}

static void qualify(Parse *p, CrType *t) {
    const Names names = name_list(p);
    t->protocols = names.items;
    t->protocol_count = names.count;
}

/* The type of a class without its pointer; `SEL` takes nothing. */
CrType *cp_object(Parse *p, StrView name, bool is_class) {
    CrType *t = cp_new_type(p->r, CR_OBJECT);
    t->name = name;
    t->is_class = is_class;
    if (sv_eq_cstr(name, "SEL") || !cp_is(now(p), "<")) return t;
    p->at++;
    if (!is_class || only_protocols(p)) { qualify(p, t); return t; }
    type_arguments(p, t);
    if (cp_accept(p, "<")) qualify(p, t);
    return t;
}

/* ---- Members ---- */

/* `(nullable A *)`; id if nothing is written. */
static const CrType *written_type(Parse *p, bool *resettable) {
    static const char *const distant[] = {"in", "out", "inout", "bycopy", "byref", "oneway"};
    CrNull null = CR_NULL_NONE;
    if (!cp_accept(p, "(")) {
        CrType *t = cp_new_type(p->r, CR_OBJECT);
        t->name = sv_from_cstr("id");
        return t;
    }
    for (bool more = true; more;) {
        more = true;
        if (cp_accept(p, "nullable")) null = CR_NULLABLE;
        else if (cp_accept(p, "nonnull")) null = CR_NONNULL;
        else if (cp_accept(p, "null_unspecified")) null = CR_NULL_UNSPECIFIED;
        else if (resettable && cp_accept(p, "null_resettable")) *resettable = true;
        else {
            more = false;
            for (size_t i = 0; i < sizeof distant / sizeof distant[0]; i++) more |= cp_accept(p, distant[i]);
        }
    }
    const CrType *t = cp_with_null(p->r, cp_type_name(p), null);
    cp_expect(p, ")");
    return cp_infer_nonnull(p, t);
}

/* What a parameter is passed as. */
static const CrType *passed(Parse *p, const CrType *t, const CrAttrs *a) {
    const CrType *plain = cr_plain(t);
    if (plain->kind == CR_ARRAY || plain->kind == CR_FUNCTION) cp_fail(p, "a parameter that becomes a pointer");
    if (a->odd) cp_fail(p, a->odd);
    return cp_with_marks(p, t, a);
}

static void method(Parse *p, CrMember *m) {
    Arena *arena = cp_arena(p->r);
    Names pieces = {0};
    ONE_VEC(CrParam) params = {0};
    OneText selector = {.arena = arena};
    m->type = written_type(p, NULL);
    cp_attributes(p, &m->attrs);
    while (!p->why && !cp_is(now(p), "__attribute__") && !cp_is(now(p), "__attribute")) {
        StrView piece = sv_empty();
        if (now(p)->kind == 'i') piece = p->t[p->at++].s;
        else if (!cp_is(now(p), ":")) break;
        *ONE_PUSH(arena, &pieces) = piece;
        one_text(&selector, "%.*s", (int)piece.len, piece.len ? piece.ptr : "");
        if (!params.count) cp_attributes(p, &m->attrs);
        if (!cp_accept(p, ":")) break;
        one_text(&selector, ":");
        CrAttrs attrs = {0};
        const CrType *t = written_type(p, NULL);
        cp_attributes(p, &attrs);
        /* Those behind the name are the method's. */
        *ONE_PUSH(arena, &params) = (CrParam){.name = now(p)->kind == 'i' ? p->t[p->at++].s : sv_empty(), .type = passed(p, t, &attrs)};
    }
    if (cp_accept(p, ",")) { cp_expect(p, "..."); m->variadic = true; }
    cp_attributes(p, &m->attrs);
    cp_expect(p, ";");
    if (!pieces.count) cp_fail(p, "a method without a name");
    m->selector = one_printf(arena, "%.*s", (int)selector.count, selector.items ? selector.items : "");
    m->pieces = pieces.items;
    m->piece_count = pieces.count;
    m->params = params.items;
    m->param_count = params.count;
}

/* `(nonatomic, copy, getter=isOn)` */
static void property_words(Parse *p, CrMember *m, CrNull *null) {
    Arena *arena = cp_arena(p->r);
    static const char *const silent[] = {"readwrite", "strong", "atomic"};
    if (!cp_accept(p, "(")) return;
    while (!p->why && !cp_is(now(p), ")")) {
        if (cp_accept(p, ",")) continue;
        if (cp_accept(p, "getter")) {
            cp_expect(p, "=");
            m->has_getter = true;
            m->selector = one_printf(arena, "%.*s", (int)now(p)->s.len, now(p)->s.ptr);
            p->at++;
        } else if (cp_accept(p, "setter")) {
            cp_expect(p, "=");
            m->has_setter = true;
            m->setter = one_printf(arena, "%.*s:", (int)now(p)->s.len, now(p)->s.ptr);
            p->at++;
            cp_expect(p, ":");
        } else if (cp_accept(p, "readonly")) m->readonly = true;
        else if (cp_accept(p, "class")) m->is_static = true;
        else if (cp_accept(p, "copy")) m->is_copy = true;
        else if (cp_accept(p, "retain")) m->is_retain = true;
        else if (cp_accept(p, "nonatomic")) m->is_nonatomic = true;
        else if (cp_accept(p, "weak")) m->is_weak = true;
        else if (cp_accept(p, "assign") || cp_accept(p, "unsafe_unretained")) m->is_unsafe = true;
        else if (cp_accept(p, "nullable")) *null = CR_NULLABLE;
        else if (cp_accept(p, "nonnull")) *null = CR_NONNULL;
        else if (cp_accept(p, "null_unspecified")) *null = CR_NULL_UNSPECIFIED;
        else if (cp_accept(p, "null_resettable")) { *null = CR_NULL_UNSPECIFIED; m->is_resettable = true; }
        else {
            bool known = false;
            for (size_t i = 0; !known && i < sizeof silent / sizeof silent[0]; i++) known = cp_accept(p, silent[i]);
            if (!known) cp_fail(p, "a word of a property that is not understood");
        }
    }
    cp_expect(p, ")");
}

/* One name behind the type; `like`: what the words in front say. */
static void property(Parse *p, const Specs *s, CrNull null, CrMember *m) {
    Arena *arena = cp_arena(p->r);
    m->attrs = s->attrs;
    const CrType *t = cp_declarator(p, s->type, &m->name, &m->attrs);
    cp_attributes(p, &m->attrs);
    m->type = cp_infer_nonnull(p, cp_with_null(p->r, cp_with_marks(p, t, &m->attrs), null));
    m->attrs.sendable = CR_SEND_NOT_SAID;
    if (!m->name.len) { cp_fail(p, "a property without a name"); return; }
    const char *name = one_printf(arena, "%.*s", (int)m->name.len, m->name.ptr);
    if (!m->selector) m->selector = name;
    if (m->readonly) m->setter = NULL;
    else if (!m->setter) m->setter = one_printf(arena, "set%c%s:", toupper((unsigned char)name[0]), name + 1);
}

typedef ONE_VEC(CrMember) Members;

static void properties(Parse *p, CrMember like, Members *out) {
    CrNull null = CR_NULL_NONE;
    Specs s = {0};
    like.is_property = true;
    property_words(p, &like, &null);
    if (!cp_specifiers(p, &s, false)) { cp_fail(p, "a property that is not understood"); return; }
    do {
        CrMember *m = ONE_PUSH(cp_arena(p->r), out);
        *m = like;
        property(p, &s, null, m);
    } while (!p->why && cp_accept(p, ","));
    cp_expect(p, ";");
}

/* Behind the `;` or the closing brace that ends what begins at `at`. */
static uint32_t behind_member(const Tok *t, uint32_t at) {
    while (t[at].kind && !cp_is(&t[at], ";") && !cp_is(&t[at], "@")) {
        if (cp_is(&t[at], "{") || cp_is(&t[at], "(") || cp_is(&t[at], "[")) at = cp_matching(t, at);
        else at++;
    }
    return cp_is(&t[at], ";") ? at + 1 : at;
}

static uint32_t behind_c(const Tok *t, uint32_t at) {
    while (t[at].kind && !cp_is(&t[at], ";") && !cp_is(&t[at], "{") && !cp_is(&t[at], "=")) {
        at = cp_is(&t[at], "(") || cp_is(&t[at], "[") ? cp_matching(t, at) : at + 1;
    }
    const bool body = cp_is(&t[at], "{") && at && cp_is(&t[at - 1], ")");
    if (body) return cp_matching(t, at);
    while (t[at].kind && !cp_is(&t[at], ";")) at = cp_is(&t[at], "(") || cp_is(&t[at], "[") || cp_is(&t[at], "{") ? cp_matching(t, at) : at + 1;
    return t[at].kind ? at + 1 : at;
}

/* A selector is known also if a type of the method is not: whoever overrides or calls it hears why it is not there. */
static const char *selector_at(Arena *arena, const Tok *t, uint32_t at) {
    OneText out = {.arena = arena};
    if (cp_is(&t[at], "(")) at = cp_matching(t, at);
    for (; t[at].kind && !cp_is(&t[at], ";") && !cp_is(&t[at], ","); at++) {
        if (cp_is(&t[at], "__attribute__")) { at = cp_matching(t, at + 1) - 1; continue; }
        const bool colon = cp_is(&t[at + 1], ":");
        if (t[at].kind == 'i' && (colon || !out.count)) one_text(&out, "%.*s", (int)t[at].s.len, t[at].s.ptr);
        if (!cp_is(&t[at], ":")) continue;
        one_text(&out, ":");
        if (cp_is(&t[at + 1], "(")) at = cp_matching(t, at + 1) - 1;
    }
    return one_printf(arena, "%.*s", (int)out.count, out.items ? out.items : "");
}

static void members(Parse *p, CrObjc *o) {
    Members all = {0};
    CrMember like = {0};
    while (now(p)->kind) {
        const uint32_t from = p->at, before = all.count;
        const bool plus = cp_is(now(p), "+");
        if (cp_accept(p, ";")) continue;
        if (plus || cp_is(now(p), "-")) {
            CrMember *m = ONE_PUSH(cp_arena(p->r), &all);
            *m = like;
            m->is_static = plus;
            p->at++;
            method(p, m);
        } else if (cp_accept(p, "@")) {
            if (cp_accept(p, "end")) break;
            if (cp_accept(p, "optional")) { like.is_optional = true; continue; }
            if (cp_accept(p, "required")) { like.is_optional = false; continue; }
            cp_expect(p, "property");
            properties(p, like, &all);
        } else {                                                 /* of C: a declaration of its own (split_inside) */
            p->at = behind_c(p->t, p->at);
            if (p->at == from) p->at++;
            continue;
        }
        if (!p->why) continue;
        for (uint32_t i = before; i < all.count; i++) {
            CrMember *m = &all.items[i];
            m->why = p->why;
            if (!m->is_property) m->selector = selector_at(cp_arena(p->r), p->t, from + 1);
        }
        if (all.count == before) *ONE_PUSH(cp_arena(p->r), &all) = (CrMember){.is_property = true, .selector = "", .why = p->why};
        p->why = NULL;
        p->depth = 0;
        p->in_params = false;
        p->at = behind_member(p->t, from + 1);
    }
    o->members = all.items;
    o->member_count = all.count;
}

/* ---- The declarations around them ---- */

/* `<__covariant T : A *, U>` */
static void type_params(Parse *p, CrObjc *o) {
    ONE_VEC(CrTypeParam) all = {0};
    do {
        CrTypeParam param = {0};
        if (!cp_accept(p, "__covariant")) (void)cp_accept(p, "__contravariant");
        if (now(p)->kind != 'i') { cp_fail(p, "the type parameters of a class"); return; }
        param.name = p->t[p->at++].s;
        if (cp_accept(p, ":")) param.bound = cp_type_name(p);
        *ONE_PUSH(cp_arena(p->r), &all) = param;
        p->type_params = all.items;
        p->type_param_count = all.count;
    } while (!p->why && cp_accept(p, ","));
    cp_close_angle(p);
    o->type_params = all.items;
    o->type_param_count = all.count;
}

static void adopt(Parse *p, CrObjc *o) {
    if (!cp_accept(p, "<")) return;
    const Names names = name_list(p);
    o->protocols = names.items;
    o->protocol_count = names.count;
}

/* `@interface A <P> { ..`: a root class that adopts P. With a superclass or a category behind it `<T>` has type parameters. */
static bool is_root_with_protocols(const Parse *p) {
    uint32_t i = p->at;
    if (!cp_is(&p->t[i], "<")) return false;
    for (int depth = 0; p->t[i].kind; i++) if (!(depth -= cp_angles(&p->t[i]))) break;
    return !cp_is(&p->t[i + 1], ":") && !cp_is(&p->t[i + 1], "(");
}

static void interface(Parse *p, CrObjc *o) {
    o->kind = CR_OBJC_CLASS;
    o->name = p->t[p->at++].s;
    if (!is_root_with_protocols(p) && cp_accept(p, "<")) type_params(p, o);
    if (cp_accept(p, "(")) {
        o->kind = CR_OBJC_CATEGORY;
        if (now(p)->kind == 'i') o->category = p->t[p->at++].s;
        cp_expect(p, ")");
    } else if (cp_accept(p, ":")) {
        const StrView super = p->t[p->at++].s;
        CrType *t = cp_object(p, super, true);
        /* `@interface A : B <P>`: what stands there are the protocols of A. */
        if (t->protocol_count && !t->arg_count) {
            o->protocols = t->protocols;
            o->protocol_count = t->protocol_count;
            t->protocols = NULL;
            t->protocol_count = 0;
        } else if (t->protocol_count) {
            o->protocols = t->protocols;
            o->protocol_count = t->protocol_count;
            t->protocol_count = 0;
        }
        o->super = t;
    }
    adopt(p, o);
    if (cp_is(now(p), "{")) p->at = cp_matching(p->t, p->at);    /* Swift does not see instance variables */
    if (!p->why) members(p, o);
}

static void protocol(Parse *p, CrObjc *o) {
    if (cp_is(&p->t[p->at + 1], ";") || cp_is(&p->t[p->at + 1], ",")) { o->kind = CR_OBJC_FORWARD; return; }
    o->kind = CR_OBJC_PROTOCOL;
    o->name = p->t[p->at++].s;
    adopt(p, o);
    if (!p->why) members(p, o);
}

void cp_objc(Parse *p) {
    CrObjc *o = ONE_NEW(cp_arena(p->r), CrObjc);
    do cp_attributes(p, &o->attrs); while (cp_accept(p, "extern"));        /* `extern __attribute__(..) @interface`: says nothing */
    cp_expect(p, "@");
    if (cp_accept(p, "class")) o->kind = CR_OBJC_FORWARD;
    else if (cp_accept(p, "interface")) interface(p, o);
    else if (cp_accept(p, "protocol")) protocol(p, o);
    else if (cp_accept(p, "import")) {
        o->kind = CR_OBJC_IMPORT;
        const char *from = now(p)->s.ptr;
        while (now(p)->kind && !cp_is(now(p), ";")) p->at++;
        o->name = sv_make(from, (uint32_t)(now(p)->s.ptr - from));
    } else cp_fail(p, "a word of Objective-C that is not understood");
    p->decl->objc = o;
}

bool cr_is_definition(const CrDecl *d) {
    return d->objc && (d->objc->kind == CR_OBJC_CLASS || d->objc->kind == CR_OBJC_PROTOCOL);
}
