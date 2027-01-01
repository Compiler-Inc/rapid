/*
 * test_compare.c: tools/obj_compare.c finds what is planted between two equal objects, and lets pass what is allowed.
 */
int compare_main(int argc, char **argv);
#define main compare_main
#include "../../../tools/obj_compare.c"
#undef main

#include "check.h"
#include "world.h"

typedef struct Pair { char ours[64], stock[64], allowed[64], out[64]; } Pair;

static void name_files(Pair *p) {
    snprintf(p->ours, sizeof(p->ours), "/tmp/compare-%ld-a.o", (long)getpid());
    snprintf(p->stock, sizeof(p->stock), "/tmp/compare-%ld-b.o", (long)getpid());
    snprintf(p->allowed, sizeof(p->allowed), "/tmp/compare-%ld-list", (long)getpid());
    snprintf(p->out, sizeof(p->out), "/tmp/compare-%ld-out", (long)getpid());
}

static void write_bytes(const char *path, const void *bytes, size_t size) {
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(bytes, 1, size, f) == size);
    if (f) fclose(f);
}

static void write_world(const char *path, void (*change)(World *)) {
    World w;
    make(&w);
    if (change) change(&w);
    size_t size = 0;
    const uint8_t *bytes = bytes_of(&w, &size);
    if (CHECK(bytes != NULL)) write_bytes(path, bytes, size);
    drop(&w);
}

/* Runs the program; *out is what it prints. */
static int run(const Pair *p, const char *allowed, char *out, size_t out_size) {
    char *args[] = {(char *)(uintptr_t)"obj_compare", (char *)(uintptr_t)"-u", (char *)(uintptr_t)p->ours,
                    (char *)(uintptr_t)p->stock, (char *)(uintptr_t)"-a", (char *)(uintptr_t)p->allowed};
    if (allowed) write_bytes(p->allowed, allowed, strlen(allowed));
    fflush(stdout);
    int before = dup(1);
    FILE *f = freopen(p->out, "w", stdout);
    int status = f ? compare_main(allowed ? 6 : 4, args) : -1;
    fflush(stdout);
    dup2(before, 1);
    close(before);
    f = fopen(p->out, "r");
    size_t n = f ? fread(out, 1, out_size - 1u, f) : 0;
    out[n] = '\0';
    if (f) fclose(f);
    return status;
}

static uint32_t *word(World *w, size_t at) { return (uint32_t *)(void *)(w->me.secs[w->records].data + at); }
static void other_number(World *w) { *word(w, w->descriptor + 24) = 3; }
static void other_target(World *w) {
    int to = me_find_sym(&w->me, "_$s1M1gyyF");
    w->me.secs[w->data].rels[0].r_symbolnum = (uint32_t)to & 0xFFFFFFu;
}
static void no_target(World *w) { w->me.secs[w->data].nrels = 0; }
static void longer(World *w) { me_emit_u32(&w->me, w->data, 7); me_emit_u32(&w->me, w->data, 7); }
static void more(World *w) { me_def(&w->me, "_$s1M5otheryyF", w->text, w->g, true, false, false); }
static void more_local(World *w) { me_def(&w->me, "_$s1M5otheryyF", w->text, w->g, false, false, false); }
static void made_up(World *w) { me_def(&w->me, "_l_one.str.0", w->text, w->g, false, false, false); }
static void seen_by_all(World *w) { w->me.syms[me_find_sym(&w->me, "_$s1M1gyyF")].is_private_ext = false; }
static void import(World *w) { (void)me_undef(&w->me, "_swift_release"); }
static void moved(World *w) { strcpy(w->me.secs[w->data].sectname, "__const"); }
static void damaged(World *w) { w->me.secs[w->types].nrels = 0; }

static void inner_at(World *w, size_t at) {
    w->me.syms[me_def(&w->me, "_$s1M1AVN", w->records, w->descriptor + at, true, false, false)].is_alt_entry = true;
}
static void inner_early(World *w) { inner_at(w, 8); }
static void inner_late(World *w) { inner_at(w, 16); }

/* Marks the import of `name` in the file as one that may be missing. */
static void may_be_missing(const char *path, const char *name) {
    Arena arena;
    arena_init(&arena, 0);
    size_t size = 0;
    char *bytes = read_whole(&arena, path, &size);
    struct mach_header_64 h;
    struct load_command c;
    struct symtab_command t = {0};
    memcpy(&h, bytes, sizeof(h));
    for (size_t at = sizeof(h), i = 0; i < h.ncmds; i++, at += c.cmdsize) {
        memcpy(&c, bytes + at, sizeof(c));
        if (c.cmd == LC_SYMTAB) memcpy(&t, bytes + at, sizeof(t));
    }
    for (uint32_t i = 0; i < t.nsyms; i++) {
        struct nlist_64 s;
        size_t at = t.symoff + i * sizeof(s);
        memcpy(&s, bytes + at, sizeof(s));
        if (!strcmp(bytes + t.stroff + s.n_un.n_strx, name)) s.n_desc |= N_WEAK_REF;
        memcpy(bytes + at, &s, sizeof(s));
    }
    write_bytes(path, bytes, size);
    arena_free(&arena);
}

/* The variable leads to a record without a name, which leads to a second one and that back to the first. */
static void circle(World *w, uint32_t number) {
    int s = me_sec(&w->me, "__DATA", "__const", 3, 0);
    me_def_here(&w->me, "l_one", s, false, false, false);
    me_emit_ptr(&w->me, s, "l_two");
    me_def_here(&w->me, "l_two", s, false, false, false);
    me_emit_ptr(&w->me, s, "l_one");
    me_emit_u32(&w->me, s, number);
    me_emit_u32(&w->me, s, 0);
    me_def_here(&w->me, "_$s1M1wSVvp", w->data, true, false, true);
    me_emit_ptr(&w->me, w->data, "l_one");
}
static void circle_7(World *w) { circle(w, 7); }
static void circle_8(World *w) { circle(w, 8); }

/* What only shows if both objects have the symbol. */
static void in_both(const Pair *p) {
    char out[8192];
    write_world(p->stock, inner_late);
    write_world(p->ours, inner_early);
    CHECK(run(p, NULL, out, sizeof(out)) == 1);
    CHECK_STR(out, "place\t_$s1M1AVN\t_$s1M1AVMn+8, stock _$s1M1AVMn+16\n1 differences, 0 allowed\n");
    write_world(p->stock, NULL);
    write_world(p->ours, NULL);
    may_be_missing(p->ours, "_swift_retain");
    CHECK(run(p, NULL, out, sizeof(out)) == 1);
    CHECK_STR(out, "import-weak\t_swift_retain\tmay be missing, stock has to be there\n1 differences, 0 allowed\n");
    write_world(p->stock, circle_8);
    write_world(p->ours, circle_8);
    CHECK(run(p, NULL, out, sizeof(out)) == 0);
    write_world(p->ours, circle_7);
    CHECK(run(p, NULL, out, sizeof(out)) == 1);
    CHECK_STR(out, "content\t_$s1M1wSVvp\tfurther behind byte 0: byte 8: 7, stock 8\n1 differences, 0 allowed\n");
}

int main(void) {
    static const struct { void (*change)(World *); const char *line, *line_back; } kinds[] = {
        {other_number, "content\t_$s1M1AVMn\tbyte 24: 3, stock 2\n", "content\t_$s1M1AVMn\tbyte 24: 2, stock 3\n"},
        {other_target, "content\t_$s1M1vSivp\tbyte 0: to _$s1M1gyyF, stock to _$s1M1AVMn\n", "stock to _$s1M1gyyF\n"},
        {no_target, "byte 0: only stock has a reference\n", "byte 0: only ours has a reference\n"},
        {longer, "size\t_$s1M1vSivp\t16, stock 8\n", "size\t_$s1M1vSivp\t8, stock 16\n"},
        {more, "extra\t_$s1M5otheryyF\tall\n", "missing\t_$s1M5otheryyF\tall\n"},
        {more_local, "extra-local\t_$s1M5otheryyF\t", "missing-local\t_$s1M5otheryyF\t"},
        {seen_by_all, "linkage\t_$s1M1gyyF\tall, stock module\n", "linkage\t_$s1M1gyyF\tmodule, stock all\n"},
        {import, "import\t_swift_release\t", "import-missing\t_swift_release\t"},
        {moved, "section\t_$s1M1vSivp\t__DATA,__const, stock __DATA,__data\n", "section\t"},
        {damaged, "broken\t", "broken\t"},
    };
    Pair p, back;
    char out[8192];
    name_files(&p);
    back = p;
    memcpy(back.ours, p.stock, sizeof(back.ours));
    memcpy(back.stock, p.ours, sizeof(back.stock));
    write_world(p.stock, NULL);
    write_world(p.ours, NULL);
    CHECK(run(&p, NULL, out, sizeof(out)) == 0);
    CHECK_STR(out, "0 differences, 0 allowed\n");
    for (size_t i = 0; i < sizeof(kinds) / sizeof(*kinds); i++) {
        write_world(p.ours, kinds[i].change);
        CHECK(run(&p, NULL, out, sizeof(out)) == 1);
        if (!CHECK(strstr(out, kinds[i].line) != NULL)) fprintf(stderr, "    change %zu: %s", i, out);
        CHECK(run(&back, NULL, out, sizeof(out)) == 1);
        if (!CHECK(strstr(out, kinds[i].line_back) != NULL)) fprintf(stderr, "    back %zu: %s", i, out);
    }
    write_world(p.ours, made_up);
    CHECK(run(&p, NULL, out, sizeof(out)) == 0);
    write_world(p.ours, more);
    CHECK(run(&p, "# why\nextra *other*  # planted\nsize *  # never\n", out, sizeof(out)) == 0);
    CHECK_STR(out, "unused\tsize *\tline 3\n0 differences, 1 allowed\n");
    CHECK(run(&p, "missing *other*  # the wrong way round\n", out, sizeof(out)) == 1);
    fputs("    the next line is expected: a list without a reason\n", stderr);
    CHECK(run(&p, "extra *other*\n", out, sizeof(out)) == 2);
    in_both(&p);
    unlink(p.ours);
    unlink(p.stock);
    unlink(p.allowed);
    unlink(p.out);
    return check_done("comparison of objects");
}
