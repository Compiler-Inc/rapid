/* The table of options and the reading of a command line. What the words of a line become, and which spelling wins, was
 * asked of the stock compiler. */
#include "../../../compiler/driver_args.h"
#include "../../../compiler/driver_options.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static void check_table(void) {
    size_t count;
    const OptionRow *rows = option_rows(&count);
    bool used[OPTION_ID_COUNT] = {false};
    CHECK(count > 900);
    for (size_t i = 0; i < count; i++) {
        const OptionRow *r = &rows[i];
        if (i && strcmp(rows[i - 1].name, r->name) >= 0) printf("%s stands behind %s\n", r->name, rows[i - 1].name), failures++;
        CHECK(r->where && r->where <= (OPTION_BOTH | OPTION_OWN));
        CHECK((r->action == OPTION_TAKE) == (r->id != OPTION_NONE));
        CHECK(r->action != OPTION_IDLE || *r->why);
        CHECK((r->form == OPTION_JOINED) == (r->name[strlen(r->name) - 1] == '='));
        used[r->id] = true;
        const char *joined;
        CHECK(option_find(r->name, r->where, &joined) == r);
        CHECK((joined != NULL) == (r->form == OPTION_JOINED) && (!joined || !*joined));
    }
    for (int i = 1; i < OPTION_ID_COUNT; i++) CHECK(used[i]);
}

static OptionAnswer read_one(OptionWord *w, size_t *at, unsigned where, char *a, char *b, char *c) {
    char *words[] = {a, b, c};
    *at = 0;
    return option_next(words, (size_t)!!a + !!b + !!c, at, where, w);
}

static void check_words(void) {
    OptionWord w;
    size_t at;
#define READ(where, a, b, c) read_one(&w, &at, where, (char[]){a}, (char[]){b}, (char[]){c})
    /* every value counts, whatever it begins with */
    CHECK(READ(OPTION_DRIVER, "-swift-version", "5", "x") == OPTION_READ && at == 2 && !strcmp(w.value, "5"));
    CHECK(w.row->id == OPTION_LANGUAGE);
    CHECK(READ(OPTION_DRIVER, "-language-mode", "-g", "x") == OPTION_READ && at == 2 && !strcmp(w.value, "-g"));
    CHECK(w.row->id == OPTION_LANGUAGE);
    /* joined, separate, and the longest spelling wins */
    CHECK(READ(OPTION_DRIVER, "-Dabc", "x", "y") == OPTION_READ && at == 1 && w.row->id == OPTION_DEFINE && !strcmp(w.value, "abc"));
    CHECK(READ(OPTION_DRIVER, "-D", "x", "y") == OPTION_READ && at == 2 && w.row->id == OPTION_DEFINE && !strcmp(w.value, "x"));
    CHECK(READ(OPTION_DRIVER, "-I=a", "x", "y") == OPTION_READ && at == 1 && w.row->id == OPTION_IMPORTS && !strcmp(w.value, "a"));
    CHECK(READ(OPTION_DRIVER, "-Isystem", "x", "y") == OPTION_READ && at == 2 && !strcmp(w.value, "x"));
    CHECK(READ(OPTION_DRIVER, "-Isystem2", "x", "y") == OPTION_READ && at == 1 && !strcmp(w.value, "system2"));
    CHECK(READ(OPTION_DRIVER, "-framework", "x", "y") == OPTION_READ && at == 2 && w.row->id == OPTION_FRAMEWORK);
    CHECK(READ(OPTION_DRIVER, "-lz", "x", "y") == OPTION_READ && at == 1 && w.row->id == OPTION_LIB && !strcmp(w.value, "z"));
    CHECK(READ(OPTION_DRIVER, "-j8", "x", "y") == OPTION_READ && at == 1 && w.row->id == OPTION_JOBS && !strcmp(w.value, "8"));
    CHECK(READ(OPTION_DRIVER, "-sanitize=", "x", "y") == OPTION_READ && at == 1 && !*w.value);
    CHECK(READ(OPTION_DRIVER, "-default-isolation=MainActor", "x", "y") == OPTION_READ && at == 1 && !strcmp(w.value, "MainActor"));
    CHECK(READ(OPTION_FRONTEND, "-scanner-prefix-map-paths", "x", "y") == OPTION_READ && at == 3 && !strcmp(w.second, "y"));
    /* what is none */
    CHECK(READ(OPTION_DRIVER, "a.swift", "x", "y") == OPTION_INPUT && at == 1 && !w.row);
    CHECK(READ(OPTION_DRIVER, "-Ox", "x", "y") == OPTION_UNKNOWN && !strcmp(w.text, "-Ox"));
    CHECK(READ(OPTION_DRIVER, "-emit-moduleX", "x", "y") == OPTION_UNKNOWN);
    CHECK(READ(OPTION_DRIVER, "--sdk-image", "x", "y") == OPTION_UNKNOWN);
    CHECK(READ(OPTION_DRIVER | OPTION_OWN, "--sdk-image", "x", "y") == OPTION_READ);
    CHECK(read_one(&w, &at, OPTION_DRIVER, (char[]){"-o"}, NULL, NULL) == OPTION_NO_VALUE && w.row->id == OPTION_OUT);
    CHECK(read_one(&w, &at, OPTION_FRONTEND, (char[]){"-scanner-prefix-map-paths"}, (char[]){"x"}, NULL) == OPTION_NO_VALUE);
    /* known to one of the two only */
    CHECK(READ(OPTION_DRIVER, "-sil-verify-all", "x", "y") == OPTION_UNKNOWN);
    CHECK(READ(OPTION_FRONTEND, "-sil-verify-all", "x", "y") == OPTION_READ);
    CHECK(READ(OPTION_FRONTEND, "-output-file-map", "x", "y") == OPTION_READ && w.row->id == OPTION_OUT); /* -o utput-file-map */
}

static char warned[4096];
static void warn(void *to, const char *text) {
    (void)to;
    snprintf(warned, sizeof warned, "%s", text);
}

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f || fputs(text, f) < 0 || fclose(f)) exit(3);
}

/* What `@r` with this text becomes, each word followed by a `|`. */
static const char *expanded(const char *text) {
    static char out[4096];
    char err[256], *argv[] = {(char[]){"driver"}, (char[]){"@r"}};
    StrList args = {0}, files = {0};
    put("r", text);
    *out = *warned = 0;
    if (!driver_expand_args(2, argv, &args, &files, warn, NULL, err, sizeof err)) return "failed";
    for (size_t i = 1; i < args.count; i++) strcat(strcat(out, args.items[i]), "|");
    sl_free(&args);
    sl_free(&files);
    return out;
}
#define BECOMES(text, words) do { const char *got = expanded(text); \
    if (strcmp(got, words)) printf("line %d: %s\n", __LINE__, got), failures++; } while (0)

static void check_files(void) {
    char root[] = "/tmp/rapidc-options.XXXXXX", err[256];
    if (!mkdtemp(root) || chdir(root)) exit(3);
    BECOMES("a b\tc\nd", "a|b|c|d|");
    BECOMES("  a  \r\n\n b\r\n", "a|b|");
    BECOMES("", "");
    BECOMES("'a b' \"c d\"", "a b|c d|");
    BECOMES("a'b c'd\"e f\"", "ab cde f|");
    BECOMES("a\\ b c\\\\d 'e\\'f' \"g\\\"h\"", "a b|c\\d|e'f|g\"h|");
    BECOMES("\"\" a ''", "a|");
    BECOMES("'open to the end\nb", "open to the end|b|");
    BECOMES("// all of it\na // b", "a|//|b|");
    BECOMES(" // b", "//|b|");
    BECOMES("#a -D#b # c", "#a|-D#b|#|c|"); /* a file may be called #a */
    BECOMES("@none a", "@none|a|");
    put("inner", "x 'y z'");
    BECOMES("a @inner b", "a|x|y z|b|");
    CHECK(!*warned);
    BECOMES("a @r b", "a|b|");
    CHECK(!strncmp(warned, "recursive expansion of: '/", 26) && strstr(warned, "/r'"));
    mkdir("folder", 0755);
    BECOMES("@folder", "@folder|");

    StrList list = {0};
    put("list", "a b.swift\r\n\n  #c.swift\n'd'.swift");
    CHECK(driver_read_list("list", &list, err, sizeof err) && list.count == 3);
    CHECK(list.count == 3 && !strcmp(list.items[0], "a b.swift") && !strcmp(list.items[1], "  #c.swift") &&
          !strcmp(list.items[2], "'d'.swift"));
    sl_free(&list);
    CHECK(!driver_read_list("none", &list, err, sizeof err) && strstr(err, "none"));
    const char *const made[] = {"r", "inner", "list"};
    for (int i = 0; i < 3; i++) unlink(made[i]);
    rmdir("folder");
    if (!chdir("/")) rmdir(root);
}

int main(void) {
    check_table();
    check_words();
    check_files();
    printf("%s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
