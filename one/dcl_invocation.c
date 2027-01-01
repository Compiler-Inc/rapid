/*
 * A distributed invocation carries types that satisfy the transport's serialization
 * protocols. Its witness table must still accept an unconstrained generic argument.
 * Open that argument at the boundary, preserving the caller's generic ABI.
 */
#include "dcl_in.h"
#include "dcl_lists.h"
#include "expand_internal.h"

#include <string.h>

static const char *adapter(DclKnown role, bool unconstrained) {
    switch (role) {
    case DCL_K_ENCODE_ARGUMENT:
        return "@_implements(DistributedTargetInvocationEncoder, recordArgument(_:))\n"
               "mutating func __encodeArgument<T>(_ a: RemoteCallArgument<T>) throws {\n"
               "  let value = a.value as! any SerializationRequirement\n"
               "  try __encodeValue(value, a.label, a.name)\n"
               "}\n"
               "mutating func __encodeValue<T: SerializationRequirement>(_ value: T, _ label: String?, _ name: String) throws {\n"
               "  try recordArgument(RemoteCallArgument(label: label, name: name, value: value))\n"
               "}\n";
    case DCL_K_ENCODE_RESULT:
        return "@_implements(DistributedTargetInvocationEncoder, recordReturnType(_:))\n"
               "mutating func __encodeResult<T>(_ type: T.Type) throws {\n"
               "  let opened = type as! any SerializationRequirement.Type\n"
               "  try recordReturnType(opened)\n"
               "}\n";
    case DCL_K_DECODE_ARGUMENT:
        return "@_implements(DistributedTargetInvocationDecoder, decodeNextArgument())\n"
               "mutating func __decodeArgument<T>() throws -> T {\n"
               "  let opened = T.self as! any SerializationRequirement.Type\n"
               "  return try __decodeValue(opened) as! T\n"
               "}\n"
               "mutating func __decodeValue<T: SerializationRequirement>(_ type: T.Type) throws -> Any {\n"
               "  let result: T = try decodeNextArgument()\n"
               "  return result\n"
               "}\n";
    case DCL_K_DELIVER_RESULT:
        return "@_implements(DistributedTargetInvocationResultHandler, onReturn(value:))\n"
               "func __deliverResult<T>(value: T) async throws {\n"
               "  let opened = value as! any SerializationRequirement\n"
               "  try await onReturn(value: opened)\n"
               "}\n";
    case DCL_K_REMOTE_CALL:
        return "@_implements(DistributedActorSystem, remoteCall(on:target:invocation:throwing:returning:))\n"
               "func __remoteCall<A, E, R>(on actor: A, target: RemoteCallTarget, invocation: inout InvocationEncoder, "
               "throwing: E.Type, returning: R.Type) async throws -> R where A: DistributedActor, A.ID == ActorID, E: Error {\n"
               "  let opened = returning as! any SerializationRequirement.Type\n"
               "  let result: Any = try await remoteCall(on: actor, target: target, invocation: &invocation, "
               "throwing: throwing, returning: opened)\n"
               "  return result as! R\n"
               "}\n";
    case DCL_K_INVOKE_HANDLER:
        if (unconstrained)
            return "func invokeHandlerOnReturn(handler: ResultHandler, resultBuffer: UnsafeRawPointer, metatype: Any.Type) async throws {\n"
                   "  try await __invokeReturn(metatype, handler, resultBuffer)\n"
                   "}\n"
                   "func __invokeReturn<T, H: DistributedTargetInvocationResultHandler>(_ type: T.Type, _ handler: H, _ buffer: UnsafeRawPointer) async throws {\n"
                   "  try await handler.onReturn(value: buffer.load(as: T.self))\n"
                   "}\n";
        return "func invokeHandlerOnReturn(handler: ResultHandler, resultBuffer: UnsafeRawPointer, metatype: Any.Type) async throws {\n"
               "  let opened = metatype as! any SerializationRequirement.Type\n"
               "  try await __invokeReturn(opened, handler, resultBuffer)\n"
               "}\n"
               "func __invokeReturn<T: SerializationRequirement, H: DistributedTargetInvocationResultHandler>(_ type: T.Type, _ handler: H, _ buffer: UnsafeRawPointer) async throws {\n"
               "  let value = buffer.load(as: T.self)\n"
               "  try await handler.onReturn(value: value)\n"
               "}\n";
    default:
        return NULL;
    }
}

typedef struct {
    OneCx *cx;
    StrView name;
} SerializationBound;

/* Both the metatype cast and the helper's generic parameter need the protocols
 * of the serialization constraint. An alias can denote an explicit existential.
 * Use it as a component of a bound so it does not stand for the container. */
static DsWalk serialization_bound(void *ctx, AstType **slot, const DsScope *scope) {
    (void)scope;
    const SerializationBound *constraint = ctx;
    AstType *type = *slot;
    if (type->kind != TYPE_NAMED || type->as.named.base || !sv_eq(type->as.named.name.name, constraint->name)) return DS_GO;
    OneCx *cx = constraint->cx;
    AstType *bound = ONE_NEW(cx->module->arena, AstType);
    bound->kind = TYPE_COMPOSITION;
    bound->loc = type->loc;
    bound->as.comp.types = ONE_NEW(cx->module->arena, AstType *);
    bound->as.comp.types[0] = type;
    bound->as.comp.type_count = 1;
    *slot = bound;
    return DS_SKIP;
}

static bool add_adapter(OneCx *cx, const DclConf *conf, DclKnown role, const Dcl *req) {
    if (dcl_bounded_witness(cx, conf, req, NULL)) return true;
    /* The primary associated type supplies the serialization constraint. */
    DclList primary;
    DclWitness w;
    if (!dcl_primary(cx, conf->proto, &primary) || primary.count != 1 ||
        !dcl_witness(cx, conf, primary.items[0], &w) || !w.decl) return true;
    const Ty *bounds = dcl_type(cx, w.decl);
    if (!ty_is(bounds, TY_EXIST)) return true;
    const bool any = !bounds->as.exist.proto_count && !bounds->as.exist.any_object;
    const Dcl *method = role == DCL_K_INVOKE_HANDLER ? NULL : dcl_bounded_witness(cx, conf, req, bounds);
    if (!method && role != DCL_K_INVOKE_HANDLER) return true;
    const char *source = adapter(role, any);
    const char *why = NULL;
    SourceFile *parsed = one_parse_decls(cx, sv_from_cstr(one_printf(cx->scratch, "struct __Witness {\n%s}\n", source)), &why);
    const Dcl *where = conf->where;
    AstDecl *host = (AstDecl *)where->ast;
    if (!parsed || parsed->decl_count != 1 || parsed->decls[0]->kind != DECL_STRUCT)
        return one_refuse(cx, ONE_DECLS, ONE_WHY_BUG, ONE_CAP_ACTORS, host->loc,
                          "cannot form the serialization witness: %s", why ? why : "invalid declaration");
    SerializationBound constraint = {cx, primary.items[0]->name};
    const DsVisitor v = {.ctx = &constraint, .type = serialization_bound};
    ds_walk_decl(&v, &parsed->decls[0], NULL);
    const AstDecl *body = parsed->decls[0];
    const uint32_t count = body->as.type_decl.member_count;
    const uint32_t have = host->as.type_decl.member_count;
    AstDecl **all = ONE_NEW_N(cx->module->arena, AstDecl *, have + count);
    if (have) memcpy(all, host->as.type_decl.members, have * sizeof(*all));
    for (uint32_t i = 0; i < count; i++) {
        AstDecl *member = body->as.type_decl.members[i];
        member->loc = host->loc;
        member->text = sv_empty();
        if (conf->type->kind == DCL_CLASS) member->mods &= ~MOD_MUTATING;
        if (i) member->mods |= MOD_PRIVATE;
        else if (conf->type->access >= DCL_PUBLIC) member->mods |= MOD_PUBLIC;
        if (method && method->ast) member->mods |= method->ast->mods & (MOD_NONISOLATED | MOD_NONSENDING);
        dcl_mark_derived(cx, member);
        if (!dcl_add_member(cx, where, member, 0)) return false;
        all[have + i] = member;
    }
    host->as.type_decl.members = all;
    host->as.type_decl.member_count += count;
    /* Finding the associated type can have cached the list of explicit witnesses
     * before the adapters were entered. */
    dl_cell(cx, conf->type, DL_IMPLEMENTS)->state = DL_NEW;
    return true;
}

/* The actor expansion supplies these aliases even when their values are
 * implicit. Examining all fields would start checking property initializers
 * before the actor's conformances have been entered. */
static const Ty *actor_alias(OneCx *cx, const Dcl *actor, const char *name) {
    DclList members;
    if (!dcl_member_types(cx, actor, &members)) return NULL;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        if (d->kind == DCL_TYPEALIAS && sv_eq_cstr(d->name, name)) return dcl_type(cx, d);
    }
    return NULL;
}

/* A caller-isolated transport must receive the original caller's actor, including
 * when the invocation goes through the generic serialization witness. */
static void propagate_caller(OneCx *cx, const Dcl *entry) {
    AstDecl *method = (AstDecl *)entry->ast;
    const Dcl *actor = entry->parent->kind == DCL_EXTENSION ? dcl_nominal(cx, entry->parent) : entry->parent;
    if (!actor || actor->kind != DCL_ACTOR || !actor->ast || !actor->ast->as.type_decl.distributed_storage) return;
    const Dcl *system = ty_decl(actor_alias(cx, actor, "ActorSystem"));
    const AstType *result = method->as.func_decl.ret_type;
    const bool empty = !result || (result->kind == TYPE_TUPLE && !result->as.tuple.elem_count) ||
                       (result->kind == TYPE_NAMED && sv_eq_cstr(result->as.named.name.name, "Void"));
    const Dcl *req = dcl_known(cx, empty ? DCL_K_REMOTE_CALL_VOID : DCL_K_REMOTE_CALL);
    const DclConf *conf;
    DclWitness w;
    if (req && system && dcl_find_conformance_raw(cx, system, req->parent, &conf) && conf &&
        dcl_witness(cx, conf, req, &w) && w.decl && (dcl_mods(w.decl) & MOD_NONSENDING)) {
        method->mods |= MOD_NONSENDING;
        /* Member lookup may already have queried the entry's isolation. */
        dcl_facts_of(cx, entry)->iso.state = DCL_ASK_NEW;
    }
}

/* A concrete distributed actor encodes its identity, never its other stored
 * properties. The protocol extension provides both implementations, but only
 * when the identity supports both operations. Enter the conformances after
 * the system's associated types have been resolved, before checking bodies. */
static void actor_coding(OneCx *cx, const Dcl *actor) {
    const GenSig *sig;
    if (!dcl_sig(cx, actor, &sig)) return;
    const Dcl *system = ty_decl(actor_alias(cx, actor, "ActorSystem"));
    if (!system || (system->kind == DCL_ACTOR && system->ast && system->ast->as.type_decl.distributed_storage)) return;
    const Ty *id = actor_alias(cx, actor, "ID");
    if (!ty_known(id)) return;
    const Dcl *protocols[] = {dcl_known(cx, DCL_K_ENCODABLE), dcl_known(cx, DCL_K_DECODABLE)};
    const DclConf *existing[2];
    for (uint32_t i = 0; i < 2; i++) {
        const Dcl *proto = protocols[i];
        if (!proto || ty_conforms(cx, id, proto, sig, NULL) != TY_YES ||
            !dcl_find_conformance_raw(cx, actor, proto, &existing[i])) return;
    }
    if (existing[0] && existing[1]) return;

    AstDecl *decl = (AstDecl *)actor->ast;
    uint32_t count = decl->as.type_decl.inherit_count;
    DsCtx c;
    ds_init(&c, cx->module->arena, NULL);
    AstType **inherit = ONE_NEW_N(c.arena, AstType *, count + 2);
    if (count) memcpy(inherit, decl->as.type_decl.inherits, count * sizeof(*inherit));
    for (uint32_t i = 0; i < 2; i++) {
        if (existing[i]) continue;
        const Dcl *proto = protocols[i];
        AstType *type = ds_named_type(&c, proto->name, NULL, 0, actor->loc);
        type->as.named.base = ds_named_type(&c, dcl_module_of(proto)->name, NULL, 0, actor->loc);
        type->as.named.base->as.named.is_module = true;
        inherit[count++] = type;
    }
    decl->as.type_decl.inherits = inherit;
    decl->as.type_decl.inherit_count = count;
    /* Checking for explicit conformances can cache the original inheritance clause. */
    DclBody *body = dcl_body_of(cx, actor);
    body->heritage.state = DCL_ASK_NEW;
    body->stated_by = 0;
    dl_cell(cx, actor, DL_HERITAGE)->state = DL_NEW;
    dcl_lists_outdated(cx, actor);
}

bool dcl_derive_invocations(OneCx *cx) {
    static const DclKnown roles[] = {DCL_K_ENCODE_ARGUMENT, DCL_K_ENCODE_RESULT, DCL_K_DECODE_ARGUMENT,
                                     DCL_K_DELIVER_RESULT, DCL_K_REMOTE_CALL, DCL_K_INVOKE_HANDLER};
    DclTable *t = dcl_table(cx);
    const Dcl *actor = dcl_known(cx, DCL_K_DISTRIBUTED_ACTOR);
    if (!actor) return true;
    const uint32_t count = t->all.count;
    for (uint32_t i = 0; i < count; i++) {
        const Dcl *where = &t->all.items[i]->d;
        if (where->image || !where->ast || (where->kind != DCL_STRUCT && where->kind != DCL_CLASS &&
            where->kind != DCL_ENUM && where->kind != DCL_EXTENSION) || !where->ast->as.type_decl.inherit_count ||
            !dcl_imports_home_of(cx, where->file, actor)) continue;
        const Dcl *type = where->kind == DCL_EXTENSION ? dcl_nominal(cx, where) : where;
        const DclVec *protocols;
        const Ty *super;
        if (!type || !dcl_heritage(cx, where, &protocols, &super)) continue;
        for (uint32_t j = 0; j < protocols->count; j++) {
            for (uint32_t k = 0; k < sizeof roles / sizeof *roles; k++) {
                const Dcl *req = dcl_known(cx, roles[k]);
                const DclConf *conf;
                if (!req || req->parent != protocols->items[j] ||
                    !dcl_find_conformance_raw(cx, type, req->parent, &conf) || !conf || conf->where != where) continue;
                if (!add_adapter(cx, conf, roles[k], req)) return false;
            }
        }
    }
    for (uint32_t i = 0; i < count; i++) {
        const Dcl *d = &t->all.items[i]->d;
        if (!d->image && d->kind == DCL_ACTOR && d->ast && d->ast->as.type_decl.distributed_storage)
            actor_coding(cx, d);
        if (!d->image && d->kind == DCL_FUNC && d->ast && d->ast->as.func_decl.distributed_target)
            propagate_caller(cx, d);
    }
    return true;
}
