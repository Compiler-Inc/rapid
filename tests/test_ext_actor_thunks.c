/* Link with -Icompiler and compiler/{arena,codegen_abi,codegen_actors}.c.
 * Run directly, or split generation (--emit DIR) from execution (--run DIR). */
#define _DARWIN_C_SOURCE
#include "codegen_actors.h"

#include <dirent.h>
#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "actor thunk check failed at %d: %s\n", __LINE__, #c); exit(1); \
} } while (0)

static void run(char *const args[]) {
    pid_t pid, child;
    int status = 0;
    CHECK(!posix_spawnp(&pid, args[0], NULL, NULL, args, environ));
    do child = waitpid(pid, &status, 0); while (child < 0 && errno == EINTR);
    if (child != pid || !WIFEXITED(status) || WEXITSTATUS(status)) {
        for (size_t i = 0; args[i]; ++i) fprintf(stderr, "%s ", args[i]);
        fprintf(stderr, "(status %d)\n", status);
        exit(1);
    }
}
#define RUN(...) run((char *const[]){"timeout", "5", __VA_ARGS__, NULL})
#define SWIFTC(...) RUN("xcrun", "swiftc", "-swift-version", "6", "-warnings-as-errors", \
                        "-parse-as-library", __VA_ARGS__)
#define COUNTER "_$s5Tally7CounterC"
#define MAYBE COUNTER "5maybeySiSgAEYaF"
#define VALIDATE "_$s5Tally8validateyS2iYaKF"

static const MeSym *exported(const MeBuilder *m, const char *name) {
    int idx = me_find_sym(m, name);
    if (idx < 0) fprintf(stderr, "missing symbol %s\n", name);
    CHECK(idx >= 0);
    const MeSym *s = &m->syms[idx];
    CHECK(s->sec_idx >= 0 && s->sec_idx < m->nsecs && s->is_ext && !s->is_private_ext);
    return s;
}

static uint32_t word(const MeBuilder *m, const MeSym *base, size_t offset) {
    const MeSec *sec = &m->secs[base->sec_idx];
    uint32_t n;
    CHECK(base->sec_off + offset + sizeof(n) <= sec->len);
    memcpy(&n, sec->data + base->sec_off + offset, sizeof(n));
    return n;
}

static void target(const MeBuilder *m, const MeSym *base, size_t offset,
                   const char *name, unsigned length) {
    const MeSec *s = &m->secs[base->sec_idx];
    int dest = me_find_sym(m, name);
    CHECK(dest >= 0 && m->syms[dest].sec_idx >= 0);
    for (size_t i = 0; i < s->nrels; ++i) {
        const struct relocation_info *r = &s->rels[i];
        if ((uint32_t)r->r_address != base->sec_off + offset || r->r_type != ARM64_RELOC_UNSIGNED)
            continue;
        CHECK(r->r_extern && r->r_symbolnum == (unsigned)dest && r->r_length == length);
        if (length == 2) {
            CHECK(i && s->rels[i - 1].r_type == ARM64_RELOC_SUBTRACTOR);
            const MeSym *from = &m->syms[s->rels[i - 1].r_symbolnum];
            CHECK(from->sec_idx == base->sec_idx && from->sec_off == base->sec_off + offset);
        }
        return;
    }
    CHECK(0 && "missing relocation");
}

static void check_metadata(const MeBuilder *m) {
    static const struct { const char *name; unsigned flags; } slots[] = {
        {COUNTER "5valueSivg", 18}, {COUNTER "5valueSivs", 19}, {COUNTER "5valueSivM", 20},
        {COUNTER "5valueACSi_tcfC", 1}, {COUNTER "4bumpyS2iYaF", 80}, {COUNTER "4fastyS2iF", 16},
        {COUNTER "3offyS2iYaF", 80}, {COUNTER "4echoyS2SYaF", 80}, {MAYBE, 80},
        {COUNTER "7checkedyS2iYaKF", 80}, {COUNTER "4pairyAA4PairVAFYaF", 80}
    };
    const MeSym *nom = exported(m, COUNTER "Mn");
    const MeSym *bounds = exported(m, COUNTER "Mo");
    const MeSym *meta = exported(m, COUNTER "N");
    const unsigned count = sizeof(slots) / sizeof(*slots);
    CHECK(word(m, nom, 0) == 0x81800050u);
    CHECK(word(m, nom, 24) == 3 && word(m, nom, 28) == 12 + count);
    CHECK(word(m, nom, 44) == 12 && word(m, nom, 48) == count);
    CHECK(word(m, bounds, 0) == 80 && word(m, bounds, 4) == 0);
    CHECK(word(m, bounds, 8) == 3 && word(m, bounds, 12) == 12 + count);
    for (unsigned i = 0; i < count; ++i) {
        char descriptor[CG_SYM_CAP], impl[CG_SYM_CAP];
        snprintf(descriptor, sizeof(descriptor), "%sTq", slots[i].name);
        snprintf(impl, sizeof(impl), "%s%s", slots[i].name, slots[i].flags & 64 ? "Tu" : "");
        int idx = me_find_sym(m, descriptor);
        CHECK(idx >= 0);
        const MeSym *method = &m->syms[idx];
        CHECK(method->sec_idx == nom->sec_idx && method->sec_off == nom->sec_off + 52 + 8 * i);
        CHECK(method->is_alt_entry && word(m, method, 0) == slots[i].flags);
        if (i == 1 || i == 2) CHECK(!method->is_ext || method->is_private_ext);
        else CHECK(exported(m, descriptor) == method);
        target(m, method, 4, impl, 2);
        target(m, meta, (12 + i) * 8, impl, 3);
    }
}

static void check_symbols(const MeBuilder *m) {
    static const char *const methods[] = {
        COUNTER "4bumpyS2iYaF", COUNTER "3offyS2iYaF", COUNTER "4echoyS2SYaF",
        MAYBE, COUNTER "7checkedyS2iYaKF", COUNTER "4pairyAA4PairVAFYaF",
        "_$s5Tally5StackC4lastyS2i_S9itYaF"
    };
    for (size_t i = 0; i < sizeof(methods) / sizeof(*methods); ++i) {
        char buf[CG_SYM_CAP];
        snprintf(buf, sizeof(buf), "%sTj", methods[i]);
        const MeSym *entry = exported(m, buf);
        snprintf(buf, sizeof(buf), "%sTjTu", methods[i]);
        const MeSym *p = exported(m, buf);
        const MeSec *sec = &m->secs[p->sec_idx];
        CHECK(!(p->sec_off & 7) && p->sec_off <= sec->len && sec->len - p->sec_off >= 8);
        uint32_t frame;
        memcpy(&frame, sec->data + p->sec_off + 4, sizeof(frame));
        CHECK(frame == 32);
        target(m, p, 0, entry->name, 2);
    }
    check_metadata(m);
    exported(m, COUNTER "5valueACSi_tcfCTj");
    exported(m, COUNTER "4fastyS2iFTj");
    exported(m, COUNTER "5valueSivgTj");
    exported(m, COUNTER "5valueACSi_tcfC");
    exported(m, "_$s5Tally4SeedCyACSicfC");
    exported(m, "_$s5Tally5StackCACycfC");
    CHECK(me_find_sym(m, COUNTER "5valueSivsTj") < 0);
    CHECK(me_find_sym(m, COUNTER "5valueSivMTj") < 0);
    exported(m, COUNTER "5fixedyS2iYaF");
    exported(m, COUNTER "5fixedyS2iYaFTu");
    CHECK(me_find_sym(m, COUNTER "5fixedyS2iYaFTj") < 0);
    CHECK(me_find_sym(m, COUNTER "5fixedyS2iYaFTjTu") < 0);
    CHECK(me_find_sym(m, COUNTER "5fixedyS2iYaFTq") < 0);
}

static CgActFuncDesc *method(CgActActorDesc *actor, const char *name, CgActType ty, CgActStmt *body) {
    CgActFuncDesc *fn = &actor->methods[actor->nmethods++];
    fn->name = name;
    fn->params[0] = (CgActParam){"x", "_", ty};
    fn->nparams = 1;
    fn->ret_ty = ty;
    fn->is_async = fn->is_public = true;
    fn->body = body;
    return fn;
}

#define ARG(ty) { .kind = CG_ACT_EXPR_VAR, .type = (ty), .u.var_name = "x" }
#define RET(e) { .kind = CG_ACT_STMT_RETURN, .u.ret_expr = &(e) }

static void check_calls(CgActContext *ctx) {
    MeBuilder *m = &ctx->mod->me;
    size_t syms = m->nsyms, text = m->secs[ctx->mod->secs.text].len;
    CgActType i = cg_act_ty(CG_ACT_TY_INT), actor = cg_act_ty_actor(0);
    CgActExpr recv = ARG(actor);
    CgActExpr one = {.kind = CG_ACT_EXPR_INT_LIT, .type = i, .u.int_val = 1};
    CgActExpr call = {.kind = CG_ACT_EXPR_CALL, .type = i, .u.call = {
        .sym = COUNTER "5valueSivgTj", .ret_ty = i, .receiver = &recv
    }};
    CgActStmt result = RET(call);
    CgActFuncDesc fn = {.name = "probe", .is_async = true, .is_public = true, .ret_ty = i,
                        .params = {{"x", "_", actor}}, .nparams = 1, .body = &result};
    CHECK(!cg_act_emit_func(ctx, &fn)); /* read outside the isolated executor */
    call.u.call.sym = COUNTER "5valueSivMTj";
    CHECK(!cg_act_emit_func(ctx, &fn)); /* modify is a coroutine */
    call.kind = CG_ACT_EXPR_AWAIT;
    call.u.call.args[0] = &one;
    call.u.call.arg_tys[0] = i;
    call.u.call.nargs = 1;
    call.u.call.is_async = true;
    call.u.call.sym = COUNTER "4bumpyS2iYaFTj";
    call.u.call.tu_sym = COUNTER "4bumpyS2iYaFTu";
    CHECK(!cg_act_emit_func(ctx, &fn)); /* mismatched context descriptor */
    call.u.call.sym = COUNTER "5fixedyS2iYaFTj";
    call.u.call.tu_sym = COUNTER "5fixedyS2iYaFTjTu";
    CHECK(!cg_act_emit_func(ctx, &fn)); /* final has no slot */
    CgActExpr group = {.kind = CG_ACT_EXPR_TASK_GROUP, .type = i, .u.task_group = {
        .count_expr = &one, .actor_recv = &recv, .child_sym = COUNTER "7checkedyS2iYaKFTj",
        .child_tu_sym = COUNTER "7checkedyS2iYaKFTjTu"
    }};
    result.u.ret_expr = &group;
    CHECK(!cg_act_emit_func(ctx, &fn)); /* nonthrowing group */
    group.u.task_group.child_sym = COUNTER "4bumpyS2iYaFTj";
    group.u.task_group.child_tu_sym = COUNTER "4bumpyS2iYaFTjTu";
    group.u.task_group.actor_recv = NULL;
    CHECK(!cg_act_emit_func(ctx, &fn));
    CgActStmt empty = {.kind = CG_ACT_STMT_BLOCK};
    fn.body = &empty;
    CHECK(!cg_act_emit_func(ctx, &fn));
    CHECK(m->nsyms == syms && m->secs[ctx->mod->secs.text].len == text);

    /* Reach the thunk from an emitted async free function as well. */
    fn.body = &result;
    result.u.ret_expr = &call;
    call.u.call.sym = COUNTER "3offyS2iYaFTj";
    call.u.call.tu_sym = COUNTER "3offyS2iYaFTjTu";
    CHECK(cg_act_emit_func(ctx, &fn));
}

static void emit_object(void) {
    CgModule *mod = calloc(1, sizeof(*mod));
    CgActContext *ctx = calloc(1, sizeof(*ctx));
    CgActActorDesc *a = calloc(1, sizeof(*a));
    CHECK(mod && ctx && a);
    cg_mod_init(mod, "Tally");
    cg_act_init(ctx, mod);
    CgActType i = cg_act_ty(CG_ACT_TY_INT);
    CgActExpr x = ARG(i), text = ARG(cg_act_ty(CG_ACT_TY_STRING));
    CgActExpr opt = ARG(cg_act_ty(CG_ACT_TY_OPT_INT)), pair = ARG(cg_act_ty_struct("Pair"));
    CgActExpr value = {.kind = CG_ACT_EXPR_FIELD, .type = i, .u.field_name = "value"};
    CgActExpr one = {.kind = CG_ACT_EXPR_INT_LIT, .type = i, .u.int_val = 1};
    CgActExpr inc = {.kind = CG_ACT_EXPR_BINOP, .type = i, .u.binop = {CG_ACT_OP_ADD, &x, &one}};
    CgActExpr sum = {.kind = CG_ACT_EXPR_BINOP, .type = i, .u.binop = {CG_ACT_OP_ADD, &value, &x}};
    CgActExpr call = {.kind = CG_ACT_EXPR_AWAIT, .type = i, .u.call = {
        .sym = VALIDATE, .tu_sym = VALIDATE "Tu", .ret_ty = i, .args = {&x}, .arg_tys = {i},
        .nargs = 1, .is_async = true, .is_throwing = true
    }};
    CgActStmt set = {.kind = CG_ACT_STMT_SET_FIELD, .u.set_field = {"value", &sum}};
    CgActStmt read = RET(value), plus = RET(inc), add = RET(sum), checked = RET(call);
    CgActStmt echo = RET(text), maybe = RET(opt), roundtrip = RET(pair);
    CgActStmt *steps[] = {&set, &read};
    CgActStmt bump = {.kind = CG_ACT_STMT_BLOCK, .u.block = {steps, 2}};

    a->name = "Counter";
    a->is_public = true;
    a->nfields = 1;
    a->fields[0] = (CgActFieldDesc){.name = "value", .type = i, .is_var = true, .is_private_set = true};
    method(a, "bump", i, &bump);
    CgActFuncDesc *fast = method(a, "fast", i, &plus);
    fast->is_nonisolated = true;
    fast->is_async = false;
    method(a, "off", i, &plus)->is_nonisolated = true;
    method(a, "echo", text.type, &echo);
    method(a, "maybe", opt.type, &maybe);
    method(a, "checked", i, &checked)->is_throws = true;
    method(a, "pair", pair.type, &roundtrip);
    method(a, "fixed", i, &add)->is_final = true;
    CHECK(cg_act_emit_actor(ctx, a) == 0);

    memset(a, 0, sizeof(*a));
    a->name = "Seed";
    a->is_public = true;
    a->nfields = 1;
    a->fields[0] = (CgActFieldDesc){.name = "number", .type = i, .is_var = true,
                                    .is_private_set = true, .init_label = "_"};
    CHECK(cg_act_emit_actor(ctx, a) == 1);

    memset(a, 0, sizeof(*a));
    a->name = "Stack";
    a->is_public = true;
    CgActExpr last = {.kind = CG_ACT_EXPR_VAR, .type = i, .u.var_name = "j"};
    CgActStmt ret_last = RET(last);
    CgActFuncDesc *wide = method(a, "last", i, &ret_last);
    const char *names[] = {"b", "c", "d", "e", "f", "g", "h", "i", "j"};
    for (size_t k = 0; k < sizeof(names) / sizeof(*names); ++k)
        wide->params[wide->nparams++] = (CgActParam){names[k], "_", i};
    CHECK(cg_act_emit_actor(ctx, a) == 2);
    memset(a, 0, sizeof(*a));
    a->name = "Notes";
    a->is_public = true;
    a->nfields = 1;
    a->fields[0] = (CgActFieldDesc){.name = "line", .type = text.type, .is_var = true,
                                    .init_label = "seed"};
    CgActExpr self = {.kind = CG_ACT_EXPR_VAR, .type = cg_act_ty_actor(3), .u.var_name = "self"};
    CgActExpr line = {.kind = CG_ACT_EXPR_FIELD, .type = text.type, .u.field_name = "line"};
    CgActExpr assign = {.kind = CG_ACT_EXPR_CALL, .type = cg_act_ty(CG_ACT_TY_VOID), .u.call = {
        .sym = "_$s5Tally5NotesC4lineSSvsTj", .receiver = &self, .ret_ty = cg_act_ty(CG_ACT_TY_VOID),
        .args = {&text}, .arg_tys = {text.type}, .nargs = 1
    }};
    CgActStmt replace = {.kind = CG_ACT_STMT_EXPR, .u.expr = &assign}, read_line = RET(line);
    CgActStmt *writes[] = {&replace, &read_line};
    CgActStmt rewrite = {.kind = CG_ACT_STMT_BLOCK, .u.block = {writes, 2}};
    method(a, "update", text.type, &rewrite);
    CHECK(cg_act_emit_actor(ctx, a) == 3);
    exported(&mod->me, "_$s5Tally5NotesC4lineSSvMTj");
    exported(&mod->me, "_$s5Tally5NotesC4seedACSS_tcfCTj");
    check_calls(ctx);
    cg_act_finalize(ctx);
    check_symbols(&mod->me);
    CHECK(cg_mod_write_obj(mod, "Native.o", CG_PLAT_MACOS));
    cg_act_free(ctx);
    cg_mod_free(mod);
    free(a);
    free(ctx);
    free(mod);
}

static const char declarations[] =
    "public func probe(_ x: Counter) async -> Int { fatalError() }\n"
    "public actor Counter {\n"
    "    public private(set) var value: Int\n"
    "    public init(value: Int) { fatalError() }\n"
    "    public func bump(_ x: Int) async -> Int { fatalError() }\n"
    "    public nonisolated func fast(_ x: Int) -> Int { fatalError() }\n"
    "    public nonisolated func off(_ x: Int) async -> Int { fatalError() }\n"
    "    public func echo(_ x: String) async -> String { fatalError() }\n"
    "    public func maybe(_ x: Int?) async -> Int? { fatalError() }\n"
    "    public func checked(_ x: Int) async throws -> Int { fatalError() }\n"
    "    public func pair(_ x: Pair) async -> Pair { fatalError() }\n"
    "    public final func fixed(_ x: Int) async -> Int { fatalError() }\n"
    "}\n"
    "public actor Notes {\n"
    "    public var line: String\n"
    "    public init(seed: String) { fatalError() }\n"
    "    public func update(_ x: String) async -> String { fatalError() }\n"
    "}\n"
    "public actor Seed {\n"
    "    public private(set) var number: Int\n"
    "    public init(_ n: Int) { fatalError() }\n"
    "}\n"
    "public actor Stack {\n"
    "    public init() { fatalError() }\n"
    "    public func last(_ x: Int, _ b: Int, _ c: Int, _ d: Int, _ e: Int,\n"
    "                     _ f: Int, _ g: Int, _ h: Int, _ i: Int, _ j: Int) async -> Int { fatalError() }\n"
    "}\n";

static const char support[] =
    "@frozen public struct Pair: Sendable {\n"
    "    public let first: Int\n"
    "    public let second: Int\n"
    "    public init(_ first: Int, _ second: Int) { self.first = first; self.second = second }\n"
    "}\n"
    "public enum Failure: Error { case negative(Int) }\n"
    "public func validate(_ x: Int) async throws -> Int {\n"
    "    await Task.yield()\n"
    "    if x < 0 { throw Failure.negative(x) }\n"
    "    return x + 1\n"
    "}\n";

static const char client[] =
    "import Tally\n"
    "\n"
    "func check(_ condition: Bool, line: UInt = #line) {\n"
    "    precondition(condition, \"actor check failed at \\(line)\")\n"
    "}\n"
    "\n"
    "@main struct Client {\n"
    "    static func main() async throws {\n"
    "        let stack = Stack()\n"
    "        check(await stack.last(1, 2, 3, 4, 5, 6, 7, 8, 9, -0x1234567890) == -0x1234567890)\n"
    "        let seed = Seed(-11)\n"
    "        check(await seed.number == -11)\n"
    "        let notes = Notes(seed: String(repeating: \"seed\", count: 32))\n"
    "        for i in 1...32 {\n"
    "            check(await notes.update(String(repeating: \"item\", count: 32 + i)).count == 4 * (32 + i))\n"
    "            await Task.yield()\n"
    "            check(await notes.line == String(repeating: \"item\", count: 32 + i))\n"
    "        }\n"
    "        let c = Counter(value: 7)\n"
    "        check(await probe(c) == 2)\n"
    "        check(await c.value == 7)\n"
    "        check(c.fast(41) == 42)\n"
    "        check(await c.off(-1) == 0)\n"
    "        check(await c.fixed(35) == 42)\n"
    "\n"
    "        for n in 1...12 {\n"
    "            let text = await c.echo(String(repeating: \"large payload \\(n) \", count: 16))\n"
    "            await Task.yield()\n"
    "            check(text == String(repeating: \"large payload \\(n) \", count: 16))\n"
    "        }\n"
    "        for n: Int? in [nil, 0, -1, Int.min, Int.max] {\n"
    "            check(await c.maybe(n) == n)\n"
    "        }\n"
    "        let p = await c.pair(Pair(Int.min + 3, Int.max - 5))\n"
    "        check(p.first == Int.min + 3 && p.second == Int.max - 5)\n"
    "        check(try await c.checked(41) == 42)\n"
    "        do {\n"
    "            _ = try await c.checked(-83)\n"
    "            preconditionFailure(\"expected a throw\")\n"
    "        } catch Failure.negative(let n) {\n"
    "            check(n == -83)\n"
    "        }\n"
    "        check(try await c.checked(0) == 1)\n"
    "        let updates = await withTaskGroup(of: Int.self) { group in\n"
    "            for _ in 0..<128 { group.addTask { await c.bump(1) } }\n"
    "            var values: [Int] = []\n"
    "            for await n in group { values.append(n) }\n"
    "            return values.sorted()\n"
    "        }\n"
    "        check(updates == Array(8...135))\n"
    "        check(await c.value == 135)\n"
    "        check(await c.fixed(-93) == 42)\n"
    "        print(\"Actor dispatch and cross-module values passed\")\n"
    "    }\n"
    "}\n";

static void write_text(const char *path, const char *body) {
    FILE *f = fopen(path, "wb");
    CHECK(f && fputs(body, f) >= 0 && !fclose(f));
}

/* Called only in a fresh directory owned by this test. */
static void remove_files(void) {
    DIR *dir = opendir(".");
    CHECK(dir);
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, ".."))
            CHECK(!unlink(entry->d_name));
    }
    CHECK(!closedir(dir));
}

static void generate(void) {
    emit_object();
    write_text("Support.swift", support);
    write_text("Client.swift", client);
    /* Keep only the textual public API. No object containing the declaration
     * stubs is built, and the binary module is discarded before import. */
    char temp[] = "schema.XXXXXXXX";
    CHECK(mkdtemp(temp) && !chdir(temp));
    write_text("Surface.swift", declarations);
    SWIFTC("-module-name", "Tally", "-enable-library-evolution", "-emit-module",
           "-emit-module-path", "Tally.swiftmodule", "-emit-module-interface-path", "Tally.swiftinterface",
           "Surface.swift", "../Support.swift");
    CHECK(!rename("Tally.swiftinterface", "../Tally.swiftinterface"));
    remove_files();
    CHECK(!chdir("..") && !rmdir(temp));
}

static void run_clients(void) {
    CHECK(!access("Tally.swiftinterface", R_OK) && access("Tally.swiftmodule", F_OK) != 0);
    SWIFTC("-enable-library-evolution", "-module-name", "Tally", "-emit-object",
           "Support.swift", "-o", "Support.o");
    SWIFTC("-I", ".", "-Onone", "Client.swift", "Native.o", "Support.o", "-o", "debug");
    RUN("./debug");
    SWIFTC("-I", ".", "-O", "Client.swift", "Native.o", "Support.o", "-o", "release");
    RUN("./release");
}

int main(int argc, char **argv) {
    if (argc == 3) {
        CHECK(!chdir(argv[2]));
        if (!strcmp(argv[1], "--emit")) generate();
        else if (!strcmp(argv[1], "--run")) run_clients();
        else return 2;
        return 0;
    }
    CHECK(argc == 1);
    char dir[] = "/tmp/actor-thunks.XXXXXXXX";
    CHECK(mkdtemp(dir) && !chdir(dir));
    generate();
    run_clients();
    remove_files();
    CHECK(!chdir("/") && !rmdir(dir));
    return 0;
}
