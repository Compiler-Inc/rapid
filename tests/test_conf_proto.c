/*
 * test_conf_proto.c - protocol descriptors and the names around them, compared with the reference compiler.
 *
 * kCases has each protocol twice: in Swift, and in a small notation that the parser below turns into a description. The
 * reference compiler builds the Swift source. Its object and ours are printed in the same way and compared line by line,
 * with and without library evolution, at -Onone and -O. Then a client is linked with each of them and must print the
 * same. check_conformance_names compares names of conformances and witnesses with the symbols of the reference object,
 * and check_growth runs a client with a newer version of its library, where defaults come from our descriptor.
 *
 *   test_conf_proto [DIR]      everything, in DIR or a new directory; needs swiftc
 *   test_conf_proto dump F     print the protocol descriptors of an object
 *
 * Build with compiler/{arena,codegen_abi,conf_names,conf_proto,rt_mangle,rt_std}.c. Functions of files that do not
 * exist yet have weak replacements here. So this test does not cover contexts of nominal types, requirement records or
 * dispatch thunks of the compiler itself.
 */
#include "../compiler/conf.h"
#include "../compiler/rt_source.h"

#include <ctype.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

static Arena arena;
static CgModule mod;
static RtEmit emit = { .mod = &mod, .arena = &arena, .minos = 0x000F0000 };
static RtDecl module_decl = { .kind = RT_DECL_MODULE, .name = "M", .access = RT_ACCESS_PUBLIC };
static int failures;

static void die(const char *what, const char *detail) {
    fprintf(stderr, "test_conf_proto: %s: %s%s%s\n", what, detail, emit.error ? ": " : "", emit.error ? emit.error : "");
    exit(2);
}

/* ---- Notation ---- */

typedef struct Named {
    const char *name;
    RtDecl *decl;
    struct Named *next;
} Named;
static Named *names;

static RtDecl *add_decl(const char *name, RtDeclKind kind, RtDecl *parent) {
    RtDecl *d = ARENA_ALLOC(&arena, RtDecl);
    Named *n = ARENA_ALLOC(&arena, Named);
    d->kind = kind;
    d->name = name;
    d->parent = parent;
    d->access = RT_ACCESS_PUBLIC;
    n->name = name;
    n->decl = d;
    n->next = names;
    names = n;
    return d;
}

static const RtDecl *find_decl(const char *name) {
    for (Named *n = names; n; n = n->next)
        if (strcmp(n->name, name) == 0) return n->decl;
    const RtDecl *d = rt_std_decl(&emit, name);
    if (!d) die("unknown name", name);
    return d;
}

/* Where names are looked up: the protocol, and the parameters of a member. */
typedef struct {
    const char *at;
    const RtDecl *proto;
    const char *params[8];
    unsigned nparams;
    unsigned depth[8], index[8];
} Reader;

static void skip(Reader *r) { while (*r->at == ' ' || *r->at == '\n') r->at++; }
static bool take(Reader *r, const char *word) {
    skip(r);
    size_t n = strlen(word);
    if (strncmp(r->at, word, n) != 0) return false;
    if ((isalnum((unsigned char)word[n - 1]) || word[n - 1] == '_') && (isalnum((unsigned char)r->at[n]) || r->at[n] == '_'))
        return false;
    r->at += n;
    return true;
}
static void expect(Reader *r, const char *word) { if (!take(r, word)) die(word, r->at); }

static const char *read_name(Reader *r) {
    skip(r);
    const char *s = r->at;
    if (*s == '`') {
        const char *end = strchr(s + 1, '`');
        r->at = end + 1;
        return arena_copy_bytes(&arena, s + 1, (size_t)(end - s - 1));
    }
    while (isalnum((unsigned char)*r->at) || *r->at == '_' || (unsigned char)*r->at >= 0x80) r->at++;
    if (r->at == s) die("name expected", s);
    char *t = (char *)arena_alloc(&arena, (size_t)(r->at - s) + 1, 1);
    memcpy(t, s, (size_t)(r->at - s));
    t[r->at - s] = '\0';
    return t;
}

static RtType *new_type(RtTypeKind kind) {
    RtType *t = ARENA_ALLOC(&arena, RtType);
    t->kind = kind;
    return t;
}

static const RtType *read_type(Reader *r);

/* The protocol that declares `name` first, among p and those it inherits from. */
static const RtDecl *declaring(const RtDecl *p, const char *name) {
    for (size_t i = 0; i < p->ninherited; i++) {
        const RtDecl *d = declaring(p->inherited[i], name);
        if (d) return d;
    }
    for (size_t i = 0; i < p->nassoc; i++)
        if (strcmp(p->assoc_names[i], name) == 0) return p;
    return NULL;
}

/* base.Name; `Name@P` says which protocol declares it. */
static const RtType *read_member(Reader *r, const RtType *base) {
    RtType *t = new_type(RT_TY_ASSOC);
    t->result = base;
    t->name = read_name(r);
    if (*r->at == '@') {
        r->at++;
        t->proto = declaring(find_decl(read_name(r)), t->name);
    } else {
        t->proto = declaring(r->proto, t->name);
    }
    if (!t->proto) die("no such associated type", t->name);
    return t;
}

static const RtType *nominal(const RtDecl *d, const RtType *const *args, size_t n) {
    return rt_type_apply(&emit, d, args, n);
}

static const RtType **grow_types(const RtType **old, size_t n) {
    const RtType **v = ARENA_ALLOC_N(&arena, const RtType *, n + 1);
    if (n) memcpy(v, old, n * sizeof(*v));
    return v;
}

static const RtType *read_any(Reader *r) {
    RtType *t = new_type(RT_TY_EXISTENTIAL);
    const RtDecl **list = ARENA_ALLOC_N(&arena, const RtDecl *, 8);
    RtRequirement *reqs = ARENA_ALLOC_N(&arena, RtRequirement, 8);
    do {
        if (take(r, "AnyObject")) { t->any_object = true; continue; }
        const char *name = read_name(r);
        const RtDecl *d = find_decl(name);
        if (d->kind == RT_DECL_CLASS) { t->superclass = nominal(d, NULL, 0); continue; }
        list[t->nprotos++] = d;
        if (*r->at != '<') continue;
        r->at++;
        do {    /* <Name = Type, ...> */
            RtType *self = new_type(RT_TY_PARAM);
            Reader inner = *r;
            inner.proto = d;
            RtRequirement *q = &reqs[t->nconstraints++];
            q->kind = RT_REQ_SAME_TYPE;
            q->subject = read_member(&inner, self);
            r->at = inner.at;
            expect(r, "=");
            q->type = read_type(r);
        } while (take(r, ","));
        expect(r, ">");
    } while (take(r, "&"));
    t->protos = list;
    t->constraints = reqs;
    return t;
}

static RtType *read_function(Reader *r, RtElem *params, size_t n) {
    RtType *t = new_type(RT_TY_FUNC);
    t->escaping = true;
    t->elems = params;
    t->nelems = n;
    t->async = take(r, "async");
    if (take(r, "throws")) {
        t->throws = true;
        if (*r->at == '(') { r->at++; t->error = read_type(r); expect(r, ")"); }
    }
    RtType *unit = new_type(RT_TY_TUPLE);
    t->result = unit;
    if (take(r, "->")) {
        t->sending_result = take(r, "sending");
        t->result = read_type(r);
    }
    return t;
}

/* Elements after "(" up to and including ")". Labels go into the elements, or into `labels` for a declaration. */
static RtElem *read_elems(Reader *r, size_t *count, const char **labels) {
    RtElem *v = ARENA_ALLOC_N(&arena, RtElem, 16);
    size_t n = 0;
    while (!take(r, ")")) {
        if (n) expect(r, ",");
        RtElem *x = &v[n];
        const char *save = r->at;
        skip(r);
        if (isalpha((unsigned char)*r->at) || *r->at == '_' || *r->at == '`' || (unsigned char)*r->at >= 0x80) {
            const char *label = read_name(r);
            if (*r->at == ':') {
                r->at++;
                if (strcmp(label, "_") != 0) { if (labels) labels[n] = label; else x->label = label; }
            } else {
                r->at = save;
            }
        }
        bool escaping = false, sendable = false, block = false, c = false, any = false, nonsending = false;
        const RtType *actor = NULL;
        for (;;) {
            if (take(r, "inout")) x->ownership = RT_OWN_INOUT;
            else if (take(r, "__owned")) x->ownership = RT_OWN_OWNED;
            else if (take(r, "__shared")) x->ownership = RT_OWN_SHARED;
            else if (take(r, "sending")) x->sending = true;
            else if (take(r, "isolated")) x->isolated = true;
            else if (take(r, "@autoclosure")) x->autoclosure = true;
            else if (take(r, "@escaping")) escaping = true;
            else if (take(r, "@Sendable")) sendable = true;
            else if (take(r, "@block")) block = true;
            else if (take(r, "@c")) c = true;
            else if (take(r, "@isolated_any")) any = true;
            else if (take(r, "@nonsending")) nonsending = true;
            else if (take(r, "@MainActor")) actor = nominal(find_decl("MainActor"), NULL, 0);
            else break;
        }
        const RtType *t = read_type(r);
        if (t->kind == RT_TY_FUNC) {
            RtType *f = ARENA_ALLOC(&arena, RtType);
            *f = *t;
            f->escaping = escaping || block || c || !labels;
            f->sendable = sendable;
            f->convention = block ? RT_FN_BLOCK : c ? RT_FN_C : RT_FN_THICK;
            f->isolation = any ? RT_ISO_ANY : nonsending ? RT_ISO_NONISOLATED_NONSENDING : actor ? RT_ISO_GLOBAL_ACTOR : RT_ISO_NONE;
            f->global_actor = actor;
            t = f;
        }
        x->type = t;
        x->variadic = take(r, "...");
        n++;
    }
    *count = n;
    return v;
}

static const RtType *read_base(Reader *r) {
    skip(r);
    if (*r->at == '(') {
        size_t n = 0;
        r->at++;
        RtElem *v = read_elems(r, &n, NULL);
        const char *save = r->at;
        if (take(r, "async") || take(r, "throws") || take(r, "->")) {
            r->at = save;
            return read_function(r, v, n);
        }
        if (n == 1 && !v[0].label) return v[0].type;
        RtType *t = new_type(RT_TY_TUPLE);
        t->elems = v;
        t->nelems = n;
        return t;
    }
    if (*r->at == '[') {
        r->at++;
        const RtType **args = ARENA_ALLOC_N(&arena, const RtType *, 2);
        size_t n = 1;
        args[0] = read_type(r);
        if (take(r, ":")) args[n++] = read_type(r);
        expect(r, "]");
        return nominal(find_decl(n == 1 ? "Array" : "Dictionary"), args, n);
    }
    if (take(r, "any")) return read_any(r);
    if (take(r, "AnyObject")) { RtType *t = new_type(RT_TY_EXISTENTIAL); t->any_object = true; return t; }
    if (take(r, "Any")) return new_type(RT_TY_EXISTENTIAL);
    if (take(r, "Self")) return new_type(RT_TY_PARAM);
    const char *name = read_name(r);
    for (unsigned i = 0; i < r->nparams; i++) {
        if (strcmp(r->params[i], name) != 0) continue;
        RtType *t = new_type(RT_TY_PARAM);
        t->depth = r->depth[i];
        t->index = r->index[i];
        return t;
    }
    if (r->proto && *r->at != '<')
        if (declaring(r->proto, name)) {
            Reader inner = *r;
            inner.at = name;
            return read_member(&inner, new_type(RT_TY_PARAM));
        }
    /* Outer.Inner, with the arguments of every level: Outer.In<Int>.Deep<String> */
    const RtType **args = NULL;
    size_t n = 0;
    const RtDecl *d = NULL;
    const char *full = name;
    for (;;) {
        d = find_decl(full);
        if (*r->at == '<') {
            r->at++;
            do {
                args = grow_types(args, n);
                args[n] = read_type(r);
                n++;
            } while (take(r, ","));
            expect(r, ">");
        }
        if (r->at[0] != '.' || !isupper((unsigned char)r->at[1]) || strncmp(r->at, ".Type", 5) == 0) break;
        r->at++;
        const char *next = read_name(r);
        char *joined = (char *)arena_alloc(&arena, strlen(full) + strlen(next) + 2, 1);
        snprintf(joined, strlen(full) + strlen(next) + 2, "%s.%s", full, next);
        full = joined;
    }
    return nominal(d, args, n);
}

static const RtType *read_type(Reader *r) {
    const RtType *t = read_base(r);
    for (;;) {
        if (*r->at == '?') {
            r->at++;
            const RtType **args = grow_types(NULL, 0);
            args[0] = t;
            t = nominal(find_decl("Optional"), args, 1);
        } else if (strncmp(r->at, ".Type", 5) == 0) {
            r->at += 5;
            RtType *m = new_type(t->kind == RT_TY_EXISTENTIAL ? RT_TY_EXIST_METATYPE : RT_TY_METATYPE);
            m->result = t;
            t = m;
        } else if (r->at[0] == '.' && (t->kind == RT_TY_PARAM || t->kind == RT_TY_ASSOC)) {
            r->at++;
            t = read_member(r, t);
        } else {
            return t;
        }
    }
}

/* "Self: P; Self.A: Q; Self.A == Int; Self: AnyObject", in the order of the signature. */
static RtRequirement *read_reqs(Reader *r, size_t *count) {
    RtRequirement *v = ARENA_ALLOC_N(&arena, RtRequirement, 32);
    size_t n = 0;
    skip(r);
    while (*r->at) {
        RtRequirement *q = &v[n++];
        q->subject = read_type(r);
        if (take(r, "==")) {
            q->kind = RT_REQ_SAME_TYPE;
            q->type = read_type(r);
        } else {
            expect(r, ":");
            if (take(r, "AnyObject")) {
                q->kind = RT_REQ_ANY_OBJECT;
            } else {
                const RtDecl *d = find_decl(read_name(r));
                q->kind = d->kind == RT_DECL_CLASS ? RT_REQ_SUPERCLASS : RT_REQ_CONFORMS;
                if (d->kind == RT_DECL_CLASS) q->type = nominal(d, NULL, 0);
                else q->proto = d;
            }
        }
        if (!take(r, ";")) break;
        skip(r);
    }
    *count = n;
    return v;
}

/* One member on a line: "[static] func name<T, U>(...) ... where reqs", "init(...)", "var x: T { get set }",
 * "subscript(...) -> T { get }". A leading "~" marks a member that repeats an inherited requirement. */
static size_t read_line(Reader *r, RtDecl *proto, ConfRequirement *out) {
    RtDecl *d = ARENA_ALLOC(&arena, RtDecl);
    static const RtDecl repeated;
    bool again = take(r, "~"), is_init = false;
    d->parent = proto;
    d->access = proto->access;
    d->is_static = take(r, "static");
    d->is_mutating = take(r, "mutating");
    r->nparams = 0;
    if (take(r, "var")) {
        d->kind = RT_DECL_VAR;
        d->name = read_name(r);
        expect(r, ":");
        d->type = read_type(r);
    } else {
        if (take(r, "subscript")) {
            d->kind = RT_DECL_SUBSCRIPT;
        } else if (take(r, "init")) {
            d->kind = RT_DECL_FUNC;
            d->name = "init";
            is_init = true;
        } else {
            expect(r, "func");
            d->kind = RT_DECL_FUNC;
            skip(r);
            if (ispunct((unsigned char)*r->at) && *r->at != '_' && *r->at != '`') {
                const char *s = r->at;
                while (*r->at != ' ') r->at++;
                d->name = arena_copy_bytes(&arena, s, (size_t)(r->at - s));
                char *t = (char *)arena_alloc(&arena, (size_t)(r->at - s) + 1, 1);
                memcpy(t, s, (size_t)(r->at - s));
                t[r->at - s] = '\0';
                d->name = t;
            } else {
                d->name = read_name(r);
            }
        }
        bool failable = take(r, "?");
        if (take(r, "<")) {
            do {
                r->depth[r->nparams] = 1;
                r->index[r->nparams] = r->nparams;
                r->params[r->nparams++] = read_name(r);
            } while (take(r, ","));
            expect(r, ">");
        }
        const char **labels = ARENA_ALLOC_N(&arena, const char *, 16);
        size_t n = 0;
        expect(r, "(");
        RtElem *v = read_elems(r, &n, labels);
        RtType *t = read_function(r, v, n);
        t->isolation = take(r, "nonsending") ? RT_ISO_NONISOLATED_NONSENDING : RT_ISO_NONE;
        if (is_init) {
            const RtType **args = grow_types(NULL, 0);
            args[0] = new_type(RT_TY_PARAM);
            t->result = failable ? nominal(find_decl("Optional"), args, 1) : args[0];
        }
        d->labels = labels;
        d->nlabels = n;
        d->type = t;
    }
    if (r->nparams) {
        unsigned *depths = ARENA_ALLOC_N(&arena, unsigned, 2);
        depths[0] = 1;
        depths[1] = r->nparams;
        d->sig.params_per_depth = depths;
        d->sig.ndepths = 2;
    }
    if (take(r, "where")) d->sig.reqs = read_reqs(r, &d->sig.nreqs);
    size_t n = 0;
    if (d->kind == RT_DECL_FUNC) {
        out[n++].kind = is_init ? RT_M_INIT : RT_M_METHOD;
    } else {
        expect(r, "{");
        for (;;) {
            if (take(r, "get")) out[n++].kind = RT_M_GETTER;
            else if (take(r, "read")) out[n++].kind = RT_M_READ;
            else if (take(r, "set")) { out[n++].kind = RT_M_SETTER; out[n++].kind = RT_M_MODIFY; }
            else break;
        }
        expect(r, "}");
    }
    for (size_t i = 0; i < n; i++) {
        out[i].member = d;
        if (again) out[i].override_of = &repeated;
    }
    skip(r);
    if (*r->at) die("end of line expected", r->at);
    return n;
}

typedef struct {
    const char *name;           /* "Outer.Name" for a nested one */
    const char *access;         /* "public", "package", "internal", "private"; "class" after it: class-bound */
    const char *inherits;       /* names, separated by spaces */
    const char *assocs;         /* "A; B = Int" */
    const char *reqs;
    const char *members;        /* lines */
} ProtoText;

/* ---- Printing the descriptors of an object ---- */

typedef struct {
    unsigned char *data;
    size_t size;
    const struct section_64 *sects[256];
    size_t nsects;
    const struct nlist_64 *syms;
    size_t nsyms;
    const char *strings;
} Object;

static bool open_object(const char *path, Object *o) {
    memset(o, 0, sizeof(*o));
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    o->size = (size_t)ftell(f);
    rewind(f);
    o->data = (unsigned char *)malloc(o->size + 1);
    if (fread(o->data, 1, o->size, f) != o->size) die("cannot read", path);
    fclose(f);
    const struct mach_header_64 *h = (const struct mach_header_64 *)(const void *)o->data;
    const unsigned char *at = o->data + sizeof(*h);
    for (uint32_t i = 0; i < h->ncmds; i++) {
        const struct load_command *c = (const struct load_command *)(const void *)at;
        if (c->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *s = (const struct segment_command_64 *)(const void *)at;
            const struct section_64 *v = (const struct section_64 *)(const void *)(s + 1);
            for (uint32_t k = 0; k < s->nsects && o->nsects < 256; k++) o->sects[o->nsects++] = &v[k];
        } else if (c->cmd == LC_SYMTAB) {
            const struct symtab_command *s = (const struct symtab_command *)(const void *)at;
            o->syms = (const struct nlist_64 *)(const void *)(o->data + s->symoff);
            o->nsyms = s->nsyms;
            o->strings = (const char *)o->data + s->stroff;
        }
        at += c->cmdsize;
    }
    return true;
}

typedef struct { const struct section_64 *sect; uint64_t addr; const char *symbol; } Place;

static const char *sym_name(const Object *o, uint32_t i) { return o->strings + o->syms[i].n_un.n_strx; }

/* The symbol that is best to name an address: a Swift one if there are several. */
static const char *symbol_at(const Object *o, uint64_t addr) {
    const char *best = NULL;
    for (size_t i = 0; i < o->nsyms; i++) {
        if ((o->syms[i].n_type & N_TYPE) != N_SECT || (o->syms[i].n_type & N_STAB) || o->syms[i].n_value != addr) continue;
        const char *s = sym_name(o, (uint32_t)i);
        if (!best || strncmp(s, "_$s", 3) == 0) best = s;
    }
    return best;
}

static const struct section_64 *section_of(const Object *o, uint64_t addr) {
    for (size_t i = 0; i < o->nsects; i++)
        if (addr >= o->sects[i]->addr && addr < o->sects[i]->addr + o->sects[i]->size) return o->sects[i];
    return NULL;
}

/* What the four or eight bytes at `addr` point to. */
static bool target_of(const Object *o, uint64_t addr, Place *out) {
    const struct section_64 *s = section_of(o, addr);
    memset(out, 0, sizeof(*out));
    if (!s) return false;
    const struct relocation_info *r = (const struct relocation_info *)(const void *)(o->data + s->reloff);
    for (uint32_t i = 0; i < s->nreloc; i++) {
        if ((uint32_t)r[i].r_address != addr - s->addr) continue;
        int64_t value = 0;
        const unsigned char *p = o->data + s->offset + (addr - s->addr);
        bool pair = r[i].r_type == ARM64_RELOC_SUBTRACTOR;
        if (pair) { int32_t v; memcpy(&v, p, 4); value = v; }
        else memcpy(&value, p, 8);
        const struct relocation_info *t = pair ? &r[i + 1] : &r[i];
        if (t->r_extern) {
            const struct nlist_64 *y = &o->syms[t->r_symbolnum];
            out->symbol = sym_name(o, t->r_symbolnum);
            if ((y->n_type & N_TYPE) != N_SECT) return true;
            out->addr = y->n_value;
        } else {
            out->addr = (uint64_t)value;
        }
        if (pair) {
            /* The base plus the addend is the place itself unless something was added on purpose. */
            uint64_t base = r[i].r_extern ? o->syms[r[i].r_symbolnum].n_value : 0;
            out->addr += (uint64_t)value + addr - base;
        }
        out->sect = section_of(o, out->addr);
        if (!out->symbol) out->symbol = symbol_at(o, out->addr);
        return true;
    }
    return false;
}

static const unsigned char *bytes_at(const Object *o, uint64_t addr) {
    const struct section_64 *s = section_of(o, addr);
    return s ? o->data + s->offset + (addr - s->addr) : NULL;
}

static uint32_t word_at(const Object *o, uint64_t addr) {
    uint32_t v = 0;
    const unsigned char *p = bytes_at(o, addr);
    if (p) memcpy(&v, p, 4);
    return v;
}

/* A string or type reference, with the symbols that it points to in angle brackets. */
static void print_text(FILE *f, const Object *o, uint64_t addr) {
    const unsigned char *p = bytes_at(o, addr);
    if (!p) { fprintf(f, "?"); return; }
    for (; *p; p++, addr++) {
        if (*p >= 0x20 && *p < 0xFF) { fputc(*p, f); continue; }
        if (*p == 0xFF) { fprintf(f, "\\xFF"); continue; }
        Place t, u;
        if (!target_of(o, addr + 1, &t)) { fprintf(f, "\\%d?", *p); return; }
        /* A pointer in between is left out: only what it points to counts. */
        if (*p == 2 && t.sect && target_of(o, t.addr, &u)) t = u;
        fprintf(f, "<%s>", t.symbol ? t.symbol : "?");
        p += 4;
        addr += 4;
    }
}

static void print_target(FILE *f, const Object *o, uint64_t addr) {
    Place t, u;
    if (!target_of(o, addr, &t)) { fprintf(f, "0x%x", word_at(o, addr)); return; }
    if (t.sect && (strncmp(t.sect->sectname, "__swift5_typeref", 16) == 0 || strcmp(t.sect->sectname, "__const") == 0 ||
                   strcmp(t.sect->sectname, "__cstring") == 0) && strncmp(t.sect->segname, "__TEXT", 6) == 0) {
        fprintf(f, "\"");
        print_text(f, o, t.addr);
        fprintf(f, "\"");
        return;
    }
    if (t.sect && strncmp(t.sect->segname, "__DATA", 6) == 0 && target_of(o, t.addr & ~7ull, &u)) t = u;
    fprintf(f, "%s", t.symbol ? t.symbol : "?");
}

static const char *linkage_name(const struct nlist_64 *s) {
    return !(s->n_type & N_EXT) ? "local" : s->n_type & N_PEXT ? "hidden" : s->n_desc & N_WEAK_DEF ? "weak" : "global";
}

static bool ends_with(const char *s, const char *end) {
    size_t a = strlen(s), b = strlen(end);
    return a >= b && strcmp(s + a - b, end) == 0;
}

static void print_descriptor(FILE *f, const Object *o, const struct nlist_64 *y) {
    uint64_t at = y->n_value;
    const char *name = o->strings + y->n_un.n_strx;
    uint32_t nsig = word_at(o, at + 12), nreq = word_at(o, at + 16);
    fprintf(f, "%s %s flags=%x parent=", name, linkage_name(y), word_at(o, at));
    print_target(f, o, at + 4);
    fprintf(f, " name=");
    print_target(f, o, at + 8);
    fprintf(f, " assoc=");
    print_target(f, o, at + 20);
    fprintf(f, "\n");
    for (uint32_t i = 0; i < nsig; i++) {
        uint64_t r = at + 24 + i * 12;
        fprintf(f, "%s   sig %u flags=%x ", name, i, word_at(o, r));
        print_target(f, o, r + 4);
        fprintf(f, " ");
        print_target(f, o, r + 8);
        fprintf(f, "\n");
    }
    for (uint32_t i = 0; i < nreq; i++) {
        uint64_t r = at + 24 + nsig * 12 + i * 8;
        fprintf(f, "%s   req %u flags=%x default=", name, i, word_at(o, r));
        print_target(f, o, r + 4);
        fprintf(f, "\n");
    }
    /* Symbols inside. The optimizer drops local ones that nothing uses. */
    for (uint64_t a = at + 4; a < at + 24 + nsig * 12 + nreq * 8; a += 4)
        for (size_t i = 0; i < o->nsyms; i++)
            if ((o->syms[i].n_type & N_TYPE) == N_SECT && !(o->syms[i].n_type & N_STAB) && o->syms[i].n_value == a &&
                (o->syms[i].n_type & N_EXT) && strncmp(sym_name(o, (uint32_t)i), "_$s", 3) == 0)
                fprintf(f, "%s   at %llu %s %s\n", name, (unsigned long long)(a - at), sym_name(o, (uint32_t)i),
                        linkage_name(&o->syms[i]));
}

static int by_name(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

/* Descriptors, records and type names of all protocols, sorted by line. */
static void dump(const char *path, const char *out) {
    Object o;
    if (!open_object(path, &o)) die("cannot open", path);
    char *text = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&text, &len);
    for (size_t i = 0; i < o.nsyms; i++) {
        const struct nlist_64 *y = &o.syms[i];
        const char *s = sym_name(&o, (uint32_t)i);
        if ((y->n_type & N_TYPE) != N_SECT || (y->n_type & N_STAB)) continue;
        if (strncmp(s, "_$s", 3) == 0 && ends_with(s, "Mp")) print_descriptor(f, &o, y);
        if (strncmp(s, "_$s", 3) == 0 && ends_with(s, "_pMF")) {
            fprintf(f, "%s %s type=", s, linkage_name(y));
            print_target(f, &o, y->n_value);
            fprintf(f, " %x %x %x\n", word_at(&o, y->n_value + 4), word_at(&o, y->n_value + 8), word_at(&o, y->n_value + 12));
        }
        if (strncmp(s, "_$s", 3) == 0 && ends_with(s, "PMXX") ) {
            fprintf(f, "%s %s flags=%x parent=", s, linkage_name(y), word_at(&o, y->n_value));
            print_target(f, &o, y->n_value + 4);
            fprintf(f, "\n");
        }
    }
    for (size_t i = 0; i < o.nsects; i++) {
        if (strncmp(o.sects[i]->sectname, "__swift5_protos", 16) != 0) continue;
        for (uint64_t a = 0; a < o.sects[i]->size; a += 4) {
            fprintf(f, "record ");
            print_target(f, &o, o.sects[i]->addr + a);
            fprintf(f, "\n");
        }
    }
    fclose(f);
    size_t n = 0, cap = 0;
    const char **lines = NULL;
    for (char *p = strtok(text, "\n"); p; p = strtok(NULL, "\n")) {
        if (n == cap) lines = (const char **)realloc(lines, (cap = cap ? cap * 2 : 256) * sizeof(*lines));
        lines[n++] = p;
    }
    if (n) qsort(lines, n, sizeof(*lines), by_name);
    f = out ? fopen(out, "w") : stdout;
    if (!f) die("cannot write", out);
    for (size_t i = 0; i < n; i++) fprintf(f, "%s\n", lines[i]);
    if (out) fclose(f);
    free(lines);
    free(text);
    free(o.data);
}

/* ---- The protocols ---- */

typedef struct {
    const char *swift;
    ProtoText text;
} Case;

static const Case kCases[] = {
    { "public protocol P0 {}", { "P0", "public", "", "", "", "" } },
    { "protocol P0i { func f(); var g: Int { get set } }",
      { "P0i", "internal", "", "", "", "func f()\nvar g: Int { get set }" } },
    { "package protocol P0k { func f() }", { "P0k", "package", "", "", "", "func f()" } },
    { "private protocol P0p { func m() }", { "P0p", "private", "", "", "", "func m()" } },
    { "fileprivate protocol P0f: P0p { associatedtype A }", { "P0f", "private", "P0p", "A", "Self: P0p", "" } },
    { "public protocol Zed { func z() -> Int }", { "Zed", "public", "", "", "", "func z() -> Int" } },
    { "public protocol Alpha { func a() }", { "Alpha", "public", "", "", "", "func a()" } },
    { "public protocol Mid: Zed, Alpha { func mm() -> Int }",
      { "Mid", "public", "Zed Alpha", "", "Self: Alpha; Self: Zed", "func mm() -> Int" } },
    { "public protocol Three: Zed, Mid, Hashable, Sendable {}",
      { "Three", "public", "Mid Hashable Sendable", "", "Self: Mid; Self: Hashable; Self: Sendable", "" } },
    { "public protocol AT { associatedtype Zeta; associatedtype Beta; associatedtype Alp }",
      { "AT", "public", "", "Zeta; Beta; Alp", "", "" } },
    { "public protocol AT2: AT { associatedtype Beta; associatedtype New: Zed; associatedtype Alp where Alp: Zed }",
      { "AT2", "public", "AT", "Beta; New; Alp", "Self: AT; Self.Alp: Zed; Self.New: Zed", "" } },
    { "public protocol AT3 { associatedtype Q: Zed, Alpha, Hashable; associatedtype C: Collection where C.Element: Zed\n"
      "  func f(_ q: Q, c: C) -> C.Element }",
      { "AT3", "public", "", "Q; C",
        "Self.C: Collection; Self.Q: Alpha; Self.Q: Zed; Self.Q: Hashable; Self.C.Element@Sequence: Zed",
        "func f(_: Q, c: C) -> Self.C.Element@Sequence" } },
    { "public protocol WhereP: Collection where Element == Int {\n"
      "  associatedtype K: AT where K.Zeta == Self.Index, K.Beta: Zed; func w() }",
      { "WhereP", "public", "Collection", "K",
        "Self: Collection; Self.Element@Sequence == Int; Self.Index@Collection == Self.K.Zeta@AT; Self.K: AT; Self.K.Beta@AT: Zed",
        "func w()" } },
    { "public protocol PA<First, Second> { associatedtype First; associatedtype Second: Sendable; var first: First { get } }",
      { "PA", "public", "", "First; Second", "Self.Second: Sendable", "var first: First { get }" } },
    { "public protocol PV: PA where First == Int { func h(_: First, _: Second) }",
      { "PV", "public", "PA", "", "Self: PA; Self.First == Int", "func h(_: Int, _: Second)" } },
    { "public protocol Dft { associatedtype X = Int; associatedtype Z = [X]; associatedtype V = (Self, Int); func x() -> X }",
      { "Dft", "public", "", "X = Int; Z = [Self.X]; V = (Self, Int)", "", "func x() -> X" } },
    { "public protocol Dfc { associatedtype Y: Zed = Dz }",
      { "Dfc", "public", "", "Y = Dz", "Self.Y: Zed", "" } },
    { "protocol DftI { associatedtype X = Int; func x() -> X }", { "DftI", "internal", "", "X = Int", "", "func x() -> X" } },
    { "public protocol ClsB: AnyObject { func c() -> Int }",
      { "ClsB", "public class", "", "", "Self: AnyObject", "func c() -> Int" } },
    { "public protocol ClsI: ClsB {}", { "ClsI", "public class", "ClsB", "", "Self: ClsB", "" } },
    { "public protocol ClsS: Kl { func c() }", { "ClsS", "public class", "", "", "Self: Kl", "func c()" } },
    { "public protocol ClsSI: ClsS { func d() }", { "ClsSI", "public class", "ClsS", "", "Self: ClsS", "func d()" } },
    { "public protocol Mem {\n"
      "  func zfirst()\n  init()\n  init?(x: Int)\n  init(y: Int) throws\n  init(z: Int) async\n  static func st(_ a: Int) -> Int\n"
      "  static func + (l: Self, r: Self) -> Self\n  static func == (l: Self, r: Int) -> Bool\n  var g: Int { get }\n"
      "  var gs: String { get set }\n  static var sg: Int { get }\n  static var sgs: Int { get set }\n"
      "  subscript(i: Int) -> Int { get }\n  subscript(key k: String, d: Int) -> Int { get set }\n"
      "  static subscript(s s: Int) -> Int { get }\n  func a1() async\n  func a2(_: Int, b: String) async throws -> Int\n"
      "  func t1() throws\n  mutating func mu()\n  func gen<T>(_ t: T) -> T\n"
      "  func gen2<T: Zed, U: Collection>(_ t: T, u: U) -> U.Element where U.Element: Alpha\n  func afirst()\n"
      "  func ret() -> Self\n  @MainActor func ma()\n  var fn: (Int) -> Void { get set }\n  var os: String? { get set }\n"
      "  var f0: () -> Void { get }\n  var f2: (Int, Int) -> Int { get }\n  subscript(_: Int) -> (Int) -> Void { get }\n"
      "  var fa: () async -> Void { get }\n  subscript(q q: Int) -> Int { get async throws }\n}",
      { "Mem", "public", "", "", "",
        "func zfirst()\ninit()\ninit?(x: Int)\ninit(y: Int) throws\ninit(z: Int) async\nstatic func st(_: Int) -> Int\n"
        "static func + (_: Self, _: Self) -> Self\nstatic func == (_: Self, _: Int) -> Bool\nvar g: Int { get }\n"
        "var gs: String { get set }\nstatic var sg: Int { get }\nstatic var sgs: Int { get set }\n"
        "subscript(_: Int) -> Int { get }\nsubscript(key: String, _: Int) -> Int { get set }\n"
        "static subscript(s: Int) -> Int { get }\nfunc a1() async\nfunc a2(_: Int, b: String) async throws -> Int\n"
        "func t1() throws\nmutating func mu()\nfunc gen<T>(_: T) -> T\n"
        "func gen2<T, U>(_: T, u: U) -> U.Element@Sequence where T: Zed; U: Collection; U.Element@Sequence: Alpha\n"
        "func afirst()\nfunc ret() -> Self\nfunc ma()\nvar fn: (Int) -> () { get set }\nvar os: String? { get set }\n"
        "var f0: () -> () { get }\nvar f2: (Int, Int) -> Int { get }\nsubscript(_: Int) -> (Int) -> () { get }\n"
        "var fa: () async -> () { get }\nsubscript(q: Int) async throws -> Int { get }" } },
    { "public protocol OvBase { func f(); var p: Int { get }; init(); func h(_ x: Int) -> Int; associatedtype A; func u(_ a: A) }",
      { "OvBase", "public", "", "A", "", "func f()\nvar p: Int { get }\ninit()\nfunc h(_: Int) -> Int\nfunc u(_: A)" } },
    { "public protocol OvD: OvBase { func f(); var p: Int { get set }; init(); func h(_ x: Int) -> Int; func u(_ a: A); func n() }",
      { "OvD", "public", "OvBase", "", "Self: OvBase",
        "~func f()\n~var p: Int { get }\nvar p: Int { set }\n~init()\n~func h(_: Int) -> Int\n~func u(_: A)\nfunc n()" } },
    { "extension Outer { public protocol Nested { func f() } }", { "Outer.Nested", "public", "", "", "", "func f()" } },
    { "extension Outer { private protocol NestP { func f() } }", { "Outer.NestP", "private", "", "", "", "func f()" } },
    { "public protocol Err: Error { var code: Int { get } }",
      { "Err", "public", "Error", "", "Self: Error", "var code: Int { get }" } },
    { "public protocol XP2 { associatedtype A: PA; func f(_: any PA<A.First, Self>); func g(_: any PA<Int, String> & Zed) }",
      { "XP2", "public", "", "A", "Self.A: PA",
        "func f(_: any PA<First = Self.A.First@PA, Second = Self>)\nfunc g(_: any PA<First = Int, Second = String> & Zed)" } },
    { "public protocol Ty { associatedtype A: Collection; associatedtype B: Zed, Alpha\n"
      "  func f01(_: () -> Void)\n  func f02(_: @escaping @Sendable (Int, inout String) async throws -> Bool)\n"
      "  func f03(_: @escaping @MainActor (Int) throws -> Void)\n"
      "  func f04(_: @autoclosure () -> Int, _: @autoclosure @escaping () -> Int)\n  func f05(_: Int..., b: String...)\n"
      "  func f06(_: inout Int, b: __owned String, c: __shared String)\n  func f07(_: sending Kl) -> sending Kl\n"
      "  func f09(_: ())\n  func f10(_: (Int, b: String)) -> (x: Int, y: (Int, Int))\n"
      "  func f11(_: [Int], _: [String: [Int]], _: Set<Int>?, _: Int?"
      "?)\n"
      "  func f12(_: any Zed & Alpha, _: any Alpha, _: Any, _: AnyObject, _: any Kl & Zed)\n"
      "  func f13(_: any PA<Int, String>) -> any Zed\n"
      "  func f14(_: Outer.In<Int>.Deep<String, Bool>, _: Outer.In<Int>.Flat, _: Outer.Un)\n"
      "  func f15(_: any Zed.Type, _: Int.Type, _: Self.Type)\n"
      "  func f16(_: A.Element, _: A, _: A.Index, _: A.SubSequence) -> A.Element\n"
      "  func f17<T: PA, U>(_: T.First, _: U, _: T) where T.First: Zed, T.First: Hashable\n"
      "  func f08(_: isolated (any Actor)?)\n  func f18<T: PA>(_: T, _: T.First) where T.First: PA, T.First.First: Zed, T.First.Second == Int\n"
      "  func f20<T>(_: T) where T: Collection, T.Element == A.Element\n  func f25<T: PA, U>(_: T, _: U) where T.Second == U\n"
      "  func f23(_: @escaping @isolated(any) @Sendable () async throws(E1) -> sending Kl)\n"
      "  func f24<T: Error>(_: () throws(T) -> Void) throws(T)\n  func f26(_: nonisolated(nonsending) () async -> Void)\n"
      "  func f27(_: (sending Kl, inout Kl) -> Void, _: __shared sending Kl)\n"
      "  func f19<T: Kl, U: AnyObject, V: Zed & Alpha & Sendable>(_: T, _: U, _: V)\n"
      "  func f21(_: any Sendable, _: any Zed & Sendable, _: any Error)\n"
      "  func f22(_: @convention(block) () -> Void, _: @convention(c) (Int32) -> Int32)\n"
      "  init<T>(_ t: T) throws\n  subscript<T: Zed>(_: T, k k: Int) -> T { get set }\n"
      "  func userProfileView(userId: Int, my2ndItem: Int, URLBox: Int, a_b: Int)\n  func f\u00fcr(\u00fcn\u00ef: Int)\n}",
      { "Ty", "public", "", "A; B", "Self.A: Collection; Self.B: Alpha; Self.B: Zed",
        "func f01(_: () -> ())\nfunc f02(_: @escaping @Sendable (Int, inout String) async throws -> Bool)\n"
        "func f03(_: @escaping @Sendable @MainActor (Int) throws -> ())\n"
        "func f04(_: @autoclosure () -> Int, _: @autoclosure @escaping () -> Int)\nfunc f05(_: Int..., b: String...)\n"
        "func f06(_: inout Int, b: __owned String, c: __shared String)\nfunc f07(_: sending Kl) -> sending Kl\n"
        "func f09(_: ())\nfunc f10(_: (Int, b: String)) -> (x: Int, y: (Int, Int))\n"
        "func f11(_: [Int], _: [String: [Int]], _: Set<Int>?, _: Int?"
      "?)\n"
        "func f12(_: any Zed & Alpha, _: any Alpha, _: Any, _: AnyObject, _: any Kl & Zed)\n"
        "func f13(_: any PA<First = Int, Second = String>) -> any Zed\n"
        "func f14(_: Outer.In<Int>.Deep<String, Bool>, _: Outer.In<Int>.Flat, _: Outer.Un)\n"
        "func f15(_: any Zed.Type, _: Int.Type, _: Self.Type)\n"
        "func f16(_: Self.A.Element@Sequence, _: A, _: Self.A.Index@Collection, _: Self.A.SubSequence@Collection)"
        " -> Self.A.Element@Sequence\n"
        "func f17<T, U>(_: T.First@PA, _: U, _: T) where T: PA; T.First@PA: Zed; T.First@PA: Hashable\n"
        "func f08(_: isolated Optional<any Actor>)\n"
        "func f18<T>(_: T, _: T.First@PA) where T: PA; T.First@PA: PA; T.First@PA.First@PA: Zed; T.First@PA.Second@PA == Int\n"
        "func f20<T>(_: T) where T: Collection; T.Element@Sequence == Self.A.Element@Sequence\n"
        "func f25<T, U>(_: T, _: U) where T: PA; U == T.Second@PA\n"
        "func f23(_: @escaping @isolated_any @Sendable () async throws(E1) -> sending Kl)\n"
        "func f24<T>(_: () throws(T) -> ()) throws(T) where T: Error\nfunc f26(_: @nonsending () async -> ())\n"
        "func f27(_: (sending Kl, inout Kl) -> (), _: __shared sending Kl)\n"
        "func f19<T, U, V>(_: T, _: U, _: V) where T: Kl; U: AnyObject; V: Alpha; V: Zed; V: Sendable\n"
        "func f21(_: any Sendable, _: any Zed & Sendable, _: any Error)\n"
        "func f22(_: @block () -> (), _: @c (Int32) -> Int32)\ninit<T>(_: T) throws\n"
        "subscript<T>(_: T, k: Int) -> T where T: Zed { get set }\n"
        "func userProfileView(userId: Int, my2ndItem: Int, URLBox: Int, a_b: Int)\nfunc f\u00fcr(\u00fcn\u00ef: Int)" } },
};
#define NCASES (sizeof(kCases) / sizeof(kCases[0]))

/* Everything that the protocols mention, and clients. The reference compiler always builds this part. */
static const char kTypes[] =
    "public class Kl { public init() {} }\npublic enum E1: Error { case a }\n"
    "public struct Outer { public struct In<T> { public struct Deep<U, V> {}; public enum Flat {} }; public enum Un {} }\n"
    "public struct Dz: Zed { public func z() -> Int { 9 } }\n"
    "struct S1: Mid, Dft, Err, OvD {\n"
    "  func z() -> Int { 11 }\n  func a() {}\n  func mm() -> Int { 22 }\n  func x() -> Int { 33 }\n  var code: Int { 44 }\n"
    "  func f() {}\n  var p = 5\n  init() {}\n  func h(_ x: Int) -> Int { x + p }\n  func u(_ a: String) {}\n  func n() {}\n}\n"
    "final class C1: ClsI { func c() -> Int { 55 } }\n"
    "struct S2: PA { var first: Int { 66 }; typealias Second = String }\n"
    "struct S3: DftI { func x() -> Int { 77 } }\n"
    "@inline(never) func sum(_ m: any Mid) -> Int { m.z() + m.mm() }\n"
    "@inline(never) func hide(_ x: Any) -> Any { x }\n"
    "@inline(never) func first<T: PA>(_ t: T) -> T.First { t.first }\n"
    "@inline(never) func item<T: Dft>(_ t: T) -> (T.X, T.Z.Type, T.V.Type) { (t.x(), T.Z.self, T.V.self) }\n"
    "func run() {\n"
    "  let s = S1()\n  print(sum(s), first(S2()), item(s), S3().x())\n"
    "  print((hide(s) as? any Zed)?.z() ?? -1, (hide(s) as? any ClsB) == nil, (hide(C1()) as? any ClsB)?.c() ?? -1)\n"
    "  print((hide(s) as? any OvBase)?.h(1) ?? -1, (hide(s) as? any Err)?.code ?? -1, hide(1) is any Zed)\n"
    "  for n in [\"1M3Zed_p\", \"1M3Mid_p\", \"1M4ClsB_p\", \"1M3OvD_p\", \"1M3Zed_1M5Alphap\", \"1M5OuterV6Nested_p\"] {\n"
    "    print(n, _typeByName(n).map { String(reflecting: $0) } ?? \"nil\")\n  }\n"
    "  let any: any Mid = s\n  print(Mirror(reflecting: any).children.map { $0.label ?? \"?\" }, (any Mid).self, (any ClsI).self)\n"
    "}\n";

static RtDecl *own_type(const char *name, RtDeclKind kind, RtDecl *parent, unsigned params) {
    RtDecl *d = add_decl(name, kind, parent);
    const char *dot = strrchr(name, '.');
    if (dot) d->name = dot + 1;
    d->origin = RT_ORIGIN_MODULE;
    size_t outer = parent->kind == RT_DECL_MODULE ? 0 : parent->sig.ndepths;
    unsigned *depths = ARENA_ALLOC_N(&arena, unsigned, outer + 1);
    if (outer) memcpy(depths, parent->sig.params_per_depth, outer * sizeof(*depths));
    if (params) depths[outer] = params;
    d->sig.params_per_depth = depths;
    d->sig.ndepths = outer + (params ? 1 : 0);
    return d;
}

static void add_types(void) {
    static RtDecl swift = { .kind = RT_DECL_MODULE, .name = "Swift", .origin = RT_ORIGIN_EXTERNAL, .access = RT_ACCESS_PUBLIC };
    RtDecl *outer = own_type("Outer", RT_DECL_STRUCT, &module_decl, 0);
    RtDecl *in = own_type("Outer.In", RT_DECL_STRUCT, outer, 1);
    own_type("Outer.In.Deep", RT_DECL_STRUCT, in, 2);
    own_type("Outer.In.Flat", RT_DECL_ENUM, in, 0);
    own_type("Outer.Un", RT_DECL_ENUM, outer, 0);
    own_type("Kl", RT_DECL_CLASS, &module_decl, 0);
    own_type("E1", RT_DECL_ENUM, &module_decl, 0);
    own_type("Dz", RT_DECL_STRUCT, &module_decl, 0);
    if (!rt_std_decl(&emit, "MainActor")) {
        emit.error = NULL;
        RtDecl *actor = add_decl("MainActor", RT_DECL_CLASS, &swift);
        actor->origin = RT_ORIGIN_EXTERNAL;
        actor->mangled = "ScM";
    }
    if (!rt_std_decl(&emit, "Actor")) {
        emit.error = NULL;
        RtDecl *actor = add_decl("Actor", RT_DECL_PROTOCOL, &swift);
        actor->origin = RT_ORIGIN_EXTERNAL;
        actor->mangled = "ScA";
        actor->class_bound = true;
    }
}

static ConfProtocol *build(const ProtoText *t, bool evolves, const char *discriminator) {
    ConfProtocol *p = ARENA_ALLOC(&arena, ConfProtocol);
    const char *dot = strrchr(t->name, '.');
    RtDecl *parent = &module_decl;
    if (dot) {
        char *outer = arena_copy_cstr(&arena, t->name);
        outer[dot - t->name] = '\0';
        parent = (RtDecl *)(uintptr_t)find_decl(outer);
    }
    RtDecl *d = add_decl(t->name, RT_DECL_PROTOCOL, parent);
    if (dot) d->name = dot + 1;
    d->origin = RT_ORIGIN_MODULE;
    static const struct { const char *name; RtAccess access; } kAccess[] = {
        { "public", RT_ACCESS_PUBLIC }, { "package", RT_ACCESS_PACKAGE }, { "internal", RT_ACCESS_INTERNAL },
        { "private", RT_ACCESS_PRIVATE } };
    for (size_t i = 0; i < 4; i++)
        if (strncmp(t->access, kAccess[i].name, strlen(kAccess[i].name)) == 0) d->access = kAccess[i].access;
    d->class_bound = strstr(t->access, "class") != NULL;
    if (d->access == RT_ACCESS_PRIVATE) d->discriminator = discriminator;
    Reader r = { .at = t->inherits, .proto = d };
    const RtDecl **inherited = ARENA_ALLOC_N(&arena, const RtDecl *, 16);
    d->inherited = inherited;
    for (skip(&r); *r.at; skip(&r)) inherited[d->ninherited++] = find_decl(read_name(&r));
    const char **assoc = ARENA_ALLOC_N(&arena, const char *, 16);
    ConfAssociated *assocs = ARENA_ALLOC_N(&arena, ConfAssociated, 16);
    d->assoc_names = assoc;
    r.at = t->assocs;
    for (skip(&r); *r.at; skip(&r)) {
        assoc[d->nassoc] = assocs[d->nassoc].name = read_name(&r);
        d->nassoc++;
        if (take(&r, "=")) assocs[d->nassoc - 1].default_type = read_type(&r);
        if (!take(&r, ";")) break;
    }
    r.at = t->reqs;
    p->reqs = read_reqs(&r, &p->nreqs);
    d->sig.reqs = p->reqs;
    d->sig.nreqs = p->nreqs;
    ConfRequirement *members = ARENA_ALLOC_N(&arena, ConfRequirement, 128);
    for (char *line = arena_copy_cstr(&arena, t->members); line && *line;) {
        char *end = strchr(line, '\n');
        if (end) *end = '\0';
        r.at = line;
        p->nmembers += read_line(&r, d, members + p->nmembers);
        line = end ? end + 1 : NULL;
    }
    p->decl = d;
    p->assocs = assocs;
    p->nassocs = d->nassoc;
    p->members = members;
    p->evolves = evolves;
    return p;
}

/* ---- Replacements for functions that do not exist yet ---- */

static void rel(int section, const char *target, const char *base, size_t base_off, uint32_t bit) {
    size_t at = mod.me.secs[section].len;
    me_emit_rel32(&mod.me, section, target, base, -(int32_t)(at - base_off) + (int32_t)bit);
}

__attribute__((weak)) const char *rt_emit_context(RtEmit *e, const RtDecl *d) {
    MeBuilder *m = &e->mod->me;
    if (d->kind != RT_DECL_MODULE) return rt_symbol(e, d, RT_SYM_DESCRIPTOR);
    const char *symbol = rt_symbol(e, d, RT_SYM_MODULE);
    int known = me_find_sym(m, symbol), s = e->mod->secs.constg_swiftt, c = e->mod->secs.text_const;
    if (known >= 0 && m->syms[known].sec_idx >= 0) return symbol;
    me_def_here(m, "l_.module_name", c, false, false, false);
    me_emit_cstr(m, c, d->name);
    me_align(m, s, 2);
    me_def_here(m, symbol, s, true, true, true);
    me_emit_u32(m, s, 0);
    me_emit_u32(m, s, 0);
    me_emit_rel32(m, s, "l_.module_name", symbol, -8);
    return symbol;
}

__attribute__((weak)) bool rt_emit_requirements(RtEmit *e, int section, const char *base, size_t base_off,
                                                const RtRequirement *reqs, size_t nreqs, const RtGenericSig *sig) {
    for (size_t i = 0; i < nreqs; i++) {
        const RtRequirement *r = &reqs[i];
        if (r->kind == RT_REQ_CONFORMS && r->proto->is_marker) continue;
        const char *subject = rt_typeref(e, r->subject, sig), *type = NULL;
        if (!subject || (r->type && !(type = rt_typeref(e, r->type, sig)))) return false;
        static const uint32_t flags[] = { [RT_REQ_CONFORMS] = 0x80, [RT_REQ_SAME_TYPE] = 1, [RT_REQ_SUPERCLASS] = 2,
                                          [RT_REQ_ANY_OBJECT] = 31 };
        me_emit_u32(&e->mod->me, section, flags[r->kind]);
        rel(section, subject, base, base_off, 0);
        if (r->kind == RT_REQ_ANY_OBJECT) {
            me_emit_u32(&e->mod->me, section, 0);
        } else if (r->kind != RT_REQ_CONFORMS) {
            rel(section, type, base, base_off, 0);
        } else {
            const char *mp = rt_symbol(e, r->proto, RT_SYM_DESCRIPTOR);
            char slot[512];
            if (!mp) return false;
            bool own = r->proto->origin == RT_ORIGIN_MODULE;
            if (!own) cg_emit_got_slot(e->mod, mp, slot, sizeof(slot));
            rel(section, own ? mp : slot, base, base_off, !own);
        }
    }
    return true;
}

__attribute__((weak)) bool rt_emit_witness_table(RtEmit *e, const RtType *t, const RtDecl *proto, const RtEnv *env) {
    /* Enough for a type without parameters whose table has a constant address. */
    ConfProtocol p = { .decl = proto };
    ConfConformance c = { .type = t, .proto = &p, .context = e->module };
    const char *table = t->nargs ? NULL : conf_symbol(e, &c, "WP");
    (void)env;
    if (!table) return false;
    cg_emit_got_load_x(&e->mod->me, e->mod->secs.text, 0, table);
    return true;
}

__attribute__((weak)) bool conf_emit_dispatch_thunk(RtEmit *e, const ConfProtocol *p, size_t index) {
    (void)e; (void)p; (void)index;
    return true;
}

static void expect_true(bool ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) failures++;
}

/* ---- Names of conformances ---- */

/* The Swift source of the conformances, a module of its own. */
static const char kConfSource[] =
    "public protocol Zed { func z() }\npublic protocol Alpha { func a() }\n"
    "public protocol PA { associatedtype First; associatedtype Second; func p() }\n"
    "public protocol PC: Zed { associatedtype A: PA where A.First: Zed; associatedtype B: Zed; func c() }\n"
    "public struct Dz: Zed { public func z() {} }\n"
    "public struct T2<A, B> {}\npublic struct T3<A, B, C> {}\npublic struct SE<T: Sequence> {}\npublic struct SF<T: Sequence> {}\n"
    "public struct T4<A, B> {}\npublic struct T5<A, B> {}\npublic class Cg<T> {}\npublic struct Two<A> { public struct In<B> {} }\n"
    "extension T2: Zed where A == B { public func z() {} }\n"
    "extension T2: Alpha where A == Int, B: Alpha { public func a() {} }\n"
    "extension T3: Zed where A == B, C: Zed { public func z() {} }\n"
    "extension T3: Alpha where B == Int, A: Alpha { public func a() {} }\n"
    "extension T3: PA where A: PA, B == A.First, C == [A] { public typealias First = A; public typealias Second = B; public func p() {} }\n"
    "extension T4: Zed where A == [B] { public func z() {} }\n"
    "extension T4: Alpha where A: PA, B == A.First { public func a() {} }\n"
    "extension T5: Zed where A: PA, A.First: Zed, A.Second == Int, B: Zed { public func z() {} }\n"
    "extension SE: Zed where T.Element: Zed { public func z() {} }\n"
    "extension SF: Zed where T.Element == Int { public func z() {} }\n"
    "extension Cg: Zed where T: Zed { public func z() {} }\nextension Cg: Alpha where T == Int { public func a() {} }\n"
    "extension Two.In: Zed where A == Int { public func z() {} }\nextension Two.In: Alpha where A == B { public func a() {} }\n"
    "extension Array: Zed where Element: Zed { public func z() {} }\n"
    "extension Array: Alpha where Element == Int { public func a() {} }\n"
    "extension Optional: Zed where Wrapped: Zed { public func z() {} }\n"
    "extension Dictionary: Alpha where Key == String, Value: Alpha { public func a() {} }\n"
    "extension Int: Zed { public func z() {} }\n"
    "public struct M1: PC, PA { public typealias A = M1; public typealias B = Dz; public typealias First = Dz\n"
    "  public typealias Second = Int; public func z() {}; public func c() {}; public func p() {} }\n"
    "public struct Gc<X: Zed, Y>: PC, PA { public typealias A = Gc<X, Y>; public typealias B = X; public typealias First = X\n"
    "  public typealias Second = Y; public func z() {}; public func c() {}; public func p() {} }\n";

static const ProtoText kConfProtos[] = {
    { "Zed", "public", "", "", "", "func z()" }, { "Alpha", "public", "", "", "", "func a()" },
    { "PA", "public", "", "First; Second", "", "func p()" },
    { "PC", "public", "Zed", "A; B", "Self: Zed; Self.A: PA; Self.B: Zed; Self.A.First@PA: Zed", "func c()" },
};

static const struct { const char *params, *type, *proto, *own, *conditions; } kConfs[] = {
    { "", "Dz", "Zed", "", "" }, { "", "Int", "Zed", "", "" },
    { "A B", "T2<A, B>", "Zed", "", "A == B" }, { "A B", "T2<A, B>", "Alpha", "", "A == Int; B: Alpha" },
    { "A B C", "T3<A, B, C>", "Zed", "", "A == B; C: Zed" }, { "A B C", "T3<A, B, C>", "Alpha", "", "A: Alpha; B == Int" },
    { "A B C", "T3<A, B, C>", "PA", "", "A: PA; B == A.First@PA; C == [A]" },
    { "A B", "T4<A, B>", "Zed", "", "A == [B]" }, { "A B", "T4<A, B>", "Alpha", "", "A: PA; B == A.First@PA" },
    { "A B", "T5<A, B>", "Zed", "", "A: PA; B: Zed; A.First@PA: Zed; A.Second@PA == Int" },
    { "T", "SE<T>", "Zed", "T: Sequence", "T.Element@Sequence: Zed" },
    { "T", "SF<T>", "Zed", "T: Sequence", "T.Element@Sequence == Int" },
    { "T", "Cg<T>", "Zed", "", "T: Zed" }, { "T", "Cg<T>", "Alpha", "", "T == Int" },
    { "A/B", "Two<A>.In<B>", "Zed", "", "A == Int" }, { "A/B", "Two<A>.In<B>", "Alpha", "", "A == B" },
    { "E", "Array<E>", "Zed", "", "E: Zed" }, { "E", "Array<E>", "Alpha", "", "E == Int" },
    { "W", "Optional<W>", "Zed", "", "W: Zed" }, { "K V", "Dictionary<K, V>", "Alpha", "K: Hashable", "K == String; V: Alpha" },
    { "", "M1", "Zed", "", "" }, { "", "M1", "PA", "", "" }, { "", "M1", "PC", "", "" },
    { "X Y", "Gc<X, Y>", "Zed", "X: Zed", "" }, { "X Y", "Gc<X, Y>", "PA", "X: Zed", "" }, { "X Y", "Gc<X, Y>", "PC", "X: Zed", "" },
};

/* Every name that we make must be a symbol of the reference object, and no name of these kinds may be left over. */
static void check_conformance_names(const char *path) {
    static const char *const kinds[] = { "Mc", "WP", "TW", "WT", "Wb" };
    Object o;
    size_t made = 0, wrong = 0, left = 0;
    if (!open_object(path, &o)) die("cannot open", path);
    bool *used = ARENA_ALLOC_N(&arena, bool, o.nsyms + 1);
    names = NULL;
    memset(&emit, 0, sizeof(emit));
    emit.mod = &mod;
    emit.arena = &arena;
    emit.module = &module_decl;
    cg_mod_init(&mod, "M");
    RtDecl *two = own_type("Two", RT_DECL_STRUCT, &module_decl, 1);
    own_type("Two.In", RT_DECL_STRUCT, two, 1);
    static const struct { const char *name; RtDeclKind kind; unsigned params; } own[] = {
        { "Dz", RT_DECL_STRUCT, 0 }, { "T2", RT_DECL_STRUCT, 2 }, { "T3", RT_DECL_STRUCT, 3 }, { "T4", RT_DECL_STRUCT, 2 },
        { "T5", RT_DECL_STRUCT, 2 }, { "SE", RT_DECL_STRUCT, 1 }, { "SF", RT_DECL_STRUCT, 1 }, { "Cg", RT_DECL_CLASS, 1 },
        { "M1", RT_DECL_STRUCT, 0 }, { "Gc", RT_DECL_STRUCT, 2 } };
    for (size_t i = 0; i < sizeof(own) / sizeof(own[0]); i++) own_type(own[i].name, own[i].kind, &module_decl, own[i].params);
    enum { NP = sizeof(kConfProtos) / sizeof(kConfProtos[0]) };
    ConfProtocol *protos[NP];
    for (size_t i = 0; i < NP; i++) protos[i] = build(&kConfProtos[i], false, NULL);
    for (size_t i = 0; i < sizeof(kConfs) / sizeof(kConfs[0]); i++) {
        Reader r = { .at = kConfs[i].params };
        unsigned depth = 0, index = 0;
        for (skip(&r); *r.at; skip(&r)) {
            if (take(&r, "/")) { depth++; index = 0; continue; }
            const char *name = read_name(&r);
            r.depth[r.nparams] = depth;
            r.index[r.nparams] = index++;
            r.params[r.nparams++] = name;
        }
        ConfConformance c = { .context = &module_decl };
        r.at = kConfs[i].type;
        c.type = read_type(&r);
        for (size_t k = 0; k < NP; k++)
            if (strcmp(kConfs[i].proto, kConfProtos[k].name) == 0) c.proto = protos[k];
        size_t nown = 0;
        r.at = kConfs[i].own;
        RtRequirement *reqs = read_reqs(&r, &nown);
        RtDecl *d = (RtDecl *)(uintptr_t)c.type->decl;
        RtGenericSig sig = d->sig;
        if (nown) {
            d->sig.reqs = reqs;
            d->sig.nreqs = nown;
        }
        r.at = kConfs[i].conditions;
        const RtRequirement *conditions = read_reqs(&r, &c.nconditions);
        c.conditions = conditions;
        RtRequirement *all = ARENA_ALLOC_N(&arena, RtRequirement, nown + c.nconditions + 1);
        size_t n = 0;
        /* A same-type condition makes a requirement on the same parameter superfluous. */
        for (size_t k = 0; k < nown; k++) {
            bool fixed = false;
            for (size_t j = 0; j < c.nconditions; j++)
                fixed |= conditions[j].kind == RT_REQ_SAME_TYPE && reqs[k].subject->kind == RT_TY_PARAM &&
                         conditions[j].subject->kind == RT_TY_PARAM && conditions[j].subject->index == reqs[k].subject->index;
            if (!fixed) all[n++] = reqs[k];
        }
        if (c.nconditions) memcpy(all + n, conditions, c.nconditions * sizeof(*all));
        sig.reqs = all;
        sig.nreqs = n + c.nconditions;
        if (r.nparams) c.sig = &sig;
        size_t count = 0;
        const ConfEntry *entries = conf_entries(&emit, c.proto, &count);
        for (size_t k = 0; k < count + 2; k++) {
            const char *s = k == count ? conf_symbol(&emit, &c, "Mc") : k > count ? conf_symbol(&emit, &c, "WP")
                          : entries ? conf_assoc_symbol(&emit, &c, &entries[k]) : NULL;
            if (!s) die("refused", kConfs[i].type);
            bool found = false;
            for (size_t y = 0; y < o.nsyms; y++)
                if (strcmp(sym_name(&o, (uint32_t)y), s) == 0) found = used[y] = true;
            made++;
            /* Whether these exist depends on the conformance; if one does, it must not be left over below. */
            bool optional = ends_with(s, "WP") || ends_with(s, "Wt") || ends_with(s, "Wb") || ends_with(s, "WT");
            if (!found && !optional) { printf("  not in the reference: %s\n", s); wrong++; }
        }
    }
    for (size_t y = 0; y < o.nsyms; y++) {
        const char *s = sym_name(&o, (uint32_t)y);
        if ((o.syms[y].n_type & N_TYPE) != N_SECT || used[y] || strncmp(s, "_$s", 3) != 0) continue;
        for (size_t k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++)
            if (ends_with(s, kinds[k])) { printf("  not made: %s\n", s); left++; }
    }
    printf("conformance names: %zu made, %zu wrong, %zu left over\n", made, wrong, left);
    expect_true(!wrong && !left, "names of conformances and witnesses");
    cg_mod_free(&mod);
    free(o.data);
}

/* ---- Running ---- */

static bool shell(const char *command) {
    fflush(stdout);
    int status = system(command);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void write_file(const char *path, const char *text, bool with_protocols) {
    FILE *f = fopen(path, "w");
    if (!f) die("cannot write", path);
    if (with_protocols)
        for (size_t i = 0; i < NCASES; i++) fprintf(f, "%s\n", kCases[i].swift);
    fprintf(f, "%s", text);
    fclose(f);
}

/* The name that the reference compiler gives to private declarations of the file. */
static const char *find_discriminator(const char *path) {
    Object o;
    if (!open_object(path, &o)) die("cannot open", path);
    for (size_t i = 0; i < o.nsyms; i++) {
        const char *s = strstr(sym_name(&o, (uint32_t)i), "P0p33_");
        if (!s) continue;
        char *t = (char *)arena_alloc(&arena, 34, 1);
        memcpy(t, s + 5, 33);
        t[33] = '\0';
        free(o.data);
        return t;
    }
    die("no private protocol in", path);
    return NULL;
}

static void emit_object(const char *path, bool evolves, const char *discriminator) {
    names = NULL;
    memset(&emit, 0, sizeof(emit));
    emit.mod = &mod;
    emit.arena = &arena;
    emit.minos = 0x000F0000;
    emit.module = &module_decl;
    cg_mod_init(&mod, "M");
    add_types();
    for (size_t i = 0; i < NCASES; i++) {
        ConfProtocol *p = build(&kCases[i].text, evolves, discriminator);
        /* The second time nothing may be added. */
        if (!conf_emit_protocol(&emit, p) || !conf_emit_protocol(&emit, p)) die("refused", kCases[i].text.name);
    }
    if (!cg_mod_write_obj(&mod, path, CG_PLAT_MACOS)) die("cannot write", me_error(&mod.me) ? me_error(&mod.me) : path);
    cg_mod_free(&mod);
}

#define RUN "perl -e 'alarm 10; exec @ARGV' "

/* ---- A library that grows ---- */

/* The client is built against the first version, where the protocol has one requirement, and runs with the second. What
 * its conformance lacks comes from the descriptor. */
static void check_growth(void) {
    static const char old[] = "public protocol Grow { func f() -> Int }\n";
    static const char new[] = "public protocol Grow { associatedtype U: Zed = Dz; func f() -> Int; associatedtype T = [Int]; func g() -> String }\n";
    static const char rest[] = "public protocol Zed { func z() -> Int }\npublic struct Dz: Zed { public init() {}; public func z() -> Int { 88 } }\n";
    static const char use[] =
        "extension Grow { public func g() -> String { \"grown \\(f())\" } }\n"
        "@inline(never) func make<Q>(_ q: Q.Type) -> String { String(reflecting: q) }\n"
        "@inline(never) func call<Q: Zed>(_ q: Q.Type) -> Int { (Dz() as! Q).z() }\n"
        "public func use<P: Grow>(_ p: P) { print(p.f(), p.g(), make(P.T.self), make(P.U.self), call(P.U.self)) }\n";
    static const char stub[] = "public func use<P: Grow>(_ p: P) { print(p.f()) }\n";
    static const char client[] = "import L\nstruct C: Grow { func f() -> Int { 7 } }\nuse(C())\n";
    static const ProtoText zed = { "Zed", "public", "", "", "", "func z() -> Int" };
    static const ProtoText text = { "Grow", "public", "", "U = Dz; T = [Int]", "Self.U: Zed", "func f() -> Int\nfunc g() -> String" };
#define LIBC "swiftc -module-name L -swift-version 6 -enable-library-evolution -parse-as-library "
    if (!shell("rm -rf v1 v2 v3; mkdir v1 v2 v3")) die("cannot make directories", "v1");
    write_file("v1/grow.swift", old, false);
    write_file("v1/rest.swift", rest, false);
    write_file("v1/use.swift", stub, false);
    write_file("v2/grow.swift", new, false);
    write_file("v2/rest.swift", rest, false);
    write_file("v2/use.swift", use, false);
    write_file("client.swift", client, false);
    if (!shell("(cd v1 && " LIBC "-emit-module -emit-library -o libL.dylib grow.swift rest.swift use.swift "
               "-Xlinker -install_name -Xlinker @rpath/libL.dylib) && "
               "swiftc -Iv1 -Lv1 -lL client.swift -o client -Xlinker -rpath -Xlinker @executable_path/lib 2> /dev/null && "
               "(cd v2 && " LIBC "-c grow.swift rest.swift use.swift && swiftc -emit-library -o libL.dylib grow.o rest.o use.o "
               "-Xlinker -install_name -Xlinker @rpath/libL.dylib)"))
        die("the reference compiler refused", "the library");
    names = NULL;
    memset(&emit, 0, sizeof(emit));
    emit.mod = &mod;
    emit.arena = &arena;
    emit.minos = 0x000F0000;
    emit.module = &module_decl;
    module_decl.name = "L";
    cg_mod_init(&mod, "L");
    own_type("Dz", RT_DECL_STRUCT, &module_decl, 0);
    build(&zed, true, NULL);
    ConfProtocol *p = build(&text, true, NULL);
    /* The function of the extension has the convention of a witness here: nothing but self and the generic arguments. */
    ((ConfRequirement *)(uintptr_t)p->members)[1].resilient_default = "_$s1L4GrowPAAE1gSSyF";
    if (!conf_emit_protocol(&emit, p)) die("refused", "Grow");
    if (!cg_mod_write_obj(&mod, "v3/grow.o", CG_PLAT_MACOS)) die("cannot write", "v3/grow.o");
    cg_mod_free(&mod);
    module_decl.name = "M";
    if (!shell("swiftc -emit-library -o v3/libL.dylib v3/grow.o v2/rest.o v2/use.o -Xlinker -install_name -Xlinker @rpath/libL.dylib"))
        die("cannot link", "v3/libL.dylib");
    if (!shell("rm -f lib && ln -s v2 lib && " RUN "./client > ref.out && cat ref.out")) die("reference client", "of the library");
    expect_true(shell("rm -f lib && ln -s v3 lib && " RUN "./client > ours.out; diff ref.out ours.out"),
                "a client of the first version runs with the second");
}

int main(int argc, char **argv) {
    arena_init(&arena, 1 << 20);
    if (argc == 3 && strcmp(argv[1], "dump") == 0) {
        dump(argv[2], NULL);
        return 0;
    }
    char dir[] = "/tmp/conf_proto_XXXXXX";
    if (argc == 2 ? chdir(argv[1]) != 0 : !mkdtemp(dir) || chdir(dir) != 0) die("cannot use a directory", dir);
    write_file("p.swift", "", true);
    write_file("types.swift", kTypes, false);
    write_file("main.swift", "run()\n", false);
#define SWIFTC "swiftc -module-name M -swift-version 6 -package-name pk "
    write_file("conf.swift", kConfSource, false);
    if (!shell(SWIFTC "-Onone -parse-as-library -c conf.swift 2> err.txt || { grep error: err.txt; false; }")) die("the reference compiler refused", "conf.swift");
    check_conformance_names("conf.o");
    check_growth();
    static const struct { const char *flags, *name; bool evolves; } kModes[] = {
        { "-Onone", "Onone", false }, { "-O", "O", false },
        { "-Onone -enable-library-evolution", "Onone, evolving", true },
        { "-O -enable-library-evolution", "O, evolving", true } };
    for (size_t i = 0; i < 4; i++) {
        char command[512], what[128];
        snprintf(command, sizeof(command), SWIFTC "%s -c p.swift types.swift main.swift 2> err.txt || { grep error: err.txt; false; }",
                 kModes[i].flags);
        if (!shell(command)) die("the reference compiler refused the source", kModes[i].name);
        emit_object("ours.o", kModes[i].evolves, find_discriminator("p.o"));
        dump("p.o", "ref.txt");
        dump("ours.o", "ours.txt");
        snprintf(what, sizeof(what), "descriptors are the same (%s)", kModes[i].name);
        expect_true(shell("wc -l < ref.txt; diff ref.txt ours.txt > diff.txt; s=$?; head -c 6000 diff.txt; exit $s"), what);
        if (!shell("swiftc p.o types.o main.o -o ref && " RUN "./ref > ref.out")) die("reference client", kModes[i].name);
        snprintf(what, sizeof(what), "client prints the same (%s)", kModes[i].name);
        expect_true(shell("swiftc ours.o types.o main.o -o ours && " RUN "./ours > ours.out; diff ref.out ours.out"), what);
    }
    printf("%d failures\n", failures);
    if (argc != 2 && !failures) {
        char command[64];
        snprintf(command, sizeof(command), "rm -rf '%s'", dir);
        shell(command);
    }
    return failures != 0;
}
