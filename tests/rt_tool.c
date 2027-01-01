/*
 * rt_tool.c — write the runtime types of a Swift file with the rt_*.c files alone, for tests/rt_overlay.c.
 *
 *   rt_tool [--module M] [--only NAME]... [--discriminator D] [--dump] [-o OUT.o] FILE.swift [SIBLING.swift...]
 *
 * The object describes the types of FILE.swift; siblings are only read. --dump prints the descriptions instead.
 * Emitters that are not linked in are reported as missing. Exit status: 0 written, 3 refused (the reason is printed).
 */
#include "parser.h"
#include "rt_source.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern bool rt_emit_struct(RtEmit *, const RtDecl *) __attribute__((weak_import));
extern bool rt_emit_enum(RtEmit *, const RtDecl *) __attribute__((weak_import));
extern bool rt_emit_class(RtEmit *, const RtDecl *) __attribute__((weak_import));

static void dump_type(const RtType *t);

static void dump_list(const RtType *const *v, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (i) printf(", ");
        dump_type(v[i]);
    }
}

static void dump_type(const RtType *t) {
    if (!t) { printf("NULL"); return; }
    switch (t->kind) {
    case RT_TY_NOMINAL:
        printf("%s", t->decl->name);
        if (t->nargs) { printf("<"); dump_list(t->args, t->nargs); printf(">"); }
        break;
    case RT_TY_TUPLE:
    case RT_TY_FUNC:
        if (t->kind == RT_TY_FUNC)
            printf("%s%s%s", t->escaping ? "" : "@noescape ", t->sendable ? "@Sendable " : "",
                   t->isolation == RT_ISO_GLOBAL_ACTOR ? "@actor " : t->convention == RT_FN_BLOCK ? "@block "
                                                       : t->convention == RT_FN_C ? "@c " : "");
        printf("(");
        for (size_t i = 0; i < t->nelems; i++) {
            const RtElem *x = &t->elems[i];
            printf("%s%s%s%s%s", i ? ", " : "", x->label ? x->label : "", x->label ? ": " : "",
                   x->ownership == RT_OWN_INOUT ? "inout " : "", x->autoclosure ? "@autoclosure " : "");
            dump_type(x->type);
        }
        printf(")");
        if (t->kind == RT_TY_FUNC) {
            printf("%s%s -> ", t->async ? " async" : "", t->throws ? " throws" : "");
            dump_type(t->result);
        }
        break;
    case RT_TY_EXISTENTIAL:
        printf("any[");
        if (t->superclass) { dump_type(t->superclass); printf(" "); }
        for (size_t i = 0; i < t->nprotos; i++) printf("%s%s", i ? " " : "", t->protos[i]->name);
        printf("%s]", t->any_object ? "AnyObject" : "");
        break;
    case RT_TY_METATYPE:
    case RT_TY_EXIST_METATYPE: dump_type(t->result); printf(".Type"); break;
    case RT_TY_PARAM: printf("T%u_%u", t->depth, t->index); break;
    case RT_TY_ASSOC: dump_type(t->result); printf(".[%s]%s", t->proto->name, t->name); break;
    case RT_TY_OPAQUE: printf("opaque"); break;
    case RT_TY_BUILTIN: printf("%s", t->name); break;
    case RT_TY_PACK: printf("Pack{"); dump_list(t->args, t->nargs); printf("}"); break;
    case RT_TY_PACK_EXPANSION: printf("repeat "); dump_type(t->result); break;
    case RT_TY_INTEGER: printf("%lld", (long long)t->integer); break;
    }
}

static void dump_decl(const RtDecl *d) {
    static const char *const kKind[] = { "module", "struct", "enum", "class", "protocol" };
    printf("%s ", kKind[d->kind]);
    for (const RtDecl *p = d->parent; p; p = p->parent)
        printf("%s%s/", p->kind == RT_DECL_EXTENSION ? "ext:" : "", p->kind == RT_DECL_EXTENSION ? p->extended->name : p->name);
    printf("%s access=%d params=%zu", d->name, d->access, rt_sig_param_count(&d->sig));
    if (d->superclass) { printf(" super="); dump_type(d->superclass); }
    printf("\n");
    for (size_t i = 0; i < d->sig.nreqs; i++) {
        printf("  where ");
        dump_type(d->sig.reqs[i].subject);
        printf(d->sig.reqs[i].kind == RT_REQ_SAME_TYPE ? " == " : ": ");
        if (d->sig.reqs[i].proto) printf("%s", d->sig.reqs[i].proto->name);
        else if (d->sig.reqs[i].type) dump_type(d->sig.reqs[i].type);
        printf("\n");
    }
    for (size_t i = 0; i < d->nfields; i++) {
        printf("  %s%s %s: ", d->fields[i].ref ? "ref " : "", d->fields[i].is_var ? "var" : "let", d->fields[i].name);
        dump_type(d->fields[i].type);
        printf("\n");
    }
    for (size_t i = 0; i < d->ncases; i++) {
        printf("  %scase %s", d->cases[i].indirect ? "indirect " : "", d->cases[i].name);
        if (d->cases[i].payload) { printf(" "); dump_type(d->cases[i].payload); }
        printf("\n");
    }
    for (size_t i = 0; i < d->nassoc; i++) printf("  associatedtype %s\n", d->assoc_names[i]);
}

static char *slurp(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *p = malloc((size_t)n + 1u);
    if (!p || fread(p, 1, (size_t)n, f) != (size_t)n) { perror(path); exit(2); }
    p[n] = '\0';
    *len = (size_t)n;
    fclose(f);
    return p;
}

int main(int argc, char **argv) {
    const char *module = "M", *out = NULL, *disc = NULL, **only = calloc((size_t)argc, sizeof(*only));
    char **files = calloc((size_t)argc, sizeof(*files));
    int nonly = 0, nfiles = 0;
    bool dump = false;
    for (int i = 1; i < argc; i++) {
        bool more = i + 1 < argc;
        if (!strcmp(argv[i], "--module") && more) module = argv[++i];
        else if (!strcmp(argv[i], "--only") && more) only[nonly++] = argv[++i];
        else if (!strcmp(argv[i], "--discriminator") && more) disc = argv[++i];
        else if (!strcmp(argv[i], "-o") && more) out = argv[++i];
        else if (!strcmp(argv[i], "--dump")) dump = true;
        else files[nfiles++] = argv[i];
    }
    if (!nfiles || (!out && !dump)) { fprintf(stderr, "usage: rt_tool [-o OUT.o | --dump] FILE.swift...\n"); return 2; }
    Arena arena;
    arena_init(&arena, 1u << 20);
    CgModule *mod = calloc(1, sizeof(*mod));
    if (!mod) return 2;
    cg_mod_init(mod, module);
    RtDecl self = { .kind = RT_DECL_MODULE, .origin = RT_ORIGIN_FILE, .access = RT_ACCESS_PUBLIC, .name = module };
    RtEmit e = { .mod = mod, .arena = &arena, .module = &self, .minos = 0x000F0000, .exported = true };
    RtSource *s = rt_source_new(&e);
    char **texts = calloc((size_t)nfiles, sizeof(*texts));
    int status = 0;
    for (int i = 0; i < nfiles && !e.error; i++) {
        size_t len;
        ParseResult res;
        texts[i] = slurp(files[i], &len);
        SourceFile *f = parse_source_file(&arena, texts[i], (uint32_t)len, &res);
        if (!f || !res.ok) { printf("cannot parse %s\n", files[i]); status = 2; goto done; }
        rt_source_add(s, f, i ? RT_ORIGIN_MODULE : RT_ORIGIN_FILE, disc);
    }
    if (!e.error) rt_source_resolve(s);
    for (size_t i = 0; !e.error && i < rt_source_count(s); i++) {
        const RtDecl *d = rt_source_decl(s, i);
        bool wanted = nonly == 0 && d->origin == RT_ORIGIN_FILE;
        for (int k = 0; k < nonly; k++) wanted |= d == rt_source_find(s, only[k]);
        if (!wanted) continue;
        if (dump) { dump_decl(d); continue; }
        bool (*emit)(RtEmit *, const RtDecl *) = d->kind == RT_DECL_STRUCT ? rt_emit_struct
            : d->kind == RT_DECL_ENUM ? rt_emit_enum : d->kind == RT_DECL_CLASS ? rt_emit_class : NULL;
        if (d->kind == RT_DECL_PROTOCOL) continue;
        if (!emit) { printf("no emitter for '%s'\n", d->name); status = 2; goto done; }
        if (!emit(&e, d) && !e.error) rt_refuse(&e, "'%s' failed without a reason", d->name);
    }
    if (!e.error && !dump && !cg_mod_write_obj(mod, out, CG_PLAT_MACOS))
        rt_refuse(&e, "cannot write %s: %s", out, me_error(&mod->me) ? me_error(&mod->me) : "unknown");
    if (e.error) { printf("REFUSED %s\n", e.error); status = 3; }
done:
    for (int i = 0; i < nfiles; i++) free(texts[i]);
    free(texts);
    free(files);
    free(only);
    cg_mod_free(mod);
    free(mod);
    arena_free(&arena);
    return status;
}
