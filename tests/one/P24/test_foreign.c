/*
 * test_foreign.c: lowers the typed trees in tests/one/P24/tt, the functions they ask for and the entry points for
 * Objective-C, and compares the IR with the .ir file beside each. Every function has to pass the verifier, which counts
 * each value's owners on every path, before and after the initialization pass.
 *
 *     test_foreign [--print] [file.tt ...]      from the top of the repository; --print shows the IR instead of comparing
 *     test_foreign --damage ROUNDS [SEED]       lowers trees with random damage: whatever is left must not crash
 *     test_foreign --many COUNT                 the time for COUNT functions of five calls each
 *
 * library.swift stands for a header. What only a header says, selectors and where the error pointer is, is in `facts`.
 */
#if !__has_include("../../../one/lw_reabstract.c") || !__has_include("sdk_image.h")
#include <stdio.h>
int main(void) { return puts("P24: the tests wait for lw_reabstract.c and sdk_image.h") < 0; }
#else

#include "lw_foreign.h"
#include "one_abi.h"
#include "rq.h"
#include "sdk_image.h"
#include "sym.h"

/* Two files (without.txt) are part of this program, with other names for the functions that the test replaces. */
DclReach reach_of_source(OneCx *cx, const Dcl *d);
const struct SdkForeign *foreign_of_source(OneCx *cx, const Dcl *d);
bool swift_conv_func(LwFn *f, const TtExpr *e, LwWant want, LwVal *out);
#define dcl_reach reach_of_source
#define dcl_foreign foreign_of_source
#include "../../../one/dcl_known.c"
#undef dcl_reach
#undef dcl_foreign
#define lw_conv_func swift_conv_func
#include "../../../one/lw_reabstract.c"
#undef lw_conv_func

#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- What the header says ---- */

typedef struct Fact { const char *type, *name, *label; SdkForeign is; } Fact;
#define METHOD(sel, enc, ...) {.kind = SDK_FOREIGN_OBJC_METHOD, .selector = sel, .encoding = enc, __VA_ARGS__}
static const Fact facts[] = {
    {"PObj", "init", "name", METHOD("initWithName:", "@", .flags = 0)},
    {"PObj", "init", "number", METHOD("initWithNumber:", "@", .flags = 0)},
    {"PObj", "init", "tag", METHOD("objWithTag:", "@", .flags = SDK_FOREIGN_FACTORY)},
    {"PObj", "load", NULL, METHOD("loadFrom:error:", "@32@0:8@16^@24", .flags = SDK_FOREIGN_ERROR_PARAM, .error_param = 1)},
    {"PObj", "save", NULL, METHOD("saveTo:error:", "B32@0:8@16^@24", .flags = SDK_FOREIGN_ERROR_PARAM, .error_param = 1)},
    {"PObj", "fetch", NULL, METHOD("fetch:completion:", "v32@0:8q16@?24", .flags = SDK_FOREIGN_ASYNC_OF_HANDLER, .handler_param = 1)},
    {"PObj", "ping", NULL, METHOD("pingWithCompletion:", "v24@0:8@?16", .flags = SDK_FOREIGN_ASYNC_OF_HANDLER)},
    {"PObj", "ask", NULL, METHOD("askWithCompletion:", "v24@0:8@?16", .flags = SDK_FOREIGN_ASYNC_OF_HANDLER)},
    {"PObj", "newChild", NULL, METHOD("newChild", "@", .flags = SDK_FOREIGN_RETAINED)},
    {"PObj", "setTitle", NULL, METHOD("setTitle:", "v", .flags = 0)},
    {"PObj", "setNames", NULL, METHOD("setNames:", "v", .flags = 0)},
    {"PObj", "turn", NULL, METHOD("turn:", "v", .flags = 0)},
    {"PObj", "take", NULL, METHOD("take:", "v", .flags = 0)},
    {"PObj", "run", NULL, METHOD("run:", "v", .flags = 0)},
    {"PObj", "each", NULL, METHOD("each:", "v", .flags = 0)},
    {"PObj", "pair", NULL, METHOD("pair:with:", "q", .flags = 0)},
    {"PObj", "maybeRun", NULL, METHOD("maybeRun:", "v", .flags = 0)},
    {"PObj", "nest", NULL, METHOD("nest:", "v", .flags = 0)},
    {"PObj", "lines", NULL, METHOD("lines:", "v", .flags = 0)},
    {"PObj", "report", NULL, METHOD("report:", "v", .flags = 0)},
    {"PObj", "kind", NULL, METHOD("kind:", "#", .flags = 0)},
    {"PObj", "find", NULL, METHOD("find:error:", "@32@0:8@16^@24", .flags = SDK_FOREIGN_ERROR_PARAM, .error_param = 1)},
    {"PObj", "child", NULL, METHOD("child:error:", "@32@0:8@16^@24", .flags = SDK_FOREIGN_ERROR_PARAM, .error_param = 1)},
    {"PObj", "check", NULL, METHOD("check:error:", "B32@0:8@16^@24", .flags = SDK_FOREIGN_ERROR_PARAM, .error_param = 1)},
    {"PObj", "dark", NULL, METHOD("dark:error:", NULL, .flags = SDK_FOREIGN_ERROR_PARAM, .error_param = 1)},
    {"PObj", "fetchPair", NULL, METHOD("fetchPair:completion:", "v32@0:8q16@?24", .flags = SDK_FOREIGN_ASYNC_OF_HANDLER, .handler_param = 1)},
    {"PObj", "fetchMaybe", NULL, METHOD("fetchMaybeWithCompletion:", "v24@0:8@?16", .flags = SDK_FOREIGN_ASYNC_OF_HANDLER)},
    {"PObj", "fetchObject", NULL, METHOD("fetchObjectWithCompletion:", "v24@0:8@?16", .flags = SDK_FOREIGN_ASYNC_OF_HANDLER)},
    {"PDel", "maybe", NULL, METHOD("maybe:", "q", .flags = SDK_FOREIGN_OPTIONAL_REQ)},
    {"PDel", "quiet", NULL, METHOD("quiet", "v", .flags = SDK_FOREIGN_OPTIONAL_REQ)},
};

static bool in_header(const Dcl *d) {
    const Dcl *type = d->parent, *module = dcl_module_of(d);
    if (module == d || (type && type->kind == DCL_EXTENSION)) return false;
    if (sv_eq_cstr(module->name, "Probe")) return true;
    const Dcl *cls = d->kind == DCL_CLASS ? d : type;
    return cls && (sv_eq_cstr(cls->name, "NSObject") || sv_eq_cstr(cls->name, "NSError") ||
                   sv_eq_cstr(cls->name, "NSString") || sv_eq_cstr(cls->name, "NSArray") || sv_eq_cstr(cls->name, "NSData"));
}

static bool is_named(OneCx *cx, const Dcl *d, const Fact *fact) {
    const DclParam *params;
    uint32_t count;
    if (!sv_eq_cstr(d->parent->name, fact->type) || !sv_eq_cstr(d->name, fact->name)) return false;
    return !fact->label || (dcl_params(cx, d, &params, &count) && count && sv_eq_cstr(params[0].label, fact->label));
}

static SdkForeign general_fact(OneCx *cx, const Dcl *d) {
    const char *name = one_printf(cx->arena, "%.*s", (int)d->name.len, d->name.ptr);
    if (d->kind == DCL_CLASS || d->kind == DCL_PROTOCOL) return (SdkForeign){.kind = SDK_FOREIGN_OBJC_CLASS, .c_name = name};
    if (d->parent->kind == DCL_MODULE) {
        return (SdkForeign){.kind = d->kind == DCL_VAR ? SDK_FOREIGN_GLOBAL : SDK_FOREIGN_FUNCTION, .c_name = name};
    }
    return (SdkForeign){.kind = d->kind == DCL_VAR ? SDK_FOREIGN_OBJC_PROPERTY : SDK_FOREIGN_OBJC_METHOD, .c_name = name,
                        .selector = name, .setter = one_printf(cx->arena, "set%c%s:", name[0] - 32, name + 1),
                        .encoding = "?"};
}

const struct SdkForeign *dcl_foreign(OneCx *cx, const Dcl *d) {
    if (!in_header(d)) return foreign_of_source(cx, d);
    for (size_t i = 0; i < sizeof facts / sizeof *facts; i++) if (is_named(cx, d, &facts[i])) return &facts[i].is;
    SdkForeign *made = ONE_NEW(cx->arena, SdkForeign);
    *made = general_fact(cx, d);
    return made;
}

DclReach dcl_reach(OneCx *cx, const Dcl *d) {
    const Dcl *entity = d->kind == DCL_ACCESSOR ? d->parent : d;
    if (!in_header(entity)) return reach_of_source(cx, d);
    return entity->parent->kind == DCL_MODULE && entity->kind != DCL_CLASS && entity->kind != DCL_PROTOCOL ? DCL_C : DCL_OBJC;
}

/* ---- The hook that lw_reabstract.c does not have yet ---- */

bool lw_conv_func(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *inner = e->as.convert.expr;
    if (inner->ty->as.func.rep == e->ty->as.func.rep) return swift_conv_func(f, e, want, out);
    if (!lw_expr(f, inner, lw_want(LW_ANY), out)) return false;
    *out = lw_function_as(f, *out, lw_type(f, e->ty));
    *out = lw_finish(f, *out, want);
    return out->v != NULL;
}

/* ---- Running ---- */

#define PRELUDE "tests/one/prelude.swift"
#define LIBRARY "tests/one/P24/library.swift"

static char *read_whole(Arena *arena, const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    ONE_VEC(char) bytes = {0};
    int c;
    while ((c = getc(file)) != EOF) *ONE_PUSH(arena, &bytes) = (char)c;
    *ONE_PUSH(arena, &bytes) = '\0';
    fclose(file);
    return bytes.items;
}

/* The bodies of library functions without a symbol are for others to make; they are not in this library. */
static bool is_library_body(const OneRefusal *r) {
    return r->cap == ONE_CAP_CLIENT_BODIES ||
           (r->text && (strstr(r->text, "tq_check_body") || !strncmp(r->text, "the body of ", 12)));
}

static void print_refusals(const OneCx *cx, uint32_t mark, OneText *out) {
    for (uint32_t i = mark; i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        if (is_library_body(r)) continue;
        one_text(out, "// refused: %s, %s: %s\n", one_why_name(r->why), one_cap_name(r->cap), r->text ? r->text : "");
    }
}

/* ---- Bodies without a node ---- */

typedef enum Use { ACCESS, READ, WRITE, OPTIONAL, VALUE } Use;
static const struct { const char *func; Use use; const char *type, *name; DclAcc acc; } direct[] = {
    {"getLabel", ACCESS, "PObj", "label", DCL_GET}, {"setLabel", ACCESS, "PObj", "label", DCL_SET},
    {"readConstant", READ, NULL, "PName", DCL_GET}, {"readGlobal", READ, NULL, "PGlobal", DCL_GET},
    {"writeGlobal", WRITE, NULL, "PGlobal", DCL_SET}, {"optionalMethod", OPTIONAL, "PDel", "maybe(_:)", DCL_GET},
    {"optionalVoid", OPTIONAL, "PDel", "quiet()", DCL_GET}, {"optionalProperty", OPTIONAL, "PDel", "name", DCL_GET},
    {"methodValue", VALUE, "PObj", "setTitle(_:)", DCL_GET}, {"throwingValue", VALUE, "PObj", "save(to:)", DCL_GET},
    {"asyncValue", VALUE, "PObj", "ask()", DCL_GET}, {"functionValue", VALUE, NULL, "PMake(_:)", DCL_GET},
};

/* What an OPEN node around the use does: the type inside the protocol value takes the place of Self. */
static bool open_self(LwFn *f, LwVal *self, TtRef *ref) {
    const Dcl *proto = dcl_nominal(f->cx, ref->decl);
    const GenSig *sig;
    const Conf *conf;
    if (proto->kind != DCL_PROTOCOL) return true;
    const Ty *opened = ty_opened(f->cx, irb_new_opened(&f->b), self->v->ty);
    if (!dcl_sig(f->cx, ref->decl, &sig) || ty_conforms(f->cx, opened, proto, f->sig, &conf) != TY_YES) return false;
    *self = lw_plain(lw_one(f, IR_OPEN_EXISTENTIAL_REF_OP, &self->v, 1, (IrAttrs){.ty = opened}));
    ref->subs = ty_substs_with(f->cx, sig, &opened, &conf);
    return ref->subs != NULL;
}

static bool write_body(LwFn *f, const Dcl *func, size_t i) {
    const Dcl *d = dcl_find(f->cx, "Probe", direct[i].type, direct[i].name, NULL);
    if (!d) return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_BASE, func->loc, "the library lacks what `%s` uses", direct[i].func);
    if (direct[i].use != READ && direct[i].use != WRITE && d->kind == DCL_VAR) d = dcl_accessor(f->cx, d, direct[i].acc);
    const Ty *result = dcl_type(f->cx, func)->as.func.result;
    TtRef ref = {.decl = d, .dispatch = direct[i].type ? TT_OBJC : TT_DIRECT};
    LwVal args[2], v = lw_plain(NULL);
    const uint32_t count = f->func->sig->param_count;
    for (uint32_t k = 0; k < count; k++) args[k] = lw_param(f, k);
    bool ok = false;
    switch (direct[i].use) {
    case ACCESS:
        ok = lw_apply_foreign(f, &(LwForeignCall){.ref = &ref, .result = result}, args, count, lw_want(LW_OWNED), &v);
        break;
    case READ: ok = lw_c_global_read(f, d, lw_want(LW_OWNED), &v); break;
    case WRITE: ok = lw_c_global_write(f, d, args[0]); break;
    case VALUE:
        ok = lw_foreign_value(f, &ref, count ? args[0] : lw_plain(NULL), result, lw_want(LW_OWNED), &v);
        break;
    case OPTIONAL: ok = open_self(f, &args[0], &ref) && lw_optional_member(f, &ref, args[0], result, lw_want(LW_OWNED), &v); break;
    }
    return ok && lw_return(f, v);
}

static void write_direct(IrModule *m, const Dcl *func) {
    for (size_t i = 0; i < sizeof direct / sizeof *direct; i++) {
        if (func->kind != DCL_FUNC || !sv_eq_cstr(func->name, direct[i].func)) continue;
        const TlFuncRef ref = {.decl = func};
        const char *symbol = sym_func(m->cx, ref);
        const IrSig *sig = tl_sig_of(m->cx, ref);
        LwFn *f = symbol && sig ? lw_begin(m, ir_func(m, symbol, IR_HIDDEN, sig, func), func->loc) : NULL;
        if (f) { write_body(f, func, i); lw_end(f); }
    }
}

static void ask(OneCx *cx, const Dcl *d) {
    rq_objc_thunk(cx, (TlFuncRef){.decl = d, .entry = TL_ENTRY_OBJC, .foreign = true}, d->loc);
}

/* Entry points of a class or extension that the file declares. */
static void ask_for_thunks(OneCx *cx, const Dcl *type) {
    DclList members;
    if (!dcl_is_type(type) || !dcl_members(cx, type, &members)) return;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        if (!dcl_has_attr(dcl_attrs(d), "@objc")) continue;
        if (d->kind == DCL_VAR) {
            const Dcl *get = dcl_accessor(cx, d, DCL_GET), *set = dcl_accessor(cx, d, DCL_SET);
            if (get) ask(cx, get);
            if (set) ask(cx, set);
        } else if (d->kind == DCL_FUNC || d->kind == DCL_INIT) ask(cx, d);
    }
}

static bool quiet;                                           /* damaged trees are refused all the time */

static bool check(IrModule *m, OneText *out) {
    bool ok = true;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        IrFunc *f = m->funcs.items[i];
        if (f->is_declaration || f->refused || f->stage != IR_RAW) continue;
        ir_print_func(out, f);
        const uint32_t mark = one_mark(m->cx);
        if (ir_verify_func(m, f) && ir_init_pass(m, f) && ir_verify_func(m, f)) continue;
        ok = false;
        if (quiet) continue;
        fprintf(stderr, "%s: the verifier is not content\n", f->symbol);
        OneText reasons = {.arena = m->cx->arena};
        print_refusals(m->cx, mark, &reasons);
        if (reasons.items) fputs(reasons.items, stderr);
    }
    return ok;
}

/* The small library does not have `pointee` of an autoreleasing pointer, through which a method gives its error. */
static char *with_pointee(OneCx *cx, const char *prelude) {
    static const char head[] = "struct AutoreleasingUnsafeMutablePointer<Pointee>: _Pointer, @unchecked Sendable {\n";
    const char *at = prelude ? strstr(prelude, head) : NULL;
    if (!at) return NULL;
    at += sizeof head - 1;
    return one_printf(cx->module->arena, "%.*s  public var pointee: Pointee { get nonmutating set }\n%s", (int)(at - prelude), prelude, at);
}

/* The first line of a tree may ask for the older language mode. */
static void choose_mode(OneCx *cx, const char *text) {
    if (!text || strncmp(text, "// Swift 5", 10)) return;
    OneOptions *o = ONE_NEW(cx->module->arena, OneOptions);
    *o = *cx->options;
    o->language_mode = 5;
    cx->options = cx->module->options = o;
}

static TtFile *read_text(OneCx *cx, const char *path, const char *text) {
    const char *why = "a file is missing";
    const char *prelude = with_pointee(cx, read_whole(cx->arena, PRELUDE)), *library = read_whole(cx->module->arena, LIBRARY);
    TtFile *file = NULL;
    choose_mode(cx, text);
    if (text && prelude && library && dcl_add_prelude(cx, prelude, strlen(prelude), &why) &&
        dcl_add_prelude(cx, library, strlen(library), &why)) file = tt_parse(cx, text, &why);
    if (file && tt_verify_file(cx, file)) return file;
    OneText reasons = {.arena = cx->arena};
    print_refusals(cx, 0, &reasons);
    if (!quiet) fprintf(stderr, "%s: %s\n%s", path, why ? why : "the tree is wrong", reasons.items ? reasons.items : "");
    return NULL;
}

static bool lower_file(OneCx *cx, TtFile *file, OneText *out) {
    IrModule *m = ir_module_new(cx);
    for (uint32_t i = 0; i < file->bodies.count; i++) {
        const TtBody *body = file->bodies.items[i];
        const uint32_t mark = one_mark(cx);
        const bool is_init = body->decl->kind == DCL_INIT;
        if (is_init ? lw_init(m, body, body->decl) : lw_body(m, body, (TlFuncRef){.decl = body->decl})) continue;
        one_text(out, "// %.*s\n", (int)body->decl->name.len, body->decl->name.ptr);
        print_refusals(cx, mark, out);
    }
    DclList top;
    const uint32_t mark = one_mark(cx);
    if (dcl_top_level(cx, cx->file, &top)) for (uint32_t i = 0; i < top.count; i++) {
        ask_for_thunks(cx, top.items[i]);
        write_direct(m, top.items[i]);
    }
    rq_run_ir(m);
    print_refusals(cx, mark, out);
    return check(m, out);
}

static bool as_expected(OneCx *cx, const char *path, const char *got) {
    const char *name = one_printf(cx->arena, "%.*s.ir", (int)(strlen(path) - 3), path);
    const char *wanted = read_whole(cx->arena, name);
    if (wanted && !strcmp(wanted, got)) return true;
    uint32_t line = 1;
    for (const char *a = wanted, *b = got; a && *a && *a == *b; a++, b++) line += *a == '\n';
    fprintf(stderr, "%s: %s, line %u\n", name, wanted ? "the IR is another one" : "missing", line);
    return false;
}

static bool one_file(const char *path, bool print) {
    OneCx *cx = one_test_cx("M");
    OneText out = {.arena = cx->arena};
    TtFile *file = read_text(cx, path, read_whole(cx->arena, path));
    bool ok = file && lower_file(cx, file, &out);
    const char *got = out.items ? out.items : "";
    if (print) printf("%s", got);
    else ok = as_expected(cx, path, got) && ok;
    if (!ok) fprintf(stderr, "%s: failed\n", path);
    one_test_cx_free(cx);
    return ok;
}

/* ---- Damaged trees ---- */

static uint32_t random_state = 1;
static uint32_t random_below(uint32_t limit) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return limit ? random_state % limit : 0;
}

/* The start of the word or bracket behind a random place. */
static size_t word_at(const char *text, size_t length) {
    size_t at = random_below((uint32_t)length);
    while (at < length && !strchr(" (){}\n", text[at])) at++;
    while (at < length && strchr(" \n", text[at])) at++;
    return at;
}

static size_t word_length(const char *text) {
    if (strchr("(){}", *text)) return 1;
    size_t n = 0;
    while (text[n] && !strchr(" (){}\n", text[n])) n++;
    return n;
}

/* A word goes, comes twice, or is replaced by another one of the same tree. */
static char *damaged(OneCx *cx, const char *text) {
    const size_t length = strlen(text), at = word_at(text, length), other = word_at(text, length);
    const int taken = (int)word_length(text + at), given = (int)word_length(text + other);
    const char *rest = text + at + taken;
    switch (random_below(3)) {
    case 0: return one_printf(cx->arena, "%.*s%s", (int)at, text, rest);
    case 1: return one_printf(cx->arena, "%.*s%.*s %.*s%s", (int)at, text, taken, text + at, taken, text + at, rest);
    default: return one_printf(cx->arena, "%.*s%.*s%s", (int)at, text, given, text + other, rest);
    }
}

/* Counts what came through: a tree that is lowered without a refusal has to give IR that the verifier accepts. */
static bool damage(char *const *paths, size_t count, uint32_t rounds) {
    uint32_t read = 0, lowered = 0, wrong = 0;
    quiet = true;
    for (uint32_t i = 0; i < rounds; i++) {
        OneCx *cx = one_test_cx("M");
        const uint32_t seed = random_state;
        const char *whole = read_whole(cx->arena, paths[i % count]), *text = whole ? damaged(cx, whole) : NULL;
        TtFile *file = text ? read_text(cx, paths[i % count], text) : NULL;
        if (file) {
            OneText out = {.arena = cx->arena};
            const bool ok = lower_file(cx, file, &out);
            read++;
            if (ok) lowered++;
            else {
                wrong++;
                fprintf(stderr, "%s: damage with seed %u gives wrong IR\n", paths[i % count], seed);
            }
        }
        one_test_cx_free(cx);
    }
    printf("P24: %u damaged trees, %u of them still trees, %u lowered or refused, %u wrong\n", rounds, read, lowered, wrong);
    return wrong == 0;
}

/* ---- Large inputs ---- */

static const char five_calls[] =
    "  (expr (call ty=\"()\" ref=@\"Probe.PObj.setTitle(_:)\"#\"(Swift.Optional<Swift.String>) -> ()\" dispatch=objc base=(var ty=\"Probe.PObj\" ref=@\"o\")"
    " func=\"(Swift.Optional<Swift.String>) -> ()\" (convert ty=\"Swift.Optional<Swift.String>\" how=wrap (var ty=\"Swift.String\" ref=@\"s\"))))\n"
    "  (expr (call ty=\"()\" ref=@\"Probe.PObj.turn(_:)\"#\"(Swift.Bool) -> ()\" dispatch=objc base=(var ty=\"Probe.PObj\" ref=@\"o\") func=\"(Swift.Bool) -> ()\""
    " (call ty=\"Swift.Bool\" ref=@\"Probe.PObj.isOn()\"#\"() -> Swift.Bool\" dispatch=objc base=(var ty=\"Probe.PObj\" ref=@\"o\") func=\"() -> Swift.Bool\")))\n"
    "  (expr (try ty=\"()\" (call ty=\"()\" ref=@\"Probe.PObj.save(to:)\"#\"(Swift.String) throws -> ()\" dispatch=objc base=(var ty=\"Probe.PObj\" ref=@\"o\")"
    " func=\"(Swift.String) throws -> ()\" throws (var ty=\"Swift.String\" ref=@\"s\"))))\n"
    "  (expr (call ty=\"Swift.String\" ref=@\"Probe.PObj.title()\"#\"() -> Swift.String\" dispatch=objc base=(var ty=\"Probe.PObj\" ref=@\"o\") func=\"() -> Swift.String\"))\n";

typedef enum Shape { MANY_FUNCTIONS, LONG_FUNCTION, MANY_THUNKS, SHAPE_COUNT } Shape;

static void write_shape(OneText *text, Shape shape, uint32_t count) {
    one_text(text, "decls {\n  import Probe\n  import Foundation\n%s", shape == MANY_THUNKS ? "  class C: NSObject {\n" : "");
    if (shape == LONG_FUNCTION) one_text(text, "  func f(_ o: PObj, _ s: String) throws\n");
    for (uint32_t i = 0; i < count; i++) {
        if (shape == MANY_FUNCTIONS) one_text(text, "  func f%u(_ o: PObj, _ s: String) throws\n", i);
        if (shape == MANY_THUNKS) one_text(text, "    @objc func m%u(_ s: String?, f: @escaping (Int) -> Void) throws\n", i);
    }
    one_text(text, "%s}\n", shape == MANY_THUNKS ? "  }\n" : "");
    if (shape == LONG_FUNCTION) one_text(text, "body @\"M.f(_:_:)\"#\"(Probe.PObj, Swift.String) throws -> ()\" {\n");
    for (uint32_t i = 0; i < count && shape != MANY_THUNKS; i++) {
        if (shape == MANY_FUNCTIONS) one_text(text, "body @\"M.f%u(_:_:)\"#\"(Probe.PObj, Swift.String) throws -> ()\" {\n", i);
        one_text(text, "%s%s", five_calls, shape == MANY_FUNCTIONS ? "}\n" : "");
    }
    if (shape == LONG_FUNCTION) one_text(text, "}\n");
}

static bool large(Shape shape, uint32_t count) {
    static const char *const names[] = {"functions of five calls", "times five calls in one function", "entry points in one class"};
    OneCx *cx = one_test_cx("M");
    OneText text = {.arena = cx->arena}, out = {.arena = cx->arena};
    write_shape(&text, shape, count);
    TtFile *file = read_text(cx, names[shape], text.items);
    const clock_t start = clock();
    IrModule *m = ir_module_new(cx);
    bool ok = file != NULL;
    for (uint32_t i = 0; ok && i < file->bodies.count; i++) {
        const TtBody *body = file->bodies.items[i];
        ok = lw_body(m, body, (TlFuncRef){.decl = body->decl});
    }
    DclList top;
    if (ok && shape == MANY_THUNKS && dcl_top_level(cx, cx->file, &top)) {
        for (uint32_t i = 0; i < top.count; i++) ask_for_thunks(cx, top.items[i]);
        rq_run_ir(m);
        ok = m->funcs.count > count;
    }
    const double ms = (double)(clock() - start) * 1000.0 / CLOCKS_PER_SEC;
    print_refusals(cx, 0, &out);
    if (out.items) fprintf(stderr, "%.2000s", out.items);
    printf("P24: %u %s: %.1f ms, %.2f us for one\n", count, names[shape], ms, ms * 1000.0 / (count ? count : 1));
    one_test_cx_free(cx);
    return ok && !out.items;
}

static bool all_large(uint32_t count) {
    bool ok = true;
    for (int shape = 0; shape < SHAPE_COUNT; shape++) ok &= large((Shape)shape, count);
    return ok;
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--large")) return !all_large((uint32_t)strtoul(argv[2], NULL, 10));
    const bool damages = argc > 2 && !strcmp(argv[1], "--damage");
    if (damages && argc > 3) random_state = (uint32_t)strtoul(argv[3], NULL, 10) | 1u;
    bool print = argc > 1 && !strcmp(argv[1], "--print"), ok = true;
    int first = print ? 2 : 1;
    glob_t found = {0};
    if ((damages || argc == first) && glob("tests/one/P24/tt/*.tt", 0, NULL, &found)) return 1;
    if (damages) return !damage(found.gl_pathv, found.gl_pathc, (uint32_t)strtoul(argv[2], NULL, 10));
    char **paths = argc == first ? found.gl_pathv : argv + first;
    size_t count = argc == first ? found.gl_pathc : (size_t)(argc - first);
    for (size_t i = 0; i < count; i++) ok = one_file(paths[i], print) && ok;
    globfree(&found);
    if (ok && !print) printf("P24: %zu files of trees lower to the IR that is expected\n", count);
    return ok ? 0 : 1;
}
#endif
