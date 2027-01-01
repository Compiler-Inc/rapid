/* What a case of link_diff.c can say about itself: a file `options` in its folder. Part of link_diff.c, not a module.
 *
 *   minos 27.0             the oldest system the program is built for; the case is left out where this machine is older
 *   modes 6                the language modes it is for, `6`, `5` or `6 5` (that is so without the line)
 *   driver none            main.swift is a subject like all others, a script, or there is none and a type has @main
 *   modules Core Shapes    folders of the case that are modules of their own, in the order they are built. The files of
 *                          the case itself import them and are module M, the last
 *   upcoming NAME          -enable-upcoming-feature      experimental NAME   -enable-experimental-feature
 *   define NAME            -D                            package NAME        -package-name
 *   isolation NAME         -default-isolation
 *   testing off            without -enable-testing, which every module gets otherwise
 *   expect errors          the program is wrong and stock rejects it, see link_reject.h; it has no driver
 *   open W0123             the case shows this fault of the queue. While it does, it counts as open and not as wrong,
 *                          and fails nobody; when it does not, the line has to go
 *
 *   -WORD ...              a line that begins with `-` goes to both compilers as it is, such as -default-isolation MainActor
 *
 * One line for each; `#` begins a comment. Both compilers get the same arguments. The folder of a module may have a file
 * of the same kind with arguments for that module alone, behind those of the case. Every file of every module but the
 * driver is a subject, so a library file of ours is linked with a client of stock and the other way round. */

typedef struct { const char **items; size_t count, cap; } Args;

static void add_arg(Arena *a, Args *list, const char *arg) {
    if (list->count == list->cap) {
        const char **more = arena_alloc(a, (list->cap = list->cap * 2 + 8) * sizeof *more);
        if (list->count) memcpy(more, list->items, list->count * sizeof *more);
        list->items = more;
    }
    list->items[list->count++] = arg;
}

static void add_args(Arena *a, Args *to, const Args *from) {
    for (size_t i = 0; i < from->count; i++) add_arg(a, to, from->items[i]);
}

typedef struct {
    bool present, no_driver, rejected, untested, mode_5, mode_6;
    const char *minos, *open; /* the number of a known fault */
    Args modules, args;
    const char *wrong; /* what is wrong with the file */
} CaseOptions;

static const struct { const char *word, *option; } PASSED_ON[] = {
    {"upcoming", "-enable-upcoming-feature"}, {"experimental", "-enable-experimental-feature"}, {"define", "-D"},
    {"package", "-package-name"}, {"isolation", "-default-isolation"},
};

static void read_option(Arena *a, CaseOptions *o, char *line) {
    if (*line == '-') {
        for (char *word; (word = strsep(&line, " ")) != NULL;) if (*word) add_arg(a, &o->args, word);
        return;
    }
    const char *word = strsep(&line, " ");
    size_t known = 0;
    if (!line || !*line) {
        o->wrong = text(a, "'%s' needs a value", word);
        return;
    }
    while (known < sizeof PASSED_ON / sizeof *PASSED_ON && strcmp(word, PASSED_ON[known].word) != 0) known++;
    if (known < sizeof PASSED_ON / sizeof *PASSED_ON) {
        add_arg(a, &o->args, PASSED_ON[known].option);
        add_arg(a, &o->args, line);
    } else if (!strcmp(word, "minos")) {
        o->minos = line;
    } else if (!strcmp(word, "modes")) {
        o->mode_5 = o->mode_6 = false;
        for (char *mode; (mode = strsep(&line, " ")) != NULL;) {
            if (!strcmp(mode, "5")) o->mode_5 = true;
            else if (!strcmp(mode, "6")) o->mode_6 = true;
            else o->wrong = text(a, "no language mode '%s'", mode);
        }
    } else if (!strcmp(word, "driver") && !strcmp(line, "none")) {
        o->no_driver = true;
    } else if (!strcmp(word, "testing") && !strcmp(line, "off")) {
        o->untested = true;
    } else if (!strcmp(word, "expect") && !strcmp(line, "errors")) {
        o->rejected = true;
    } else if (!strcmp(word, "open")) {
        o->open = line;
    } else if (!strcmp(word, "modules")) {
        for (char *name; (name = strsep(&line, " ")) != NULL;) add_arg(a, &o->modules, name);
    } else {
        o->wrong = text(a, "it is not known what '%s %s' means", word, line);
    }
}

static CaseOptions read_options(Arena *a, const char *folder) {
    CaseOptions o = {.mode_5 = true, .mode_6 = true};
    char *rest = read_file(a, text(a, "%s/options", folder), NULL);
    o.present = rest != NULL;
    for (char *line; rest && !o.wrong && (line = strsep(&rest, "\n")) != NULL;) {
        line[strcspn(line, "#")] = 0;
        for (size_t n = strlen(line); n && line[n - 1] == ' '; n--) line[n - 1] = 0;
        if (*line) read_option(a, &o, line);
    }
    return o;
}

/* Compares versions by their numbers. */
static int by_version(const char *x, const char *y) {
    while (*x || *y) {
        char *after_x, *after_y;
        const long m = strtol(x, &after_x, 10), n = strtol(y, &after_y, 10);
        if (m != n) return m < n ? -1 : 1;
        if ((after_x == x && *x) || (after_y == y && *y)) return strcmp(x, y); /* no version at all */
        x = after_x + (*after_x == '.'), y = after_y + (*after_y == '.');
    }
    return 0;
}
