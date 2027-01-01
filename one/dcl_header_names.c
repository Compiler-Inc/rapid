/* dcl_header_names.c: what the methods and properties of Objective-C are called in Swift.
 *
 * `- (BOOL)loadFile:(NSString *)path error:(NSError **)error` is `loadFile(_:) throws`. A member that takes the place of
 * another has its name; `swift_name` comes before the rules; the words that types say already go (c_words.c). */
#include "dcl_headers_int.h"

#include "c_words.h"

#include <ctype.h>
#include <string.h>

/* ---- What is above a class ---- */

bool hd_set_has(const HdNameSet *s, StrView name) {
    if (!s->cap || !name.len) return false;
    for (uint32_t at = sv_hash(name) & (s->cap - 1); s->slots[at].len; at = (at + 1) & (s->cap - 1)) {
        if (sv_eq(s->slots[at], name)) return true;
    }
    return false;
}

void hd_set_add(Arena *arena, HdNameSet *s, StrView name) {
    if (!name.len || hd_set_has(s, name)) return;
    if ((s->count + 1) * 2 > s->cap) {
        const HdNameSet old = *s;
        s->cap = old.cap ? old.cap * 2 : 64;
        s->slots = ONE_NEW_N(arena, StrView, s->cap);
        s->count = 0;
        for (uint32_t i = 0; i < old.cap; i++) hd_set_add(arena, s, old.slots[i]);
    }
    uint32_t at = sv_hash(name) & (s->cap - 1);
    while (s->slots[at].len) at = (at + 1) & (s->cap - 1);
    s->slots[at] = name;
    s->count++;
}

static const CrObjc *objc_of(const Header *h, const CrDecl *d) { return d ? cr_objc(h->reader, d) : NULL; }

static bool is_above(const HdOwner *o, const CrDecl *d) {
    for (uint32_t i = 0; i < o->above.count; i++) if (o->above.items[i] == d) return true;
    return false;
}

static void add_sdk(Header *h, HdOwner *o, SdkDeclId id) {
    if (!id) return;
    for (uint32_t i = 0; i < o->sdk.count; i++) if (o->sdk.items[i] == id) return;
    *ONE_PUSH(h->arena, &o->sdk) = id;
}

static void add_above(Header *h, HdOwner *o, StrView name, bool is_protocol);

static void add_protocols(Header *h, HdOwner *o, const StrView *names, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) add_above(h, o, names[i], true);
}

/* What the SDK describes brings all that is above it with it. */
static void add_above(Header *h, HdOwner *o, StrView name, bool is_protocol) {
    const CrDecl *d = is_protocol ? cr_find_protocol(h->reader, name) : cr_find(h->reader, name, false);
    if (!hd_is_project(h, d) && h->sdk) {
        const SdkDeclId id = hd_sdk_find(h, name, 1u << (is_protocol ? SDK_FOREIGN_OBJC_PROTOCOL : SDK_FOREIGN_OBJC_CLASS));
        add_sdk(h, o, id);
        const SdkIds supers = id && !is_protocol ? sdk_superclasses(h->sdk, id) : (SdkIds){0};
        for (uint32_t i = 0; i < supers.count; i++) add_sdk(h, o, supers.ids[i]);
        for (uint32_t k = 0, n = o->sdk.count; id && k < n; k++) {
            const SdkIds protocols = sdk_all_protocols(h->sdk, o->sdk.items[k]);
            for (uint32_t i = 0; i < protocols.count; i++) add_sdk(h, o, protocols.ids[i]);
        }
    }
    const CrObjc *c = objc_of(h, d);
    if (!c || !cr_is_definition(d) || is_above(o, d)) return;
    *ONE_PUSH(h->arena, &o->above) = d;
    if (!is_protocol) {
        const CrDecl *const *more;
        const uint32_t count = hd_categories(h, name, &more);
        for (uint32_t i = 0; i < count; i++) {
            const CrObjc *category = objc_of(h, more[i]);
            *ONE_PUSH(h->arena, &o->categories) = more[i];
            if (category) add_protocols(h, o, category->protocols, category->protocol_count);
        }
        if (c->super) add_above(h, o, c->super->name, false);
    }
    add_protocols(h, o, c->protocols, c->protocol_count);
}

HdOwner *hd_owner(Header *h, StrView c_name, bool is_protocol) {
    HdOwner *o = ONE_NEW(h->arena, HdOwner);
    const CrDecl *d = is_protocol ? cr_find_protocol(h->reader, c_name) : cr_find(h->reader, c_name, false);
    o->c_name = c_name;
    o->is_protocol = is_protocol;
    o->decl = d && objc_of(h, d) && cr_is_definition(d) ? d : NULL;
    add_above(h, o, c_name, is_protocol);
    return o;
}

/* ---- Members ---- */

static bool is_named_object(const CrType *t, const char *name) {
    t = cr_plain(t);
    return t->kind == CR_OBJECT && sv_eq_cstr(t->name, name);
}

static bool is_void(const CrType *t) { return cr_plain(t)->kind == CR_VOID; }

/* An init of a class, or a method that gives what it is asked of. */
static bool returns_self(const HdOwner *o, const CrMember *m);

static bool in_init_family(const CrMember *m) {
    if (m->attrs.family != CR_FAMILY_NOT_SAID) return m->attrs.family == CR_FAMILY_INIT;
    const char *s = m->selector;
    while (*s == '_') s++;
    return !strncmp(s, "init", 4) && !islower((unsigned char)s[4]) && cr_plain(m->type)->kind == CR_OBJECT;
}

static bool is_init_method(const CrMember *m) {
    return !m->is_property && !m->is_static && in_init_family(m) && sv_eq_cstr(cw_first(m->pieces[0]), "init");
}

bool hd_is_init(const CrMember *m) { return is_init_method(m); }

static bool returns_self(const HdOwner *o, const CrMember *m) {
    (void)o;
    if (is_named_object(m->type, "instancetype")) return true;
    if (!is_named_object(m->type, "id") || cr_plain(m->type)->protocol_count || m->type->kind != CR_OBJECT) return false;
    /* `id` of these is the same: clang gives them a related result. */
    if (m->is_static) return !strcmp(m->selector, "alloc") || !strncmp(m->selector, "allocWithZone", 13) || !strcmp(m->selector, "new");
    return in_init_family(m) || !strcmp(m->selector, "self") || !strcmp(m->selector, "retain") || !strcmp(m->selector, "autorelease");
}

/* How much of the front of `name` repeats the last words of `type`; 0: nothing. */
static uint32_t repeated_type(StrView name, StrView type) {
    for (uint32_t i = 0; i < type.len; i++) {
        const bool word = !i || (isupper((unsigned char)type.ptr[i]) &&
                                 (!isupper((unsigned char)type.ptr[i - 1]) || (i + 1 < type.len && islower((unsigned char)type.ptr[i + 1]))));
        const uint32_t n = type.len - i;
        if (!word || n > name.len || strncasecmp(type.ptr + i, name.ptr, n) != 0) continue;
        if (n == name.len || !islower((unsigned char)name.ptr[n])) return n;
    }
    return 0;
}

static bool can_be_factory(const HdOwner *o, const CrMember *m) {
    if (!m->is_static || o->is_protocol || m->is_property) return false;
    const CrType *t = cr_plain(m->type);
    return returns_self(o, m) || (t->kind == CR_OBJECT && t->is_class && sv_eq(t->name, o->c_name));
}

/* The length of the front of the first piece that goes when the method becomes an init; UINT32_MAX: it does not. */
static uint32_t init_prefix(const HdOwner *o, const CrMember *m) {
    if (is_init_method(m)) return 4;
    if (!can_be_factory(o, m)) return UINT32_MAX;
    if (m->attrs.swift_name) return strncmp(m->attrs.swift_name, "init(", 5) ? UINT32_MAX : 0;
    const StrView piece = m->pieces[0];
    const uint32_t n = piece.len ? repeated_type(piece, o->c_name) : 0;
    if (!n || (n < piece.len && !m->param_count)) return UINT32_MAX;
    return n;
}

static bool marks_designated(Header *h, HdOwner *o) {
    if (!o->marks_designated) {
        const CrObjc *c = o->is_protocol ? NULL : objc_of(h, o->decl);
        bool any = false;
        for (uint32_t i = 0; c && i < c->member_count; i++) any |= c->members[i].attrs.designated;
        o->marks_designated = any ? 2 : 1;
    }
    return o->marks_designated == 2;
}

static HdInit init_kind(Header *h, HdOwner *o, const CrMember *m) {
    if (!is_init_method(m)) return HD_FACTORY;
    return !m->attrs.designated && marks_designated(h, o) ? HD_CONVENIENCE : HD_DESIGNATED;
}

/* ---- Finding what a member takes the place of ---- */

static bool answers(const CrMember *m, const char *selector, bool is_static, bool property) {
    return m->is_static == is_static && m->is_property == property && m->selector && !strcmp(m->selector, selector);
}

static const CrMember *member_in(const CrObjc *c, const char *selector, bool is_static, bool property) {
    for (uint32_t i = 0; c && i < c->member_count; i++) {
        if (answers(&c->members[i], selector, is_static, property)) return &c->members[i];
    }
    return NULL;
}

/* In ours that is above, but not in the class or protocol itself. */
static const CrMember *project_above(Header *h, const HdOwner *o, const CrMember *m, const CrDecl **where) {
    for (uint32_t i = 0; i < o->above.count; i++) {
        const CrDecl *d = o->above.items[i];
        if (d == o->decl || !hd_is_project(h, d)) continue;
        const CrMember *found = member_in(objc_of(h, d), m->selector, m->is_static, m->is_property);
        if (found) { *where = d; return found; }
    }
    return NULL;
}

/* The declaration of the SDK that answers to the selector; with a handler there are two, `async` picks one. */
static SdkDeclId sdk_above(Header *h, const HdOwner *o, const char *selector, bool is_static, bool property, bool async) {
    const SdkIds ids = h->sdk && *selector ? sdk_by_selector(h->sdk, sv_from_cstr(selector)) : (SdkIds){0};
    for (uint32_t k = 0; k < o->sdk.count; k++) {
        for (uint32_t i = 0; i < ids.count; i++) {
            SdkDecl s;
            SdkForeign f;
            if (!sdk_decl(h->sdk, ids.ids[i], &s) || s.nominal != o->sdk.items[k] || !sdk_foreign(h->sdk, ids.ids[i], &f)) continue;
            const bool factory = (f.flags & SDK_FOREIGN_FACTORY) != 0, awaits = (s.mods & MOD_ASYNC) != 0;
            if ((s.kind == DECL_INIT ? factory : (s.flags & SDK_DECL_STATIC) != 0) != is_static) continue;
            if ((f.kind == SDK_FOREIGN_OBJC_PROPERTY) != property || awaits != async) continue;
            return ids.ids[i];
        }
    }
    return SDK_NONE;
}

bool hd_sdk_shows(Header *h, const CrDecl *protocol, const CrMember *m) {
    HdOwner only = {0};
    const SdkDeclId id = hd_sdk_find(h, objc_of(h, protocol)->name, 1u << SDK_FOREIGN_OBJC_PROTOCOL);
    if (!id) return false;
    *ONE_PUSH(h->arena, &only.sdk) = id;
    return sdk_above(h, &only, m->selector, m->is_static, m->is_property, false) != SDK_NONE;
}

static bool is_class_id(Header *h, SdkDeclId id) {
    SdkDecl s;
    return sdk_decl(h->sdk, id, &s) && s.kind == DECL_CLASS;
}

bool hd_overrides(Header *h, const HdOwner *o, const CrMember *m) {
    if (o->is_protocol) return false;
    for (uint32_t i = 0; i < o->above.count + o->categories.count; i++) {
        const CrDecl *d = i < o->above.count ? o->above.items[i] : o->categories.items[i - o->above.count];
        const CrObjc *c = objc_of(h, d);
        if (!c || c->kind == CR_OBJC_PROTOCOL || sv_eq(c->name, o->c_name) || !hd_is_project(h, d)) continue;
        const CrMember *found = member_in(c, m->selector, m->is_static, m->is_property);
        if (found && !found->why && !found->attrs.unavailable) return true;
    }
    HdOwner classes = {0};
    for (uint32_t i = 0; i < o->sdk.count; i++) if (is_class_id(h, o->sdk.items[i])) *ONE_PUSH(h->arena, &classes.sdk) = o->sdk.items[i];
    return sdk_above(h, &classes, m->selector, m->is_static, m->is_property, false) != SDK_NONE;
}

const CrMember *hd_method_of(Header *h, const HdOwner *o, const char *selector, bool *own) {
    const CrMember *found = NULL;
    for (uint32_t i = 0; i < o->above.count + o->categories.count; i++) {
        const CrObjc *c = objc_of(h, i < o->above.count ? o->above.items[i] : o->categories.items[i - o->above.count]);
        const CrMember *m = member_in(c, selector, false, false);
        if (!m || m->why) continue;
        *own = (c->kind == CR_OBJC_PROTOCOL) == o->is_protocol && sv_eq(c->name, o->c_name);
        if (*own) return m;
        if (!found) found = m;
    }
    *own = false;
    return found;
}

static bool is_there(Header *h, const HdOwner *o, const char *selector, bool is_static) {
    for (uint32_t i = 0; i < o->above.count + o->categories.count; i++) {
        const CrDecl *d = i < o->above.count ? o->above.items[i] : o->categories.items[i - o->above.count];
        const CrMember *m = member_in(objc_of(h, d), selector, is_static, false);
        if (m && !m->attrs.unavailable) return true;
        if (!strchr(selector, ':') && (m = member_in(objc_of(h, d), selector, is_static, true)) && !m->attrs.unavailable) return true;
    }
    return sdk_above(h, o, selector, is_static, false, false) != SDK_NONE;
}

/* ---- What types are called ---- */

static CwType type_words(Header *h, const CrType *t);

static StrView element_words(Header *h, const CrType *t) { return type_words(h, t).name; }

static bool is_collection(StrView name) {
    const StrView last = cw_last(name);
    return sv_eq_cstr(last, "Array") || sv_eq_cstr(last, "Set");
}

static CwType object_words(Header *h, const CrType *t) {
    CwType out = {.name = t->name};
    if (!t->is_class || sv_eq_cstr(t->name, "NSObject")) {
        if (t->protocol_count == 1) return (CwType){.name = t->protocols[0]};
        if (t->is_class) return out;
        if (sv_eq_cstr(t->name, "Class")) return out;
        if (sv_eq_cstr(t->name, "SEL")) return (CwType){.name = sv_from_cstr("Selector")};
        return (CwType){.name = sv_from_cstr("Object")};         /* also a type parameter without a bound */
    }
    if (!is_collection(t->name)) return out;
    const CrObjc *c = objc_of(h, cr_find(h->reader, t->name, false));
    if (c && c->type_param_count) out.element = t->arg_count ? element_words(h, t->args[0]) : sv_from_cstr("Object");
    else out.element = sv_make(t->name.ptr, t->name.len - cw_last(t->name).len);
    return out;
}

static CwType type_words(Header *h, const CrType *t) {
    static const char *const numbers[] = {"Int8", "Int8", "UInt8", "Int16", "UInt16", "Int32", "UInt32", "Int64", "UInt64", "Int64",
                                          "UInt64", "", "Float", "Double", ""};
    StrView alias = sv_empty();
    for (;;) {
        if (t->kind == CR_ALIAS) {
            const StrView n = t->alias->name;
            const CrType *plain = cr_plain(t);
            if (sv_eq_cstr(n, "BOOL")) return (CwType){.name = sv_from_cstr("Bool"), .is_bool = true};
            if (sv_eq_cstr(n, "NSInteger") || sv_eq_cstr(n, "NSUInteger") || sv_eq_cstr(n, "CGFloat")) return (CwType){.name = n};
            if (n.len > 3 && !memcmp(n.ptr + n.len - 3, "Ref", 3) && plain->kind == CR_POINTER &&
                hd_sdk_find(h, n, 1u << SDK_FOREIGN_CF_CLASS)) return (CwType){.name = sv_make(n.ptr, n.len - 3)};
            if (is_collection(n) && t->to->kind == CR_POINTER) return (CwType){.name = n, .element = element_words(h, t->to->to)};
            alias = n;
            t = t->to;
        } else if (t->kind == CR_ARRAY) return (CwType){.name = sv_from_cstr("Array"), .element = element_words(h, t->to)};
        else if (t->kind == CR_POINTER) t = t->to;
        else break;
    }
    switch (t->kind) {
        case CR_OBJECT: return object_words(h, t);
        case CR_VOID: return (CwType){.name = sv_from_cstr("Void")};
        case CR_BOOL: return (CwType){.name = sv_from_cstr("Bool"), .is_bool = true};
        case CR_INTEGER: case CR_FLOATING:
            if (*numbers[t->number]) return (CwType){.name = sv_from_cstr(numbers[t->number])};
            break;
        case CR_FUNCTION: return (CwType){.name = alias.len ? alias : sv_from_cstr("Function"), .is_function = true};
        case CR_BLOCK:                                           /* whatever its alias is called */
            return (CwType){.name = sv_from_cstr("Block"), .is_function = true};
        case CR_RECORD: if (t->record->tag.len) return (CwType){.name = t->record->tag}; break;
        case CR_ENUM: if (t->tag->tag.len) return (CwType){.name = t->tag->tag}; break;
        default: break;
    }
    return (CwType){.name = alias};
}

/* ---- The properties of a class ---- */

typedef struct Properties { Header *h; HdOwner *o; bool of_instances; } Properties;

static void add_properties(Header *h, HdNameSet *set, const CrObjc *c, bool of_instances) {
    for (uint32_t i = 0; c && i < c->member_count; i++) {
        const CrMember *m = &c->members[i];
        if (m->is_property) {
            if (of_instances) hd_set_add(h->arena, set, m->name);
        } else if (m->is_static != of_instances && !m->param_count && m->type && !is_void(m->type) && !returns_self(NULL, m)) {
            hd_set_add(h->arena, set, sv_from_cstr(m->selector));
        }
    }
}

static bool has_property(void *ctx, StrView name) {
    const Properties *p = ctx;
    HdNameSet **set = &p->o->properties[!p->of_instances];
    if (!*set) {
        *set = ONE_NEW(p->h->arena, HdNameSet);
        for (uint32_t i = 0; i < p->o->above.count; i++) {
            const CrDecl *d = p->o->above.items[i];
            const CrObjc *c = objc_of(p->h, d);
            const CrDecl *const *more;
            if (!c || c->kind != CR_OBJC_CLASS) continue;
            add_properties(p->h, *set, c, p->of_instances);
            /* Those of categories of the same module only. */
            const uint32_t count = hd_categories(p->h, c->name, &more);
            for (uint32_t k = 0; k < count; k++) {
                if (hd_is_project(p->h, more[k]) == hd_is_project(p->h, d)) add_properties(p->h, *set, objc_of(p->h, more[k]), p->of_instances);
            }
        }
    }
    return hd_set_has(*set, name);
}

/* ---- Default values ---- */

static bool has_word(StrView name, const char *word) {
    for (uint32_t at = 0; at < name.len; at = cw_word_end(name, at)) {
        const uint32_t end = cw_word_end(name, at);
        if (cw_same(sv_make(name.ptr + at, end - at), sv_from_cstr(word))) return true;
    }
    return false;
}

static bool is_option_set(const CrType *t) {
    t = cr_plain(t);
    return t->kind == CR_ENUM && t->tag->attrs.flags && has_word(t->tag->tag, "options");
}

static bool names_a_dictionary(StrView label, StrView base) {
    const StrView text = label.len ? label : base;
    bool info = false;
    for (uint32_t end = text.len; end;) {
        const StrView word = cw_last(sv_make(text.ptr, end));
        if (cw_same(word, sv_from_cstr("options")) || cw_same(word, sv_from_cstr("attributes"))) return true;
        if (cw_same(word, sv_from_cstr("info"))) info = true;
        else if (info && cw_same(word, sv_from_cstr("user"))) return true;
        else if (!label.len) return false;
        else info = false;
        end -= word.len;
    }
    return false;
}

static const char *default_of(const CrMember *m, uint32_t i, bool has_error, uint32_t error_at, StrView base, StrView label) {
    const CrType *t = m->params[i].type, *plain = cr_plain(t);
    const uint32_t n = m->param_count;
    const bool last = i + 1 == n || (i + 2 == n && has_error && error_at + 1 == n);
    const bool nullable = hd_null_of(t) == CR_NULLABLE && !(i < 64 && m->attrs.nonnull >> i & 1);
    if (!i && sv_eq_cstr(cw_first(base), "set")) return NULL;
    if (nullable && last && (plain->kind == CR_BLOCK || (plain->kind == CR_POINTER && cr_plain(plain->to)->kind == CR_FUNCTION))) return "nil";
    if (nullable && plain->kind == CR_POINTER && cr_plain(plain->to)->kind == CR_RECORD &&
        sv_eq_cstr(cr_plain(plain->to)->record->tag, "_NSZone")) return "nil";
    if (is_option_set(t)) return "[]";
    if (is_named_object(t, "NSDictionary") && names_a_dictionary(label, base)) return nullable ? "nil" : "[:]";
    return NULL;
}

const char *hd_default(Header *h, const CrMember *m, uint32_t i, const HdName *name, StrView label) {
    (void)h;
    return default_of(m, i, name->has_error, name->error_at, name->base, label);
}

/* ---- Errors and completion handlers ---- */

static bool is_error_pointer(const CrType *t) {
    t = cr_plain(t);
    return t->kind == CR_POINTER && !t->to->is_const && is_named_object(t->to, "NSError");
}

/* How the result tells that there is an error. */
static CrErrorKind error_kind(const CrMember *m) {
    const CrType *plain = cr_plain(m->type);
    const bool pointer = plain->kind == CR_OBJECT || plain->kind == CR_POINTER || plain->kind == CR_BLOCK;
    const bool can_be_null = pointer && !m->attrs.returns_nonnull && hd_null_of(m->type) != CR_NONNULL;
    switch (m->attrs.error_kind) {
        case CR_ERROR_NONE: return CR_ERROR_NONE;
        case CR_ERROR_NULL_RESULT: return can_be_null ? CR_ERROR_NULL_RESULT : CR_ERROR_NONE;
        case CR_ERROR_NOT_SAID: break;
        default: return m->attrs.error_kind;
    }
    if (hd_is_bool_alias(m->type) || plain->kind == CR_BOOL) return CR_ERROR_ZERO_RESULT;
    if (m->type->kind == CR_ALIAS && sv_eq_cstr(m->type->alias->name, "Boolean")) return CR_ERROR_ZERO_RESULT;
    return can_be_null ? CR_ERROR_NULL_RESULT : CR_ERROR_NONE;
}

static void drop_label(HdName *n, uint32_t at) {
    for (uint32_t i = at; i + 1 < n->label_count; i++) n->labels[i] = n->labels[i + 1];
    n->label_count--;
}

static bool ends_with(StrView s, const char *end) {
    const uint32_t n = (uint32_t)strlen(end);
    return s.len >= n && !memcmp(s.ptr + s.len - n, end, n);
}


/* The selector without the piece at `at`, or with `strip` characters less at its end. */
static const char *shorter_selector(Arena *arena, const CrMember *m, uint32_t at, uint32_t strip) {
    OneText out = {.arena = arena};
    uint32_t left = m->param_count - 1;                                   /* colons */
    for (uint32_t i = 0; i < m->piece_count; i++) {
        if (i == at && !strip && i) continue;
        const uint32_t len = m->pieces[i].len - (i == at ? strip : 0);
        one_text(&out, "%.*s", (int)len, m->pieces[i].len ? m->pieces[i].ptr : "");
        if (left) { one_text(&out, ":"); left--; }
    }
    return one_printf(arena, "%.*s", (int)out.count, out.items ? out.items : "");
}

/* Takes the parameter of the error out of the name. */
static void take_error(Header *h, const HdOwner *o, const CrMember *m, bool custom, HdName *n) {
    const bool removed = custom && n->label_count + 1 == m->param_count;
    if (!removed && n->label_count != m->param_count) return;
    for (uint32_t i = m->param_count; i-- > 0;) {
        if (cr_plain(m->params[i].type)->kind == CR_BLOCK) continue;
        if (!is_error_pointer(m->params[i].type)) return;
        const CrErrorKind kind = error_kind(m);
        if (kind == CR_ERROR_NONE) return;
        bool adjust = !custom && !(n->init && !i);
        const StrView whole = n->base;
        uint32_t strip = 0;
        if (adjust && !i && !n->labels[0].len) {
            strip = ends_with(n->base, "AndReturnError") ? 14 : ends_with(n->base, "WithError") ? 9 : 0;
            const StrView left = sv_make(whole.ptr, whole.len - strip);
            if (strip && (!left.len || hd_is_reserved(left))) { adjust = false; strip = 0; }
            else n->base = left;
        }
        if (adjust && is_there(h, o, shorter_selector(h->arena, m, i, strip), m->is_static)) {
            if (!i && !strip) { n->base = whole; return; }
            if (i) adjust = false;
            strip = 0;
            n->base = whole;
        }
        if (adjust) drop_label(n, i);
        n->has_error = true;
        n->error_at = i;
        n->error = kind;
        n->error_stays = !adjust && !removed;
        return;
    }
}

static bool is_handler_label(StrView s) {
    static const char *const names[] = {"completionHandler", "withCompletionHandler", "completion", "withCompletion",
                                        "completionBlock", "withCompletionBlock", "reply", "withReply", "replyTo", "withReplyTo"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) if (sv_eq_cstr(s, names[i])) return true;
    return false;
}

static bool is_nullable_error(const CrType *t) { return is_named_object(t, "NSError") && hd_null_of(t) != CR_NONNULL; }

/* The block at `at` is what one waits for. False: it cannot be. */
static bool waits_for(const CrMember *m, uint32_t at, HdName *n) {
    const CrType *block = cr_plain(m->params[at].type), *f = block->kind == CR_BLOCK ? cr_plain(block->to) : NULL;
    if (!f || f->kind != CR_FUNCTION || f->no_prototype || !is_void(f->to)) return false;
    uint32_t errors = 0;
    for (uint32_t i = 0; i < f->param_count; i++) if (is_nullable_error(f->params[i].type) && !errors++) n->handler_error = i;
    n->handler_throws = errors == 1;
    n->has_handler = true;
    n->handler_at = at;
    return true;
}

/* Takes the completion handler out of the name. False: there is no form that Swift awaits. */
static bool take_handler(const CrMember *m, bool custom, HdName *n) {
    const uint32_t less = n->has_error ? 1 : 0;
    const bool async_name = custom && m->attrs.async_name;
    if (m->attrs.async_kind == CR_ASYNC_NONE || n->init || m->param_count == less) return false;
    if (m->param_count != n->label_count + less + (async_name ? 1 : 0)) return false;
    const uint32_t at = m->param_count - 1, label = async_name ? 0 : n->label_count - 1;
    StrView rest;
    if (!async_name && !(!custom && !at && cw_strip_handler(n->base, &rest)) && !is_handler_label(n->labels[label]) &&
        !(label && cw_strip_handler(n->labels[label], &rest)) && !is_handler_label(m->params[at].name)) return false;
    if (!is_void(m->type) && !(n->has_error && (n->error == CR_ERROR_ZERO_RESULT || n->error == CR_ERROR_NONZERO_RESULT))) return false;
    if (!waits_for(m, at, n)) return false;
    if (!async_name) drop_label(n, label);
    return true;
}

/* ---- One name ---- */

/* "foo(bar:_:)" */
static bool parse_name(Arena *arena, const char *text, HdName *out) {
    const char *open = strchr(text, '('), *p = open ? open + 1 : NULL;
    const size_t len = strlen(text);
    if (!open || open == text || text[len - 1] != ')' || strchr(text, '.') || memchr(text, ':', (size_t)(open - text))) return false;
    ONE_VEC(StrView) labels = {0};
    for (const char *colon; *p != ')'; p = colon + 1) {
        colon = strchr(p, ':');
        if (!colon) return false;
        const StrView label = sv_make(p, (uint32_t)(colon - p));
        *ONE_PUSH(arena, &labels) = sv_eq_cstr(label, "_") ? sv_empty() : label;
    }
    out->base = sv_make(text, (uint32_t)(open - text));
    out->labels = labels.items;
    out->label_count = labels.count;
    return true;
}

static void name_init(Arena *arena, const CrMember *m, uint32_t prefix, HdName *out) {
    const StrView piece = m->pieces[0];
    StrView label = sv_make(piece.ptr + prefix, piece.len - prefix);
    const bool with = label.len >= 4 && !memcmp(label.ptr, "With", 4);
    if (with) label = sv_make(label.ptr + 4, label.len - 4);
    label = cw_lower_word(arena, label);
    if (with && hd_is_reserved(label)) label = sv_from_cstr(one_printf(arena, "with%.*s", (int)label.len, piece.ptr + prefix + 4));
    if (out->label_count) out->labels[0] = label;
    else if (label.len) {
        out->labels = ONE_NEW_N(arena, StrView, 1);
        out->labels[0] = label;
        out->label_count = 1;
        out->is_empty_label = true;
    }
}

/* Without the words that types say. */
static void leave_out_words(Header *h, HdOwner *o, const CrMember *m, HdName *n) {
    CwType *params = ONE_NEW_N(h->arena, CwType, m->param_count + 1);
    for (uint32_t i = 0; i < m->param_count; i++) {
        params[i] = type_words(h, m->params[i].type);
        const StrView label = i < n->label_count ? n->labels[i] : sv_empty();
        params[i].has_default = default_of(m, i, n->has_error, n->error_at, n->base, label) != NULL;
    }
    Properties all = {.h = h, .o = o, .of_instances = !m->is_static};
    const CwProperties properties = {.has = has_property, .ctx = &all};
    CwNames names = {.base = n->base, .args = n->labels, .arg_count = n->label_count};
    const CwCall call = {
        .first_param = m->param_count ? m->params[0].name : sv_empty(), .result = type_words(h, m->type),
        .context = {.name = o->c_name}, .params = params, .param_count = m->param_count, .returns_self = returns_self(o, m),
        .is_async = n->has_handler, .handler = n->handler_at,
        .handler_name = n->has_handler && n->handler_at < m->piece_count ? m->pieces[n->handler_at] : sv_empty(),
        .properties = o->is_protocol ? NULL : &properties};
    cw_omit(h->arena, &names, &call);
    n->base = names.base;
}

/* The name that the SDK gives to what is above; its own parameters say the rest. */
static bool take_sdk_name(Draft *d, SdkDeclId id, const CrMember *m, HdName *out) {
    SdkForeign f;
    const char *full = sdk_full_name_in_mode(d->h->sdk, id, d->h->cx->options->language_mode);
    if (!sdk_foreign(d->h->sdk, id, &f) || !full) return hd_no(d, "a method of the SDK that cannot be read");
    if (!parse_name(d->h->arena, full, out)) return hd_no(d, "the Swift name of a method of the SDK");
    if (f.flags & SDK_FOREIGN_ERROR_PARAM) {
        out->has_error = true;
        out->error_at = f.error_param;
        out->error = error_kind(m);
        out->error_stays = out->label_count == m->param_count;
        if (out->error == CR_ERROR_NONE) return hd_no(d, "a method that no longer throws as the one above it does");
    }
    /* Its name is without the label of the handler already. */
    if ((f.flags & SDK_FOREIGN_ASYNC_OF_HANDLER) && !(f.handler_param < m->param_count && waits_for(m, f.handler_param, out)))
        return hd_no(d, "the completion handler of a method of the SDK");
    out->is_empty_label = !m->param_count && out->label_count == 1;
    return true;
}

static bool own_name(Draft *d, HdOwner *o, const CrMember *m, bool async, HdName *out) {
    Header *h = d->h;
    Arena *arena = h->arena;
    const char *custom = async && m->attrs.async_name ? m->attrs.async_name : m->attrs.swift_name;
    const uint32_t prefix = init_prefix(o, m);
    const bool is_init = prefix != UINT32_MAX;
    if (custom && is_init != !strncmp(custom, "init(", 5)) {
        if (!is_init) return hd_no(d, "a Swift name of an init for a method that is none");
        custom = NULL;                                                    /* it says nothing that can be */
    }
    if (custom) {
        if (!parse_name(arena, custom, out)) return hd_no(d, "a Swift name that is not plain");
        out->is_empty_label = !m->param_count && out->label_count == 1;
        out->init = is_init ? HD_DESIGNATED : HD_NO_INIT;
        take_error(h, o, m, true, out);
        if (async && !take_handler(m, true, out)) return false;
    } else {
        out->base = is_init ? sv_from_cstr("init") : m->pieces[0];
        out->init = is_init ? HD_DESIGNATED : HD_NO_INIT;
        out->label_count = m->param_count;
        out->labels = ONE_NEW_N(arena, StrView, m->param_count + 1);
        for (uint32_t i = 1; i < m->param_count; i++) out->labels[i] = m->pieces[i];
        if (is_init) name_init(arena, m, prefix, out);
        take_error(h, o, m, false, out);
        if (async && !take_handler(m, false, out)) return false;
        leave_out_words(h, o, m, out);
    }
    if (!m->attrs.swift_private) return true;
    StrView *first = out->init ? out->label_count ? &out->labels[0] : NULL : &out->base;
    if (!first) return hd_no(d, "an init without arguments that is hidden from Swift");
    *first = sv_from_cstr(one_printf(arena, "__%.*s", (int)first->len, first->len ? first->ptr : ""));
    return true;
}

bool hd_method_name(Draft *d, HdOwner *o, const CrMember *m, bool async, HdName *out) {
    Header *h = d->h;
    const CrDecl *where = NULL;
    *out = (HdName){0};
    if (async && (m->attrs.async_kind == CR_ASYNC_ODD)) return hd_no(d, "an attribute about completion handlers");
    const CrMember *above = project_above(h, o, m, &where);
    if (above && !above->why) {
        const CrObjc *c = objc_of(h, where);
        if (!hd_method_name(d, hd_owner(h, c->name, c->kind == CR_OBJC_PROTOCOL), above, async, out)) return false;
    } else {
        const SdkDeclId id = sdk_above(h, o, m->selector, m->is_static, false, async);
        if (id ? !take_sdk_name(d, id, m, out) : !own_name(d, o, m, async, out)) return false;
    }
    if (sv_eq_cstr(out->base, "init")) out->init = init_kind(h, o, m);
    return true;
}

bool hd_property_name(Draft *d, HdOwner *o, const CrMember *m, StrView *out) {
    Header *h = d->h;
    const CrDecl *where = NULL;
    const CrMember *above = project_above(h, o, m, &where);
    if (above) {
        const CrObjc *c = objc_of(h, where);
        return hd_property_name(d, hd_owner(h, c->name, c->kind == CR_OBJC_PROTOCOL), above, out);
    }
    const SdkDeclId id = sdk_above(h, o, m->selector, m->is_static, true, false);
    if (id) {
        *out = sv_from_cstr(sdk_name_in_mode(h->sdk, id, h->cx->options->language_mode));
        return true;
    }
    StrView name = m->name;
    if (m->attrs.swift_name) {
        if (strpbrk(m->attrs.swift_name, ".(:")) return hd_no(d, "a Swift name that is not plain");
        name = sv_from_cstr(m->attrs.swift_name);
    } else {
        const CrType *plain = cr_plain(m->type);
        if (hd_is_bool_alias(m->type) || plain->kind == CR_BOOL) name = sv_from_cstr(m->selector);
        Properties all = {.h = h, .o = o, .of_instances = true};
        const CwProperties properties = {.has = has_property, .ctx = &all};
        CwNames names = {.base = name};
        const CwCall call = {.result = type_words(h, m->type), .context = {.name = o->c_name}, .is_property = true,
                             .properties = o->is_protocol ? NULL : &properties};
        cw_omit(h->arena, &names, &call);
        name = names.base;
    }
    if (m->attrs.swift_private) name = sv_from_cstr(one_printf(h->arena, "__%.*s", (int)name.len, name.ptr));
    *out = name;
    return true;
}
