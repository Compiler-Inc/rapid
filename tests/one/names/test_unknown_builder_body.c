/*
 * Regression check for methods in extensions of types with an unknown protocol conformance:
 * When tc_member_builder returns TC_TY_ERROR because a conformance on the type is unknown,
 * a body without an explicit `return` must still stay TC_BODY_REFUSED in tc_built_body AND
 * still check its plain statements so resolved names and types remain attached.
 */
#include "check.h"
#include "parser.h"
#include "typecheck.h"

static const AstStmt *dummy_build(const void *data, Arena *arena, const struct TcBuildJob *job, const char **why) {
    (void)data; (void)arena; (void)job;
    if (why) *why = "not used";
    return NULL;
}

static const AstExpr *find_call_named(const AstExpr *e, const char *name) {
    if (!e) return NULL;
    if (e->kind == EXPR_CALL && e->as.call.callee) {
        const AstExpr *c = e->as.call.callee;
        if (c->kind == EXPR_IDENT && sv_eq_cstr(c->as.ident.name, name)) return c;
        if (c->kind == EXPR_MEMBER && sv_eq_cstr(c->as.member.member.name, name)) return c;
    }
    if (e->kind == EXPR_MEMBER) return find_call_named(e->as.member.base, name);
    return NULL;
}

int main(void) {
    const char *src =
        "struct Helper {\n"
        "    func ping() {}\n"
        "}\n"
        "struct S {\n"
        "    var h: Helper\n"
        "}\n"
        "extension S: UnknownProto {}\n"
        "extension S: Equatable {\n"
        "    static func == (lhs: S, rhs: S) -> Bool { return true }\n"
        "    func work() {\n"
        "        h.ping()\n"
        "    }\n"
        "}\n";

    Arena arena;
    arena_init(&arena, 65536);
    ParseResult pres = {0};
    SourceFile *sf = parse_source_file(&arena, src, (uint32_t)strlen(src), &pres);
    CHECK(sf && pres.ok);

    TcOptions opts = {.build = dummy_build, .module_name = "M"};
    TcContext *tc = tc_create(&opts);
    CHECK(tc != NULL);
    TcResult res = {0};
    (void)tc_check_files(tc, (const SourceFile *const *)&sf, 1, &res);

    const AstDecl *work = NULL;
    for (uint32_t i = 0; i < sf->decl_count; ++i) {
        const AstDecl *d = sf->decls[i];
        if (!d || d->kind != DECL_EXTENSION) continue;
        for (uint32_t m = 0; m < d->as.type_decl.member_count; ++m) {
            const AstDecl *mem = d->as.type_decl.members[m];
            if (mem && mem->kind == DECL_FUNC && sv_eq_cstr(mem->as.func_decl.name.name, "work")) work = mem;
        }
    }
    CHECK(work != NULL);
    CHECK(work->as.func_decl.body_count == 1u);

    const void *owner = tc_body_owner(work, NULL);
    const void *key = tc_body_key(work->as.func_decl.body, work->as.func_decl.body_count, owner);
    AstStmt *const *out_body = NULL;
    uint32_t out_count = 0;
    const char *why = NULL;
    TcBodyState state = tc_built_body(tc, key, &out_body, &out_count, &why);
    CHECK(state == TC_BODY_REFUSED);
    CHECK(why != NULL);

    const AstStmt *stmt = work->as.func_decl.body[0];
    CHECK(stmt && stmt->kind == STMT_EXPR);
    const AstExpr *ping = find_call_named(stmt->as.expr, "ping");
    CHECK(ping != NULL);
    const TcDeclRef *ref = tc_expr_decl(tc, ping);
    CHECK(ref != NULL && ref->kind == TC_REF_METHOD && sv_eq_cstr(ref->name, "ping"));
    CHECK(tc_expr_type(tc, ping) != NULL);

    tc_destroy(tc);
    arena_free(&arena);
    return check_done("unknown builder body still records decl refs");
}
