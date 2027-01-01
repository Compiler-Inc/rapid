/* driver_args.c: see the header. The rules for quotes, escapes and comments were measured at the stock driver. */
#include "driver_args.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

bool sl_push(StrList *sl, const char *s) {
    if (!s || sl->count >= SIZE_MAX / sizeof(*sl->items) - 1) return false;
    if (sl->count + 1 >= sl->cap) {
        if (sl->cap > SIZE_MAX / sizeof(*sl->items) / 2) return false;
        size_t ncap = sl->cap ? sl->cap * 2 : 16;
        char **items = realloc(sl->items, ncap * sizeof(*items));
        if (!items) return false;
        sl->items = items;
        sl->cap = ncap;
    }
    char *copy = strdup(s);
    if (!copy) return false;
    sl->items[sl->count++] = copy;
    sl->items[sl->count] = NULL;
    return true;
}

void sl_free(StrList *sl) {
    for (size_t i = 0; i < sl->count; i++) free(sl->items[i]);
    free(sl->items);
    memset(sl, 0, sizeof(*sl));
}

/* The files that are being read, from the innermost out. */
typedef struct Reading {
    dev_t device;
    ino_t number;
    const struct Reading *outer;
} Reading;

typedef struct {
    StrList *out, *files;
    void (*warn)(void *to, const char *text);
    void *to;
    char *err;
    size_t cap;
} Expansion;

static bool fail(char *err, size_t cap, const char *path, const char *what) {
    if (err && cap) snprintf(err, cap, "%s%s%s", what, path ? ": " : "", path ? path : "");
    return false;
}

/* The text of a regular file with a 0 behind it, or NULL and errno. */
static char *read_text(const char *path, struct stat *st, size_t *length) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *text = NULL;
    if (fstat(fileno(f), st)) goto out;
    if (!S_ISREG(st->st_mode)) {
        errno = S_ISDIR(st->st_mode) ? EISDIR : EINVAL;
        goto out;
    }
    text = malloc((size_t)st->st_size + 1);
    if (!text) goto out;
    *length = fread(text, 1, (size_t)st->st_size, f);
    text[*length] = 0;
out:
    fclose(f);
    return text;
}

static bool expand_word(Expansion *x, const char *word, const Reading *in);

static bool is_blank(char c) { return c == ' ' || c == '\t' || c == '\v' || c == '\f' || c == '\r'; }

/* Words of one line, written over it: the read end is never behind the write end. */
static bool expand_line(Expansion *x, char *s, const Reading *in) {
    if (s[0] == '/' && s[1] == '/') return true; /* a comment starts a line, and nothing else does */
    while (*s) {
        while (is_blank(*s)) s++;
        char *start = s, *out = s, quote = 0;
        for (; *s && (quote || !is_blank(*s)); s++) {
            if (*s == '\\') {
                if (!*++s) break;
                *out++ = *s;
            } else if (quote ? *s == quote : *s == '"' || *s == '\'') {
                quote = quote ? 0 : *s;
            } else *out++ = *s;
        }
        const bool more = *s != 0;
        const bool any = out > start; /* "" is no word */
        *out = 0;
        if (any && !expand_word(x, start, in)) return false;
        if (!more) return true;
        s++;
    }
    return true;
}

static bool expand_file(Expansion *x, const char *path, char *text, const Reading *in) {
    if (!sl_push(x->files, path)) return fail(x->err, x->cap, NULL, "out of memory expanding arguments");
    char *rest = text, *line;
    while ((line = strsep(&rest, "\n")) != NULL)
        if (!expand_line(x, line, in)) return false;
    return true;
}

static bool expand_word(Expansion *x, const char *word, const Reading *in) {
    if (word[0] == '@' && word[1]) {
        struct stat st;
        size_t length = 0;
        char *text = read_text(word + 1, &st, &length);
        for (const Reading *r = in; text && r; r = r->outer) {
            if (r->device != st.st_dev || r->number != st.st_ino) continue;
            char message[PATH_MAX * 2 + 64], cwd[PATH_MAX];
            const bool relative = word[1] != '/' && getcwd(cwd, sizeof(cwd));
            snprintf(message, sizeof(message), "recursive expansion of: '%s%s%s'", relative ? cwd : "", relative ? "/" : "",
                     word + 1);
            x->warn(x->to, message);
            free(text);
            return true;
        }
        if (text) {
            const Reading here = {st.st_dev, st.st_ino, in};
            bool ok = strlen(text) == length || fail(x->err, x->cap, word + 1, "NUL byte in argument file");
            ok = ok && expand_file(x, word + 1, text, &here);
            free(text);
            return ok;
        }
    }
    return sl_push(x->out, word) || fail(x->err, x->cap, NULL, "out of memory expanding arguments");
}

bool driver_expand_args(int argc, char *const *argv, StrList *args, StrList *files,
                        void (*warn)(void *to, const char *text), void *to, char *err, size_t cap) {
    Expansion x = {args, files, warn, to, err, cap};
    for (int i = 0; i < argc; i++) {
        if (i ? !expand_word(&x, argv[i], NULL) : !sl_push(args, argv[0]))
            return fail(NULL, 0, NULL, "");
    }
    return true;
}

bool driver_read_list(const char *path, StrList *to, char *err, size_t cap) {
    struct stat st;
    size_t length = 0;
    char *text = read_text(path, &st, &length);
    if (!text) return fail(err, cap, path, strerror(errno));
    bool ok = strlen(text) == length || fail(err, cap, path, "NUL byte in argument file");
    char *rest = text, *line;
    while (ok && (line = strsep(&rest, "\n")) != NULL) {
        size_t n = strlen(line);
        if (n && line[n - 1] == '\r') line[--n] = 0;
        if (n && !sl_push(to, line)) ok = fail(err, cap, path, "out of memory reading arguments");
    }
    free(text);
    return ok;
}
