/* Tests of `#Playground`. The reference compiler expands the same programs and prints the expansions
 * (-dump-macro-expansions); both have to be equal, positions in the file included. Then a program that finds and runs its
 * playgrounds through the library runs before and after the pass and has to print the same. */

#include "desugar_macro_fixtures.h"
#include "macro_expand.h"
#include <ctype.h>

static const struct Case {
    const char *name, *src;
    const char *refuse;     /* a part of the reason, if it has to be refused; it is not compared then */
    uint32_t uses;          /* how many the reference compiler expands: not those in a branch that is left out */
} k_cases[] = {
    { "places and names",
      "import Playgrounds\n"
      "#Playground { print(1) }\n"
      "#Playground(\"named\") {\n"
      "  let x = 2 // é\n"
      "  print(x)\n"
      "}\n"
      "  #Playground { }; /* é */ #Playground(\"ü\") { print(3) }\n"
      "/// about it\n"
      "#Playground\n"
      "{\n"
      "  /* c */ print(1); print(2)\n"
      "}\n"
      "#Playground { // c\n"
      "  print(1)\n"
      "}\n"
      "#Playground { /* only */ }\n"
      "#Playground(nil) { print(1) }\n"
      "#Playground(\"a\" + \"b\") { print(1) }\n"
      "#Playground(\"a\\(1)\") { print(1) }\n"
      "#Playground(#\"raw\"#) { print(1) }\n"
      "#Playground(\"\"\"\n"
      "  multi\n"
      "  \"\"\") { print(1) }\n"
      "#Playground(\"é\") { print(\"é\"); print(2) }\n"
      "#Playground /* z */ { print(1) }\n"
      "#Playground(\"k\",) { print(1) }\n"
      "let name = \"n\"\n"
      "enum N { static let s = \"x\"; static func f() -> String { \"y\" } }\n"
      "#Playground(name) { print(1) }\n"
      "#Playground(N.s) { print(1) }\n"
      "#Playground(N.f()) { print(1) }\n"
      "#Playground((\"p\")) { print(1) }\n"
      "#Playground(\"a\" as String) { print(1) }\n"
      "#Playground(true ? \"a\" : \"b\") { print(1) }\n"
      "#Playgrounds::Playground { print(1) }\n"
      "#if os(macOS)\n"
      "#Playground { print(\"in if\") }\n"
      "#if DEBUG\n"
      "#Playground { print(\"not there\") }\n"
      "#else\n"
      "#Playground(\"else\") { print(\"there\") }\n"
      "#endif\n"
      "#endif\n", NULL, 24 },
    { "closures",
      "import Playgrounds\n"
      "#Playground(\"b\", body: { print(1) })\n"
      "#Playground(body: { print(1) })\n"
      "#Playground { () in print(1) }\n"
      "#Playground { () async throws -> Void in print(1) }\n"
      "#Playground { @Sendable in print(1) }\n"
      "#Playground { [] in print(1) }\n"
      "#Playground { [k = 1] in print(k) }\n"
      "#Playground { [k = 1] () async throws -> () in print(k) }\n"
      "#Playground(body: { [k = (1, [2]).0] in print(k) })\n"
      "#Playground {\n"
      "\n"
      "  let a = 1\n"
      "\n"
      "  // x\n"
      "  #if DEBUG\n"
      "  print(a)\n"
      "  #endif\n"
      "  if a == 1 { print(a) } else { print(2) }\n"
      "  struct Q { var a = 1 }\n"
      "  func f() { print(3) }\n"
      "  f(); f()\n"
      "  for _ in 0..<2 { f() }\n"
      "  _ = [1].map { x in\n"
      "    let y = x\n"
      "    return y\n"
      "  }\n"
      "  _ = [1].map { $0 }\n"
      "  if #available(macOS 26, *) { print(4) }\n"
      "}\n"
      "#Playground { try await Task.sleep(nanoseconds: 1) }\n"
      "#Playground { return }\n"
      "#Playground { if true { return }; print(1); return }\n"
      "#Playground { 5 }\n"
      "#Playground { @MainActor func f() { }; f() }\n"
      "#Playground { (1, 2).0.description.count > 1 ? print(1) : print(2) }\n"
      "#Playground { x() ; func x() { } }\n"
      "#Playground { for x in [1] { print(x) } }\n"
      "#Playground { () }\n"
      "#Playground { (); print([].isEmpty as Bool, [Int]()) }\n", NULL, 20 },
    { "refused: attribute",
      "import Playgrounds\n"
      "@MainActor #Playground { print(1) }\n", "with attributes or modifiers", 0 },
    { "refused: availability",
      "import Playgrounds\n"
      "@available(macOS 26, *) #Playground { print(1) }\n", "with attributes or modifiers", 0 },
    { "refused: modifier",
      "import Playgrounds\n"
      "private #Playground { print(1) }\n", "with attributes or modifiers", 0 },
    { "refused: line",
      "import Playgrounds\n"
      "#Playground { print(#line) }\n", "a macro or '#' value", 0 },
    { "refused: function in the name",
      "import Playgrounds\n"
      "#Playground(#function) { print(1) }\n", "a macro or '#' value", 0 },
    { "refused: in a type",
      "import Playgrounds\n"
      "struct S { #Playground { print(1) } }\n", "not at file scope", 0 },
    { "refused: in an extension",
      "import Playgrounds\n"
      "extension Int { #Playground { print(1) } }\n", "not at file scope", 0 },
    { "refused: in a function",
      "import Playgrounds\n"
      "func f() { #Playground { print(1) } }\n", "not at file scope", 0 },
    { "refused: as a value",
      "import Playgrounds\n"
      "let x = #Playground { print(1) }\n", "not at file scope", 0 },
    { "refused: a function as the body",
      "import Playgrounds\n"
      "func f() { }\n"
      "#Playground(\"a\", body: f)\n", "needs a closure", 0 },
    { "refused: no body",
      "import Playgrounds\n"
      "#Playground(\"a\")\n", "needs a closure", 0 },
    { "refused: a label",
      "import Playgrounds\n"
      "#Playground(name: \"a\") { print(1) }\n", "needs a closure", 0 },
    { "refused: two closures",
      "import Playgrounds\n"
      "#Playground { print(1) } more: { print(2) }\n", "needs a closure", 0 },
};

static const char k_program[] =
    "import Playgrounds\n"
    "struct Point { var x = 1 }\n"
    "#Playground { print(\"first\", Point().x) }\n"
    "#Playground(\"second\") { () async throws -> Void in\n"
    "  // about it\n"
    "  try await Task.sleep(nanoseconds: 1)\n"
    "  print(\"second\")\n"
    "}\n"
    "  #Playground(\"ü\\(1)\", body: { [k = 3] in MainActor.assertIsolated(); print(\"third\", k) })\n"
    "let name = \"n\"\n"
    "#Playground(name) { struct Bad: Error { }; throw Bad() }\n"
    "#Playground { }\n"
    "@main struct Main {\n"
    "  static func main() async {\n"
    "    for p in Playgrounds.__Playground.__allPlaygrounds().sorted(by: { $0.__id.__line < $1.__id.__line }) {\n"
    "      print(p.__name ?? \"-\", p.__id.__line, p.__id.__column, p.__id.__fileID, p.__displayName)\n"
    "      do { try await p.__run() } catch { print(\"throws\", String(describing: error)) }\n"
    "    }\n"
    "    print(Playgrounds.__Playground.__getPlayground(named: \"second\") != nil)\n"
    "  }\n"
    "}\n";

/* Only for directories that this program made with mkdtemp. */
static void ds_remove_dir(const char *dir) {
    const char *argv[] = { "rm", "-rf", dir, NULL };
    ds_run_program(argv, "/dev/null", "/dev/null", 20);
}

static int g_mode; /* language mode of this process: 5 or 6 */
static char g_plugins[1024], g_libraries[1024];

static bool find_toolchain(void) {
    FILE *f = popen("dirname \"$(dirname \"$(xcrun -f swiftc)\")\"", "r");
    if (!f) return false;
    char line[700] = "";
    const bool ok = fgets(line, sizeof(line), f) != NULL;
    pclose(f);
    line[strcspn(line, "\n")] = '\0';
    snprintf(g_plugins, sizeof(g_plugins), "%s/lib/swift/host/plugins", line);
    snprintf(g_libraries, sizeof(g_libraries), "%s/lib/swift/macosx", line);
    return ok;
}

static bool expand(DsCtx *c, SourceFile *sf, const char *src) {
    MacroConfig cfg;
    MacroExpandResult r;
    macro_config_init_defaults(&cfg);
    cfg.module_name = "te";
    cfg.swift_major = g_mode;
    macro_expand_file(c->arena, sf, &cfg, &r);
    c->swift_major = g_mode;
    c->source = sv_from_cstr(src);
    return ds_test_macros(c, sf);
}

/* ---- Expansions as text ---- */

typedef struct Found {
    DsCtx *c;
    DsVec texts;
    const char *why;
} Found;

/* The made-up names, by the last letters that the reference compiler gives them, and by the first ones of ours. */
static const char *const k_names[][2] = {
    { "PlaygroundEntryContainerfMu_", "$__playground_container" }, { "PlaygroundRunFuncfMu_", "$__playground_run" },
    { "PlaygroundEntryfMu_", "$__playground_entry" }, { "PlaygroundContentRecordfMu_", "$__playground_record" },
    { "$PlaygroundContentRecordContainerfMu_", "$____\xF0\x9F\x9F\xA1$PlaygroundContentRecordContainer" },
};

static bool is_name_char(char ch) { return ch == '_' || ch == '$' || (ch & 0x80) || isalnum((unsigned char)ch); }

/* `ours` or the reference compiler's names become `made_0` and so on, other `$` in front of letters `dlr_`. */
static char *plain_names(Arena *a, const char *text, size_t len, bool ours) {
    const size_t room = len * 4 + 1;
    char *out = (char *)arena_alloc(a, room, 1);
    size_t n = 0;
    for (size_t i = 0; i < len;) {
        if (text[i] != '$' || (i > 0 && is_name_char(text[i - 1])) || i + 1 == len || isdigit((unsigned char)text[i + 1])) {
            out[n++] = text[i++];
            continue;
        }
        size_t end = i;
        while (end < len && is_name_char(text[end])) end++;
        uint32_t k = 0;
        for (; k < DS_COUNT(k_names); k++) {
            const size_t size = strlen(k_names[k][ours]);
            if (end - i >= size && memcmp(ours ? text + i : text + end - size, k_names[k][ours], size) == 0) break;
        }
        if (k < DS_COUNT(k_names)) n += (size_t)snprintf(out + n, room - n, "made_%u", k);
        else n += (size_t)snprintf(out + n, room - n, "dlr_%.*s", (int)(end - i - 1), text + i + 1);
        i = end;
    }
    out[n] = '\0';
    return out;
}

/* The three declarations of one use, without white space. */
static void keep(Found *f, AstDecl *const *decls, uint32_t count, bool ours) {
    const DsPrintOptions o = { .keep_dollar = true };
    size_t size = 1, n = 0;
    const char *texts[3] = { "", "", "" };
    for (uint32_t i = 0; i < count && i < 3; i++) {
        texts[i] = ds_print_decl(f->c->arena, decls[i], &o, &f->why);
        if (!texts[i]) return;
        if (ours) texts[i] = plain_names(f->c->arena, texts[i], strlen(texts[i]), true);
        size += strlen(texts[i]);
    }
    char *out = (char *)arena_alloc(f->c->arena, size, 1);
    for (uint32_t i = 0; i < 3; i++) {
        for (const char *p = texts[i]; *p; p++) {
            if (!strchr(" \t\n", *p)) out[n++] = *p;
        }
    }
    out[n] = '\0';
    ds_push(f->c, &f->texts, out);
}

/* What the pass added; of a `#if` only the branches that the reference compiler takes. */
static void collect(Found *f, AstDecl *const *decls, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const AstDecl *d = decls[i];
        for (uint32_t j = 0; d->kind == DECL_IF_CONFIG && j < d->as.if_config.clause_count; j++) {
            const AstIfConfigClause *c = &d->as.if_config.clauses[j];
            const AstExpr *on = c->condition;
            if (!on || on->kind != EXPR_IDENT || !sv_eq_cstr(on->as.ident.name, "DEBUG")) collect(f, c->decls, c->decl_count);
        }
        if (d->kind != DECL_ENUM || !sv_starts_with_cstr(d->as.type_decl.name.name, k_names[0][1])) continue;
        if (i + 2 < count) keep(f, decls + i, 3, true);
        i += 2;
    }
}

/* The attribute for this platform, without the `#if` around it. */
static void choose_platform(char *text) {
    static const char k_from[] = "#if os(macOS)", k_line[] = "@section(\"__DATA_CONST,__swift5_tests\")\n", k_to[] = "#endif\n";
    char *from = strstr(text, k_from), *line = from ? strstr(from, k_line) : NULL, *to = line ? strstr(line, k_to) : NULL;
    if (!to) return;
    memmove(from, line, sizeof(k_line) - 1);
    to += sizeof(k_to) - 1;
    memmove(from + sizeof(k_line) - 1, to, strlen(to) + 1);
}

/* The expansions in a dump: `@__swiftmacro_...`, a line, the text, a line. */
static bool read_dump(Found *f, const char *dump) {
    static const char k_line[] = "------------------------------\n";
    for (const char *p = dump; (p = strstr(p, "@__swiftmacro_")) != NULL;) {
        const char *text = strstr(p, k_line);
        const char *end = text ? strstr(text + sizeof(k_line) - 1, k_line) : NULL;
        if (!end) return true;
        text += sizeof(k_line) - 1;
        p = end;
        char *piece = plain_names(f->c->arena, text, (size_t)(end - text), false);
        choose_platform(piece);
        SourceFile *sf = ds_parse_or_report(f->c->arena, piece, "an expansion of the reference compiler");
        if (!sf) return ds_fail("it is", piece, 60);
        if (sf->decl_count != 3) return ds_fail("not three declarations:", piece, 60);
        keep(f, sf->decls, 3, false);
    }
    return true;
}

static bool compile(const char *dir, const char *src, const char *exe, char *out, size_t size) {
    char file[200], err[200];
    snprintf(file, sizeof(file), "%s/te.swift", dir);
    snprintf(out, size, "%s/out", dir);
    snprintf(err, sizeof(err), "%s/err", dir);
    ds_write_all(file, src, strlen(src));
    const char *dump[] = { "swiftc", "-swift-version", g_mode == 5 ? "5" : "6", "-parse-as-library", "-suppress-warnings", "-target",
                           "arm64-apple-macos15", "-plugin-path", g_plugins, file, exe ? "-o" : "-typecheck",
                           exe ? exe : "-Xfrontend", exe ? NULL : "-dump-macro-expansions", NULL };
    if (ds_run_program(dump, out, err, 110) == 0) return true;
    DsText o = ds_read_all(out), e = ds_read_all(err);
    const char *error = strstr(e.ptr, " error: ");
    while (error && error > e.ptr && error[-1] != '\n') error--;
    ds_fail("the reference compiler reports an error:", error ? error : e.ptr, 12);
    free(o.ptr);
    free(e.ptr);
    return false;
}

static char *copy_file(Arena *a, const char *path) {
    DsText t = ds_read_all(path);
    char *out = (char *)arena_alloc(a, t.len + 1, 1);
    memcpy(out, t.ptr, t.len + 1);
    free(t.ptr);
    return out;
}

static char *dump_of(Arena *a, const char *src) {
    char dir[] = "/tmp/ds_playground.XXXXXX", out[200], err[200];
    if (!mkdtemp(dir)) return NULL;
    char *all = NULL;
    if (compile(dir, src, NULL, out, sizeof(out))) {
        snprintf(err, sizeof(err), "%s/err", dir);
        const char *o = copy_file(a, out), *e = copy_file(a, err);
        const size_t size = strlen(o) + strlen(e) + 1;
        all = (char *)arena_alloc(a, size, 1);
        snprintf(all, size, "%s%s", o, e);
    }
    ds_remove_dir(dir);
    return all;
}

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static bool compare(Found *ours, Found *theirs) {
    static const char *const k_sides[] = { "ours", "the reference compiler's" };
    uint32_t i = 0, j = 0, shown = 0, wrong = 0;
    if (ours->texts.count) qsort(ours->texts.items, ours->texts.count, sizeof(void *), by_text);
    if (theirs->texts.count) qsort(theirs->texts.items, theirs->texts.count, sizeof(void *), by_text);
    while (i < ours->texts.count || j < theirs->texts.count) {
        const char *a = i < ours->texts.count ? (const char *)ours->texts.items[i] : NULL;
        const char *b = j < theirs->texts.count ? (const char *)theirs->texts.items[j] : NULL;
        const int order = !a ? 1 : !b ? -1 : strcmp(a, b);
        if (order != 0) {
            wrong++;
            if (shown++ < 12) printf("  only in %s: %.700s\n", k_sides[order > 0], order < 0 ? a : b);
        }
        i += order <= 0;
        j += order >= 0;
    }
    return wrong == 0;
}

/* Expands and compares, or looks for the reason of the refusal. */
static bool run_case(const struct Case *t) {
    Arena arena;
    arena_init(&arena, 1 << 20);
    SourceFile *sf = ds_parse_or_report(&arena, t->src, "the program");
    bool ok = sf != NULL;
    uint32_t count = 0;
    if (ok) {
        DsCtx c;
        ds_init(&c, &arena, ds_facts_from_files(&arena, &sf, 1));
        const bool done = expand(&c, sf, t->src);
        if (t->refuse) {
            ok = c.refusal_count == 1 && strstr(c.refusals[0].why, t->refuse);
            for (uint32_t i = 0; !ok && i < c.refusal_count; i++) printf("  refused: %s\n", c.refusals[i].why);
            if (c.refusal_count == 0) printf("  nothing was refused\n");
        } else {
            for (uint32_t i = 0; i < c.refusal_count; i++) printf("  refused in line %u: %s\n", c.refusals[i].loc.line, c.refusals[i].why);
            Found ours = { .c = &c }, theirs = { .c = &c };
            collect(&ours, sf->decls, sf->decl_count);
            const char *dump = dump_of(&arena, t->src);
            ok = dump && read_dump(&theirs, dump) && compare(&ours, &theirs) && done;
            if (ours.why) ok = ds_fail("cannot be printed:", ours.why, 2);
            count = theirs.texts.count;
            if (count != t->uses) printf("  %u expansions instead of %u\n", count, t->uses), ok = false;
        }
    }
    printf("%s %s (mode %d): %u expansions\n", ok ? "ok  " : "FAIL", t->name, g_mode, count);
    arena_free(&arena);
    return ok;
}

/* ---- The same output ---- */

static char *output_of(Arena *a, const char *src) {
    char dir[] = "/tmp/ds_playground.XXXXXX", exe[100], out[200], err[200];
    if (!mkdtemp(dir)) return NULL;
    char *all = NULL;
    snprintf(exe, sizeof(exe), "%s/exe", dir);
    if (compile(dir, src, exe, out, sizeof(out))) {
        const char *run[] = { exe, NULL };
        snprintf(err, sizeof(err), "%s/err", dir);
        /* The library is a part of the toolchain and not of the system. */
        setenv("DYLD_LIBRARY_PATH", g_libraries, 1);
        const int status = ds_run_program(run, out, err, 20);
        unsetenv("DYLD_LIBRARY_PATH");
        if (status == 0) all = copy_file(a, out);
        else ds_fail("the program does not end well:", copy_file(a, err), 10);
    }
    ds_remove_dir(dir);
    return all;
}

static bool run_output(void) {
    Arena arena;
    arena_init(&arena, 1 << 20);
    SourceFile *sf = ds_parse_or_report(&arena, k_program, "the program");
    if (!sf) return false;
    DsCtx c;
    ds_init(&c, &arena, ds_facts_from_files(&arena, &sf, 1));
    bool ok = expand(&c, sf, k_program);
    for (uint32_t i = 0; i < c.refusal_count; i++) printf("  refused: %s\n", c.refusals[i].why);
    const char *why = NULL, *text = ok ? ds_print_file(&arena, sf, NULL, &why) : NULL;
    if (ok && !text) ok = ds_fail("cannot be printed:", why, 2);
    if (ok) {
        const char *before = output_of(&arena, k_program), *after = output_of(&arena, text);
        ok = before && after && strcmp(before, after) == 0 && strstr(before, "third 3") && strstr(before, "throws Bad");
        if (before && after && !ok) ds_fail("before:", before, 60), ds_fail("after:", after, 60);
        if (before && ok) printf("%s", before);
    }
    printf("%s output (mode %d)\n", ok ? "ok  " : "FAIL", g_mode);
    arena_free(&arena);
    return ok;
}

/* Every case runs in its own process, a few at a time, and prints its report at once at the end. */
int main(int argc, char **argv) {
    if (!find_toolchain()) return ds_fail("the toolchain was not found", "", 0), 1;
    const uint32_t count = DS_COUNT(k_cases), all = 2 * (count + 1); /* in both modes */
    uint32_t failed = 0, cases = 0, running = 0;
    for (uint32_t i = 0; i < all || running > 0;) {
        if (i < all && running < DS_PARALLEL) {
            const uint32_t k = i / 2;
            g_mode = i++ % 2 ? 5 : 6;
            if (argc > 1 && !strstr(k < count ? k_cases[k].name : "output", argv[1])) continue;
            fflush(NULL);
            const pid_t pid = fork();
            if (pid == 0) {
                static char buffer[1 << 20];
                setvbuf(stdout, buffer, _IOFBF, sizeof(buffer));
                const bool ok = k < count ? run_case(&k_cases[k]) : run_output();
                fflush(NULL);
                _exit(ok ? 0 : 1);
            }
            if (pid < 0) return 1;
            cases++;
            running++;
            continue;
        }
        int status = 0;
        if (wait(&status) < 0) break;
        running--;
        if (WIFSIGNALED(status)) printf("FAIL a case was killed by signal %d\n", WTERMSIG(status));
        failed += status != 0;
    }
    printf("SUMMARY playground: %u runs, %u passed, %u failed\n", cases, cases - failed, failed);
    return failed > 0;
}
