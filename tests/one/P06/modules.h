/* modules.h: modules for the tests of P06, made from source texts in memory, and a dump of everything that dcl.h says
 * about the declarations of one. */
#ifndef P06_MODULES_H
#define P06_MODULES_H

#include "dcl_in.h"
#include "module_image.h"

#include "desugar.h"
#include "parser.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "../P01/check.h"

typedef struct TestFile { const char *path, *text; } TestFile;

static const char p06_prelude[] =
    "// module: Swift\n"
    "public protocol Copyable {}\n"
    "public protocol Escapable {}\n"
    "public protocol Sendable {}\n"
    "public protocol Error : Sendable {}\n"
    "public protocol Equatable { static func == (lhs: Self, rhs: Self) -> Bool }\n"
    "public protocol Hashable : Equatable { var hashValue: Int { get } }\n"
    "public protocol Comparable : Equatable { static func < (lhs: Self, rhs: Self) -> Bool }\n"
    "public protocol RawRepresentable { associatedtype RawValue\n init?(rawValue: RawValue); var rawValue: RawValue { get } }\n"
    "public protocol CustomStringConvertible { var description: String { get } }\n"
    "public protocol Sequence<Element> { associatedtype Element }\n"
    "public protocol ExpressibleByNilLiteral {}\n"
    "@frozen public struct Bool {}\n"
    "@frozen public struct Int : Hashable { public var hashValue: Int { get }\n public static func == (lhs: Int, rhs: Int) -> Bool }\n"
    "@frozen public struct UInt {}\n"
    "@frozen public struct Double {}\n"
    "@frozen public struct Float {}\n"
    "@frozen public struct Int32 {}\n@frozen public struct UInt32 {}\n@frozen public struct UInt8 {}\n@frozen public struct Int64 {}\n"
    "@frozen public struct Int8 {}\n"
    "@frozen public struct Int16 {}\n@frozen public struct UInt16 {}\n@frozen public struct UInt64 {}\npublic typealias CChar = Int8\n"
    "@frozen public struct UnsafePointer<Pointee> {}\n@frozen public struct UnsafeMutablePointer<Pointee> {}\n"
    "@frozen public struct OpaquePointer {}\n"
    "@frozen public struct String : Hashable { public var hashValue: Int { get }\n public static func == (lhs: String, rhs: String) -> Bool }\n"
    "@frozen public struct StaticString {}\n"
    "@frozen public enum Never {}\n"
    "public typealias Void = ()\n"
    "@frozen public enum Optional<Wrapped> { case none\n case some(Wrapped) }\n"
    "@frozen public struct Array<Element> : Sequence {}\n"
    "@frozen public struct Dictionary<Key : Hashable, Value> {}\n"
    "public protocol _ObjectiveCBridgeable { associatedtype _ObjectiveCType : AnyObject }\n"
    "// module: _Concurrency\n"
    "import Swift\n"
    "public protocol Actor : AnyObject, Sendable { nonisolated var unownedExecutor: UnownedSerialExecutor { get } }\n"
    "@frozen public struct UnownedSerialExecutor {}\n"
    "public protocol GlobalActor { associatedtype ActorType : Actor\n static var shared: ActorType { get } }\n"
    "@globalActor public final actor MainActor : GlobalActor { public static let shared: MainActor }\n";

static OneOptions *test_options(OneCx *cx) { return (OneOptions *)(uintptr_t)cx->options; }

static SourceFile *test_parse(OneCx *cx, const char *name, const char *text) {
    ParseResult result;
    SourceFile *file = parse_source_file(cx->module->arena, text, (uint32_t)strlen(text), &result);
    if (!CHECK(result.ok)) fprintf(stderr, "    %s:%u: %s\n", name, result.first_error.loc.line, result.first_error.msg);
    return file;
}

static void show_refusals(const OneCx *cx, const char *where) {
    for (uint32_t i = 0; i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        if (r->why == ONE_WHY_TODO) continue;               /* a function of another package */
        fprintf(stderr, "    %s: %s %s %u:%u %s\n", where, one_why_name(r->why), r->place, r->loc.line, r->loc.col, r->text);
    }
}

/* What pipe_open does, without expansion. */
static inline OneCx *test_open(const char *name, const OneOptions *with, const TestFile *files, uint32_t count) {
    OneCx *cx = one_test_cx(name);
    const char *why = "";
    if (with) {
        OneOptions *o = test_options(cx);
        o->language_mode = with->language_mode;
        o->default_main_actor = with->default_main_actor;
        o->features = with->features;
        o->feature_count = with->feature_count;
        o->evolution = with->evolution;
        o->testable = with->testable;
        o->package_name = with->package_name;
        o->module_images = with->module_images;
        o->module_image_count = with->module_image_count;
        o->bridging_header = with->bridging_header;
        o->module_maps = with->module_maps;
        o->module_map_count = with->module_map_count;
        o->include_dirs = with->include_dirs;
        o->include_dir_count = with->include_dir_count;
        o->framework_dirs = with->framework_dirs;
        o->framework_dir_count = with->framework_dir_count;
        if (with->sdk_path) o->sdk_path = with->sdk_path;
    }
    cx->module->opening = cx;
    cx->module->files = ONE_NEW_N(cx->module->arena, OneFile, count);
    cx->module->file_count = count;
    for (uint32_t i = 0; i < count; i++) {
        cx->module->files[i] = (OneFile){.path = files[i].path, .source = test_parse(cx, files[i].path, files[i].text)};
    }
    if (!CHECK(dcl_add_prelude(cx, p06_prelude, sizeof p06_prelude - 1, &why))) fprintf(stderr, "    %s\n", why);
    CHECK(dcl_add_headers(cx));
    CHECK(dcl_add_module_images(cx));
    for (uint32_t i = 0; i < count; i++) CHECK(dcl_add_names(cx, cx->module->files[i].source, i));
    for (uint32_t i = 0; i < count; i++) CHECK(dcl_add_members(cx, cx->module->files[i].source, i));
    return cx;
}

/* ---- The dump ---- DCL_F_RESILIENT is left out: a module knows the layout of its own types. */

static const char *dump_iso(OneCx *cx, const Dcl *d) {
    const DclIso iso = dcl_isolation(cx, d);
    return one_printf(cx->arena, "%d.%u.%s", (int)iso.kind, iso.param, iso.actor ? ty_str(cx, iso.actor) : "");
}

static const char *dump_expr(OneCx *cx, const AstExpr *e) {
    const char *why = NULL;
    const char *text = e ? ds_print_expr(cx->arena, e, NULL, &why) : "-";
    return text ? text : "?";
}

static void dump_params(OneCx *cx, OneText *out, const Dcl *d) {
    const DclParam *p;
    uint32_t count;
    if (!dcl_params(cx, d, &p, &count)) {
        one_text(out, " params:?");
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        one_text(out, "\n      (%.*s %.*s %s %d%d%d%d%d def %d %s %s)", (int)p[i].label.len, p[i].label.ptr, (int)p[i].name.len,
                 p[i].name.ptr, ty_str(cx, p[i].type), (int)p[i].own, p[i].variadic, p[i].autoclosure, p[i].isolated,
                 p[i].sending, (int)p[i].def, dump_expr(cx, p[i].expr), p[i].builder ? dcl_full_name(cx, p[i].builder) : "-");
    }
}

static void dump_storage(OneCx *cx, OneText *out, const Dcl *d) {
    DclStorage s;
    if (!dcl_storage(cx, d, &s)) {
        one_text(out, " storage:?");
        return;
    }
    one_text(out, " storage:%d%d%d%d%d%d%d written %x entries %x init %s", s.stored, s.settable, s.observed, s.is_ref, (int)s.ref,
             s.get_mutating, s.set_nonmutating, s.written, s.entry_points, dump_expr(cx, s.init));
    for (DclAcc a = DCL_GET; a < DCL_ACC_COUNT; a++) {
        const Dcl *acc = dcl_accessor(cx, d, a);
        if (acc) one_text(out, "\n      %s %x %d", dcl_full_name(cx, acc), acc->flags, (int)acc->access);
    }
}

static void dump_heritage(OneCx *cx, OneText *out, const Dcl *d) {
    const DclVec *protocols;
    const Ty *superclass;
    if (!dcl_heritage(cx, d, &protocols, &superclass)) {
        one_text(out, " clause:?");
        return;
    }
    if (superclass) one_text(out, " : %s", ty_str(cx, superclass));
    for (uint32_t i = 0; i < protocols->count; i++) one_text(out, " : %s", dcl_full_name(cx, protocols->items[i]));
}

/* The alias that stands for an associated type is entered when somebody asks for the witness, in either module. */
static bool is_made_on_demand(const Dcl *d) { return d->kind == DCL_TYPEALIAS && !d->ast; }

static void dump_decl(OneCx *cx, OneText *out, const Dcl *d) {
    if (is_made_on_demand(d)) return;
    const GenSig *sig = NULL;
    const char *private_name = dcl_discriminator(cx, d);
    const bool has_members = dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_EXTENSION;
    one_text(out, "%s kind %d flags %x access %d/%d id %s", dcl_full_name(cx, d), (int)d->kind, d->flags & ~(uint32_t)DCL_F_RESILIENT, (int)d->access,
             (int)dcl_formal_access(d), private_name ? private_name : "-");
    if (!dcl_sig(cx, d, &sig)) one_text(out, " sig:? %s", getenv("P06_WHY") ? dcl_why(cx, d) : "");
    else if (sig) {
        one_text(out, " ");
        ty_print_sig(out, sig);
    }
    if (d->kind != DCL_EXTENSION) one_text(out, " type %s", ty_str(cx, dcl_type(cx, d)));
    one_text(out, " iso %s", dump_iso(cx, d));
    if (d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_SUBSCRIPT || d->kind == DCL_CASE) dump_params(cx, out, d);
    if (d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT) dump_storage(cx, out, d);
    if (d->kind == DCL_ASSOC || has_members) dump_heritage(cx, out, d);
    one_text(out, "\n");
    if (!has_members) return;
    DclList members;
    if (!dcl_members(cx, d, &members)) one_text(out, "  members:?\n");
    else for (uint32_t i = 0; i < members.count; i++) dump_decl(cx, out, members.items[i]);
}

static inline const char *dump_module(OneCx *cx, const char *name) {
    OneText out = {.arena = cx->arena};
    const Dcl *module = dcl_module(cx, sv_from_cstr(name));
    if (!CHECK(module != NULL)) return "";
    const DclMod *mod = dcl_rec(module)->mod;
    for (uint32_t f = 0; f < mod->files.count; f++) {
        one_text(&out, "-- file %u\n", f);
        for (uint32_t i = 0; i < mod->files.items[f]->top.count; i++) dump_decl(cx, &out, mod->files.items[f]->top.items[i]);
    }
    return out.count ? out.items : "";
}

/* The first line that differs. */
static inline bool same_dump(const char *what, const char *a, const char *b) {
    if (CHECK(!strcmp(a, b))) return true;
    while (*a && *b) {
        const size_t n = strcspn(a, "\n"), m = strcspn(b, "\n");
        if (n != m || strncmp(a, b, n) != 0) {
            fprintf(stderr, "    %s:\n    source %.*s\n    image  %.*s\n", what, (int)n, a, (int)m, b);
            return false;
        }
        a += n + (a[n] != 0);
        b += m + (b[m] != 0);
    }
    fprintf(stderr, "    %s: one of them ends early\n", what);
    return false;
}

#endif /* P06_MODULES_H */
