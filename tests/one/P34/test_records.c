/*
 * test_records.c: the protocol descriptors, conformance records and witness tables that the makers in one/ write from
 * declarations, against those of the stock compiler.
 *
 *     test_records                             all tests/one/P34/<name>.swift against <name>.expected
 *     test_records write <a.swift> <out.o>     our object with the records of one file
 *     test_records visible <a.swift> <out.o>   the same, and private records are visible for the program that `swap` makes
 *     test_records show <object>               the records of an object as text; with the stock compiler's object this
 *                                              makes <name>.expected, see stock.sh
 *     test_records swap <a.s> <ours.o> <b.s>   the stock compiler's assembly without what our object defines: linked
 *                                              with our object, the program runs on our records, see run.sh
 *
 * Every symbol of a record is shown with who can see it, each word, and what the word refers to. The witnesses and the
 * types' own records are only named: others write them. A file <name>.refused has the reasons instead.
 */
#include "check.h"
#include "em.h"
#include "sym_priv.h"
#include "../P10/prelude_conf.h"
#include "../../rt_records.h"

#include <glob.h>
#include <unistd.h>

static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    rewind(f);
    char *text = calloc((size_t)n + 1u, 1);
    if (text && fread(text, 1, (size_t)n, f) != (size_t)n) text[0] = '\0';
    fclose(f);
    return text;
}

/* ---- Which symbols are records ---- */

static bool ends(const char *s, const char *with) {
    const size_t n = strlen(s), k = strlen(with);
    return n >= k && !strcmp(s + n - k, with);
}

static bool is_record(const char *name) {
    static const char *const kinds[] = {"Mp", "TL", "Tb", "Tl", "Tn", "Mc", "WP", "Wp", "Hr", "Hc", "QOMQ", "FMXX", "cipMXX"};
    if (strncmp(name, "_$s", 3) != 0 && strncmp(name, "l_$s", 4) != 0) return false;
    for (size_t i = 0; i < sizeof(kinds) / sizeof(*kinds); i++)
        if (ends(name, kinds[i])) return true;
    return false;
}

/* ---- Our object ---- */

static bool ask_conformances(OneCx *cx, const Dcl *where) {
    const Dcl *type = where->kind == DCL_EXTENSION ? dcl_nominal(cx, where) : where;
    const DclConf *const *list;
    uint32_t count;
    bool ok = true;
    if (!type || type->kind == DCL_PROTOCOL) return true;
    if (!dcl_conformances(cx, type, &list, &count)) {
        fprintf(stderr, "conformances of %s: %s\n", dcl_full_name(cx, type), dcl_why(cx, type));
        return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        const Dcl *proto = list[i]->proto;
        if (list[i]->where != where || (proto->flags & (DCL_F_MARKER | DCL_F_OBJC))) continue;
        ok = rq_witness_table(cx, list[i], type->loc) && ok;
    }
    return ok;
}

/* What is behind the `some` results of `d`: "// = M.S, Swift.Int" at the end of its line says it, since no body is read
 * here. */
static bool members_of(OneCx *cx, const Dcl *d, DclList *out) {
    const GenSig *sig;
    const bool ok = dcl_sig(cx, d, &sig) && dcl_members(cx, d, out);
    if (!ok) fprintf(stderr, "members of %s: %s\n", dcl_full_name(cx, d), dcl_why(cx, d) ? dcl_why(cx, d) : "no reason told");
    return ok;
}

static bool tell_opaque(OneCx *cx, const Dcl *d, const char *source, uint32_t count) {
    const GenSig *sig;
    const Ty **types = ONE_NEW_N(cx->arena, const Ty *, count);
    const char *line = source, *why = "";
    for (uint32_t i = 2; i < d->loc.line && line; i++)      /* one_parse_decls puts a line in front */
        if ((line = strchr(line, '\n'))) line++;
    const char *text = line ? strstr(line, "// = ") : NULL;
    if (!text || memchr(line, '\n', (size_t)(text - line)) || !dcl_sig(cx, d, &sig)) {
        fprintf(stderr, "no type is told for %s\n", dcl_full_name(cx, d));
        return false;
    }
    text += strlen("// = ");
    for (uint32_t i = 0; i < count; i++) {
        text += i ? strspn(text, ", ") : 0;
        if ((types[i] = ty_parse(cx, &text, sig, &why))) continue;
        fprintf(stderr, "behind %s: %s\n", dcl_full_name(cx, d), why);
        return false;
    }
    return dcl_set_opaque(cx, d, types, count);
}

static bool tell_all_opaque(OneCx *cx, const Dcl *d, const char *source) {
    DclList members;
    const uint32_t count = d->kind == DCL_FUNC || d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT ? dcl_opaque_count(cx, d) : 0;
    if (count) return tell_opaque(cx, d, source, count);
    if (d->kind != DCL_EXTENSION && !dcl_is_type(d)) return true;
    if (!members_of(cx, d, &members)) return false;
    for (uint32_t i = 0; i < members.count; i++) if (!tell_all_opaque(cx, members.items[i], source)) return false;
    return true;
}

/* Others may look for it; within the file nobody does, unless the runtime has to. */
static bool ask_opaque(OneCx *cx, const Dcl *d) {
    SymLink link;
    if (!dcl_opaque_count(cx, d)) return true;
    return sym_link_data(cx, d, NULL, &link) && (link.linkage == IR_PRIVATE || rq_opaque_descriptor(cx, d, 0, d->loc));
}

static bool ask(OneCx *cx, const Dcl *d) {
    DclList members;
    if (d->kind == DCL_FUNC || d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT) return ask_opaque(cx, d);
    if (d->kind == DCL_PROTOCOL) return rq_protocol(cx, d, d->loc) != NULL;
    if (d->kind != DCL_EXTENSION && !dcl_is_type(d)) return true;
    bool ok = ask_conformances(cx, d);
    if (!ok) return false;
    ok = members_of(cx, d, &members);
    for (uint32_t i = 0; ok && i < members.count; i++) ok = ask(cx, members.items[i]);
    return ok;
}

/* Our object at `out`, or the reasons in *why. */
static bool write_records(const char *path, const char *out, bool visible, char **why) {
    OneCx *cx = one_test_cx("M");
    const char *said = NULL;
    char *library = slurp("tests/one/prelude.swift"), *text = slurp(path);
    prelude = library;
    cx->module->files[0].path = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;     /* private names say it */
    CgModule *mod = calloc(1, sizeof(*mod));
    SourceFile *file = library && text && mod && dcl_add_prelude(cx, library, strlen(library), &said)
                           ? one_parse_decls(cx, sv_from_cstr(text), &said) : NULL;
    DclList top;
    bool ok = file && dcl_add_source(cx, file, 0) && dcl_top_level(cx, 0, &top);
    if (ok) {
        bool more = true;
        cg_mod_init(mod, "M");
        EmModule *em = em_module_new(cx, ir_module_new(cx), mod);
        ok = em != NULL;
        for (uint32_t i = 0; ok && i < top.count; i++) ok = tell_all_opaque(cx, top.items[i], text);
        for (uint32_t i = 0; ok && i < top.count; i++) ok = ask(cx, top.items[i]);
        ok = ok && rq_run_write(em, &more) && !cx->refusals.count;
        for (size_t i = 0; ok && visible && i < em->me->nsyms; i++) {
            MeSym *s = &em->me->syms[i];
            if (s->sec_idx >= 0 && is_record(s->name)) s->is_ext = true;
        }
        ok = ok && me_write_obj(em->me, out, 15u << 16, 15u << 16);
    }
    OneText t = {.arena = cx->arena};
    one_text(&t, "%s", said ? said : "");
    for (uint32_t i = 0; i < cx->refusals.count; i++)
        one_text(&t, "%s\n", cx->refusals.items[i].text ? cx->refusals.items[i].text : "refused");
    if (!ok && !t.count) one_text(&t, "something asked for has no name: %s\n", sym_rt_why(cx) ? sym_rt_why(cx) : "no reason told");
    *why = strdup(t.items ? t.items : "");
    if (mod) cg_mod_free(mod);
    free(mod);
    free(library);
    free(text);
    one_test_cx_free(cx);
    return ok;
}

/* ---- Records as text ---- */

/* `associatedtype A: P` in P itself: stock's assembler has worked out the distance between the two parts of one record. */
static void show_requirements(const RecObject *o, const char *name, RecText *out) {
    RecText t = {0};
    rec_put(&t, "%s", "");
    rec_render(o, name, 0, &t);
    for (char *line = t.v, *end; (end = strchr(line, '\n')); line = end + 1) {
        const char *back = strstr(line, " 0xfffff");
        if (back && back < end) rec_put(out, "%.*s -> %.*sMp\n", (int)(back - line), line, (int)strlen(name) - 2, name);
        else rec_put(out, "%.*s\n", (int)(end - line), line);
    }
    free(t.v);
}

/* The record of a private `some` result is left out: stock writes some that nothing refers to. */
static void show(const RecObject *o, RecText *out) {
    rec_put(out, "%s", "");
    for (size_t i = 0; i < o->nsyms; i++) {
        const RecSym *s = o->by_name[i];
        if (!is_record(s->name) || (ends(s->name, "QOMQ") && !s->external && !s->private_ext)) continue;
        rec_put(out, "%s %s%s %.16s\n", s->name, s->private_ext ? "hidden" : s->external ? "public" : "local",
                s->weak ? " weak" : "", o->sects[s->sect - 1u].sectname);
        if (ends(s->name, "TL")) show_requirements(o, s->name, out);
        else rec_render(o, s->name, 0, out);
    }
}

/* The stock compiler lets the linker make the pointer slot for a type of a library, we make it ourselves. Its field then
 * has 32 bits that are not a difference of symbols, shown as "=> name + -1073...". Both become "-> *name". */
static void same_slots(char *text) {
    static const char kLeft[] = " + -1073";
    char *out = text;
    for (char *line = text; *line;) {
        const size_t len = strcspn(line, "\n");
        char *left = strstr(line, kLeft), *arrow = strstr(line, "=> ");
        if (left && arrow && arrow < left && left < line + len) {
            const size_t head = (size_t)(arrow - line), name = (size_t)(left - arrow) - 3u;
            memmove(out, line, head);
            memmove(out + head + 4u, arrow + 3, name);      /* one longer than before; what is left out is more */
            memcpy(out + head, "-> *", 4);
            out += head + 4u + name;
        } else {
            memmove(out, line, len);
            out += len;
        }
        line += len;
        if (*line) *out++ = *line++;
    }
    *out = '\0';
}

/* The function that gives a table for a `some` result has a name that each compiler makes up. What it does shows when the
 * program runs. */
static void same_functions(char *text) {
    char *out = text;
    for (char *line = text; *line;) {
        const size_t len = strcspn(line, "\n");
        char *arrow = strstr(line, "-> ");
        const char *end = line + len;
        const bool made_up = arrow && arrow < end && (!strncmp(arrow + 3, "_get_witness_table ", 19) ||
                                                      (len > 10 && !strncmp(end - 10, ".reference", 10)));
        const size_t kept = made_up ? (size_t)(arrow - line) : len;
        memmove(out, line, kept);
        out += kept;
        if (made_up) out = stpcpy(out, "-> table");
        line += len;
        if (*line) *out++ = *line++;
    }
    *out = '\0';
}

static char *shown(const char *object) {
    RecObject o;
    RecText t = {0};
    if (!rec_open(&o, object)) return NULL;
    show(&o, &t);
    rec_close(&o);
    if (t.v) same_slots(t.v);
    if (t.v) same_functions(t.v);
    return t.v;
}

/* ---- Our records in a program of the stock compiler ---- */

/* The symbol at `s`, quoted or not; *end is behind it. */
static char *symbol_at(char *s, char **end) {
    const bool quoted = *s == '"';
    if (quoted) s++;
    const size_t len = strcspn(s, quoted ? "\"\n" : ": ,\t+=\n");
    *end = s + len + (quoted && s[len] == '"');
    return strndup(s, len);
}

static bool starts(const char *s, const char *with) { return !strncmp(s, with, strlen(with)); }

/* Local definitions stay, others may have the same; the lists that the runtime reads would have entries twice. */
static bool is_ours(const RecObject *o, const char *name) {
    const RecSym *s = rec_find(o, name);
    return s && (s->external || s->private_ext || ends(name, "Hc") || ends(name, "Hr"));
}

static bool is_needed(const RecObject *o, const char *name) {
    const struct mach_header_64 *h = (const struct mach_header_64 *)(void *)o->data;
    const struct load_command *c = (const struct load_command *)(const void *)(h + 1);
    for (uint32_t i = 0; i < h->ncmds; i++, c = (const struct load_command *)(const void *)((const char *)c + c->cmdsize)) {
        if (c->cmd != LC_SYMTAB) continue;
        const uint32_t count = ((const struct symtab_command *)(const void *)c)->nsyms;
        for (uint32_t k = 0; k < count; k++)
            if ((o->all[k].n_type & N_TYPE) == N_UNDF && !strcmp(o->strings + o->all[k].n_un.n_strx, name)) return true;
    }
    return false;
}

static bool swap(const char *in, const char *object, const char *to) {
    static const char *const kAbout[] = {".globl", ".private_extern", ".weak_definition", ".weak_def_can_be_hidden",
                                         ".no_dead_strip", ".alt_entry", ".set"};
    RecObject o;
    char *text = slurp(in);
    FILE *f = fopen(to, "wb");
    if (!text || !f || !rec_open(&o, object)) return false;
    bool dropping = false;
    unsigned dropped = 0;
    for (char *line = text, *next; *line; line = next) {
        next = line + strcspn(line, "\n");
        next += *next == '\n';
        char *word = line + strspn(line, " \t"), *end;
        bool drop = dropping;
        if (*line == '"' || *line == '_' || *line == 'l') {
            char *name = symbol_at(line, &end);
            const bool label = *end == ':';
            drop = is_ours(&o, name);
            if (label) dropping = drop;
            dropped += drop;
            if (!drop && is_needed(&o, name)) fprintf(f, "\t.globl\t\"%s\"\n", name);
            free(name);
        } else if (*word == '.') {
            for (size_t i = 0; i < sizeof(kAbout) / sizeof(*kAbout); i++) {
                if (!starts(word, kAbout[i])) continue;
                char *name = symbol_at(word + strcspn(word, " \t") + 1, &end);
                drop = is_ours(&o, name);
                free(name);
            }
            if (starts(word, ".section") || starts(word, ".p2align") || starts(word, ".zerofill")) drop = dropping = false;
        }
        if (!drop) fwrite(line, 1, (size_t)(next - line), f);
    }
    fprintf(stderr, "%u definitions are ours\n", dropped);
    rec_close(&o);
    free(text);
    return !fclose(f) && dropped;
}

/* ---- All cases ---- */

static const char *beside(char *buffer, size_t cap, const char *source, const char *ending) {
    snprintf(buffer, cap, "%.*s%s", (int)(strlen(source) - strlen(".swift")), source, ending);
    return buffer;
}

static void first_difference(const char *name, const char *got, const char *want) {
    size_t at = 0, line = 0, record = 0;
    for (; got[at] && got[at] == want[at]; at++)
        if (got[at] == '\n') {
            line = at + 1u;
            if (got[line] == '_' || got[line] == 'l') record = line;
        }
    fprintf(stderr, "%s: in %.*s\n    got  %.*s\n    want %.*s\n", name, (int)strcspn(want + record, "\n"), want + record,
            (int)strcspn(got + line, "\n"), got + line, (int)strcspn(want + line, "\n"), want + line);
}

static void one_case(const char *source) {
    char path[1024], object[] = "/tmp/p34-records-XXXXXX";
    const int fd = mkstemp(object);
    if (!CHECK(fd >= 0)) return;
    close(fd);
    char *why, *want = slurp(beside(path, sizeof(path), source, ".refused"));
    const bool refused = want != NULL, ok = write_records(source, object, false, &why);
    if (!refused) want = slurp(beside(path, sizeof(path), source, ".expected"));
    char *got = refused ? strdup(why) : ok ? shown(object) : NULL;
    if (!CHECK(ok != refused)) fprintf(stderr, "%s: %s\n", source, ok ? "written, not refused" : why);
    if (got && want && !CHECK(!strcmp(got, want))) first_difference(source, got, want);
    if (!want) CHECK(!"there is a file with what to expect");
    free(got);
    free(want);
    free(why);
    unlink(object);
}

int main(int argc, char **argv) {
    if (argc == 4 && (!strcmp(argv[1], "write") || !strcmp(argv[1], "visible"))) {
        char *why;
        const bool ok = write_records(argv[2], argv[3], *argv[1] == 'v', &why);
        fputs(why, stderr);
        free(why);
        return !ok;
    }
    if (argc == 3 && !strcmp(argv[1], "show")) {
        char *text = shown(argv[2]);
        if (text) fputs(text, stdout);
        free(text);
        return !text;
    }
    if (argc == 5 && !strcmp(argv[1], "swap")) return !swap(argv[2], argv[3], argv[4]);
    glob_t found;
    if (glob("tests/one/P34/*.swift", 0, NULL, &found)) return check_done("records");
    for (size_t i = 0; i < found.gl_pathc; i++) one_case(found.gl_pathv[i]);
    globfree(&found);
    return check_done("records");
}
