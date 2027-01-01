/*
 * test_scan.c: what caps_scan.c notes for one construct at a time. The declarations and types are made by hand, and
 * dcl.h answers from what is written next to each declaration. Every case names all capabilities it expects, so one too
 * many fails as well.
 *
 * caps_scan.c is included, with the names of the questions it asks changed to those of this file. So the test stays
 * what it is when the real answers are linked in.
 */
#define dcl_known fake_dcl_known
#define dcl_module_of fake_dcl_module_of
#define dcl_nominal fake_dcl_nominal
#define dcl_is_local fake_dcl_is_local
#define dcl_introduced fake_dcl_introduced
#define dcl_foreign fake_dcl_foreign
#define dcl_reach fake_dcl_reach
#define dcl_isolation fake_dcl_isolation
#define dcl_sig fake_dcl_sig
#define dcl_req_sig fake_dcl_req_sig
#define dcl_params fake_dcl_params
#define dcl_storage fake_dcl_storage
#define dcl_opaque_count fake_dcl_opaque_count
#define dcl_type fake_dcl_type
#define dcl_self_type fake_dcl_self_type
#define ty_superclass fake_ty_superclass
#define dcl_members fake_dcl_members
#define dcl_conformances fake_dcl_conformances
#define dcl_top_level fake_dcl_top_level
#define one_scan_caps tested_one_scan_caps

#include "../../../one/caps_scan.c"

#include "check.h"

/* ---- Declarations with their facts ---- */

typedef struct Fact {
    Dcl d;                             /* first */
    const Ty *type;
    const GenSig *sig;
    DclReach reach;
    DclIso iso;
    DclStorage storage;
    const DclParam *params;
    uint32_t param_count, introduced, opaque;
    DclList members;
    const DclConf *const *confs;
    uint32_t conf_count;
    bool foreign, no_sig, no_params, no_members, no_confs, no_storage;
} Fact;

static uint32_t next_id;
static Fact swift, concurrency, module, error_proto, actor_proto, optional, array, string, never, integer;
static Dcl *top_items[8];
static uint32_t top_count;

static Fact *fact(const Dcl *d) { return (Fact *)(uintptr_t)d; }

static Dcl *declare(Fact *f, DclKind kind, const char *name, const Fact *parent) {
    memset(f, 0, sizeof(*f));
    f->d = (Dcl){.kind = kind, .name = sv_from_cstr(name), .parent = parent ? &parent->d : NULL, .id = next_id++};
    f->storage = (DclStorage){.stored = true, .direct_here = true};
    return &f->d;
}
static Dcl *at_top(Fact *f, DclKind kind, const char *name) {
    return top_items[top_count++] = declare(f, kind, name, &module);
}

const Dcl *dcl_known(OneCx *cx, DclKnown which) {
    (void)cx;
    switch (which) {
    case DCL_K_ERROR: return &error_proto.d;
    case DCL_K_ACTOR: return &actor_proto.d;
    case DCL_K_OPTIONAL: return &optional.d;
    case DCL_K_ARRAY: return &array.d;
    case DCL_K_STRING: return &string.d;
    case DCL_K_NEVER: return &never.d;
    default: return NULL;
    }
}
const Dcl *dcl_module_of(const Dcl *d) { while (d->parent) d = d->parent; return d; }
const Dcl *dcl_nominal(OneCx *cx, const Dcl *d) {
    (void)cx;
    for (; d; d = d->parent)
        if (dcl_is_type(d) || d->kind == DCL_PROTOCOL) return d;
    return NULL;
}
bool dcl_is_local(const Dcl *d) { return d->parent && d->parent->kind == DCL_FUNC; }
uint32_t dcl_introduced(OneCx *cx, const Dcl *d) { (void)cx; return fact(d)->introduced; }
const struct SdkForeign *dcl_foreign(OneCx *cx, const Dcl *d) {
    (void)cx;
    return fact(d)->foreign ? (const struct SdkForeign *)(const void *)d : NULL;
}
DclReach dcl_reach(OneCx *cx, const Dcl *d) { (void)cx; return fact(d)->reach; }
DclIso dcl_isolation(OneCx *cx, const Dcl *d) { (void)cx; return fact(d)->iso; }
bool dcl_sig(OneCx *cx, const Dcl *d, const GenSig **out) {
    (void)cx;
    *out = fact(d)->sig;
    return !fact(d)->no_sig;
}
const GenSig *dcl_req_sig(OneCx *cx, const Dcl *proto) { (void)cx; (void)proto; return NULL; }
bool dcl_params(OneCx *cx, const Dcl *d, const DclParam **out, uint32_t *count) {
    (void)cx;
    *out = fact(d)->params;
    *count = fact(d)->param_count;
    return !fact(d)->no_params;
}
bool dcl_storage(OneCx *cx, const Dcl *d, DclStorage *out) {
    (void)cx;
    *out = fact(d)->storage;
    return !fact(d)->no_storage;
}
uint32_t dcl_opaque_count(OneCx *cx, const Dcl *owner) { (void)cx; return fact(owner)->opaque; }
const Ty *dcl_type(OneCx *cx, const Dcl *d) { (void)cx; return fact(d)->type; }
const Ty *dcl_self_type(OneCx *cx, const Dcl *d) { (void)cx; return fact(d)->type; }
const Ty *ty_superclass(OneCx *cx, const Ty *t, const GenSig *sig) { (void)cx; (void)t; (void)sig; return NULL; }
bool dcl_members(OneCx *cx, const Dcl *d, DclList *out) {
    (void)cx;
    *out = fact(d)->members;
    return !fact(d)->no_members;
}
bool dcl_conformances(OneCx *cx, const Dcl *d, const DclConf *const **out, uint32_t *count) {
    (void)cx;
    *out = fact(d)->confs;
    *count = fact(d)->conf_count;
    return !fact(d)->no_confs;
}
bool dcl_top_level(OneCx *cx, uint32_t file, DclList *out) {
    (void)cx; (void)file;
    *out = (DclList){(const Dcl *const *)top_items, top_count};
    return true;
}

/* ---- Types ---- */

static Ty int_type, void_type, plain;

static Ty *make(Ty *t, TyKind kind) {
    memset(t, 0, sizeof(*t));
    t->kind = kind;
    t->id = next_id++;
    return t;
}
static const Ty *nominal(Ty *t, Fact *f, const Ty *const *args, uint32_t count) {
    make(t, TY_NOMINAL)->as.nominal.decl = &f->d;
    t->as.nominal.args = args;
    t->as.nominal.arg_count = count;
    return f->type = t;
}
static Ty *function(Ty *t, const Ty *result) {
    make(t, TY_FUNC)->as.func.result = result;
    return t;
}

/* ---- One case ---- */

static OneCx *cx;
static TtFile *file;

static void start(void) {
    cx = one_test_cx("M");
    file = ONE_NEW(cx->arena, TtFile);
    next_id = 0;
    top_count = 0;
    declare(&swift, DCL_MODULE, "Swift", NULL);
    declare(&concurrency, DCL_MODULE, "_Concurrency", NULL);
    declare(&module, DCL_MODULE, "M", NULL);
    declare(&error_proto, DCL_PROTOCOL, "Error", &swift);
    declare(&actor_proto, DCL_PROTOCOL, "Actor", &concurrency);
    declare(&optional, DCL_ENUM, "Optional", &swift);
    declare(&array, DCL_STRUCT, "Array", &swift);
    declare(&string, DCL_STRUCT, "String", &swift);
    declare(&never, DCL_ENUM, "Never", &swift);
    declare(&integer, DCL_STRUCT, "Int", &swift);
    nominal(&int_type, &integer, NULL, 0);
    make(&void_type, TY_TUPLE);
    function(&plain, &void_type);
}

static void noted(char *out, size_t size) {
    out[0] = '\0';
    for (int c = 0; c < ONE_CAP_COUNT; c++) {
        if (!cx->cap_used[c]) continue;
        if (out[0]) strlcat(out, " ", size);
        strlcat(out, one_cap_name((OneCap)c), size);
    }
}

/* `want`: all capabilities, in the order of one_caps.def. `unknown`: a fact is missing, so the file is refused. */
static void finish(const char *what, const char *want, bool unknown) {
    bool ok = one_scan_caps(cx, file);
    char got[1024];
    noted(got, sizeof(got));
    bool refused = cx->refusals.count && cx->refusals.items[0].why == ONE_WHY_UNKNOWN;
    if (!check_that(!strcmp(got, want) && ok != unknown && refused == unknown, __FILE__, __LINE__, what)) {
        printf("FAIL %s\n     want %s%s\n     got  %s%s%s\n", what, want, unknown ? " and a refusal" : "", got,
               cx->refusals.count ? ", refused: " : "", cx->refusals.count ? cx->refusals.items[0].text : "");
    }
    one_test_cx_free(cx);
}

static TtExpr *expr(TtExprKind kind, const Ty *type) {
    TtExpr *e = ONE_NEW(cx->arena, TtExpr);
    e->kind = kind;
    e->ty = type;
    return e;
}
static TtStmt *stmt(TtStmtKind kind) {
    TtStmt *s = ONE_NEW(cx->arena, TtStmt);
    s->kind = kind;
    return s;
}
/* A function `f` whose body is the one statement. */
static TtBody *body_with(const TtStmt *only) {
    static Fact f;
    static Ty type;
    static const TtStmt *items[1];
    at_top(&f, DCL_FUNC, "f");
    f.type = function(&type, &void_type);
    items[0] = only;
    TtBody *b = ONE_NEW(cx->arena, TtBody);
    b->decl = &f.d;
    b->type = &type;
    b->stmts = (TtStmt *const *)(uintptr_t)items;
    b->stmt_count = 1;
    *ONE_PUSH(cx->arena, &file->bodies) = b;
    return b;
}
static void body_of(TtExpr *e) {
    TtStmt *s = stmt(TT_S_EXPR);
    s->as.expr = e;
    body_with(s);
}

static void of_type(const char *what, const Ty *type, const char *want) {
    body_of(expr(TT_E_PLACEHOLDER, type));
    finish(what, want, false);
}

/* ---- Types ---- */

static void test_types(void) {
    static Fact own;
    static Ty t, inner;
    static const Ty *args[1];
    start(); of_type("Int", &int_type, "base");
    start(); of_type("Never", nominal(&t, &never, NULL, 0), "base");
    args[0] = &int_type;
    start(); of_type("Int?", nominal(&t, &optional, args, 1), "base optionals");
    start(); of_type("[Int]", nominal(&t, &array, args, 1), "base collections");
    start(); of_type("String", nominal(&t, &string, NULL, 0), "base strings");
    start(); declare(&own, DCL_ENUM, "E", &module); of_type("enum", nominal(&t, &own, NULL, 0), "base enums");
    start(); declare(&own, DCL_CLASS, "C", &module); of_type("class", nominal(&t, &own, NULL, 0), "base classes");
    start(); declare(&own, DCL_ACTOR, "A", &module); of_type("actor", nominal(&t, &own, NULL, 0), "base actors");
    start(); declare(&own, DCL_STRUCT, "G", &module); of_type("G<Int>", nominal(&t, &own, args, 1), "base generic-types");
    start(); declare(&own, DCL_STRUCT, "R", &swift)->flags = DCL_F_RESILIENT;
    of_type("resilient struct", nominal(&t, &own, NULL, 0), "base library");
    start(); declare(&own, DCL_STRUCT, "N", &module)->flags = DCL_F_NONCOPYABLE;
    of_type("noncopyable", nominal(&t, &own, NULL, 0), "base ownership");
    start(); declare(&own, DCL_CLASS, "O", &swift); own.foreign = true;
    of_type("foreign class", nominal(&t, &own, NULL, 0), "base objc-calls");
    start(); declare(&own, DCL_STRUCT, "S", &swift); own.foreign = true;
    of_type("C struct", nominal(&t, &own, NULL, 0), "base c-interop");
    start(); declare(&own, DCL_STRUCT, "Task", &concurrency);
    of_type("task", nominal(&t, &own, args, 1), "base generic-types structured");
    start(); declare(&own, DCL_STRUCT, "New", &swift); own.introduced = 27u << 16;
    of_type("newer type", nominal(&t, &own, NULL, 0), "base availability");

    static TyElem elems[2];
    elems[0].type = elems[1].type = &int_type;
    start(); make(&t, TY_TUPLE); t.as.tuple.elems = elems; t.as.tuple.count = 2; of_type("(Int, Int)", &t, "base tuples");
    start(); of_type("() -> ()", function(&t, &void_type), "base closures");
    start(); function(&t, &void_type)->as.func.rep = TY_REP_BLOCK; of_type("block", &t, "base closures objc-calls");
    start(); function(&t, &void_type)->as.func.rep = TY_REP_C; of_type("C function", &t, "base closures c-interop");

    static const Dcl *protos[1];
    start(); protos[0] = &error_proto.d;
    make(&inner, TY_EXIST); inner.as.exist.protos = protos; inner.as.exist.proto_count = 1;
    of_type("any Error", &inner, "base errors");
    start(); function(&t, &void_type)->as.func.thrown = &inner; make(&inner, TY_EXIST);
    inner.as.exist.protos = protos; inner.as.exist.proto_count = 1;
    of_type("() throws -> ()", &t, "base closures errors");
    start(); nominal(&inner, &integer, NULL, 0); function(&t, &void_type)->as.func.thrown = &inner;
    of_type("() throws(E) -> ()", &t, "base closures errors typed-throws");
    start(); function(&t, &void_type)->as.func.async = true; t.as.func.iso = TY_ISO_ERASED;
    of_type("@isolated(any) () async -> ()", &t, "base closures async isolation");
    start(); make(&t, TY_EXIST); of_type("Any", &t, "base existentials");
    start(); make(&t, TY_EXIST)->as.exist.any_object = true; of_type("AnyObject", &t, "base classes existentials");
    start(); declare(&own, DCL_PROTOCOL, "P", &module); protos[0] = &own.d;
    make(&t, TY_EXIST); t.as.exist.protos = protos; t.as.exist.proto_count = 1;
    of_type("any P", &t, "base protocols existentials");
    start(); make(&t, TY_PACK_EXPANSION)->as.inner = &int_type; of_type("repeat", &t, "base packs");
    start(); make(&t, TY_OPAQUE); of_type("some", &t, "base opaque");
}

/* ---- Declarations ---- */

static void test_declarations(void) {
    static Fact own, member;
    static Ty t, u;
    static const Dcl *members[1];
    static TyParam param;
    static DclParam named;
    static GenParam params[1];
    static GenSig sig;
    sig = (GenSig){.params = params, .param_count = 1};
    params[0] = (GenParam){0};

    start(); finish("empty file", "base", false);
    start(); at_top(&own, DCL_FUNC, "f"); own.type = &plain; finish("function", "base", false);
    start(); at_top(&own, DCL_FUNC, "f"); own.type = &plain; own.sig = &sig; finish("generic function", "base generic-funcs", false);
    start(); at_top(&own, DCL_FUNC, "f"); own.type = &plain; own.opaque = 1; finish("some result", "base opaque", false);
    start(); at_top(&own, DCL_FUNC, "f")->flags = DCL_F_INLINABLE; own.type = &plain; finish("inlinable", "base library", false);
    start(); at_top(&own, DCL_FUNC, "f"); own.type = &plain; own.iso.kind = DCL_ISO_GLOBAL_ACTOR;
    finish("global actor", "base isolation", false);
    start(); at_top(&own, DCL_FUNC, "f"); own.type = function(&t, &void_type);
    param = (TyParam){.type = &int_type, .own = TY_OWN_INOUT}; t.as.func.params = &param; t.as.func.param_count = 1;
    finish("inout", "base accessors", false);
    start(); at_top(&own, DCL_FUNC, "f"); own.type = &plain;
    named = (DclParam){.type = &int_type, .builder = &integer.d}; own.params = &named; own.param_count = 1;
    finish("builder parameter", "base builders", false);
    start(); at_top(&own, DCL_VAR, "g"); own.type = &int_type; finish("global", "base globals", false);

    start(); at_top(&own, DCL_STRUCT, "S"); nominal(&t, &own, NULL, 0); finish("struct", "base", false);
    start(); at_top(&own, DCL_STRUCT, "S"); nominal(&t, &own, NULL, 0); own.sig = &sig; finish("generic struct", "base generic-types", false);
    start(); at_top(&own, DCL_CLASS, "C")->flags = DCL_F_OBJC; nominal(&t, &own, NULL, 0); finish("@objc class", "base classes objc-classes", false);
    start(); at_top(&own, DCL_PROTOCOL, "P"); make(&t, TY_PARAM); own.type = &t; finish("protocol", "base protocols", false);
    start(); at_top(&own, DCL_MACRO, "m"); finish("macro", "base macros", false);

    struct { const char *what; DclKind kind; uint32_t flags; bool computed, observed, weak; const char *want; } rows[] = {
        {"stored property", DCL_VAR, 0, false, false, false, "base"},
        {"computed property", DCL_VAR, 0, true, false, false, "base accessors"},
        {"observed property", DCL_VAR, 0, false, true, false, "base accessors"},
        {"lazy property", DCL_VAR, DCL_F_LAZY, false, false, false, "base accessors"},
        {"weak property", DCL_VAR, 0, false, false, true, "base classes"},
        {"static property", DCL_VAR, DCL_F_STATIC, false, false, false, "base globals"},
        {"mutating method", DCL_FUNC, DCL_F_MUTATING, false, false, false, "base accessors"},
        {"consuming method", DCL_FUNC, DCL_F_CONSUMING, false, false, false, "base ownership"},
        {"@objc method", DCL_FUNC, DCL_F_OBJC, false, false, false, "base objc-classes"},
        {"async method", DCL_FUNC, DCL_F_ASYNC, false, false, false, "base async"},
        {"throwing method", DCL_FUNC, DCL_F_THROWS, false, false, false, "base errors"},
        {"deinit", DCL_DEINIT, 0, false, false, false, "base"},
    };
    for (size_t i = 0; i < sizeof(rows) / sizeof(*rows); i++) {
        start(); at_top(&own, DCL_STRUCT, "S"); nominal(&t, &own, NULL, 0);
        members[0] = declare(&member, rows[i].kind, "m", &own);
        member.d.flags = rows[i].flags;
        member.type = rows[i].kind == DCL_VAR ? &int_type : function(&u, &void_type);
        member.storage.stored = !rows[i].computed;
        member.storage.observed = rows[i].observed;
        member.storage.is_ref = rows[i].weak;
        own.members = (DclList){members, 1};
        finish(rows[i].what, rows[i].want, false);
    }
    start(); at_top(&own, DCL_STRUCT, "S"); nominal(&t, &own, NULL, 0);
    members[0] = declare(&member, DCL_SUBSCRIPT, "subscript", &own); member.type = function(&u, &int_type);
    named = (DclParam){.label = sv_from_cstr("dynamicMember"), .type = &int_type}; member.params = &named; member.param_count = 1;
    own.members = (DclList){members, 1};
    finish("dynamic member", "base accessors dynamic-members", false);
}

static void test_conformances(void) {
    static Fact own, proto;
    static Ty t;
    static DclConf conf;
    static const DclConf *confs[1] = {&conf};
    struct { const char *what; bool marker, derived, conditional, elsewhere; DclIsoKind iso; const char *want; bool unknown; } rows[] = {
        {"conformance", false, false, false, false, DCL_ISO_NONE, "base protocols", false},
        {"derived", false, true, false, false, DCL_ISO_NONE, "base protocols derived", false},
        {"conditional", false, false, true, false, DCL_ISO_NONE, "base protocols generic-types", false},
        {"isolated", false, false, false, false, DCL_ISO_GLOBAL_ACTOR, "base protocols isolation", false},
        {"isolation not known", false, false, false, false, DCL_ISO_UNKNOWN, "base protocols", true},
        {"marker", true, false, false, false, DCL_ISO_NONE, "base", false},
        {"stated in another file", false, false, false, true, DCL_ISO_NONE, "base", false},
    };
    for (size_t i = 0; i < sizeof(rows) / sizeof(*rows); i++) {
        start();
        at_top(&own, DCL_STRUCT, "S");
        nominal(&t, &own, NULL, 0);
        declare(&proto, DCL_PROTOCOL, "P", &swift)->flags = rows[i].marker ? DCL_F_MARKER : 0;
        static Fact where;
        declare(&where, DCL_EXTENSION, "", &module)->file = rows[i].elsewhere;
        conf = (DclConf){.type = &own.d, .proto = &proto.d, .where = &where.d, .derived = rows[i].derived,
                         .conditional = rows[i].conditional, .iso = {.kind = rows[i].iso}};
        own.confs = confs;
        own.conf_count = 1;
        finish(rows[i].what, rows[i].want, rows[i].unknown);
    }
}

/* ---- Uses ---- */

static void test_uses(void) {
    static Fact used;
    static Ty t;
    static const char *const reach_wants[] = {
        [DCL_HERE] = "base", [DCL_SIBLING] = "base", [DCL_EXTERNAL] = "base", [DCL_CLIENT] = "base client-bodies",
        [DCL_BACK_DEPLOY] = "base availability", [DCL_OBJC] = "base objc-calls", [DCL_C] = "base c-interop",
        [DCL_INLINE_C] = "base inline-c", [DCL_NOWHERE] = "base", [DCL_REACH_UNKNOWN] = "base",
    };
    static const char *const dispatch_wants[] = {
        [TT_DIRECT] = "base", [TT_CLASS] = "base classes", [TT_SUPER] = "base classes", [TT_WITNESS] = "base protocols",
        [TT_OBJC] = "base objc-calls", [TT_OBJC_SUPER] = "base objc-calls", [TT_VALUE] = "base closures",
    };
    for (int reach = DCL_HERE; reach <= DCL_REACH_UNKNOWN; reach++) {
        start();
        declare(&used, DCL_FUNC, "g", &swift);
        used.type = function(&t, &void_type);
        used.reach = (DclReach)reach;
        TtExpr *call = expr(TT_E_CALL, &void_type);
        call->as.call.callee.decl = &used.d;
        call->as.call.func_type = &t;
        body_of(call);
        finish("reach", reach_wants[reach], reach >= DCL_NOWHERE);
    }
    for (int dispatch = TT_DIRECT; dispatch <= TT_VALUE; dispatch++) {
        start();
        declare(&used, DCL_FUNC, "g", &swift);
        used.type = function(&t, &void_type);
        TtExpr *call = expr(TT_E_CALL, &void_type);
        call->as.call.callee = (TtRef){.decl = &used.d, .dispatch = (TtDispatch)dispatch};
        call->as.call.func_type = &t;
        body_of(call);
        finish("dispatch", dispatch_wants[dispatch], false);
    }
    start(); declare(&used, DCL_FUNC, "run", &concurrency); used.type = function(&t, &void_type);
    TtExpr *e = expr(TT_E_CALL, &void_type); e->as.call.callee.decl = &used.d; e->as.call.func_type = &t;
    body_of(e); finish("task library", "base structured", false);
    start(); declare(&used, DCL_FUNC, "buildBlock", &integer)->flags = DCL_F_STATIC; used.type = function(&t, &void_type);
    e = expr(TT_E_CALL, &void_type); e->as.call.callee.decl = &used.d; e->as.call.func_type = &t;
    body_of(e); finish("builder", "base builders", false);
    start(); declare(&used, DCL_FUNC, "g", &swift); used.type = function(&t, &void_type);
    e = expr(TT_E_CALL, &void_type); e->as.call.callee.decl = &used.d; e->as.call.func_type = &t;
    e->as.call.hop = (TtHop){.needed = true, .to = {.kind = DCL_ISO_SELF}};
    body_of(e); finish("hop to an actor", "base isolation actors", false);
    static const Ty *args[1] = {&int_type};
    start(); declare(&used, DCL_STRUCT, "G", &module); nominal(&t, &used, args, 1);
    e = expr(TT_E_CALL, &t); e->as.call.callee.decl = &used.d; body_of(e);
    finish("generic type met as a declaration first", "base generic-types", false);
    start(); declare(&used, DCL_VAR, "count", &array); used.type = &int_type;
    e = expr(TT_E_MEMBER, &int_type); e->as.ref.decl = &used.d; body_of(e);
    finish("property through its accessor", "base accessors", false);
    start(); declare(&used, DCL_VAR, "n", &integer); used.type = &int_type;
    e = expr(TT_E_MEMBER, &int_type); e->as.ref = (TtRef){.decl = &used.d, .direct_storage = true}; body_of(e);
    finish("property touched directly", "base", false);
}

/* Each node brings the capability of tt_nodes.def, also deep inside others; here through a few that nest. */
static void test_nodes(void) {
    start();
    TtStmt *loop = stmt(TT_S_FOR_IN);
    static TtPat any;
    any = (TtPat){.kind = TT_P_ANY, .ty = &int_type};
    loop->as.for_in.pat = &any;
    loop->as.for_in.make_iterator = expr(TT_E_PLACEHOLDER, &int_type);
    loop->as.for_in.next = expr(TT_E_PLACEHOLDER, &int_type);
    loop->as.for_in.is_async = true;
    body_with(loop);
    finish("for await", "base control structured", false);

    start();
    TtExpr *closure = expr(TT_E_CLOSURE, &plain);
    TtBody *inside = closure->as.closure = ONE_NEW(cx->arena, TtBody);
    TtStmt *fail = stmt(TT_S_THROW);
    fail->as.expr = expr(TT_E_CONSUME, &int_type);
    fail->as.expr->as.unary = expr(TT_E_PLACEHOLDER, &int_type);
    static TtStmt *items[1];
    items[0] = fail;
    inside->type = &plain;
    inside->stmts = items;
    inside->stmt_count = 1;
    body_of(closure);
    finish("throw consume x, in a closure", "base closures errors ownership", false);

    start();
    TtBody *refused = body_with(fail = stmt(TT_S_THROW));
    fail->as.expr = expr(TT_E_PLACEHOLDER, &int_type);
    refused->refused = true;
    finish("refused body", "base", false);

    static const struct { TtConvKind how; const char *want; } conversions[] = {
        {TT_C_WRAP, "base optionals"}, {TT_C_UPCAST, "base classes"}, {TT_C_ERASE, "base existentials"},
        {TT_C_FUNC, "base closures"}, {TT_C_COLLECTION, "base collections"}, {TT_C_BRIDGE_TO_OBJC, "base objc-calls"},
        {TT_C_PTR_TO_PTR, "base c-interop"}, {TT_C_TO_OPAQUE, "base opaque"}, {TT_C_ERROR, "base errors"},
        {TT_C_DOUBLE_CGFLOAT, "base"},
    };
    for (size_t i = 0; i < sizeof(conversions) / sizeof(*conversions); i++) {
        start();
        TtExpr *e = expr(TT_E_CONVERT, &int_type);
        e->as.convert.how = conversions[i].how;
        e->as.convert.expr = expr(TT_E_PLACEHOLDER, &int_type);
        body_of(e);
        finish("conversion", conversions[i].want, false);
    }
}

/* What is not known is refused, whatever else the file needs. */
static void test_unknown(void) {
    static Fact own;
    static Ty t;
    start(); at_top(&own, DCL_FUNC, "f"); own.type = &plain; own.no_sig = true; finish("no signature", "base", true);
    start(); at_top(&own, DCL_FUNC, "f"); own.type = &plain; own.no_params = true; finish("no parameters", "base", true);
    start(); at_top(&own, DCL_FUNC, "f"); finish("no type", "base", true);
    start(); at_top(&own, DCL_FUNC, "f"); own.type = &plain; own.iso.kind = DCL_ISO_UNKNOWN; finish("no isolation", "base", true);
    start(); at_top(&own, DCL_VAR, "g"); own.type = &int_type; own.no_storage = true; finish("no storage", "base", true);
    start(); at_top(&own, DCL_STRUCT, "S"); nominal(&t, &own, NULL, 0); own.no_members = true; finish("no members", "base", true);
    start(); at_top(&own, DCL_STRUCT, "S"); nominal(&t, &own, NULL, 0); own.no_confs = true; finish("no conformances", "base", true);
}

/* A closed capability is refused once, however often it occurs. */
static void test_closed(void) {
    static Fact own, second;
    static Ty t, u;
    start();
    at_top(&own, DCL_ENUM, "E");
    nominal(&t, &own, NULL, 0);
    at_top(&second, DCL_ENUM, "F");
    nominal(&u, &second, NULL, 0);
    cx->cap_open[ONE_CAP_ENUMS] = 0;
    bool ok = one_scan_caps(cx, file);
    CHECK(!ok && cx->refusals.count == 1);
    CHECK(cx->refusals.items[0].cap == ONE_CAP_ENUMS && cx->refusals.items[0].why == ONE_WHY_CLOSED);
    one_test_cx_free(cx);
}

int main(void) {
    test_types();
    test_declarations();
    test_conformances();
    test_uses();
    test_nodes();
    test_unknown();
    test_closed();
    return check_done("capability scan");
}
