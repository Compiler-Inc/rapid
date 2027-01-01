/*
 * Enter the identity and transport of a distributed actor as real stored properties.
 * Both local instances and remote references have that prefix. Only a local instance
 * runs the user initializer, registers with its transport and owns the rest of the fields.
 */
#include "dcl_in.h"
#include "expand.h"
#include "desugar.h"

#include <string.h>

static AstDecl *carrier(OneCx *cx, const AstDecl *actor, const char *body) {
    const char *why = NULL;
    const char *source = one_printf(cx->scratch, "actor __Carrier: DistributedActor {\n%s\n}\n", body);
    SourceFile *parsed = one_parse_decls(cx, sv_from_cstr(source), &why);
    if (parsed && parsed->decl_count == 1 && parsed->decls[0]->kind == DECL_ACTOR) {
        one_normal_forms(cx, parsed);
        return parsed->decls[0];
    }
    one_refuse(cx, ONE_DECLS, ONE_WHY_BUG, ONE_CAP_ACTORS, actor->loc,
               "cannot form the distributed members: %s", why ? why : "invalid declaration");
    return NULL;
}

static bool names(const AstType *type, const char *name) {
    return type && type->kind == TYPE_NAMED && sv_eq_cstr(type->as.named.name.name, name);
}

static bool delegates(const AstDecl *init) {
    for (uint32_t i = 0; i < init->as.func_decl.body_count; i++) {
        const AstStmt *s = init->as.func_decl.body[i];
        if (s->kind != STMT_EXPR) continue;
        const AstExpr *e = s->as.expr;
        while (e && (e->kind == EXPR_TRY || e->kind == EXPR_AWAIT || e->kind == EXPR_UNSAFE))
            e = e->kind == EXPR_TRY ? e->as.try_expr.expr : e->as.unary.inner;
        if (e && e->kind == EXPR_CALL) {
            const AstExpr *callee = e->as.call.callee;
            if (callee && callee->kind == EXPR_MEMBER && callee->as.member.base &&
                callee->as.member.base->kind == EXPR_SELF && sv_eq_cstr(callee->as.member.member.name, "init")) return true;
        }
    }
    return false;
}

static const char *const local_init =
    "init(actorSystem: ActorSystem) {\n"
    "  self.actorSystem = actorSystem\n"
    "  self.id = actorSystem.assignID(Self.self)\n"
    "  actorSystem.actorReady(self)\n"
    "}\n";

/* The identity must come from the stored system. If the initializer supplies that store, keep
 * its evaluation order and insert the identity immediately after it. Leave subsequent stores to
 * definite initialization so that a second assignment to the immutable property is still an error. */
static uint32_t system_store_end(const AstDecl *init) {
    for (uint32_t i = 0; i < init->as.func_decl.body_count; i++) {
        const AstStmt *s = init->as.func_decl.body[i];
        const AstExpr *e = s->kind == STMT_EXPR ? s->as.expr : NULL;
        if (!e || e->kind != EXPR_ASSIGN || !sv_eq_cstr(e->as.op_expr.op, "=")) continue;
        const AstExpr *lhs = e->as.op_expr.lhs;
        if (lhs && lhs->kind == EXPR_MEMBER && lhs->as.member.base && lhs->as.member.base->kind == EXPR_SELF &&
            sv_eq_cstr(lhs->as.member.member.name, "actorSystem")) return i + 1;
    }
    return 0;
}

/* Initialize the identity before user code can inspect self, and register only after success. */
static bool lifecycle(OneCx *cx, AstDecl *member, const AstType *system) {
    const bool init = member->kind == DECL_INIT;
    StrView name = sv_empty();
    if (init) {
        if (delegates(member)) return true;
        for (uint32_t i = 0; i < member->as.func_decl.param_count; i++) {
            const AstParam *p = &member->as.func_decl.params[i];
            if (!names(p->type, "ActorSystem") && !(system && system->kind == TYPE_NAMED &&
                p->type && p->type->kind == TYPE_NAMED && sv_eq(system->as.named.name.name, p->type->as.named.name.name))) continue;
            if (name.len) return one_refuse(cx, ONE_DECLS, ONE_WHY_SOURCE, ONE_CAP_ACTORS, member->loc,
                                            "distributed initializer has multiple actor systems");
            name = p->name.name;
        }
        if (!name.len) return one_refuse(cx, ONE_DECLS, ONE_WHY_SOURCE, ONE_CAP_ACTORS, member->loc,
                                         "distributed initializer needs an actor system parameter");
    }
    const char *text = init ? one_printf(cx->scratch,
        "init() {\n self.actorSystem = `%.*s`\n self.id = self.actorSystem.assignID(Self.self)\n"
        " self.actorSystem.actorReady(self)\n}", (int)name.len, name.ptr) : "deinit { self.actorSystem.resignID(self.id) }";
    AstDecl *temp = carrier(cx, member, text);
    if (!temp || !temp->as.type_decl.member_count) return false;
    const AstDecl *parts = temp->as.type_decl.members[0];
    const uint32_t size = member->as.func_decl.body_count;
    const uint32_t at = init ? system_store_end(member) : 0;
    const uint32_t last = init ? 2 : 0;
    if (parts->as.func_decl.body_count != last + 1) return false;
    AstStmt **body = member->as.func_decl.body;
    AstStmt **all = ONE_NEW_N(cx->module->arena, AstStmt *, size + last + 1);
    uint32_t n = 0;
    for (uint32_t i = 0; i < at; i++) all[n++] = body[i];
    if (init) {
        if (!at) all[n++] = parts->as.func_decl.body[0];
        all[n++] = parts->as.func_decl.body[1];
    }
    for (uint32_t i = at; i < size; i++) all[n++] = body[i];
    all[n++] = parts->as.func_decl.body[last];
    member->as.func_decl.body = all;
    member->as.func_decl.body_count = n;
    return true;
}

static bool expand_actor(OneCx *cx, AstDecl *actor) {
    const uint32_t count = actor->as.type_decl.member_count;
    AstDecl **members = actor->as.type_decl.members;
    bool has_init = false, has_deinit = false, has_id = false, has_requirement = false;
    const AstType *system = NULL;
    for (uint32_t i = 0; i < count; i++) {
        const AstDecl *a = members[i];
        has_init |= a->kind == DECL_INIT;
        has_deinit |= a->kind == DECL_DEINIT;
        if (a->kind != DECL_TYPEALIAS) continue;
        const StrView name = a->as.alias_decl.name.name;
        if (sv_eq_cstr(name, "ActorSystem")) system = a->as.alias_decl.aliased_type;
        has_id |= sv_eq_cstr(name, "ID");
        has_requirement |= sv_eq_cstr(name, "SerializationRequirement");
    }
    const char *body = one_printf(cx->scratch,
        "%s%s%s"
        "nonisolated let id: ID\n"
        "nonisolated let actorSystem: ActorSystem\n"
        "private init(__remoteIdentity id: ID, system: ActorSystem) { self.id = id; self.actorSystem = system }\n"
        "static func resolve(id: ID, using system: ActorSystem) throws -> Self {\n"
        "  if let known = try system.resolve(id: id, as: Self.self) { return known }\n"
        "  return Self(__remoteIdentity: id, system: system)\n"
        "}\n%s%s",
        system ? "" : "typealias ActorSystem = DefaultDistributedActorSystem\n",
        has_id ? "" : "typealias ID = ActorSystem.ActorID\n",
        has_requirement ? "" : "typealias SerializationRequirement = ActorSystem.SerializationRequirement\n",
        has_init ? "" : local_init, has_deinit ? "" : "deinit { actorSystem.resignID(id) }\n");
    const AstDecl *temp = carrier(cx, actor, body);
    if (!temp) return false;
    const uint32_t extra = temp->as.type_decl.member_count;
    AstDecl **all = ONE_NEW_N(cx->module->arena, AstDecl *, count + extra);
    for (uint32_t i = 0; i < extra; i++) {
        AstDecl *a = temp->as.type_decl.members[i];
        if (a->kind == DECL_INIT && (a->mods & MOD_PRIVATE)) a->as.func_decl.remote_proxy_init = true;
        else if (a->kind != DECL_DEINIT) a->mods |= actor->mods & (MOD_PUBLIC | MOD_PACKAGE);
        all[i] = a;
    }
    for (uint32_t i = 0; i < count; i++) {
        AstDecl *member = members[i];
        if ((member->kind == DECL_INIT || member->kind == DECL_DEINIT) && !lifecycle(cx, member, system)) return false;
        all[extra + i] = member;
    }
    const uint32_t n = actor->as.type_decl.inherit_count;
    AstType **inherit = ONE_NEW_N(cx->module->arena, AstType *, n + 1);
    if (n) memcpy(inherit, actor->as.type_decl.inherits, n * sizeof(*inherit));
    inherit[n] = temp->as.type_decl.inherits[0];
    actor->as.type_decl.inherit_count = n + 1;
    actor->as.type_decl.inherits = inherit;
    actor->as.type_decl.members = all;
    actor->as.type_decl.member_count = count + extra;
    actor->as.type_decl.distributed_storage = true;
    actor->mods &= ~MOD_DISTRIBUTED;
    return true;
}

static bool void_result(const AstType *result) {
    return !result || (result->kind == TYPE_TUPLE && !result->as.tuple.elem_count) || names(result, "Void");
}

/* Keep the actor-isolated body separate. The callable entry first distinguishes a
 * local instance from a proxy, then either hops to that body or records exactly
 * the generic substitutions, arguments, error and result of this invocation. */
static AstDecl *make_thunk(OneCx *cx, AstDecl *method) {
    AstDecl signature = *method;
    signature.mods &= ~(MOD_DISTRIBUTED | MOD_RETHROWS);
    signature.mods |= MOD_ASYNC | MOD_THROWS | MOD_NONISOLATED;
    signature.as.func_decl.throws_type = NULL;
    signature.as.func_decl.body_count = 0;
    signature.as.func_decl.has_body = false;
    signature.as.func_decl.body = NULL;
    signature.text = sv_empty();
    const AstType *result = signature.as.func_decl.ret_type;
    const bool returns = !void_result(result);
    const bool throws = (method->mods & (MOD_THROWS | MOD_RETHROWS)) != 0;
    const char *why = NULL;
    const char *head = ds_print_decl(cx->scratch, &signature, NULL, &why);
    const char *type = returns ? ds_print_type(cx->scratch, result, NULL, &why) : NULL;
    if (!head || (returns && !type)) {
        one_refuse(cx, ONE_DECLS, ONE_WHY_UNKNOWN, ONE_CAP_ACTORS, method->loc,
                   "cannot spell the distributed method signature: %s", why ? why : "unknown type");
        return NULL;
    }
    const StrView name = method->as.func_decl.name.name;
    const char *local = one_printf(cx->module->arena, "__local_%.*s", (int)name.len, name.ptr);
    OneText body = {.arena = cx->scratch}, call = {.arena = cx->scratch};
    one_text(&body, "%s {\n  if __isRemoteActor(self) {\n"
                    "    let __target = RemoteCallTarget(\"\")\n"
                    "    var __encoder = self.actorSystem.makeInvocationEncoder()\n", head);
    one_text(&call, "return %sawait self.%s(", throws ? "try " : "", local);
    const AstGenericClause g = signature.as.func_decl.generics;
    for (uint32_t i = 0; i < g.param_count; i++) {
        StrView param = g.params[i].name.name;
        one_text(&body, "    try __encoder.recordGenericSubstitution(`%.*s`.self)\n", (int)param.len, param.ptr);
    }
    for (uint32_t i = 0; i < signature.as.func_decl.param_count; i++) {
        const AstParam *p = &signature.as.func_decl.params[i];
        StrView value = p->name.name, label = p->label.len ? p->label : value;
        if (i) one_text(&call, ", ");
        one_text(&body, "    try __encoder.recordArgument(RemoteCallArgument(label: ");
        if (sv_eq_cstr(label, "_")) one_text(&body, "nil");
        else {
            one_text(&body, "\"%.*s\"", (int)label.len, label.ptr);
            one_text(&call, "`%.*s`: ", (int)label.len, label.ptr);
        }
        one_text(&body, ", name: \"%.*s\", value: `%.*s`))\n", (int)value.len, value.ptr, (int)value.len, value.ptr);
        one_text(&call, "`%.*s`", (int)value.len, value.ptr);
    }
    one_text(&call, ")");
    if (throws) one_text(&body, "    try __encoder.recordErrorType(Error.self)\n");
    if (returns) one_text(&body, "    try __encoder.recordReturnType((%s).self)\n", type);
    one_text(&body, "    try __encoder.doneRecording()\n"
                    "    return try await self.actorSystem.remoteCall%s(on: self, target: __target, "
                    "invocation: &__encoder, throwing: %s.self", returns ? "" : "Void", throws ? "Error" : "Never");
    if (returns) one_text(&body, ", returning: (%s).self", type);
    one_text(&body, ")\n  }\n  %s\n}", call.items);
    AstDecl *temp = carrier(cx, method, body.items);
    if (!temp || temp->as.type_decl.member_count != 1) return NULL;
    AstDecl *thunk = temp->as.type_decl.members[0];
    const AstStmt *branch = thunk->as.func_decl.body_count ? thunk->as.func_decl.body[0] : NULL;
    const AstStmt *first = branch && branch->kind == STMT_IF && branch->as.if_stmt.then_count
                             ? branch->as.if_stmt.then_body[0] : NULL;
    const AstDecl *target = first && first->kind == STMT_DECL ? first->as.decl : NULL;
    AstExpr *create = target && target->kind == DECL_LET && target->as.var_decl.binding_count
                       ? target->as.var_decl.bindings[0].init : NULL;
    AstExpr *lit = create && create->kind == EXPR_CALL && create->as.call.arg_count == 1 ? create->as.call.args[0].value : NULL;
    if (!lit || lit->kind != EXPR_STRING) {
        one_refuse(cx, ONE_DECLS, ONE_WHY_BUG, ONE_CAP_ACTORS, method->loc, "the distributed entry has no target");
        return NULL;
    }
    /* The exported signature must identify the distributed entry even
     * after a module image has stripped its body and target literal. */
    thunk->mods |= MOD_DISTRIBUTED;
    thunk->as.func_decl.distributed_target = lit;
    thunk->as.func_decl.distributed_body = method;
    thunk->loc = method->loc;
    method->as.func_decl.name.name = sv_from_cstr(local);
    method->mods &= ~(MOD_DISTRIBUTED | MOD_PUBLIC | MOD_PACKAGE | MOD_FILEPRIVATE | MOD_OPEN);
    method->mods |= MOD_PRIVATE;
    method->text = sv_empty();
    return thunk;
}

static bool expand_methods(OneCx *cx, AstDecl *owner) {
    const uint32_t count = owner->as.type_decl.member_count;
    AstDecl **members = owner->as.type_decl.members;
    AstDecl **all = NULL;
    uint32_t size = count;
    for (uint32_t i = 0; i < count; i++) {
        AstDecl *m = members[i];
        if (m->kind != DECL_FUNC || !(m->mods & MOD_DISTRIBUTED) || !m->as.func_decl.has_body ||
            m->as.func_decl.distributed_target) continue;
        if (!all) {
            all = ONE_NEW_N(cx->module->arena, AstDecl *, 2 * count);
            memcpy(all, members, count * sizeof(*all));
        }
        AstDecl *entry = make_thunk(cx, m);
        if (!entry) return false;
        all[size++] = entry;
    }
    if (all) {
        owner->as.type_decl.members = all;
        owner->as.type_decl.member_count = size;
    }
    return true;
}

bool dcl_expand_distributed(OneCx *cx, AstDecl *decl) {
    switch (decl->kind) {
    case DECL_ACTOR: case DECL_STRUCT: case DECL_CLASS: case DECL_ENUM: case DECL_EXTENSION:
        for (uint32_t i = 0; i < decl->as.type_decl.member_count; i++)
            if (!dcl_expand_distributed(cx, decl->as.type_decl.members[i])) return false;
        if ((decl->kind == DECL_ACTOR || decl->kind == DECL_EXTENSION) && !expand_methods(cx, decl)) return false;
        return decl->kind != DECL_ACTOR || !(decl->mods & MOD_DISTRIBUTED) || expand_actor(cx, decl);
    default:
        return true;
    }
}
