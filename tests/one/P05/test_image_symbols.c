/* Every symbol that a library exports, against the name that sym_* writes for the same declaration of an SDK image. The
 * image has the names from the libraries themselves, and sym_* does not look at them. "other" is a wrong name, which is
 * worse than "unknown", a refusal. The row "no symbol" compares the mangled name of what the library does not export; the
 * image has it from the stock compiler's identifiers, which do not say where a type was defined originally.
 * RAPIDC_SDK_IMAGE names the image, RAPIDC_SDK_MODULES the modules ("Swift UIKit", default all), RAPIDC_SHOW how many
 * causes are listed (default 25), RAPIDC_LIST a text: every difference whose cause contains it is printed.
 * A cause is the first place where two names differ; the numbers are symbols, then names without one.
 * Not asked: value witnesses, nominal descriptors, property descriptors, metaclasses, method lookup functions. */
#include "check.h"
#include "dcl_image.h"
#include "sym_priv.h"
#include "ty.h"

#include <stdlib.h>
#include <string.h>

typedef enum Row {
    R_FUNC, R_GETTER, R_SETTER, R_MODIFY, R_READ, R_ADDRESSOR, R_ALLOC, R_INIT, R_THUNK, R_DESCRIPTOR, R_ASYNC,
    R_METADATA, R_PROTOCOL, R_CASE, R_FIELD, R_OPAQUE, R_DEINIT, R_CONFORMANCE,
    R_NAME, R_COUNT
} Row;
static const char *const row_names[R_COUNT] = {
    "function", "getter", "setter", "modify", "read", "addressor", "allocating init", "init",
    "dispatch thunk", "method descriptor", "async pointer", "metadata", "protocol descriptor", "case tag", "field offset",
    "opaque type", "deinit", "conformance", "no symbol",
};

typedef struct Cause { const char *text, *want, *got, *module; uint32_t count, names; bool wrong; } Cause;
typedef struct Count { uint32_t same, other, unknown; } Count;
typedef struct Run {
    OneCx *cx;
    SdkImage *sdk;
    const char *module, *list;
    const char *why;                  /* instead of the reason that the declaration has */
    uint32_t compared;                /* symbols of the present declaration */
    Count rows[R_COUNT];
    SymMap known;
    ONE_VEC(Cause *) causes;
} Run;

/* ---- Counting ---- */

static void add_cause(Run *r, Row row, const char *text, const char *want, const char *got) {
    if (r->list && strstr(text, r->list)) printf("%s\t%s\t%s\t%s\n", row_names[row], text, want, got ? got : "");
    const SymKey key = {text, NULL, (uint32_t)strlen(text), 0, true};
    Cause *c = (Cause *)(uintptr_t)sym_map_get(&r->known, key);
    if (!c) {
        c = ONE_NEW(r->cx->arena, Cause);
        *c = (Cause){.text = text, .want = want, .got = got, .module = r->module, .wrong = got != NULL};
        sym_map_put(r->cx->arena, &r->known, key, c);
        *ONE_PUSH(r->cx->arena, &r->causes) = c;
    }
    if (row == R_NAME) c->names++;
    else c->count++;
}

/* What is between the common start and the common end of the two names. */
static const char *difference(OneCx *cx, const char *want, const char *got) {
    size_t from = 0, a = strlen(want), b = strlen(got);
    while (want[from] && want[from] == got[from]) from++;
    while (a > from && b > from && want[a - 1] == got[b - 1]) a--, b--;
    const int first = (int)(a - from), second = (int)(b - from);
    return one_printf(cx->arena, "stock `%.*s%s` ours `%.*s%s`", first > 14 ? 14 : first, want + from, first > 14 ? "..." : "",
                      second > 14 ? 14 : second, got + from, second > 14 ? "..." : "");
}

static void check(Run *r, Row row, const Dcl *d, const char *want, const char *got) {
    Count *c = &r->rows[row];
    if (!want) return;
    r->compared++;
    if (row != R_NAME && want[0] == '_') want++;
    if (got && !strcmp(want, got)) {
        c->same++;
    } else if (got) {
        c->other++;
        add_cause(r, row, difference(r->cx, want, got), want, got);
    } else {
        c->unknown++;
        const char *why = r->why && r->why[0] ? r->why : dcl_why(r->cx, d);
        if (!why || !why[0]) why = one_printf(r->cx->arena, "no reason is given: %s", row_names[row]);
        add_cause(r, row, why, want, NULL);
    }
}

/* ---- Questions ---- */

static const char *name_of(OneCx *cx, const Dcl *d) {
    SymM *m = sym_begin(cx);
    if (d->kind == DCL_VAR) sym_put_variable(m, d, "p", "", true);
    else if (dcl_is_type(d) || d->kind == DCL_PROTOCOL) sym_put_nominal(m, d);
    else sym_put_entity(m, d, d->kind == DCL_DEINIT ? TL_ENTRY_DESTROY : TL_ENTRY_INIT);
    return sym_end(m);
}

static const char *entry(Run *r, const Dcl *d, TlEntry which) {
    return d ? sym_func(r->cx, (TlFuncRef){.decl = d, .entry = which}) : NULL;
}

/* `d` is a function, an accessor or an init. */
static void check_method(Run *r, const Dcl *d, bool allocates, const char *thunk, const char *descriptor) {
    if (thunk) check(r, R_THUNK, d, thunk, sym_dispatch_thunk(r->cx, d, allocates));
    if (descriptor) check(r, R_DESCRIPTOR, d, descriptor, sym_method_descriptor(r->cx, d, allocates));
}

static void check_accessor(Run *r, SdkDeclId id, const Dcl *d, DclAcc acc, Row row, SdkSymbolKind kind, SdkSymbolKind thunk,
                           SdkSymbolKind descriptor) {
    const char *symbol = sdk_symbol(r->sdk, id, kind), *of_thunk = sdk_symbol(r->sdk, id, thunk);
    const char *of_descriptor = sdk_symbol(r->sdk, id, descriptor);
    if (!symbol && !of_thunk && !of_descriptor) return;
    const Dcl *accessor = dcl_accessor(r->cx, d, acc);
    if (!accessor) {
        check(r, row, d, symbol ? symbol : of_thunk ? of_thunk : of_descriptor, NULL);
        return;
    }
    if (symbol) check(r, row, d, symbol, entry(r, accessor, TL_ENTRY_SELF));
    check_method(r, accessor, false, of_thunk, of_descriptor);
}

static void check_storage(Run *r, SdkDeclId id, const Dcl *d) {
    check_accessor(r, id, d, DCL_GET, R_GETTER, SDK_SYM_GETTER, SDK_SYM_DISPATCH_THUNK, SDK_SYM_METHOD_DESCRIPTOR);
    check_accessor(r, id, d, DCL_SET, R_SETTER, SDK_SYM_SETTER, SDK_SYM_DISPATCH_THUNK_SETTER, SDK_SYM_METHOD_DESCRIPTOR_SETTER);
    check_accessor(r, id, d, DCL_MODIFY, R_MODIFY, SDK_SYM_MODIFY, SDK_SYM_DISPATCH_THUNK_MODIFY, SDK_SYM_METHOD_DESCRIPTOR_MODIFY);
    check_accessor(r, id, d, DCL_READ, R_READ, SDK_SYM_READ, SDK_SYM_DISPATCH_THUNK_READ, SDK_SYM_METHOD_DESCRIPTOR_READ);
    if (sdk_symbol(r->sdk, id, SDK_SYM_ADDRESSOR)) {
        check(r, R_ADDRESSOR, d, sdk_symbol(r->sdk, id, SDK_SYM_ADDRESSOR), sym_global_addressor(r->cx, d));
    }
    if (sdk_symbol(r->sdk, id, SDK_SYM_FIELD_OFFSET)) {
        check(r, R_FIELD, d, sdk_symbol(r->sdk, id, SDK_SYM_FIELD_OFFSET), sym_field_offset(r->cx, d));
    }
}

static void check_async(Run *r, SdkDeclId id, const Dcl *d, SdkSymbolKind kind, TlEntry which) {
    const char *want = sdk_symbol(r->sdk, id, kind);
    if (!want || (d->kind != DCL_FUNC && d->kind != DCL_INIT)) return;
    const char *func = entry(r, d, which);
    check(r, R_ASYNC, d, want, func ? sym_async_pointer(r->cx, func) : NULL);
}

static void check_code(Run *r, SdkDeclId id, const Dcl *d) {
    if (d->kind == DCL_FUNC) {
        const char *want = sdk_symbol(r->sdk, id, SDK_SYM_ENTITY);
        if (want) check(r, R_FUNC, d, want, dcl_foreign(r->cx, d) ? sym_foreign(r->cx, d) : entry(r, d, TL_ENTRY_SELF));
        check_method(r, d, false, sdk_symbol(r->sdk, id, SDK_SYM_DISPATCH_THUNK), sdk_symbol(r->sdk, id, SDK_SYM_METHOD_DESCRIPTOR));
        check_async(r, id, d, SDK_SYM_ASYNC_POINTER, TL_ENTRY_SELF);
    } else {
        const char *alloc = sdk_symbol(r->sdk, id, SDK_SYM_ALLOC_INIT), *init = sdk_symbol(r->sdk, id, SDK_SYM_INIT);
        if (alloc) check(r, R_ALLOC, d, alloc, entry(r, d, TL_ENTRY_ALLOC));
        if (init) check(r, R_INIT, d, init, entry(r, d, TL_ENTRY_INIT));
        check_method(r, d, true, sdk_symbol(r->sdk, id, SDK_SYM_DISPATCH_THUNK_ALLOC), sdk_symbol(r->sdk, id, SDK_SYM_METHOD_DESCRIPTOR));
        check_async(r, id, d, SDK_SYM_ASYNC_POINTER, TL_ENTRY_ALLOC);
        check_async(r, id, d, SDK_SYM_INIT_ASYNC_POINTER, TL_ENTRY_INIT);
    }
}

static void check_conformances(Run *r, SdkDeclId id, const Dcl *d) {
    const uint32_t count = sdk_conformance_count(r->sdk, id);
    for (uint32_t i = 0; i < count; i++) {
        SdkConformance c;
        if (!sdk_conformance_at(r->sdk, id, i, &c) || !c.descriptor || !c.descriptor[0]) continue;
        const Dcl *proto = dcl_image_decl(r->cx, c.protocol);
        const DclConf *conf = NULL;
        const bool known = proto && dcl_find_conformance(r->cx, d, proto, &conf);
        const char *name = known && conf ? sym_conformance(r->cx, conf) : NULL;
        const GenSig *sig;
        if (!proto) r->why = "the protocol has no record";
        else if (!known) r->why = dcl_why(r->cx, d)[0] ? NULL : one_printf(r->cx->arena, "of the protocol: %s", dcl_why(r->cx, proto));
        else if (!conf) r->why = "the answer is that it does not conform";
        else if (!dcl_sig(r->cx, conf->where, &sig)) r->why = one_printf(r->cx->arena, "its extension: %s", dcl_why(r->cx, conf->where));
        else if (!name) r->why = "it is known, but the name of its conformance is not";
        check(r, R_CONFORMANCE, d, c.descriptor, name);
        r->why = NULL;
    }
}

static void check_type(Run *r, SdkDeclId id, const Dcl *d) {
    const char *metadata = sdk_symbol(r->sdk, id, SDK_SYM_METADATA), *proto = sdk_symbol(r->sdk, id, SDK_SYM_PROTOCOL_DESCRIPTOR);
    if (metadata) check(r, R_METADATA, d, metadata, sym_metadata(r->cx, d));
    if (proto) check(r, R_PROTOCOL, d, proto, sym_protocol(r->cx, d));
    if (dcl_is_type(d)) check_conformances(r, id, d);
}

static void check_decl(Run *r, SdkDeclId id) {
    const Dcl *d = dcl_image_decl(r->cx, id);
    if (!d) return;
    const bool type = dcl_is_type(d) || d->kind == DCL_PROTOCOL, storage = d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT;
    const bool code = d->kind == DCL_FUNC || d->kind == DCL_INIT;
    if (!type && !storage && !code && d->kind != DCL_CASE && d->kind != DCL_DEINIT) return;
    r->compared = 0;
    if (type) check_type(r, id, d);
    if (storage) check_storage(r, id, d);
    if (code) check_code(r, id, d);
    if (d->kind == DCL_CASE && sdk_symbol(r->sdk, id, SDK_SYM_CASE_TAG)) {
        check(r, R_CASE, d, sdk_symbol(r->sdk, id, SDK_SYM_CASE_TAG), sym_enum_case(r->cx, d));
    }
    const char *opaque = sdk_symbol(r->sdk, id, SDK_SYM_OPAQUE_DESCRIPTOR);
    if (opaque) check(r, R_OPAQUE, d, opaque, sym_opaque_descriptor(r->cx, d, 0));
    if (d->kind == DCL_DEINIT) {
        check(r, R_DEINIT, d, sdk_symbol(r->sdk, id, SDK_SYM_DEINIT), entry(r, d, TL_ENTRY_DESTROY));
        check(r, R_DEINIT, d, sdk_symbol(r->sdk, id, SDK_SYM_DEALLOCATOR), entry(r, d, TL_ENTRY_DEALLOC));
    }
    const char *name = r->compared ? NULL : sdk_mangled(r->sdk, id);
    if (name) check(r, R_NAME, d, name, name_of(r->cx, d));
}

/* ---- The report ---- */

static int by_count(const void *a, const void *b) {
    const Cause *x = *(Cause *const *)a, *y = *(Cause *const *)b;
    if (x->wrong != y->wrong) return x->wrong ? -1 : 1;
    if (x->count != y->count) return x->count < y->count ? 1 : -1;
    return x->names != y->names ? (x->names < y->names ? 1 : -1) : strcmp(x->text, y->text);
}

static void report(Run *r) {
    Count all = {0};
    for (int i = 0; i < R_COUNT; i++) {
        const Count *c = &r->rows[i];
        printf("%-20s same %6u other %6u unknown %6u\n", row_names[i], c->same, c->other, c->unknown);
        all = (Count){all.same + c->same, all.other + c->other, all.unknown + c->unknown};
    }
    printf("%-20s same %6u other %6u unknown %6u\n", "all", all.same, all.other, all.unknown);
    CHECK(all.same > 0);
    if (!r->causes.count) return;
    qsort(r->causes.items, r->causes.count, sizeof *r->causes.items, by_count);
    const char *show = getenv("RAPIDC_SHOW");
    const uint32_t limit = show ? (uint32_t)strtoul(show, NULL, 10) : 25;
    uint32_t shown[2] = {0};
    for (uint32_t i = 0; i < r->causes.count; i++) {
        const Cause *c = r->causes.items[i];
        if (shown[c->wrong]++ >= limit) continue;
        printf("%s\t%u\t%u\t%s\t%s\t%s\t%s\n", c->wrong ? "other" : "unknown", c->count, c->names, c->text, c->module, c->want, c->got ? c->got : "");
    }
    printf("causes: %u of other, %u of unknown\n", shown[1], shown[0]);
}

static bool is_wanted(const char *list, const char *name) {
    const size_t n = strlen(name);
    if (!list) return true;
    for (const char *at = strstr(list, name); at; at = strstr(at + 1, name)) {
        if ((at == list || at[-1] == ' ') && (at[n] == 0 || at[n] == ' ')) return true;
    }
    return false;
}

int main(void) {
    const char *image = getenv("RAPIDC_SDK_IMAGE"), *list = getenv("RAPIDC_SDK_MODULES");
    if (!image) {
        puts("no RAPIDC_SDK_IMAGE: nothing is compared");
        return 0;
    }
    char err[256];
    Run r = {.list = getenv("RAPIDC_LIST"), .cx = one_test_cx("M"), .sdk = sdk_image_open(image, err, sizeof err)};
    ((OneOptions *)(uintptr_t)r.cx->options)->sdk_image_path = image;
    if (!CHECK(r.sdk && dcl_open_images(r.cx))) return check_done("image symbols");
    for (SdkDeclId id = 1; id <= sdk_decl_count(r.sdk); id++) {
        SdkDecl s;
        SdkModule m;
        if (!sdk_decl(r.sdk, id, &s) || !sdk_module(r.sdk, s.module, &m) || !is_wanted(list, m.name)) continue;
        r.module = m.name;
        check_decl(&r, id);
        if (id % 256 == 0) arena_reset(r.cx->scratch);
    }
    report(&r);
    sdk_image_close(r.sdk);
    dcl_close_images(r.cx->module);
    one_test_cx_free(r.cx);
    return check_done("image symbols");
}
