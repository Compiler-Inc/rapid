/* Declarations of an SDK image. RAPIDC_SDK_IMAGE names it; without one only the errors of opening are tested. */
#include "check.h"
#include "dcl_image.h"
#include "parser.h"
#include "sdk_image_format.h"
#include "sym.h"
#include "tl.h"
#include "ty.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/clonefile.h>
#include <unistd.h>

static OneCx *context(const char *image) {
    OneCx *cx = one_test_cx("M");
    OneOptions *o = (OneOptions *)(uintptr_t)cx->options;
    o->sdk_image_path = image;
    cx->module->opening = NULL;
    return cx;
}

static void done(OneCx *cx) {
    dcl_close_images(cx->module);
    one_test_cx_free(cx);
}

static void test_errors(void) {
    OneCx *cx = context(NULL);
    CHECK(!dcl_open_images(cx) && cx->refusals.count == 1);
    CHECK(!dcl_open_images(cx) && cx->refusals.count == 1);                  /* once */
    done(cx);
    cx = context("/nowhere/sdk.img");
    CHECK(!dcl_open_images(cx) && cx->refusals.count == 1);
    CHECK(cx->refusals.count && strstr(cx->refusals.items[0].text, "cannot be used") != NULL);
    done(cx);
    cx = context(__FILE__);
    CHECK(!dcl_open_images(cx) && cx->refusals.count == 1);
    done(cx);
}

static const char *const default_names[] = {"", " =generator", " =client", " =caller"};

/* "label:type =default, ... -> result" */
static const char *call_text(OneCx *cx, const Dcl *d) {
    const DclParam *items;
    uint32_t count;
    if (!d) return "no declaration";
    if (!dcl_params(cx, d, &items, &count)) return "parameters are not known";
    const char *text = "";
    for (uint32_t i = 0; i < count; i++) {
        text = one_printf(cx->arena, "%s%s%.*s:%s%s%s", text, i ? ", " : "", (int)items[i].label.len, items[i].label.ptr,
                          ty_str(cx, items[i].type), items[i].variadic ? "..." : "", default_names[items[i].def]);
    }
    return text;
}

static void list_found(OneCx *cx, const char *type, const char *name) {
    DclList found;
    if (!type || !dcl_lookup(cx, dcl_find_type(cx, "Swift", type), sv_make(name, (uint32_t)strcspn(name, "(")), &found)) return;
    for (uint32_t i = 0; i < found.count; i++) {
        fprintf(stderr, "    found in %.*s: %s\n", (int)found.items[i]->parent->name.len, found.items[i]->parent->name.ptr,
                ty_str(cx, dcl_type(cx, found.items[i])));
    }
}

static void check_func(OneCx *cx, const char *type, const char *name, const char *type_text, const char *call,
                       const char *symbol, DclReach reach) {
    const Dcl *d = dcl_find(cx, "Swift", type, name, NULL);
    if (!CHECK(d != NULL)) {
        fprintf(stderr, "    %s.%s\n", type ? type : "", name);
        list_found(cx, type, name);
        return;
    }
    const uint32_t before = cx->refusals.count;
    CHECK_STR(call_text(cx, d), call);
    CHECK_STR(dcl_image_symbol(cx, d, SDK_SYM_ENTITY), symbol);
    CHECK(dcl_reach(cx, d) == reach);
    CHECK_STR(ty_str(cx, dcl_type(cx, d)), type_text);
    for (uint32_t i = before; i < cx->refusals.count; i++) fprintf(stderr, "    refused: %s\n", cx->refusals.items[i].text);
}

static void test_slice_one(const char *image) {
    OneCx *cx = context(image);
    if (!CHECK(dcl_open_images(cx))) {
        for (uint32_t i = 0; i < cx->refusals.count; i++) fprintf(stderr, "%s\n", cx->refusals.items[i].text);
        done(cx);
        return;
    }
    const Dcl *swift = dcl_module(cx, sv_from_cstr("Swift")), *number = dcl_find_type(cx, "Swift", "Int");
    CHECK(swift && swift->kind == DCL_MODULE && swift == dcl_module(cx, sv_from_cstr("Swift")));
    CHECK(!dcl_module(cx, sv_from_cstr("NoSuchModule")));
    CHECK(number && number->kind == DCL_STRUCT && number->parent == swift && number == dcl_find_type(cx, "Swift", "Int"));
    CHECK(number && (number->flags & DCL_F_FROZEN) && !(number->flags & DCL_F_RESILIENT));
    CHECK(!dcl_find_type(cx, "Swift", "NoSuchType"));
    check_func(cx, NULL, "print(_:separator:terminator:)", "((Any)..., Swift.String, Swift.String) -> ()",
               ":Any..., separator:Swift.String =client, terminator:Swift.String =client",
               "$ss5print_9separator10terminatoryypd_S2StF", DCL_EXTERNAL);
    const Dcl *print = dcl_find(cx, "Swift", NULL, "print(_:separator:terminator:)", NULL);
    if (print) {
        CHECK_STR(dcl_image_default_symbol(cx, print, 0), NULL);
        CHECK_STR(dcl_image_default_symbol(cx, print, 1), NULL);

    }
    static const struct { const char *name, *result, *symbol; } operators[] = {
        {"+(_:_:)", "Swift.Int", "$sSi1poiyS2i_SitFZ"}, {"-(_:_:)", "Swift.Int", "$sSi1soiyS2i_SitFZ"},
        {"<(_:_:)", "Swift.Bool", "$sSi1loiySbSi_SitFZ"}, {"==(_:_:)", "Swift.Bool", "$sSi2eeoiySbSi_SitFZ"},
    };
    for (size_t i = 0; i < sizeof operators / sizeof operators[0]; i++) {
        const char *type = one_printf(cx->arena, "(Swift.Int, Swift.Int) -> %s", operators[i].result);
        check_func(cx, "Int", operators[i].name, type, ":Swift.Int, :Swift.Int", operators[i].symbol, DCL_EXTERNAL);
        const Dcl *d = dcl_find(cx, "Swift", "Int", operators[i].name, NULL);
        CHECK(d && (d->flags & DCL_F_STATIC) && dcl_nominal(cx, d) == number);
    }
    /* An open class: its library has only the entries that go through the table. */
    const Dcl *encoder = dcl_find_type(cx, "Foundation", "JSONEncoder");
    DclList found = {0};
    CHECK(encoder && dcl_lookup(cx, encoder, sv_from_cstr("outputFormatting"), &found) && found.count == 1);
    if (found.count == 1) {
        const Dcl *get = dcl_accessor(cx, found.items[0], DCL_GET), *set = dcl_accessor(cx, found.items[0], DCL_SET);
        CHECK(dcl_reach(cx, found.items[0]) == DCL_EXTERNAL);
        CHECK(get && set && dcl_reach(cx, get) == DCL_EXTERNAL && dcl_reach(cx, set) == DCL_EXTERNAL);
    }
    done(cx);
}

/* How values of library types are held, as `swiftc -emit-silgen` shows it for a parameter: `T` is trivial,
 * `@guaranteed T` is not, `@in_guaranteed T` is only behind an address. */
static void test_held(const char *image) {
    static const struct { const char *type; bool address_only, trivial; } types[] = {
        {"Swift.Int", false, true}, {"Swift.Double", false, true}, {"Swift.Bool", false, true}, {"Swift.String", false, false},
        {"Swift.Array<Swift.Int>", false, false}, {"Swift.Optional<Swift.Int>", false, true},
        {"Swift.Dictionary<Swift.String, Swift.Int>", false, false}, {"Foundation.URL", true, false},
        {"Foundation.Date", true, false},
        {"Swift.UnsafeMutablePointer<Swift.Optional<Swift.UnsafeMutablePointer<Swift.Int8>>>", false, true},
    };
    OneCx *cx = context(image);
    CHECK(dcl_open_images(cx));
    for (size_t i = 0; i < sizeof types / sizeof types[0]; i++) {
        const char *text = types[i].type, *why = "";
        const Ty *type = ty_parse(cx, &text, NULL, &why);
        const TlClass c = type ? tl_class(cx, type, NULL) : (TlClass){0};
        const Dcl *d = type ? ty_decl(type) : NULL;
        if (!CHECK(c.known)) {
            const Conf *conf;
            const Dcl *copyable = dcl_known(cx, DCL_K_COPYABLE);
            const Ty *asked = type && type->as.nominal.arg_count ? type->as.nominal.args[0] : type;
            fprintf(stderr, "    %s: %s; is its first argument copyable: %d\n", types[i].type, d ? dcl_why(cx, d) : why,
                    asked && copyable ? (int)ty_conforms(cx, asked, copyable, NULL, &conf) : -1);
        }
        CHECK(c.address_only == types[i].address_only && c.trivial == types[i].trivial && c.copyable);
    }
    done(cx);
}

/* What an interface proves about the memory of a property. `{ get set }` in a type whose layout may change proves nothing. */
static void test_storage(const char *image) {
    static const struct { const char *module, *type, *name; bool stored, maybe, settable; } props[] = {
        {"Swift", "Int", "_value", true, false, true}, {"Swift", "Range", "lowerBound", true, false, false},
        {"Swift", "Array", "count", false, false, false}, {"Swift", "Array", "hashValue", false, false, false},
        {"Foundation", "JSONEncoder", "outputFormatting", false, true, true},
        {"CoreFoundation", "CGPoint", "x", true, false, true},
    };
    OneCx *cx = context(image);
    CHECK(dcl_open_images(cx));
    for (size_t i = 0; i < sizeof props / sizeof props[0]; i++) {
        const Dcl *type = dcl_find_type(cx, props[i].module, props[i].type);
        DclList found = {0};
        DclStorage s = {0};
        const bool known = type && dcl_lookup(cx, type, sv_from_cstr(props[i].name), &found) && found.count &&
                           dcl_storage(cx, found.items[0], &s);
        if (!CHECK(known && s.stored == props[i].stored && s.maybe_stored == props[i].maybe && s.settable == props[i].settable)) {
            fprintf(stderr, "    %s.%s: found %u, known %d, stored %d %d, settable %d %s\n", props[i].type, props[i].name, found.count,
                    known, s.stored, s.maybe_stored, s.settable, found.count ? dcl_why(cx, found.items[0]) : "");
        }
    }
    done(cx);
}

/* `-default-isolation MainActor` of the compiled module says nothing about a library. */
static void test_isolation(const char *image) {
    static const struct { const char *module, *type, *name; DclIsoKind kind; } decls[] = {
        {"Swift", "Array", NULL, DCL_ISO_NONE}, {"Swift", "Array", "count", DCL_ISO_NONE}, {"Swift", "Array", "append", DCL_ISO_NONE},
        {"Foundation", "URL", NULL, DCL_ISO_NONE}, {"UIKit", "UIView", NULL, DCL_ISO_GLOBAL_ACTOR},
        {"UIKit", "UIView", "addSubview", DCL_ISO_GLOBAL_ACTOR},
    };
    OneCx *cx = context(image);
    ((OneOptions *)(uintptr_t)cx->options)->default_main_actor = true;
    CHECK(dcl_open_images(cx));
    for (size_t i = 0; i < sizeof decls / sizeof decls[0]; i++) {
        const Dcl *d = dcl_find_type(cx, decls[i].module, decls[i].type);
        DclList found = {0};
        if (d && decls[i].name) d = dcl_lookup(cx, d, sv_from_cstr(decls[i].name), &found) && found.count ? found.items[0] : NULL;
        if (!CHECK(d && dcl_isolation(cx, d).kind == decls[i].kind)) {
            fprintf(stderr, "    %s.%s: isolation %d %s\n", decls[i].type, decls[i].name ? decls[i].name : "",
                    d ? (int)dcl_isolation(cx, d).kind : -1, d ? dcl_why(cx, d) : "not found");
        }
    }
    done(cx);
}

/* The image has a conformance only at the class that states it. */
static void test_inherited_conformance(const char *image) {
    OneCx *cx = context(image);
    CHECK(dcl_open_images(cx));
    const Dcl *literal = dcl_find_type(cx, "Swift", "ExpressibleByStringLiteral");
    static const char *const classes[] = {"NSString", "NSMutableString"};
    for (size_t i = 0; literal && i < 2; i++) {
        const Dcl *d = dcl_find_type(cx, "Foundation", classes[i]);
        const Conf *conf = NULL;
        const TyAnswer answer = d ? ty_conforms(cx, ty_nominal(cx, d, NULL, 0), literal, NULL, &conf) : TY_CANNOT_TELL;
        if (!CHECK(answer == TY_YES)) fprintf(stderr, "    %s: %d %s\n", classes[i], (int)answer, d ? dcl_why(cx, d) : "not found");
    }
    CHECK(literal != NULL);
    done(cx);
}

/* A pack parameter as an argument of its own type, and `repeat each T` written for a pack. The names are stock ones. */
static void test_pack_names(const char *image) {
    OneCx *cx = context(image);
    CHECK(dcl_open_images(cx));
    const Dcl *tuple = dcl_find_type(cx, "Charts", "BuilderTuple"), *content = dcl_find_type(cx, "Charts", "Chart3DContent");
    const DclConf *conf = NULL;
    const char *name = tuple && content && dcl_find_conformance(cx, tuple, content, &conf) && conf ? sym_conformance(cx, conf) : NULL;
    CHECK(name && !strcmp(name, "$s6Charts12BuilderTupleVyxxQp_QPGAA14Chart3DContentAARvzAaERzlMc"));
    const Dcl *builder = dcl_find_type(cx, "SwiftUI", "ViewBuilder");
    DclList found = {0};
    bool written = false;
    CHECK(builder && dcl_lookup(cx, builder, sv_from_cstr("buildBlock"), &found));
    for (uint32_t i = 0; i < found.count; i++) {
        name = sym_func(cx, (TlFuncRef){.decl = found.items[i], .entry = TL_ENTRY_SELF});
        written = written || (name && !strcmp(name, "$s7SwiftUI11ViewBuilderV10buildBlockyAA12TupleContentVyxxQp_QPGxxQpRvzlFZ"));
    }
    CHECK(written);
    done(cx);
}

/* Two files of a module: the first one imports a module that re-exports another one, the second one none. */
static void test_imports_of_a_file(const char *image) {
    static const char *const texts[] = {"import Foundation\n", "struct Own {}\n"};
    OneCx *cx = context(image);
    Arena *arena = cx->module->arena;
    OneFile sources[2] = {{.path = "a.swift"}, {.path = "b.swift"}};
    cx->module->files = sources;
    cx->module->file_count = 2;
    CHECK(dcl_open_images(cx));
    for (uint32_t i = 0; i < 2; i++) {
        ParseResult result = {0};
        SourceFile *file = parse_source_file(arena, arena_copy_cstr(arena, texts[i]), (uint32_t)strlen(texts[i]), &result);
        CHECK(file && result.ok && dcl_add_source(cx, file, i));
    }
    CHECK(dcl_infer_all(cx));
    const Dcl *date = dcl_find_type(cx, "Foundation", "Date"), *text = dcl_find_type(cx, "Swift", "String");
    const Dcl *own = dcl_find_type(cx, "M", "Own"), *object = dcl_find_type(cx, "ObjectiveC", "NSObject");
    const Dcl *view = dcl_find_type(cx, "SwiftUI", "Text");
    CHECK(date && dcl_imports_home_of(cx, 0, date) && !dcl_imports_home_of(cx, 1, date));
    CHECK(object && dcl_imports_home_of(cx, 0, object) && !dcl_imports_home_of(cx, 1, object));
    CHECK(text && dcl_imports_home_of(cx, 0, text) && dcl_imports_home_of(cx, 1, text));
    CHECK(own && dcl_imports_home_of(cx, 0, own) && dcl_imports_home_of(cx, 1, own));
    CHECK(view && !dcl_imports_home_of(cx, 0, view) && !dcl_imports_home_of(cx, 1, view));
    done(cx);
}

/* A copy of the image in which the kind of one declaration makes no sense. */
static bool damage(const char *image, const char *copy, SdkDeclId id) {
    SdkImgHeader head;
    const uint32_t kind = 200;
    (void)unlink(copy);
    if (clonefile(image, copy, 0) != 0) return false;
    FILE *f = fopen(copy, "r+b");
    if (!f) return false;
    bool ok = fread(&head, sizeof head, 1, f) == 1;
    const uint64_t at = head.sections[SDK_SEC_DECLS].offset + id * sizeof(SdkImgDecl) + offsetof(SdkImgDecl, kind);
    ok = ok && fseeko(f, (off_t)at, SEEK_SET) == 0 && fwrite(&kind, sizeof kind, 1, f) == 1;
    return (fclose(f) == 0) && ok;
}

static uint32_t id_of(const char *image, const char *type, const char *name) {
    OneCx *cx = context(image);
    uint32_t id = 0;
    if (dcl_open_images(cx)) {
        const Dcl *d = name ? dcl_find(cx, "Swift", type, name, NULL) : dcl_find_type(cx, "Swift", type);
        id = d ? d->image_id : 0;
    }
    done(cx);
    return id;
}

/* A candidate that cannot be read must not leave the others looking like the whole answer. */
static void test_damaged(const char *image, const char *copy) {
    OneCx *cx;
    DclList found;
    CHECK(damage(image, copy, id_of(image, NULL, "print(_:separator:terminator:to:)")));
    cx = context(copy);
    CHECK(dcl_open_images(cx));
    CHECK(!dcl_find(cx, "Swift", NULL, "print(_:separator:terminator:)", NULL));
    CHECK(dcl_find(cx, "Swift", NULL, "debugPrint(_:separator:terminator:)", NULL) != NULL);
    done(cx);

    const uint32_t mixed = id_of(image, "String", "+(_:_:)"), same = id_of(image, "String", "append(contentsOf:)");
    CHECK(damage(image, copy, mixed ? mixed : same));
    cx = context(copy);
    CHECK(dcl_open_images(cx));
    const Dcl *text = dcl_find_type(cx, "Swift", "String");
    if (CHECK(text != NULL)) {
        CHECK(!dcl_lookup(cx, text, mixed ? sv_from_cstr("+") : sv_from_cstr("append"), &found));
        CHECK(dcl_why(cx, text)[0] != 0);
        CHECK(dcl_lookup(cx, text, sv_from_cstr("count"), &found) && found.count == 1);
    }
    done(cx);

    CHECK(damage(image, copy, id_of(image, "String", NULL)));
    cx = context(copy);
    CHECK(dcl_open_images(cx));
    CHECK(!dcl_find_type(cx, "Swift", "String"));
    const Dcl *print = dcl_find(cx, "Swift", NULL, "print(_:separator:terminator:)", NULL);
    CHECK(print && !ty_known(dcl_type(cx, print)));
    done(cx);
    (void)unlink(copy);
}

/* Generic requirements that the image does not know are not the same as none. */
static void test_unknown_generics(const char *image) {
    OneCx *cx = context(image);
    char err[256];
    SdkImage *sdk = sdk_image_open(image, err, sizeof err);
    uint32_t seen = 0;
    if (!CHECK(dcl_open_images(cx) && sdk)) return;
    for (SdkDeclId id = 1; id <= sdk_decl_count(sdk) && seen < 200; id++) {
        SdkDecl s;
        const GenSig *sig;
        if (!sdk_decl(sdk, id, &s) || !(s.flags & SDK_DECL_GENERICS_UNKNOWN)) continue;
        const Dcl *d = dcl_image_decl(cx, id);
        if (!d) continue;
        if (!seen++) printf("unknown generics: %s in module %u\n", s.full_name, s.module);
        CHECK(!dcl_sig(cx, d, &sig) && dcl_why(cx, d)[0] != 0);
        if (d->kind == DCL_FUNC) CHECK(!ty_known(dcl_type(cx, d)));
    }
    CHECK(seen > 0);
    sdk_image_close(sdk);
    done(cx);
}

/* What has another name in Swift 6 mode is found in mode 5 only. */
static void test_mode_names(const char *image) {
    char err[256];
    SdkImage *sdk = sdk_image_open(image, err, sizeof err);
    if (!CHECK(sdk != NULL)) return;
    for (uint32_t mode = 5; mode <= 6; mode++) {
        OneCx *cx = context(image);
        uint32_t seen = 0;
        ((OneOptions *)(uintptr_t)cx->options)->language_mode = mode;
        if (!CHECK(dcl_open_images(cx))) return;
        for (SdkDeclId id = 1; id <= sdk_decl_count(sdk); id++) {
            SdkDecl s;
            SdkModule m;
            if (!sdk_decl(sdk, id, &s) || !(s.flags & SDK_DECL_MODE_NAME) || s.parent || s.kind == DECL_FUNC) continue;
            if (!CHECK(sdk_module(sdk, s.module, &m))) continue;
            const Dcl *d = dcl_find_type(cx, m.name, s.name);
            /* in mode 6 it may be another one of that name, from a module that this one re-exports */
            if (!CHECK((d && d->image_id == id) == (mode == 5))) printf("%s.%s in mode %u\n", m.name, s.name, mode);
            seen++;
        }
        CHECK(seen > 0);
        done(cx);
    }
    sdk_image_close(sdk);
}

/* A macro is found through its module, whatever else has its name there, and says by what it is implemented. */
static void test_macros(const char *image) {
    char err[256];
    SdkImage *sdk = sdk_image_open(image, err, sizeof err);
    OneCx *cx = context(image);
    if (!CHECK(sdk != NULL) || !CHECK(dcl_open_images(cx))) return;
    uint32_t seen = 0, shared = 0;
    for (SdkDeclId id = 1; id <= sdk_decl_count(sdk); id++) {
        SdkDecl s;
        SdkModule m;
        if (!sdk_decl(sdk, id, &s) || s.kind != DECL_MACRO || !CHECK(sdk_module(sdk, s.module, &m))) continue;
        const StrView module = sv_from_cstr(m.name), name = sv_from_cstr(s.name);
        const Dcl *found = NULL;
        for (int freestanding = 0; freestanding < 2; freestanding++) {
            DclList list;
            if (!CHECK(dcl_macros(cx, 0, module, name, freestanding, &list))) printf("%s.%s\n", m.name, s.name);
            for (uint32_t i = 0; i < list.count; i++) {
                CHECK(sv_eq(dcl_module_of(list.items[i])->name, module));
                if (list.items[i]->image_id == id) found = list.items[i];
            }
        }
        /* `#line` and the like are of the language: `= Builtin.LineMacro` */
        const AstExpr *init = found && found->ast ? found->ast->as.macro_decl.init : NULL;
        if (!CHECK(init && (init->kind != EXPR_POUND_EXPR || dcl_macro_impl(cx, found)))) printf("%s.%s\n", m.name, s.name);
        shared += dcl_find_type(cx, m.name, s.name) != NULL;
        seen++;
    }
    printf("macros: %u, %u of them have the name of a type\n", seen, shared);
    CHECK(seen > 0 && shared > 0);
    sdk_image_close(sdk);
    done(cx);
}

int main(int argc, char **argv) {
    (void)argc;
    const char *image = getenv("RAPIDC_SDK_IMAGE");
    test_errors();
    if (image) {
        char copy[1024];
        snprintf(copy, sizeof copy, "%s.damaged", argv[0]);
        test_slice_one(image);
        test_held(image);
        test_storage(image);
        test_isolation(image);
        test_inherited_conformance(image);
        test_pack_names(image);
        test_imports_of_a_file(image);
        test_unknown_generics(image);
        test_mode_names(image);
        test_macros(image);
        test_damaged(image, copy);
    } else puts("no RAPIDC_SDK_IMAGE: only the errors of opening are tested");
    return check_done("image");
}
