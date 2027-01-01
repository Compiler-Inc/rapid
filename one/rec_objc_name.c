/*
 * rec_objc_name.c: the names under which Objective-C knows Swift declarations. All rules are measured on the stock
 * compiler (tests/one/P35/probes).
 */
#include "cbody.h"
#include "rec_objc.h"

#include <ctype.h>

/* ---- Attributes ---- */

static StrView without_at(StrView s) {
    return s.len && s.ptr[0] == '@' ? sv_make(s.ptr + 1, s.len - 1) : s;
}

static const char *plain_argument(OneCx *cx, StrView raw) {
    OneText out = {.arena = cx->arena};
    one_text(&out, "%s", "");
    for (uint32_t i = 0; i < raw.len; i++) {
        const char c = raw.ptr[i];
        if (!isspace((unsigned char)c) && c != '(' && c != ')' && c != '`' && c != '"') one_text(&out, "%c", c);
    }
    return out.items;
}

const char *objc_attribute(OneCx *cx, const Dcl *d, const char *name) {
    const AstAttrList *attrs = d->kind == DCL_ACCESSOR ? (d->acc_ast ? &d->acc_ast->attrs : NULL)
                                                       : (d->ast ? &d->ast->attrs : NULL);
    for (uint32_t i = 0; attrs && i < attrs->count; i++) {
        if (sv_eq_cstr(without_at(attrs->items[i].name), name)) return plain_argument(cx, attrs->items[i].raw_args);
    }
    return NULL;
}

static const char *stated_name(OneCx *cx, const Dcl *d) {
    const char *name = objc_attribute(cx, d, "objc");
    return name && *name ? name : NULL;
}

/* ---- Classes and protocols ---- */

const char *objc_class_name(OneCx *cx, const Dcl *cls) {
    static const char prefix[] = "OBJC_CLASS_$_";
    const char *symbol = sym_objc_class(cx, cls);
    return symbol && !strncmp(symbol, prefix, sizeof(prefix) - 1) ? symbol + sizeof(prefix) - 1 : NULL;
}

/* The old mangling writes the kinds of the contexts first, then their names. It cannot say what is generic: `generic`
 * leaves that out. */
static bool old_context(OneCx *cx, const Dcl *d, bool generic, OneText *kinds, OneText *names) {
    if (d->kind == DCL_MODULE) {
        const char *module = dcl_module_abi_name(cx, d);
        if (!module) return false;
        if (d == dcl_module(cx, sv_from_cstr("Swift"))) one_text(names, "s");
        else one_text(names, "%zu%s", strlen(module), module);
        return true;
    }
    if (!d->parent || dcl_is_local(d) || dcl_foreign(cx, d)) return false;
    if (d->kind == DCL_EXTENSION) {
        const Dcl *type = dcl_nominal(cx, d);
        return type && dcl_module_of(type) == dcl_module_of(d) && old_context(cx, type, generic, kinds, names);
    }
    const GenSig *sig;
    if (d->kind != DCL_PROTOCOL && (!dcl_is_type(d) || !dcl_sig(cx, d, &sig) || (sig && !generic))) return false;
    one_text(kinds, "%s", d->kind == DCL_PROTOCOL ? "P" : d->kind == DCL_STRUCT ? "V" : d->kind == DCL_ENUM ? "O" : "C");
    if (!old_context(cx, d->parent, generic, kinds, names)) return false;
    const char *file = dcl_discriminator(cx, d);
    if (file) one_text(names, "P%zu%s", strlen(file), file);
    one_text(names, "%u", d->name.len);
    one_text_sv(names, d->name);
    return true;
}

static const char *header_name(OneCx *cx, const Dcl *d) {
#ifdef REC_HAS_SDK_IMAGE
    const struct SdkForeign *f = dcl_foreign(cx, d);
    return f && f->kind == SDK_FOREIGN_OBJC_PROTOCOL && f->c_name && *f->c_name ? f->c_name : NULL;
#else
    (void)cx; (void)d;
    return NULL;
#endif
}

const char *objc_protocol_name(OneCx *cx, const Dcl *proto) {
    if (dcl_foreign(cx, proto)) return header_name(cx, proto);
    const char *name = stated_name(cx, proto);
    if (!name && (name = objc_attribute(cx, proto, "_objcRuntimeName")) != NULL && !*name) name = NULL;
    if (name) return name;
    OneText kinds = {.arena = cx->arena}, names = {.arena = cx->arena};
    if (!old_context(cx, proto, false, &kinds, &names)) return NULL;
    return one_printf(cx->arena, "_Tt%s%s_", kinds.items, names.items);
}

const char *objc_generic_label(OneCx *cx, const Dcl *cls) {
    if (dcl_is_local(cls)) return sym_old_class(cx, cls, true);
    OneText kinds = {.arena = cx->arena}, names = {.arena = cx->arena};
    if (old_context(cx, cls, true, &kinds, &names)) return one_printf(cx->arena, "_Tt%s%s", kinds.items, names.items);
    return sym_old_class(cx, cls, true);
}

/* ---- Words of a camel-case name ---- */

static bool upper(char c) { return c >= 'A' && c <= 'Z'; }
static bool lower(char c) { return c >= 'a' && c <= 'z'; }

/* `_` is a word of its own. */
static StrView first_word(StrView s) {
    uint32_t i = 0;
    if (s.len && s.ptr[0] == '_') return sv_make(s.ptr, 1);
    while (i < s.len && upper(s.ptr[i])) i++;
    if (i > 1) return sv_make(s.ptr, i == s.len || !lower(s.ptr[i]) ? i : i - 1);   /* an acronym */
    while (i < s.len && !upper(s.ptr[i]) && s.ptr[i] != '_') i++;
    return sv_make(s.ptr, i);
}

static StrView last_word(StrView s) {
    uint32_t i = s.len;
    if (s.len && s.ptr[s.len - 1] == '_') return sv_make(s.ptr + s.len - 1, 1);
    while (i > 0 && !upper(s.ptr[i - 1]) && s.ptr[i - 1] != '_') i--;
    if (i < s.len) i -= i > 0 && s.ptr[i - 1] != '_' && lower(s.ptr[i]);
    else while (i > 0 && upper(s.ptr[i - 1])) i--;
    return sv_make(s.ptr + i, s.len - i);
}

static bool is_preposition(StrView word) {
    static const char *const words[] = {
        "above", "after", "along", "alongside", "as", "at", "before", "below", "by", "following", "for", "from", "given",
        "in", "including", "inside", "into", "matching", "of", "on", "passing", "preceding", "since", "to", "until",
        "using", "via", "when", "with", "within",
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(*words); i++) {
        if (strlen(words[i]) == word.len && !strncasecmp(words[i], word.ptr, word.len)) return true;
    }
    return false;
}

static void sentence_case(OneText *t, StrView s) {
    if (!s.len) return;
    one_text(t, "%c", lower(s.ptr[0]) ? s.ptr[0] - 'a' + 'A' : s.ptr[0]);
    one_text_sv(t, sv_make(s.ptr + 1, s.len - 1));
}

/* ---- Selectors ---- */

/* The base name and the label of the first parameter in one piece: "moveWithSpeed", "moveTo", "initWithX". */
static void first_piece(OneText *t, StrView base, StrView label) {
    one_text_sv(t, base);
    if (!label.len) return;
    if (!is_preposition(first_word(label)) && !is_preposition(last_word(base))) one_text(t, "With");
    sentence_case(t, label);
}

/* `init(quietly: ())` takes nothing. */
bool objc_takes_nothing(const Dcl *f, const DclParam *params, uint32_t count) {
    return f->kind == DCL_INIT && count == 1 && params[0].label.len && ty_is_void(params[0].type);
}

/* A thrown error becomes a parameter in front of the closures at the end, unless a stated selector says otherwise. */
static uint32_t before_closures(OneCx *cx, const DclParam *params, uint32_t count) {
    while (count > 0) {
        const Ty *wrapped = ty_wrapped(cx, params[count - 1].type);
        if (!ty_is(wrapped ? wrapped : params[count - 1].type, TY_FUNC)) break;
        count--;
    }
    return count;
}

static const char *function_selector(OneCx *cx, const Dcl *f) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(cx, f, &params, &count)) return NULL;
    OneText t = {.arena = cx->module->arena};
    if (objc_takes_nothing(f, params, count)) {
        first_piece(&t, f->name, params[0].label);
        return t.items;
    }
    const bool async = (f->flags & DCL_F_ASYNC) != 0;
    const uint32_t error = (f->flags & DCL_F_THROWS) && !async ? before_closures(cx, params, count) : UINT32_MAX;
    uint32_t pieces = 0;
    for (uint32_t i = 0; i <= count; i++) {
        if (i == error) {
            if (!pieces++) one_text(&t, "%.*sAndReturnError:", (int)f->name.len, f->name.ptr);
            else one_text(&t, "error:");
        }
        if (i == count) break;
        if (pieces++) one_text_sv(&t, params[i].label);
        else first_piece(&t, f->name, params[i].label);
        one_text(&t, ":");
    }
    if (async) {
        if (pieces++) one_text(&t, "completionHandler:");
        else one_text(&t, "%.*sWithCompletionHandler:", (int)f->name.len, f->name.ptr);
    }
    if (!pieces) one_text_sv(&t, f->name);
    return t.items;
}

/* A stated selector shows the place of the error: the last piece `error`, or else a first piece that ends with `Error`. */
static bool stated_error_place(const char *selector, uint32_t *place) {
    bool found = false;
    for (uint32_t piece = 0; *selector; piece++) {
        const size_t length = strcspn(selector, ":");
        if ((length == 5 && !memcmp(selector, "error", 5)) ||
            (!piece && length >= 5 && !memcmp(selector + length - 5, "Error", 5))) {
            *place = piece;
            found = true;
        }
        selector += length + (selector[length] == ':');
    }
    return found;
}

#ifdef REC_HAS_SDK_IMAGE
/* Whether the encoding of a method has a block, or a pointer to an object, at a parameter. An image that does not know
 * the place says 0, or UINT32_MAX, and then what lies there is something else. */
static bool encoded_at(const char *encoding, uint32_t place, const char *wanted) {
    const char *p = encoding;
    if (!p || !*p) return place != UINT32_MAX;                 /* a table without encodings: nothing to compare with */
    for (uint32_t at = 0; p && *p && place < 64; at++) {       /* the result, self and the selector come first */
        if (at == place + 3) return !strncmp(p + strspn(p, "rnNoORVA"), wanted, 2);     /* `out NSError **` is o^@ */
        p = dcl_skip_encoding(p);
        while (p && *p >= '0' && *p <= '9') p++;
    }
    return false;
}

/* For an async method imported without SDK_FOREIGN_ASYNC_OF_HANDLER (e.g. NS_SWIFT_ASYNC_NAME(getter:...)),
 * accept place 0 only when the method has no formal Swift parameters and its Objective-C encoding has exactly
 * one parameter, which is a block (`@?`). */
static bool is_single_async_handler(OneCx *cx, const Dcl *d, const struct SdkForeign *fact) {
    if (fact->kind != SDK_FOREIGN_OBJC_METHOD || (fact->flags & SDK_FOREIGN_ERROR_PARAM)) return false;
    if (fact->handler_param == UINT32_MAX || !fact->encoding || !*fact->encoding) return false;
    if (d->kind == DCL_ACCESSOR) {
        if (d->acc != DCL_GET || !d->parent || d->parent->kind != DCL_VAR) return false;
    } else if (d->kind == DCL_FUNC) {
        const DclParam *params;
        uint32_t count;
        if (!dcl_params(cx, d, &params, &count) || count != 0) return false;
    } else {
        return false;
    }
    const char *p = fact->encoding;
    uint32_t total = 0;
    while (p && *p) {
        if (total == 3 && strncmp(p + strspn(p, "rnNoORVA"), "@?", 2) != 0) return false;
        p = dcl_skip_encoding(p);
        while (p && *p >= '0' && *p <= '9') p++;
        total++;
    }
    return p != NULL && total == 4;
}
#endif

bool objc_added_place(OneCx *cx, const Dcl *f, uint32_t *place) {
    const bool handler = (f->flags & DCL_F_ASYNC) != 0;
    const Dcl *d = f;
    for (const Dcl *from = f; from; ) {
        d = from;
#ifdef REC_HAS_SDK_IMAGE
        const struct SdkForeign *fact = dcl_foreign(cx, d);
        if (fact) {
            if (fact->flags & (handler ? SDK_FOREIGN_ASYNC_OF_HANDLER : SDK_FOREIGN_ERROR_PARAM)) {
                *place = handler ? fact->handler_param : fact->error_param;
                return fact->kind != SDK_FOREIGN_OBJC_METHOD || encoded_at(fact->encoding, *place, handler ? "@?" : "^@");
            }
            if (handler && is_single_async_handler(cx, d, fact)) {
                *place = 0;
                return true;
            }
            return false;
        }
#endif
        if (!objc_source_of_name(cx, d, NULL, &from)) return false;
    }
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(cx, d, &params, &count)) return false;
    if (objc_takes_nothing(d, params, count)) count = 0;
    const char *name = handler ? NULL : stated_name(cx, d);
    if (!name || !stated_error_place(name, place)) *place = handler ? count : before_closures(cx, params, count);
    return *place <= count;
}

static const char *setter_of(OneCx *cx, const char *property) {
    OneText t = {.arena = cx->module->arena};
    one_text(&t, "set");
    sentence_case(&t, sv_from_cstr(property));
    one_text(&t, ":");
    return t.items;
}

static const char *subscript_selector(OneCx *cx, const Dcl *f) {
    const DclParam *params;
    uint32_t count;
    bool number;
    if (!dcl_params(cx, f->parent, &params, &count) || count != 1 ||
        !objc_indexed_by_number(cx, params[0].type, &number)) return NULL;
    if (f->acc == DCL_GET) return number ? "objectAtIndexedSubscript:" : "objectForKeyedSubscript:";
    return number ? "setObject:atIndexedSubscript:" : "setObject:forKeyedSubscript:";
}

static const char *accessor_selector(OneCx *cx, const Dcl *f, const ObjcWanted *wanted) {
    if (f->acc != DCL_GET && f->acc != DCL_SET) return NULL;
    if (f->parent->kind == DCL_SUBSCRIPT) return subscript_selector(cx, f);
    const char *name = objc_property_name(cx, f->parent, wanted);
    return !name || f->acc == DCL_GET ? name : setter_of(cx, name);
}

/* ---- What a declaration takes its name from ---- */

bool objc_is_seen(const Dcl *d) {
    return (d->flags & DCL_F_OBJC) || (d->kind == DCL_ACCESSOR && (d->parent->flags & DCL_F_OBJC));
}

/* The last requirement goes in first, so that a chain starts with the first one. */
static void index_wanted(OneCx *cx, ObjcWanted *w) {
    for (w->cap = 16; w->cap < 2 * w->items.count; w->cap *= 2) {}
    w->heads = ONE_NEW_N(cx->arena, uint32_t, w->cap);
    for (uint32_t i = w->items.count; i > 0; i--) {
        struct ObjcWant *item = &w->items.items[i - 1];
        uint32_t *head = &w->heads[sv_hash(item->requirement->name) & (w->cap - 1)];
        item->next = *head;
        *head = i;
    }
}

bool objc_wanted(OneCx *cx, const Dcl *type, ObjcWanted *out) {
    const DclConf *const *confs;
    uint32_t count;
    *out = (ObjcWanted){.type = type};
    if (!dcl_conformances(cx, type, &confs, &count)) return false;
    for (uint32_t i = 0; i < count; i++) {
        DclList members;
        if (!objc_is_objc_protocol(cx, confs[i]->proto)) continue;
        if (!dcl_members(cx, confs[i]->proto, &members)) return false;
        for (uint32_t k = 0; k < members.count; k++) {
            *ONE_PUSH(cx->arena, &out->items) = (struct ObjcWant){.conf = confs[i], .requirement = members.items[k]};
        }
    }
    index_wanted(cx, out);
    return true;
}

/* A completion-handler Objective-C requirement and its async twin share one selector. */
static const Dcl *satisfied_twin(OneCx *cx, const DclConf *conf, const Dcl *req, DclWitness *out_w) {
#ifdef REC_HAS_SDK_IMAGE
    if (req->kind != DCL_FUNC) return NULL;
    const struct SdkForeign *rf = dcl_foreign(cx, req);
    if (!rf || rf->kind != SDK_FOREIGN_OBJC_METHOD || !rf->selector || !*rf->selector) return NULL;
    DclList found;
    if (!dcl_lookup(cx, conf->proto, req->name, &found)) return NULL;
    for (uint32_t k = 0; k < found.count; k++) {
        const Dcl *other = found.items[k];
        if (other == req || other->parent != conf->proto || other->kind != DCL_FUNC) continue;
        if (!((other->flags ^ req->flags) & DCL_F_ASYNC)) continue;
        const struct SdkForeign *of = dcl_foreign(cx, other);
        if (!of || of->kind != SDK_FOREIGN_OBJC_METHOD || !of->selector || strcmp(rf->selector, of->selector) != 0)
            continue;
        if (dcl_witness(cx, conf, other, out_w) && out_w->decl) return other;
    }
#else
    (void)cx; (void)conf; (void)req; (void)out_w;
#endif
    return NULL;
}

/* Whether `d` satisfies `requirement`: *out is then the requirement, or its accessor. */
static bool satisfies(OneCx *cx, const Dcl *d, const DclConf *conf, const Dcl *requirement, const Dcl **out) {
    DclWitness w;
    const Dcl *asked = requirement;
    if (requirement->parent != conf->proto || requirement->kind != (d->kind == DCL_ACCESSOR ? d->parent : d)->kind) return true;
    if (d->kind == DCL_ACCESSOR && !(asked = dcl_accessor(cx, requirement, d->acc))) return true;
    if (!dcl_witness(cx, conf, asked, &w)) {
        const Dcl *twin = satisfied_twin(cx, conf, asked, &w);
        if (!twin) return false;
        if (w.decl == d) *out = twin;
        return true;
    }
    if (w.decl == d) *out = asked;
    return true;
}

/* The same for all requirements of that name in the protocol of `conf`. */
static bool asked_by(OneCx *cx, const Dcl *d, StrView name, const DclConf *conf, const Dcl **out) {
    DclList found;
    if (!objc_is_objc_protocol(cx, conf->proto)) return true;
    if (!dcl_lookup(cx, conf->proto, name, &found)) return false;
    for (uint32_t k = 0; k < found.count && !*out; k++) {
        if (!satisfies(cx, d, conf, found.items[k], out)) return false;
    }
    return true;
}

static void push_proto_once(OneCx *cx, ObjcProtocols *list, const Dcl *proto) {
    for (uint32_t i = 0; i < list->count; i++) if (list->items[i] == proto) return;
    *ONE_PUSH(cx->arena, list) = proto;
}

/* A subclass can implement an @optional requirement of an @objc protocol that a superclass conforms to. */
static bool inherited_objc_requirement(OneCx *cx, const Dcl *d, const Dcl *type, const Dcl **out) {
    if (type->kind != DCL_CLASS) return true;
    const Dcl *storage = d->kind == DCL_ACCESSOR ? d->parent : d;
    for (const Dcl *cur = type; cur && !*out;) {
        const Ty *super = NULL;
        if (!dcl_superclass(cx, cur, &super) || !super) break;
        const Dcl *next = ty_decl(super);
        if (!next || next == cur) break;
        cur = next;
        const DclConf *const *confs;
        uint32_t count;
        if (!dcl_conformances(cx, cur, &confs, &count)) return false;
        ObjcProtocols protos = {0};
        for (uint32_t i = 0; i < count; i++) push_proto_once(cx, &protos, confs[i]->proto);
        DclList in_build;
        if (dcl_protocols_in_build(cx, cur, &in_build)) {
            for (uint32_t i = 0; i < in_build.count; i++) push_proto_once(cx, &protos, in_build.items[i]);
        }
        for (uint32_t i = 0; i < protos.count; i++) {
            const GenReq *reqs;
            uint32_t rcount;
            if (!dcl_proto_reqs(cx, protos.items[i], &reqs, &rcount)) continue;
            for (uint32_t k = 0; k < rcount; k++) {
                if (reqs[k].kind == GEN_CONFORMS && ty_is(reqs[k].subject, TY_PARAM))
                    push_proto_once(cx, &protos, reqs[k].proto);
            }
        }
        for (uint32_t i = 0; i < protos.count && !*out; i++) {
            const Dcl *p = protos.items[i];
            DclList found;
            if (!objc_is_objc_protocol(cx, p)) continue;
            if (!dcl_lookup(cx, p, storage->name, &found)) return false;
            for (uint32_t k = 0; k < found.count && !*out; k++) {
                const Dcl *req = found.items[k];
                if (req->parent != p || !(req->flags & DCL_F_OBJC) || !dcl_matches_objc_req(cx, type, storage, req, true)) continue;
                const Dcl *asked = d->kind == DCL_ACCESSOR ? dcl_accessor(cx, req, d->acc) : req;
                if (asked) *out = asked;
            }
        }
    }
    return true;
}

/* The requirement of an @objc protocol that `d` satisfies. */
static bool witnessed(OneCx *cx, const Dcl *d, const ObjcWanted *wanted, const Dcl **out) {
    *out = NULL;
    const Dcl *storage = d->kind == DCL_ACCESSOR ? d->parent : d;
    const Dcl *type = dcl_nominal(cx, storage);
    const DclConf *const *confs;
    uint32_t count;
    if (!type || !dcl_is_type(type)) return true;
    if (wanted && wanted->type == type) {
        for (uint32_t i = wanted->heads[sv_hash(storage->name) & (wanted->cap - 1)]; i && !*out;) {
            const struct ObjcWant *item = &wanted->items.items[i - 1];
            if (sv_eq(item->requirement->name, storage->name) &&
                !satisfies(cx, d, item->conf, item->requirement, out)) return false;
            i = item->next;
        }
        return *out ? true : inherited_objc_requirement(cx, d, type, out);
    }
    if (!dcl_conformances(cx, type, &confs, &count)) return false;
    for (uint32_t i = 0; i < count && !*out; i++) {
        if (!asked_by(cx, d, storage->name, confs[i], out)) return false;
    }
    DclList protocols;
    if (*out) return true;
    if (!dcl_protocols_in_build(cx, type, &protocols)) return false;
    for (uint32_t i = 0; i < protocols.count && !*out; i++) {
        const DclConf *conf;
        if (!objc_is_objc_protocol(cx, protocols.items[i])) continue;
        if (!dcl_find_conformance(cx, type, protocols.items[i], &conf)) return false;
        if (conf && !asked_by(cx, d, storage->name, conf, out)) return false;
    }
    return *out ? true : inherited_objc_requirement(cx, d, type, out);
}

bool objc_source_of_name(OneCx *cx, const Dcl *d, const ObjcWanted *wanted, const Dcl **out) {
    if (!dcl_overridden(cx, d, out)) return false;
    if (*out && objc_is_seen(*out)) return true;
    if (d->parent && d->parent->kind == DCL_PROTOCOL) { *out = NULL; return true; }
    return witnessed(cx, d, wanted, out);
}

#ifdef REC_HAS_SDK_IMAGE
/* `x[i] = v` in Objective-C calls the method that the language names; a header that declares the getter declares it too,
 * else the subscript has no setter. */
static const char *indexed_setter(const struct SdkForeign *f) {
    if (!f->selector) return NULL;
    if (!strcmp(f->selector, "objectAtIndexedSubscript:")) return "setObject:atIndexedSubscript:";
    return !strcmp(f->selector, "objectForKeyedSubscript:") ? "setObject:forKeyedSubscript:" : NULL;
}

static const char *header_selector(const struct SdkForeign *f, const Dcl *d) {
    if (f->kind == SDK_FOREIGN_OBJC_METHOD && d->kind == DCL_ACCESSOR && d->acc == DCL_SET) return indexed_setter(f);
    const char *s = f->kind == SDK_FOREIGN_OBJC_PROPERTY && d->kind == DCL_ACCESSOR && d->acc == DCL_SET ? f->setter
                  : f->kind == SDK_FOREIGN_OBJC_PROPERTY || f->kind == SDK_FOREIGN_OBJC_METHOD ? f->selector : NULL;
    return s && *s ? s : NULL;
}
#endif

const char *objc_selector_in(OneCx *cx, const Dcl *f, const ObjcWanted *wanted) {
    for (const Dcl *d = f; d;) {
#ifdef REC_HAS_SDK_IMAGE
        const struct SdkForeign *fact = dcl_foreign(cx, d->kind == DCL_ACCESSOR ? d->parent : d);
        if (fact) return header_selector(fact, d);
#endif
        const char *name = stated_name(cx, d);
        if (name) return name;
        const Dcl *from;
        if (!objc_source_of_name(cx, d, wanted, &from)) return NULL;
        if (from) { d = from; continue; }
        if (!d->ast && !(d->flags & DCL_F_IMPLICIT) && !(d->kind == DCL_ACCESSOR && d->parent->ast)) return NULL;
        return d->kind == DCL_ACCESSOR ? accessor_selector(cx, d, wanted) : function_selector(cx, d);
    }
    return NULL;
}

const char *objc_selector(OneCx *cx, const Dcl *func) { return objc_selector_in(cx, func, NULL); }

const char *objc_property_name(OneCx *cx, const Dcl *var, const ObjcWanted *wanted) {
    for (const Dcl *d = var; d;) {
#ifdef REC_HAS_SDK_IMAGE
        const struct SdkForeign *fact = dcl_foreign(cx, d);
        if (fact) return fact->kind == SDK_FOREIGN_OBJC_PROPERTY && fact->c_name && *fact->c_name ? fact->c_name : NULL;
#endif
        const char *name = stated_name(cx, d);
        if (name) return name;
        const Dcl *from;
        if (!objc_source_of_name(cx, d, wanted, &from)) return NULL;
        if (!from) return one_printf(cx->module->arena, "%.*s", (int)d->name.len, d->name.ptr);
        d = from;
    }
    return NULL;
}
