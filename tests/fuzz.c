/* Broken, cut and mixed sources for the compiler: whatever it is given, it has to end by itself with an object or an error.
 *
 * build: clang -std=c11 -O2 -Wall -Wextra -Werror tests/fuzz.c -o fuzz      (macOS)
 * usage: fuzz --rapidc PATH --corpus DIR --work DIR [--seed N] [--count N] [--jobs N] [--same] [--reduce] -- <options for the compiler>
 *        fuzz --rapidc PATH --cases DIR --work DIR [--jobs N] [--same] -- <options>
 *
 * With --corpus each input is one case of tests/features (all its Swift files but main.swift, and bridge.h) with a few
 * changes. The same seed gives the same input, on every machine and with any number of jobs. The changes keep most files
 * parsable, so that the later stages see them too: words are exchanged for words of the same kind, whole declarations and
 * statements are taken out, doubled, moved and brought in from other cases, names are changed in the whole module.
 * --whole: every case once and unchanged, which with --same asks for the same bytes of sources that are written.
 *
 * With --cases every *.swift of the folder is an input of its own, and the first line of it says what has to happen:
 * `// fuzz: error` or `// fuzz: written`. `//// NAME.swift` on a line begins another file of the same module.
 *
 * What counts as a fault, worst first:
 *   signal     the compiler was ended by a signal, or a process of it was
 *   sanitizer  a report of a compiler built with SAN=1
 *   time       more than --seconds of processor time (default 20): never wall time, a busy machine is no fault
 *   memory     more than --megabytes (default 1000), the compiler and its workers together
 *   bug        a refusal of the kind "bug": a stage gave the next one something that it may not. Not after an error in the
 *              source of the same file: there the later stages only look for more reasons
 *   silent     no object and no error, or no error of the module that names a line
 *   other      --same: other bytes or other messages with the files in another order, more processes and patterned memory.
 *              By the language the order of the files decides which file has a conformance that two of them imply
 *   expected   --cases: not what the first line says
 * Each fault is printed once per signature (kind, first functions of the report or the text) with the seed of the first
 * input, and its files stay in WORK/keep/<seed>. --reduce makes these files small as long as the signature stays.
 * All compilers together never get more than --all-megabytes (default 6000): there are at most as many jobs as fit into it.
 * However the fuzzer itself ends, also by SIGKILL, a second process then ends the compilers that it had started.
 * The last line begins with FUZZ. The exit status is 1 if there was a fault.
 */
#define _DARWIN_C_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static _Noreturn void die(const char *format, ...) {
    va_list args;
    va_start(args, format);
    fputs("fuzz: ", stderr);
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
    exit(2);
}

static void *need(void *p) {
    if (!p) die("out of memory");
    return p;
}

/* ---- text: one malloc each, always with a 0 at the end ---- */

typedef struct { char *p; size_t n; } Text;

static Text text_of(const char *p, size_t n) {
    Text t = {need(malloc(n + 1)), n};
    if (n) memcpy(t.p, p, n);
    t.p[n] = 0;
    return t;
}

__attribute__((format(printf, 1, 2))) static char *format(const char *f, ...) {
    va_list args;
    va_start(args, f);
    char *s = NULL;
    if (vasprintf(&s, f, args) < 0) die("out of memory");
    va_end(args);
    return s;
}

static Text load(const char *path) {
    Text t = {need(calloc(1, 1)), 0};
    int fd = open(path, O_RDONLY);
    struct stat st;
    if (fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
        t.p = need(realloc(t.p, (size_t)st.st_size + 1));
        ssize_t n = read(fd, t.p, (size_t)st.st_size);
        t.n = n > 0 ? (size_t)n : 0;
        t.p[t.n] = 0;
    }
    if (fd >= 0) close(fd);
    return t;
}

static void store(const char *path, Text t) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || write(fd, t.p, t.n) != (ssize_t)t.n || close(fd) != 0) die("%s: %s", path, strerror(errno));
}

/* `old` of t is replaced by n bytes of p, which may point into t. */
typedef struct { size_t at, n; } Span;

static void splice(Text *t, Span old, const char *p, size_t n) {
    Text r = {need(malloc(t->n - old.n + n + 1)), t->n - old.n + n};
    memcpy(r.p, t->p, old.at);
    if (n) memcpy(r.p + old.at, p, n);
    memcpy(r.p + old.at + n, t->p + old.at + old.n, t->n - old.at - old.n);
    r.p[r.n] = 0;
    free(t->p);
    *t = r;
}

/* ---- inputs ---- */

typedef struct { char *name; Text text; } File;
typedef struct { File *files; int count; char *options; } Module; /* options: more words for the compiler, or NULL */

static void module_add(Module *m, const char *name, Text t) {
    m->files = need(realloc(m->files, (size_t)(m->count + 1) * sizeof *m->files));
    m->files[m->count++] = (File){need(strdup(name)), t};
}

static Module module_copy(const Module *m) {
    Module c = {.options = m->options ? need(strdup(m->options)) : NULL};
    for (int i = 0; i < m->count; i++) module_add(&c, m->files[i].name, text_of(m->files[i].text.p, m->files[i].text.n));
    return c;
}

static void module_free(Module *m) {
    for (int i = 0; i < m->count; i++) free(m->files[i].name), free(m->files[i].text.p);
    free(m->files);
    free(m->options);
    *m = (Module){0};
}

static bool ends(const char *s, const char *with) {
    size_t n = strlen(s), k = strlen(with);
    return n >= k && !strcmp(s + n - k, with);
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static char **names_in(const char *dir, int *count) {
    char **names = NULL;
    *count = 0;
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d)) != NULL;) {
        if (e->d_name[0] == '.') continue;
        names = need(realloc(names, (size_t)(*count + 1) * sizeof *names));
        names[(*count)++] = need(strdup(e->d_name));
    }
    if (d) closedir(d);
    if (*count) qsort(names, (size_t)*count, sizeof *names, by_name);
    return names;
}

static void names_free(char **names, int count) {
    for (int i = 0; i < count; i++) free(names[i]);
    free(names);
}

/* ---- random numbers: the seed alone decides ---- */

typedef struct { uint64_t s; } Random;

static uint64_t next(Random *r) { /* splitmix64 */
    uint64_t z = (r->s += 0x9E3779B97F4A7C15u);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9u;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBu;
    return z ^ (z >> 31);
}

static size_t below(Random *r, size_t n) { return n ? (size_t)(next(r) % n) : 0; }

/* ---- words of a source: enough of a lexer to change it where a compiler would look ---- */

typedef enum { W_NAME, W_KEYWORD, W_NUMBER, W_STRING, W_OPERATOR, W_OPEN, W_CLOSE, W_MARK } WordKind;
typedef struct { Span at; WordKind kind; bool line_start; } Word;
typedef struct { Word *w; size_t count; } Words;

static bool name_byte(char c) { return isalnum((unsigned char)c) || c == '_' || (unsigned char)c >= 128; }

static const char *const KEYWORDS[] = {
    "actor", "any", "as", "associatedtype", "async", "await", "borrowing", "break", "case", "catch", "class", "consuming",
    "continue", "convenience", "default", "defer", "deinit", "do", "dynamic", "each", "else", "enum", "extension", "fallthrough",
    "false", "fileprivate", "final", "for", "func", "get", "guard", "if", "import", "in", "indirect", "infix", "init", "inout",
    "internal", "is", "isolated", "lazy", "let", "mutating", "nil", "nonisolated", "nonmutating", "open", "operator", "override",
    "package", "postfix", "precedencegroup", "prefix", "private", "protocol", "public", "repeat", "required", "rethrows",
    "return", "self", "Self", "sending", "set", "some", "static", "struct", "subscript", "super", "switch", "throw", "throws",
    "true", "try", "typealias", "unowned", "var", "weak", "where", "while"};
enum { KEYWORD_COUNT = sizeof KEYWORDS / sizeof *KEYWORDS };

static bool is_keyword(const char *p, size_t n) {
    for (int i = 0; i < KEYWORD_COUNT; i++)
        if (strlen(KEYWORDS[i]) == n && !memcmp(KEYWORDS[i], p, n)) return true;
    return false;
}

static Words words_of(Text t) {
    Words r = {need(malloc((t.n + 1) * sizeof(Word))), 0};
    bool line_start = true;
    for (size_t i = 0; i < t.n;) {
        size_t b = i;
        char c = t.p[i];
        if (c == '\n') line_start = true;
        if (isspace((unsigned char)c) || !c) { i++; continue; }
        if (c == '/' && t.p[i + 1] == '/') { while (i < t.n && t.p[i] != '\n') i++; continue; }
        if (c == '/' && t.p[i + 1] == '*') { char *e = strstr(t.p + i + 2, "*/"); i = e ? (size_t)(e - t.p) + 2 : t.n; continue; }
        WordKind kind = W_MARK;
        if (isdigit((unsigned char)c)) {
            kind = W_NUMBER;
            while (i < t.n && (name_byte(t.p[i]) || (t.p[i] == '.' && isdigit((unsigned char)t.p[i + 1])))) i++;
        } else if (name_byte(c) || c == '@' || c == '#' || c == '$' || c == '`') {
            i++;
            while (i < t.n && (name_byte(t.p[i]) || (c == '`' && t.p[i] == '`'))) i++;
            kind = c == '@' || c == '#' || is_keyword(t.p + b, i - b) ? W_KEYWORD : W_NAME;
        } else if (c == '"') {
            kind = W_STRING;
            bool long_text = !strncmp(t.p + i, "\"\"\"", 3);
            i += long_text ? 3 : 1;
            while (i < t.n && (long_text ? strncmp(t.p + i, "\"\"\"", 3) != 0 : t.p[i] != '"' && t.p[i] != '\n'))
                i += t.p[i] == '\\' && i + 1 < t.n ? 2 : 1;
            i += long_text ? 3 : 1;
            if (i > t.n) i = t.n;
        } else if (strchr("([{", c)) kind = W_OPEN, i++;
        else if (strchr(")]}", c)) kind = W_CLOSE, i++;
        else if (strchr("+-*/%<>=!&|^~?.", c)) {
            kind = W_OPERATOR;
            while (i < t.n && strchr("+-*/%<>=!&|^~?.", t.p[i]) && t.p[i]) i++;
        } else i++;
        r.w[r.count++] = (Word){{b, i - b}, kind, line_start};
        line_start = false;
    }
    return r;
}

/* The word that closes the bracket at `open`, or the count. */
static size_t closing(Words w, size_t open) {
    int depth = 0;
    for (size_t i = open; i < w.count; i++) {
        if (w.w[i].kind == W_OPEN) depth++;
        if (w.w[i].kind == W_CLOSE && --depth <= 0) return i;
    }
    return w.count;
}

/* A declaration or statement, near enough: from a word that begins a line to the end of the line on which every bracket
 * that it opened is closed again. */
static bool item_at(Text t, Words w, size_t first, Span *item) {
    while (first < w.count && (!w.w[first].line_start || w.w[first].kind == W_CLOSE)) first++;
    if (first >= w.count) return false;
    int depth = 0;
    size_t i = first;
    for (; i < w.count; i++) {
        if (i > first && w.w[i].line_start && depth <= 0) break;
        if (w.w[i].kind == W_OPEN) depth++;
        if (w.w[i].kind == W_CLOSE && --depth < 0) break;
    }
    size_t b = w.w[first].at.at, e = i < w.count ? w.w[i].at.at : t.n;
    *item = (Span){b, e - b};
    return e > b;
}

/* One part between commas of a bracket that opens at or behind `from`. */
static bool part_at(Random *r, Words w, size_t from, Span *part) {
    for (size_t o = from; o < w.count; o++) {
        if (w.w[o].kind != W_OPEN) continue;
        size_t c = closing(w, o), begin = o + 1, chosen = 0, seen = 0;
        if (c >= w.count || c == o + 1) continue;
        Span found = {0};
        int depth = 0;
        for (size_t i = o + 1; i <= c; i++) {
            bool last = i == c, comma = depth == 0 && w.w[i].at.n == 1 && w.w[i].kind == W_MARK;
            if (last || comma) {
                if (i > begin && below(r, ++seen) == 0) {
                    chosen++;
                    found = (Span){w.w[begin].at.at, w.w[i - 1].at.at + w.w[i - 1].at.n - w.w[begin].at.at};
                }
                begin = i + 1;
            }
            if (w.w[i].kind == W_OPEN) depth++;
            if (w.w[i].kind == W_CLOSE) depth--;
        }
        if (chosen) { *part = found; return true; }
    }
    return false;
}

/* ---- the changes ---- */

static const char *const MODIFIERS[] = {
    "indirect ", "static ", "class ", "final ", "lazy ", "weak ", "unowned ", "mutating ", "consuming ", "borrowing ", "override ",
    "private ", "public ", "open ", "nonisolated ", "nonisolated(unsafe) ", "@MainActor ", "@objc ", "@Sendable ", "@escaping ", "@autoclosure ",
    "@available(*, unavailable) ", "@inlinable ", "@frozen ", "@discardableResult ", "@concurrent ", "@propertyWrapper ",
    "@resultBuilder ", "@dynamicMemberLookup ", "@main ", "async ", "try ", "await ", "try? ", "inout ", "sending ", "each ", "repeat each ", "any ",
    "some ", "isolated ", "required ", "convenience ", "optional ", "#if DEBUG\n", "return ", "throw ", "defer ", "~"};
static const char *const TYPES[] = {
    "Int", "String", "Self", "Any", "AnyObject", "Never", "()", "Int?", "[Int]", "[String: Int]", "(Int, String)", "(Int) -> Int",
    "() async throws -> Void", "any Error", "some Sequence", "T", "T.Type", "Self.Element", "Result<Int, any Error>", "Int!", "Int8", "Double",
    "UnsafeMutablePointer<Int>", "any Any.Type", "Array", "Optional", "_", "@Sendable () -> Void", "(repeat each T)", "KeyPath<Int, Int>"};
static const char *const BYTES[] = {"\"", "\"\"\"", "\\(", "/*", "*/", "//", "#", "`", "\xFF", "\xF0\x9F\x98", "\xEF\xBB\xBF", "{", "}", "(", ")", "[", "]",
    "<", ">", "\\", "'", "\r", "\t", "\x01", ";", "$0", "$", "@", "#if", "#endif", "#else", "0x", "1e9999", "99999999999999999999999999999999999999", "/", "#/", "->"};
#define PICK(r, list) (list)[below(r, sizeof(list) / sizeof *(list))]

static File *any_source(Random *r, Module *m) {
    for (int tries = 0; tries < 20; tries++) {
        File *f = &m->files[below(r, (size_t)m->count)];
        if (f->text.n && (ends(f->name, ".swift") || below(r, 4) == 0)) return f;
    }
    return &m->files[0];
}

/* The n-th next word of a kind, from a random place on. */
static bool word_of_kind(Random *r, Words w, WordKind kind, size_t *found) {
    for (size_t n = 0, k = below(r, w.count); n < w.count; n++, k = (k + 1) % w.count)
        if (w.w[k].kind == kind) return *found = k, true;
    return false;
}

static void rename_everywhere(Module *m, const char *from, size_t from_n, const char *to, size_t to_n) {
    for (int i = 0; i < m->count; i++) {
        Words w = words_of(m->files[i].text);
        for (size_t k = w.count; k--;) /* from behind, so that the places in front stay right */
            if (w.w[k].at.n == from_n && !memcmp(m->files[i].text.p + w.w[k].at.at, from, from_n))
                splice(&m->files[i].text, w.w[k].at, to, to_n);
        free(w.w);
    }
}

static void change(Random *r, Module *m, Module *other) {
    File *f = any_source(r, m), *g = any_source(r, below(r, 3) ? m : other);
    Text *t = &f->text;
    Text from = text_of(g->text.p, g->text.n); /* it may be the same file, which changes */
    Words w = words_of(*t), u = words_of(from);
    if (!w.count || !u.count) goto done;
    size_t k = below(r, w.count), j = 0;
    Span a, b;
    switch (below(r, 32)) {
    case 0: t->p[below(r, t->n)] = (char)next(r); break;
    case 1: { const char *s = PICK(r, BYTES); splice(t, (Span){below(r, t->n), 0}, s, strlen(s)); break; }
    case 2: { size_t at = below(r, t->n); splice(t, (Span){at, t->n - at}, "", 0); break; } /* the file ends too early */
    case 3: { size_t at = below(r, t->n); splice(t, (Span){at, below(r, t->n - at) % 60}, "", 0); break; }
    case 4: splice(t, w.w[k].at, "", 0); break;
    case 5: splice(t, (Span){w.w[k].at.at, 0}, t->p + w.w[k].at.at, w.w[k].at.n); break;
    case 6: { const char *s = KEYWORDS[below(r, KEYWORD_COUNT)]; if (word_of_kind(r, w, W_KEYWORD, &k)) splice(t, w.w[k].at, s, strlen(s)); break; }
    case 7: case 8: case 9: case 10: /* a word for one of the same kind */
        if (word_of_kind(r, u, w.w[k].kind, &j)) splice(t, w.w[k].at, from.p + u.w[j].at.at, u.w[j].at.n);
        break;
    case 11: { const char *s = PICK(r, MODIFIERS); splice(t, (Span){w.w[k].at.at, 0}, s, strlen(s)); break; }
    case 12: { /* a modifier in front of a declaration or statement */
        if (!item_at(*t, w, k, &a)) break;
        const char *s = PICK(r, MODIFIERS);
        splice(t, (Span){a.at, 0}, s, strlen(s));
        break;
    }
    case 13: case 14: if (item_at(*t, w, k, &a)) splice(t, a, "", 0); break;
    case 15: if (item_at(*t, w, k, &a)) splice(t, (Span){a.at, 0}, t->p + a.at, a.n); break;
    case 16: case 17: case 18: case 19: /* an item for another, or in front of it */
        if (item_at(*t, w, k, &a) && item_at(from, u, below(r, u.count), &b))
            splice(t, (Span){a.at, below(r, 2) ? a.n : 0}, from.p + b.at, b.n);
        break;
    case 20: if (part_at(r, w, k, &a)) splice(t, a, "", 0); break;
    case 21: case 22: if (part_at(r, w, k, &a) && part_at(r, u, below(r, u.count), &b)) splice(t, a, from.p + b.at, b.n); break;
    case 23: if (part_at(r, w, k, &a)) { char *s = format("%.*s, ", (int)a.n, t->p + a.at); splice(t, (Span){a.at, 0}, s, strlen(s)); free(s); } break;
    case 24: case 25: { /* two names of the module become one */
        size_t x, y;
        if (!word_of_kind(r, w, W_NAME, &x) || !word_of_kind(r, u, W_NAME, &y)) break;
        Text one = text_of(t->p + w.w[x].at.at, w.w[x].at.n);
        rename_everywhere(m, one.p, one.n, from.p + u.w[y].at.at, u.w[y].at.n);
        free(one.p);
        break;
    }
    case 26: case 27: { /* another type, behind a colon or an arrow */
        for (size_t n = 0; n < w.count; n++, k = (k + 1) % w.count) {
            const char *p = t->p + w.w[k].at.at;
            if (k + 1 >= w.count || !((w.w[k].at.n == 1 && *p == ':') || (w.w[k].at.n == 2 && !memcmp(p, "->", 2)))) continue;
            const char *s = PICK(r, TYPES);
            splice(t, w.w[k + 1].at, s, strlen(s));
            break;
        }
        break;
    }
    case 28: { /* a bracket and what is in it: around itself, or another kind of bracket */
        if (!word_of_kind(r, w, W_OPEN, &k)) break;
        size_t c = closing(w, k);
        if (c >= w.count) break;
        static const char *const around[][2] = {{"(", ")"}, {"[", "]"}, {"{ ", " }"}, {"<", ">"}, {"(", ")?"}, {"[", "]()"}, {"\"\\(", ")\""}, {"(", ") -> ()"}, {"try! (", ")"}, {"if true { ", " }"}};
        size_t kind = below(r, sizeof around / sizeof *around);
        bool inside = below(r, 2);
        Span open = {inside ? w.w[k].at.at + 1 : w.w[k].at.at, 0}, close = {inside ? w.w[c].at.at : w.w[c].at.at + 1, 0};
        if (inside && below(r, 2)) open = w.w[k].at, close = w.w[c].at;
        splice(t, close, around[kind][1], strlen(around[kind][1]));
        splice(t, open, around[kind][0], strlen(around[kind][0]));
        break;
    }
    case 29: if (item_at(from, u, below(r, u.count), &b)) splice(t, (Span){t->n, 0}, from.p + b.at, b.n); break;
    case 30: { /* an item goes into the braces of a type or function */
        for (size_t n = 0; n < w.count; n++, k = (k + 1) % w.count) {
            if (w.w[k].kind != W_OPEN || t->p[w.w[k].at.at] != '{') continue;
            if (!item_at(from, u, below(r, u.count), &b)) break;
            char *s = format("\n%.*s\n", (int)b.n, from.p + b.at);
            splice(t, (Span){w.w[k].at.at + 1, 0}, s, strlen(s));
            free(s);
            break;
        }
        break;
    }
    default: { /* a member name behind a point */
        for (size_t n = 0; n < w.count; n++, k = (k + 1) % w.count) {
            if (k + 1 >= w.count || w.w[k].at.n != 1 || t->p[w.w[k].at.at] != '.') continue;
            if (word_of_kind(r, u, W_NAME, &j)) splice(t, w.w[k + 1].at, from.p + u.w[j].at.at, u.w[j].at.n);
            break;
        }
    }
    }
done:
    free(from.p);
    free(w.w);
    free(u.w);
}

/* ---- options and the corpus ---- */

static struct {
    const char *rapidc, *corpus, *cases, *work;
    char **more;
    int more_count, jobs;
    uint64_t seed, count;
    double seconds;
    unsigned megabytes, all_megabytes;
    bool same, reduce, whole;
} opt = {.jobs = 4, .seed = 1, .count = 1000, .seconds = 20, .megabytes = 1000, .all_megabytes = 6000};

static Module *corpus;
static char **corpus_names;
static int corpus_count;

static void load_corpus(void) {
    int features;
    char **feature = names_in(opt.corpus, &features);
    for (int f = 0; f < features; f++) {
        char *dir = format("%s/%s", opt.corpus, feature[f]);
        int cases;
        char **name = names_in(dir, &cases);
        for (int c = 0; c < cases; c++) {
            char *folder = format("%s/%s", dir, name[c]);
            int files;
            char **file = names_in(folder, &files);
            Module m = {0};
            bool own_modules = false; /* a folder of C modules needs options that only link_diff knows */
            for (int i = 0; i < files; i++) {
                char *path = format("%s/%s", folder, file[i]);
                if (!strcmp(file[i], "clang.txt") || !strcmp(file[i], "module.modulemap")) own_modules = true;
                else if (!strcmp(file[i], "options")) m.options = load(path).p;
                else if (!strcmp(file[i], "bridge.h") || (ends(file[i], ".swift") && strcmp(file[i], "main.swift")))
                    module_add(&m, file[i], load(path));
                free(path);
            }
            bool swift = false;
            for (int i = 0; i < m.count; i++) swift |= ends(m.files[i].name, ".swift");
            if (swift && !own_modules) {
                corpus = need(realloc(corpus, (size_t)(corpus_count + 1) * sizeof *corpus));
                corpus_names = need(realloc(corpus_names, (size_t)(corpus_count + 1) * sizeof *corpus_names));
                corpus_names[corpus_count] = format("%s/%s", feature[f], name[c]);
                corpus[corpus_count++] = m;
            } else module_free(&m);
            names_free(file, files);
            free(folder);
        }
        names_free(name, cases);
        free(dir);
    }
    names_free(feature, features);
    if (corpus_count < 2) die("%s: no cases", opt.corpus);
}

static Module input_of(uint64_t seed, const char **origin) {
    Random r = {seed * 0xD1342543DE82EF95u + 7};
    size_t which = opt.whole ? (size_t)seed : below(&r, (size_t)corpus_count);
    Module m = module_copy(&corpus[which]);
    if (origin) *origin = corpus_names[which];
    for (size_t n = opt.whole ? 0 : 1 + below(&r, 3); n--;) change(&r, &m, &corpus[below(&r, (size_t)corpus_count)]);
    return m;
}

/* A case of --cases: files behind lines `//// NAME`, and what the first line expects. */
static Module split_case(Text t, bool *error) {
    Module m = {0};
    *error = !strncmp(t.p, "// fuzz: error", 14);
    if (!*error && strncmp(t.p, "// fuzz: written", 16)) die("a case has to begin with // fuzz: error or // fuzz: written");
    char *name = need(strdup("a.swift"));
    size_t begin = 0;
    for (size_t i = 0; i <= t.n;) {
        size_t e = i + strcspn(t.p + i, "\n");
        bool mark = !strncmp(t.p + i, "//// ", 5);
        if (mark || e >= t.n) {
            size_t end = mark ? i : t.n;
            if (end > begin) module_add(&m, name, text_of(t.p + begin, end - begin));
            if (mark) free(name), name = format("%.*s", (int)(e - i - 5), t.p + i + 5), begin = e + 1;
        }
        i = e + 1;
    }
    free(name);
    return m;
}

/* ---- one run of the compiler ---- */

typedef struct { pid_t pid; char *dir; double last, used; uint64_t most; const char *killed; bool aborted; } Run;

/* ---- the guard: a process that outlives this one just long enough to end what it leaves behind ---- */

static int guard = -1; /* what is written here: a process group that began, or, negative, one that has ended */

static void guard_says(pid_t group) {
    if (guard >= 0 && write(guard, &group, sizeof group) != (ssize_t)sizeof group) die("the guard is gone");
}

static void guard_start(void) {
    int ends_of[2];
    if (pipe(ends_of) != 0) die("pipe: %s", strerror(errno));
    pid_t p = fork();
    if (p < 0) die("fork: %s", strerror(errno));
    if (p) {
        close(ends_of[0]);
        fcntl(ends_of[1], F_SETFD, FD_CLOEXEC);
        guard = ends_of[1];
        return;
    }
    setsid(); /* a signal for the group of the fuzzer does not reach it */
    signal(SIGALRM, SIG_IGN);
    close(ends_of[1]);
    enum { MOST = 1024 };
    pid_t group[MOST] = {0}, said;
    while (read(ends_of[0], &said, sizeof said) == (ssize_t)sizeof said)
        for (int i = 0; i < MOST; i++)
            if (group[i] == (said > 0 ? 0 : -said)) { group[i] = said > 0 ? said : 0; break; }
    for (int i = 0; i < MOST; i++)
        if (group[i]) kill(-group[i], SIGKILL);
    _exit(0);
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void clear(const char *dir) {
    int n;
    char **names = names_in(dir, &n);
    for (int i = 0; i < n; i++) {
        char *p = format("%s/%s", dir, names[i]);
        unlink(p);
        free(p);
    }
    names_free(names, n);
}

/* The first result makes room for the second: that one is made in the same folder, whose path stands in debug information. */
static void put_aside(const char *dir, const char *aside) {
    mkdir(aside, 0755);
    clear(aside);
    if (rmdir(aside) != 0 || rename(dir, aside) != 0) die("%s: %s", aside, strerror(errno));
}

static void start(Run *run, const char *dir, const Module *m, bool turned) {
    mkdir(dir, 0755);
    clear(dir);
    Text spec = text_of("", 0);
    const char *header = NULL;
    for (int k = 0; k < m->count; k++) {
        const File *f = &m->files[turned ? m->count - 1 - k : k];
        char *path = format("%s/%s", dir, f->name);
        store(path, f->text);
        free(path);
        if (!ends(f->name, ".swift")) { header = f->name; continue; }
        char *line = format("%s\t%.*s.o\n", f->name, (int)(strlen(f->name) - 6), f->name);
        splice(&spec, (Span){spec.n, 0}, line, strlen(line));
        free(line);
    }
    char *path = format("%s/batch.tsv", dir);
    store(path, spec);
    free(path);
    free(spec.p);
    const char *argv[200];
    int n = 0;
    argv[n++] = opt.rapidc, argv[n++] = "--batch", argv[n++] = "batch.tsv", argv[n++] = "--module-name", argv[n++] = "M";
    argv[n++] = "--one-report=one.tsv", argv[n++] = "-j", argv[n++] = turned ? "3" : "1";
    if (header) argv[n++] = "-import-objc-header", argv[n++] = header;
    char *words = m->options ? need(strdup(m->options)) : NULL;
    for (char *lines = words, *s; lines && (s = strsep(&lines, "\n")) != NULL;) {
        if (*s != '-') continue;                         /* a word for who runs the cases, as `modules` */
        for (char *one; (one = strsep(&s, " \t")) != NULL;)
            if (*one && n < 100) argv[n++] = one;
    }
    for (int i = 0; i < opt.more_count && n < 198; i++) argv[n++] = opt.more[i];
    argv[n] = NULL;
    *run = (Run){.dir = need(strdup(dir)), .last = now()};
    fflush(stdout);
    run->pid = fork();
    if (run->pid < 0) die("fork: %s", strerror(errno));
    if (!run->pid) {
        setpgid(0, 0);
        struct rlimit cpu = {(rlim_t)(opt.seconds * 3), (rlim_t)(opt.seconds * 3) + 1}; /* for a worker that nobody watches */
        setrlimit(RLIMIT_CPU, &cpu);
        setenv("ASAN_OPTIONS", "detect_leaks=0:abort_on_error=1:handle_abort=1:symbolize=1:log_path=san", 1);
        setenv("UBSAN_OPTIONS", "print_stacktrace=1:halt_on_error=1:abort_on_error=1:log_path=san", 1);
        if (turned) setenv("MallocPreScribble", "1", 1), setenv("MallocScribble", "1", 1);
        if (chdir(dir) != 0) _exit(126);
        int in = open("/dev/null", O_RDONLY), out = open("log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        dup2(in, 0), dup2(out, 1), dup2(out, 2);
        execv(opt.rapidc, (char **)(uintptr_t)argv);
        _exit(127);
    }
    setpgid(run->pid, run->pid);
    guard_says(run->pid);
    free(words);
}

/* Looks at a running compiler. Over a limit it gets SIGABRT first: with sanitizers it then says where it was. */
static bool finished(Run *run, int *status) {
    struct rusage use;
    pid_t w = wait4(run->pid, status, WNOHANG, &use);
    if (w == run->pid || (w < 0 && errno == ECHILD)) {
        kill(-run->pid, SIGKILL);
        guard_says(-run->pid);
        return true;
    }
    static double tick;
    if (!tick) { /* the unit of these times is that of mach_absolute_time */
        mach_timebase_info_data_t c;
        mach_timebase_info(&c);
        tick = (double)c.numer / c.denom / 1e9;
    }
    double t = now();
    pid_t member[256]; /* the compiler and its workers */
    int members = proc_listpgrppids(run->pid, member, sizeof member);
    uint64_t together = 0;
    for (int i = 0; i < members && i < (int)(sizeof member / sizeof *member); i++) {
        struct rusage_info_v4 u;
        if (member[i] <= 0 || proc_pid_rusage(member[i], RUSAGE_INFO_V4, (rusage_info_t *)&u) != 0) continue;
        double used = (double)(u.ri_user_time + u.ri_system_time) * tick;
        if (used > run->used) run->used = used; /* the longest of them, so that more workers are no fault */
        together += u.ri_phys_footprint;
    }
    if (together > run->most) run->most = together;
    if (run->aborted) {
        if (t - run->last > 10) kill(-run->pid, SIGKILL);
        return false;
    }
    if (run->used > opt.seconds) run->killed = "time";
    else if (run->most >> 20 > opt.megabytes) run->killed = "memory";
    if (run->killed) kill(-run->pid, SIGABRT), run->aborted = true, run->last = t;
    return false;
}

/* ---- what came of it ---- */

typedef struct { char *text; bool written; } Outcome; /* text: the signature of a fault, or NULL */

/* Numbers and quoted names are not part of a signature. */
static char *plain(const char *s, size_t n) {
    char *r = need(malloc(n + 1)), *o = r;
    for (size_t i = 0; i < n && s[i] != '\n'; i++) {
        if (isdigit((unsigned char)s[i])) { if (o == r || o[-1] != 'N') *o++ = 'N'; }
        else if (s[i] == '\'') { *o++ = '\''; for (i++; i < n && s[i] != '\'' && s[i] != '\n'; i++) {} }
        else *o++ = s[i] == '\t' ? ' ' : s[i];
    }
    *o = 0;
    return r;
}

/* The first functions of a report that are ours, and what it says. */
static char *report_signature(const char *kind, const char *s) {
    char frames[700] = "", what[120] = "";
    const char *e = strstr(s, "ERROR: AddressSanitizer: ");
    if (e) snprintf(what, sizeof what, "%.*s", (int)strcspn(e + 25, " \n"), e + 25);
    else if ((e = strstr(s, "runtime error: ")) != NULL) { /* a value that nobody set is another one each time */
        char *t = plain(e, strcspn(e, "\n"));
        snprintf(what, sizeof what, "%.100s", t);
        free(t);
    }
    char last[120] = "";
    int n = 0;
    for (const char *p = e ? e : s; n < 6 && (p = strstr(p, " in ")) != NULL;) {
        p += 4;
        size_t len = strcspn(p, " \n");
        char name[120];
        snprintf(name, sizeof name, "%.*s", (int)len, p);
        const char *rest = p + len;
        size_t line = strcspn(rest, "\n");
        bool ours = memmem(rest, line, ".c:", 3) != NULL;
        if (!ours || !strcmp(name, last)) continue; /* a function that calls itself counts once */
        snprintf(last, sizeof last, "%s", name);
        size_t at = strlen(frames);
        snprintf(frames + at, sizeof frames - at, "%s%s", n++ ? " < " : "", name);
    }
    return format("%s\t%s\t%s", kind, what, frames);
}

/* The first refusal of the kind "bug" in a report, whose lines begin with the file, the stage and the kind. --one=only goes on
 * after an error of the source to find all reasons; what later stages say about that same file is then no fault of theirs. */
static const char *first_bug(const char *report) {
    char wrong[24] = "";
    for (const char *line = report, *next; *line; line = next) {
        const size_t n = strcspn(line, "\n"), file = strcspn(line, "\t\n");
        next = line + n + (line[n] == '\n');
        const bool same = file && file < sizeof wrong && strlen(wrong) == file && !memcmp(line, wrong, file);
        if (n > file && file < sizeof wrong && !strncmp(line + file, "\tcheck\tsource\t", 14)) snprintf(wrong, sizeof wrong, "%.*s", (int)file, line);
        const char *bug = memmem(line, n, "\tbug\t", 5);
        if (bug && !same) return bug;
    }
    return NULL;
}

static Outcome judge(const Run *run, int status, const Module *m) {
    Outcome o = {0};
    int n;
    char **names = names_in(run->dir, &n), *report = NULL;
    for (int i = 0; i < n && !report; i++)
        if (!strncmp(names[i], "san.", 4)) report = format("%s/%s", run->dir, names[i]);
    names_free(names, n);
    char *path = format("%s/log", run->dir);
    Text log = load(path), san = report ? load(report) : text_of("", 0);
    free(path);
    path = format("%s/one.tsv", run->dir);
    Text one = load(path);
    free(path);
    free(report);
    int missing = 0;
    for (int i = 0; i < m->count; i++) {
        if (!ends(m->files[i].name, ".swift")) continue;
        path = format("%s/%.*s.o", run->dir, (int)strlen(m->files[i].name) - 6, m->files[i].name);
        struct stat st;
        if (stat(path, &st) != 0 || !st.st_size) missing++;
        free(path);
    }
    o.written = !missing && WIFEXITED(status) && !WEXITSTATUS(status);
    const char *e;
    if (run->killed) o.text = report_signature(run->killed, san.p);
    else if (san.n) o.text = report_signature("sanitizer", san.p);
    else if (WIFSIGNALED(status)) o.text = format("signal\t%d\t", WTERMSIG(status));
    else if ((e = strstr(log.p, "the compiler crashed on this file")) || (e = strstr(log.p, "the compiler gave up on this file")))
        o.text = format("signal\t%.*s\t", (int)strcspn(e, "\n"), e);
    else if ((e = first_bug(one.p)) != NULL) {
        const char *b = e, *end = e + strcspn(e, "\n"), *text = end;
        while (b > one.p && b[-1] != '\t') b--;
        for (int tabs = 0; text > e && (tabs += text[-1] == '\t') < 1;) text--;
        char *t = plain(text, (size_t)(end - text));
        o.text = format("bug\t%.*s\t%s", (int)(e - b), b, t);
        free(t);
    } else if (missing) { /* `FALLBACK file reason` for each file without an object, and one of the reasons with ` at LINE:COLUMN` */
        int said = 0;
        bool placed = false;
        const char *first = NULL;
        for (e = log.p; (e = strstr(e, "FALLBACK\t")) != NULL; e += 9) {
            size_t len = strcspn(e, "\n");
            if (!first) first = e;
            said++;
            for (const char *c = e; (c = memmem(c, (size_t)(e + len - c), " at ", 4)) != NULL; c += 4) placed |= isdigit((unsigned char)c[4]);
        }
        if (said < missing) o.text = format("silent\tno object and no error, exit %d\t%.80s", WEXITSTATUS(status), log.p);
        else if (!placed) {
            size_t skip = strcspn(first + 9, "\t\n") + 9;
            char *t = plain(first + skip + 1, strcspn(first + skip + 1, "\n"));
            o.text = format("silent\tan error without a place\t%s", t);
            free(t);
        }
    } else if (WEXITSTATUS(status)) o.text = format("silent\texit %d with every object\t", WEXITSTATUS(status));
    free(log.p);
    free(san.p);
    free(one.p);
    return o;
}

static int by_line(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* The lines of a log in an order of their own: files may be reported in the order in which they were given. */
static char *sorted(const char *path) {
    Text t = load(path);
    char **line = need(malloc((t.n + 2) * sizeof *line)), *s = t.p;
    size_t n = 0;
    while (s && *s) line[n++] = strsep(&s, "\n");
    if (n) qsort(line, n, sizeof *line, by_line);
    char *r = need(malloc(t.n + n + 2)), *o = r;
    for (size_t i = 0; i < n; i++) o += sprintf(o, "%s\n", line[i]);
    *o = 0;
    free(line);
    free(t.p);
    return r;
}

static char *differs(const char *a, const char *b, const Module *m) {
    for (int i = 0; i < m->count; i++) {
        const char *name = m->files[i].name;
        if (!ends(name, ".swift")) continue;
        char *p = format("%s/%.*s.o", a, (int)strlen(name) - 6, name), *q = format("%s/%.*s.o", b, (int)strlen(name) - 6, name);
        Text x = load(p), y = load(q);
        bool same = x.n == y.n && !memcmp(x.p, y.p, x.n), one = !x.n != !y.n;
        free(p), free(q), free(x.p), free(y.p);
        if (!same) return need(strdup(one ? "other\ta file is written in one order only\t" : "other\tother bytes\t"));
    }
    char *p = format("%s/log", a), *q = format("%s/log", b), *x = sorted(p), *y = sorted(q), *r = NULL;
    if (strcmp(x, y)) {
        size_t k = 0;
        while (x[k] && x[k] == y[k]) k++;
        while (k && x[k - 1] != '\n') k--;
        char *s = plain(x + k, strlen(x + k)), *u = plain(y + k, strlen(y + k));
        const char *se = strstr(s, "error:"), *ue = strstr(u, "error:");
        r = format("other\tother messages\t%.120s | %.120s", se ? se : s, ue ? ue : u);
        free(s), free(u);
    }
    free(p), free(q), free(x), free(y);
    return r;
}

static Outcome wait_for(Run *run, const Module *m) {
    int status = 0;
    while (!finished(run, &status)) usleep(5000);
    Outcome o = judge(run, status, m);
    free(run->dir);
    run->dir = NULL;
    return o;
}

/* Runs a module to its end, with --same a second time. */
static Outcome try_module(const char *dir, const Module *m) {
    Run run;
    start(&run, dir, m, false);
    Outcome o = wait_for(&run, m);
    if (o.text || !opt.same) return o;
    char *first = format("%s.first", dir);
    put_aside(dir, first);
    start(&run, dir, m, true);
    Outcome p = wait_for(&run, m);
    if (p.text) o.text = p.text;
    else o.text = differs(first, dir, m);
    free(first);
    return o;
}

/* ---- making a finding small ---- */

static bool still(const char *dir, const Module *m, const char *want) {
    Outcome o = try_module(dir, m);
    bool same = o.text && !strcmp(o.text, want);
    free(o.text);
    return same;
}

/* Takes out pieces, from half of the text down to one word, as long as the signature stays. By lines first: a word alone
 * seldom leaves something that parses. */
static void reduce(const char *dir, Module *m, const char *want) {
    for (int i = m->count; i-- > 0 && m->count > 1;) {
        Module less = {.options = m->options ? need(strdup(m->options)) : NULL};
        for (int k = 0; k < m->count; k++) if (k != i) module_add(&less, m->files[k].name, text_of(m->files[k].text.p, m->files[k].text.n));
        if (still(dir, &less, want)) module_free(m), *m = less;
        else module_free(&less);
    }
    for (int round = 0; round < 3; round++) {
        size_t before = 0, after = 0;
        for (int i = 0; i < m->count; i++) {
            Text *t = &m->files[i].text;
            before += t->n;
            Words w = words_of(*t); /* whole items first, large ones before small ones */
            for (size_t k = 0; k < w.count;) {
                Span a;
                bool cut = false;
                if (w.w[k].line_start && item_at(*t, w, k, &a) && a.at == w.w[k].at.at) {
                    Text old = text_of(t->p, t->n);
                    splice(t, a, "", 0);
                    if (still(dir, m, want)) cut = true, free(old.p), free(w.w), w = words_of(*t);
                    else free(t->p), *t = old;
                }
                if (!cut) k++;
            }
            for (size_t size = w.count / 2; size; size /= 2) {
                for (size_t k = 0; k + size <= w.count;) {
                    Span a = {w.w[k].at.at, w.w[k + size - 1].at.at + w.w[k + size - 1].at.n - w.w[k].at.at};
                    Text old = text_of(t->p, t->n);
                    splice(t, a, "", 0);
                    if (still(dir, m, want)) free(old.p), free(w.w), w = words_of(*t);
                    else free(t->p), *t = old, k += size;
                }
            }
            free(w.w);
            after += t->n;
        }
        if (after == before) break;
    }
}

/* ---- the rounds ---- */

typedef struct { char *signature, *name; uint64_t times; } Finding;
static Finding *findings;
static int finding_count;

static void found(const char *signature, const char *name, const char *origin, const Module *m) {
    for (int i = 0; i < finding_count; i++)
        if (!strcmp(findings[i].signature, signature)) { findings[i].times++; return; }
    findings = need(realloc(findings, (size_t)(finding_count + 1) * sizeof *findings));
    findings[finding_count++] = (Finding){need(strdup(signature)), need(strdup(name)), 1};
    printf("FAULT\t%s\t%s\t%s\n", name, origin, signature);
    fflush(stdout);
    char *dir = format("%s/keep/%s", opt.work, name);
    mkdir(dir, 0755);
    clear(dir);
    for (int i = 0; i < m->count; i++) {
        char *p = format("%s/%s", dir, m->files[i].name);
        store(p, m->files[i].text);
        free(p);
    }
    free(dir);
}

typedef struct { Run run; Module m; char *name; const char *origin; bool busy, second, error; char *dir[2]; } Slot;

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--")) { opt.more = argv + i + 1; opt.more_count = argc - i - 1; break; }
        if (!strcmp(a, "--same")) { opt.same = true; continue; }
        if (!strcmp(a, "--whole")) { opt.whole = true; continue; }
        if (!strcmp(a, "--reduce")) { opt.reduce = true; continue; }
        if (i + 1 >= argc) die("%s needs a value", a);
        const char *v = argv[++i];
        if (!strcmp(a, "--rapidc")) opt.rapidc = v;
        else if (!strcmp(a, "--corpus")) opt.corpus = v;
        else if (!strcmp(a, "--cases")) opt.cases = v;
        else if (!strcmp(a, "--work")) opt.work = v;
        else if (!strcmp(a, "--seed")) opt.seed = strtoull(v, NULL, 10);
        else if (!strcmp(a, "--count")) opt.count = strtoull(v, NULL, 10);
        else if (!strcmp(a, "--jobs")) opt.jobs = atoi(v);
        else if (!strcmp(a, "--seconds")) opt.seconds = atof(v);
        else if (!strcmp(a, "--megabytes")) opt.megabytes = (unsigned)atoi(v);
        else if (!strcmp(a, "--all-megabytes")) opt.all_megabytes = (unsigned)atoi(v);
        else die("unknown option %s", a);
    }
    if (!opt.rapidc || !opt.work || !opt.corpus == !opt.cases || opt.jobs < 1) die("wrong arguments, see the top of tests/fuzz.c");
    if (!opt.megabytes || opt.all_megabytes < opt.megabytes) die("one compiler may take more than all together");
    if ((unsigned)opt.jobs > opt.all_megabytes / opt.megabytes) opt.jobs = (int)(opt.all_megabytes / opt.megabytes);
    opt.rapidc = need(realpath(opt.rapidc, NULL));
    guard_start();
    mkdir(opt.work, 0755);
    char *keep = format("%s/keep", opt.work);
    mkdir(keep, 0755);
    char **case_name = NULL;
    int cases = 0;
    if (opt.corpus) {
        load_corpus();
        if (opt.whole) opt.seed = 0, opt.count = (uint64_t)corpus_count;
    } else {
        case_name = names_in(opt.cases, &cases);
        opt.seed = 0, opt.count = (uint64_t)cases;
    }
    Slot *slot = need(calloc((size_t)opt.jobs, sizeof *slot));
    for (int s = 0; s < opt.jobs; s++) slot[s].dir[0] = format("%s/w%d", opt.work, s), slot[s].dir[1] = format("%s/w%d.first", opt.work, s);
    uint64_t next_seed = opt.seed, end = opt.seed + opt.count, runs = 0, written = 0, faults = 0;
    double longest = 0;
    uint64_t largest = 0;
    char *longest_name = need(strdup("-")), *largest_name = need(strdup("-"));
    for (int busy = 1; busy;) {
        busy = 0;
        for (int s = 0; s < opt.jobs; s++) {
            Slot *w = &slot[s];
            if (!w->busy && next_seed < end) {
                uint64_t seed = next_seed++;
                if (opt.cases) {
                    if (!ends(case_name[seed], ".swift")) continue;
                    char *p = format("%s/%s", opt.cases, case_name[seed]);
                    Text t = load(p);
                    w->m = split_case(t, &w->error);
                    free(p), free(t.p);
                    w->name = format("%.*s", (int)strlen(case_name[seed]) - 6, case_name[seed]);
                    w->origin = "";
                } else w->m = input_of(seed, &w->origin), w->name = format("%llu", (unsigned long long)seed);
                start(&w->run, w->dir[0], &w->m, false);
                w->busy = true, w->second = false;
            }
            if (!w->busy) continue;
            busy++;
            int status = 0;
            if (!finished(&w->run, &status)) continue;
            Outcome o = judge(&w->run, status, &w->m);
            if (w->run.used > longest) longest = w->run.used, free(longest_name), longest_name = need(strdup(w->name));
            if (w->run.most > largest) largest = w->run.most, free(largest_name), largest_name = need(strdup(w->name));
            free(w->run.dir);
            if (!o.text && opt.same && !w->second) {
                w->second = true;
                put_aside(w->dir[0], w->dir[1]);
                start(&w->run, w->dir[0], &w->m, true);
                continue;
            }
            if (!o.text && w->second) o.text = differs(w->dir[1], w->dir[0], &w->m);
            if (!o.text && opt.cases && w->error == o.written) o.text = format("expected\t%s\t%s", w->error ? "an error, it was written" : "to be written, it was not", w->name);
            runs++, written += o.written;
            if (o.text) faults++, found(o.text, w->name, w->origin, &w->m);
            free(o.text);
            module_free(&w->m);
            free(w->name);
            w->busy = false;
        }
        usleep(3000);
    }
    for (int i = 0; i < finding_count; i++) {
        const Finding *f = &findings[i];
        if (opt.reduce && opt.corpus) {
            Module m = input_of(strtoull(f->name, NULL, 10), NULL);
            char *dir = format("%s/r", opt.work);
            if (still(dir, &m, f->signature)) reduce(dir, &m, f->signature);
            char *small = format("%s/keep/%s.small", opt.work, f->name);
            Text all = text_of("", 0);
            for (int k = 0; k < m.count; k++) {
                char *head = format("//// %s\n", m.files[k].name);
                splice(&all, (Span){all.n, 0}, head, strlen(head));
                splice(&all, (Span){all.n, 0}, m.files[k].text.p, m.files[k].text.n);
                splice(&all, (Span){all.n, 0}, "\n", 1);
                free(head);
            }
            store(small, all);
            printf("SMALL\t%s\t%zu bytes\n", f->name, all.n);
            free(small), free(all.p), free(dir);
            module_free(&m);
        }
        printf("TIMES\t%llu\t%s\t%s\n", (unsigned long long)f->times, f->name, f->signature);
    }
    printf("FUZZ inputs=%llu written=%llu faults=%llu kinds=%d longest=%.1fs(%s) largest=%lluMB(%s)\n", (unsigned long long)runs,
           (unsigned long long)written, (unsigned long long)faults, finding_count, longest, longest_name, (unsigned long long)(largest >> 20), largest_name);
    return faults != 0;
}
