/*
 * records.c: compiles only the Objective-C records of a Swift file and writes them to an object.
 *
 *     P35 <prelude.swift> <library.swift> <file.swift> <out.o>
 *
 * Library modules are source; what only a header knows is in the table below. The metadata of each class is reduced to
 * the five words that Objective-C reads. run.sh compares the result with the records of the stock compiler.
 */
#include "rec_objc.h"

#include "dcl_in.h"
#include "parser.h"

#include <time.h>

/* ---- Facts of headers ---- */

typedef struct Fact { const char *of; SdkForeignKind kind; const char *name, *selector, *encoding; uint32_t size; } Fact;
static const Fact facts[] = {
    {"ObjectiveC.NSObject.isEqual(_:)", SDK_FOREIGN_OBJC_METHOD, "", "isEqual:", "B24@0:8@16", 0},
    {"ObjectiveC.NSObject.value(forKey:)", SDK_FOREIGN_OBJC_METHOD, "", "valueForKey:", "@24@0:8@16", 0},
    {"ObjectiveC.NSObject.automaticallyNotifiesObservers(forKey:)", SDK_FOREIGN_OBJC_METHOD, "",
     "automaticallyNotifiesObserversForKey:", "B24@0:8@16", 0},
    {"CoreFoundation.CGPoint", SDK_FOREIGN_STRUCT, "CGPoint", "", "{CGPoint=dd}", 16},
    {"CoreFoundation.CGSize", SDK_FOREIGN_STRUCT, "CGSize", "", "{CGSize=dd}", 16},
    {"CoreFoundation.CGRect", SDK_FOREIGN_STRUCT, "CGRect", "", "{CGRect={CGPoint=dd}{CGSize=dd}}", 32},
    {"Foundation.NSRange", SDK_FOREIGN_STRUCT, "_NSRange", "", "{_NSRange=QQ}", 16},
    {"Foundation.URLResponse", SDK_FOREIGN_OBJC_CLASS, "NSURLResponse", "", "", 0},
    {"Foundation.UserDefaults", SDK_FOREIGN_OBJC_CLASS, "NSUserDefaults", "", "", 0},
    {"UIKit.UIView.init(frame:)", SDK_FOREIGN_OBJC_METHOD, "", "initWithFrame:", "@48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16", 0},
    {"UIKit.UILabel.init(frame:)", SDK_FOREIGN_OBJC_METHOD, "", "initWithFrame:", "@48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16", 0},
    {"UIKit.UIView.init(coder:)", SDK_FOREIGN_OBJC_METHOD, "", "initWithCoder:", "@24@0:8@16", 0},
    {"UIKit.UILabel.init(coder:)", SDK_FOREIGN_OBJC_METHOD, "", "initWithCoder:", "@24@0:8@16", 0},
    {"UIKit.UIViewController.init(coder:)", SDK_FOREIGN_OBJC_METHOD, "", "initWithCoder:", "@24@0:8@16", 0},
    {"UIKit.UIViewController.init(nibName:bundle:)", SDK_FOREIGN_OBJC_METHOD, "", "initWithNibName:bundle:",
     "@32@0:8@16@24", 0},
};

static bool from_header(const Dcl *d) {
    while (d->parent && !dcl_is_type(d) && d->kind != DCL_PROTOCOL) d = d->parent;
    return (d->flags & DCL_F_OBJC) != 0;
}

const struct SdkForeign *dcl_foreign(OneCx *cx, const Dcl *d) {
    if (!d->image || d->kind == DCL_MODULE || d->kind == DCL_EXTENSION || d->kind == DCL_PARAM) return NULL;
    const char *name = dcl_full_name(cx, d);
    struct SdkForeign *f = ONE_NEW(cx->arena, struct SdkForeign);
    f->c_name = f->selector = f->setter = f->encoding = f->setter_encoding = f->c_type = "";
    for (size_t i = 0; i < sizeof(facts) / sizeof(*facts); i++) {
        if (strcmp(facts[i].of, name)) continue;
        f->kind = facts[i].kind;
        f->c_name = facts[i].name;
        f->selector = facts[i].selector;
        f->encoding = facts[i].encoding;
        f->size = facts[i].size;
        if (f->kind == SDK_FOREIGN_STRUCT) f->c_type = one_printf(cx->arena, "struct %s", f->c_name);
        return f;
    }
    if (!from_header(d) || !(d->flags & DCL_F_OBJC)) return NULL;
    f->c_name = f->selector = one_printf(cx->arena, "%.*s", (int)d->name.len, d->name.ptr);
    f->kind = d->kind == DCL_CLASS ? SDK_FOREIGN_OBJC_CLASS : d->kind == DCL_PROTOCOL ? SDK_FOREIGN_OBJC_PROTOCOL
            : d->kind == DCL_VAR ? SDK_FOREIGN_OBJC_PROPERTY : SDK_FOREIGN_OBJC_METHOD;
    if (d->kind == DCL_INIT) f->encoding = "@16@0:8";
    return f;
}

/* ---- The one thunk that belongs to a class ---- */

const char *real_rq_objc_thunk(OneCx *cx, TlFuncRef f, SrcLoc loc);

const char *rq_objc_thunk(OneCx *cx, TlFuncRef f, SrcLoc loc) {
    if (!dcl_is_type(f.decl)) return real_rq_objc_thunk(cx, f, loc);
    const char *metadata = sym_metadata(cx, f.decl);
    return metadata ? one_printf(cx->arena, "%.*sfETo", (int)strlen(metadata) - 1, metadata) : NULL;
}

/* ---- Files ---- */

static char *read_text(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f || fseek(f, 0, SEEK_END)) return NULL;
    const long length = ftell(f);
    char *text = length < 0 ? NULL : malloc((size_t)length + 1);
    rewind(f);
    *size = text ? fread(text, 1, (size_t)length, f) : 0;
    if (text) text[*size] = '\0';
    fclose(f);
    return text;
}

/* `end`: only what stands in front of that line. */
static bool add_library(OneCx *cx, const char *path, const char *end) {
    size_t size;
    const char *why = "it cannot be read";
    char *text = read_text(path, &size);
    char *stop = text && end ? strstr(text, end) : NULL;
    if (stop) size = (size_t)(stop - text);
    const bool ok = text && dcl_add_prelude(cx, text, size, &why);
    if (!ok) fprintf(stderr, "%s: %s\n", path, why);
    free(text);
    return ok;
}

static bool add_file(OneCx *cx, const char *path) {
    size_t size;
    ParseResult result = {0};
    char *text = read_text(path, &size);
    if (!text) return false;
    Arena *arena = cx->module->arena;
    const char *name = strrchr(path, '/');
    cx->module->files[0].path = arena_copy_cstr(arena, name ? name + 1 : path);
    SourceFile *file = parse_source_file(arena, arena_copy_bytes(arena, text, size), (uint32_t)size, &result);
    free(text);
    if (!file || !result.ok) {
        fprintf(stderr, "%s:%u: does not parse\n", path, result.first_error.loc.line);
        return false;
    }
    *cx->source = *file;
    return dcl_add_source(cx, cx->source, 0);
}

/* ---- Records ---- */

static void write_metadata(EmModule *em, const Dcl *cls, const ObjcClass *c) {
    ObjcOut o = objc_out(em);
    const char *symbol = sym_metadata(em->cx, cls);
    const uint32_t start = objc_start(&o, o.data, symbol, OBJC_HIDDEN);
    objc_pointer(&o, o.data, c->metaclass);
    objc_pointer(&o, o.data, c->superclass);
    objc_pointer(&o, o.data, "_objc_empty_cache");
    objc_pointer(&o, o.data, NULL);
    const uint32_t at = (uint32_t)me_emit_u64(em->me, o.data, 2);
    me_add_reloc(em->me, o.data, at, me_undef(em->me, one_printf(em->cx->arena, "_%s", c->data)), 0, 3, 1,
                 ARM64_RELOC_UNSIGNED);
    objc_end(&o, o.data, start, symbol);
}

static void classes_in(EmModule *em, const DclList *list) {
    for (uint32_t i = 0; i < list->count; i++) {
        const Dcl *d = list->items[i];
        DclList members;
        ObjcClass record;
        if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR) {
            if (rec_objc_class(em, d, &record)) write_metadata(em, d, &record);
        }
        if ((dcl_is_type(d) || d->kind == DCL_EXTENSION) && dcl_members(em->cx, d, &members)) classes_in(em, &members);
    }
}

/* So that the time of the records is not that of finding out what conforms to what. */
static void ask_conformances(OneCx *cx, const DclList *list) {
    for (uint32_t i = 0; i < list->count; i++) {
        const DclConf *const *confs;
        uint32_t count;
        if (dcl_is_type(list->items[i])) dcl_conformances(cx, list->items[i], &confs, &count);
    }
}

static bool references(EmModule *em, const DclList *top) {
    OneCx *cx = em->cx;
    bool ok = rq_objc_selector(cx, sv_from_cstr("description"), one_no_loc()) != NULL;
    ok &= rq_objc_class_ref(cx, dcl_known(cx, DCL_K_NSOBJECT), one_no_loc()) != NULL;
    for (uint32_t i = 0; i < top->count; i++) {
        const Dcl *d = top->items[i];
        if (d->kind == DCL_PROTOCOL && objc_is_objc_protocol(cx, d)) ok &= rq_objc_protocol(cx, d, one_no_loc()) != NULL;
    }
    for (uint32_t i = 0; i < rq_count(cx->requests); i++) {
        RqItem *item = (RqItem *)(uintptr_t)rq_item(cx->requests, i);
        if (item->key.kind >= RQ_OBJC_CLASS_REF && item->key.kind <= RQ_OBJC_PROTOCOL) ok &= em_write_objc_ref(em, item);
    }
    return ok;
}

int main(int argc, char **argv) {
    if (argc != 5) { fprintf(stderr, "P35 <prelude> <library> <file> <object>\n"); return 2; }
    OneCx *cx = one_test_cx("M");
    CgModule *cg = calloc(1, sizeof(*cg));
    DclList top;
    int status = 1;
    if (cg && add_library(cx, argv[1], "// module: ObjectiveC") && add_library(cx, argv[2], NULL) && add_file(cx, argv[3])) {
        IrModule ir = {.cx = cx};
        cg_mod_init(cg, "M");
        EmModule *em = em_module_new(cx, &ir, cg);
        if (em && dcl_infer_all(cx) && dcl_top_level(cx, 0, &top)) {
            me_emit_u32(em->me, cg->secs.text, 0xD65F03C0u);      /* the reader takes address 0 for "nowhere" */
            clock_t start = clock();
            ask_conformances(cx, &top);
            const double asked = 1000.0 * (double)(clock() - start) / CLOCKS_PER_SEC;
            start = clock();
            classes_in(em, &top);
            rec_objc_categories(em);
            rec_objc_protocols(em);
            if (getenv("P35_TIME")) printf("%.1f+%.0f ms\n", 1000.0 * (double)(clock() - start) / CLOCKS_PER_SEC, asked);
            if (!references(em, &top)) fprintf(stderr, "a reference is not written\n");
            me_emit_u32(em->me, cg->secs.objc_imageinfo, 0);           /* the driver writes this section at the end of a module */
            me_emit_u32(em->me, cg->secs.objc_imageinfo, 0x06040760u);
            for (uint32_t i = 0; i < cx->refusals.count; i++) {
                const OneRefusal *r = &cx->refusals.items[i];
                fprintf(stderr, "%u: %s [%s]\n", r->loc.line, r->text, r->place);
            }
            const bool written = me_write_obj_plat(em->me, argv[4], PLATFORM_IOSSIMULATOR, 26u << 16, 26u << 16);
            if (!written) fprintf(stderr, "no object: %s\n", em->me->error ? em->me->error : "?");
            status = written ? 0 : 1;
        }
        cg_mod_free(cg);
    }
    free(cg);
    one_test_cx_free(cx);
    return status;
}
