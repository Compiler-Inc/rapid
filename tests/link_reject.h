/* Programs that are wrong, with `expect errors` in `options`. Part of link_diff.c, not a module.
 *
 * Stock has to reject the case. expected.txt holds one line for each line of the source on which it reports an error:
 * `Subject.swift:3: error: ...`. A file with such a line is right ("compiled" in the tables) if ours refuses it as an
 * error of the program, on lines of stock only; refused if it stops for another reason or reports another line; and
 * wrong if it writes an object. A file without one is no subject. */

/* `path:line:column: error: text` gives its line, 0 for any other text. `name` is then the file without its folder. */
static int error_place(Arena *a, const char *line, const char **name, const char **message) {
    const char *mark = strstr(line, ": error: "), *start = line, *colon;
    if (!mark || !(colon = strstr(line, ".swift:")) || colon > mark) return 0;
    colon += 6;
    for (const char *p = line; p < colon; p++) if (*p == '/') start = p + 1;
    *name = text_n(a, start, (size_t)(colon - start));
    *message = mark + 2;
    return atoi(colon + 1);
}

/* The lines of expected.txt from what the stock compiler printed. */
static char *rejected_lines(Arena *a, char *log) {
    Buffer b = {0};
    put(&b, "");
    for (char *line = log, *end; *line; line = end) {
        const char *name, *message;
        end = line + strcspn(line, "\n");
        if (*end) *end++ = 0;
        const int at = error_place(a, line, &name, &message);
        if (!at) continue;
        const char *place = text(a, "%s:%d: ", name, at);
        bool known = false;
        for (const char *p = b.data; p && b.len && (p = strstr(p, place)) != NULL && !known; p++) known = p == b.data || p[-1] == '\n';
        if (!known) put(&b, text(a, "%s%s\n", place, message));
    }
    return finish(a, &b);
}

/* What ours did with file `i`. */
static void judge_rejected(Case *c, int i) {
    Arena *a = &c->arena;
    const char *base = strrchr(c->source[i], '/') + 1;
    const size_t n = strlen(base);
    int lines[MAX_FILES * 4], count = 0, other = 0, same = 0;
    for (const char *p = c->expected.out; *p; p += strcspn(p, "\n"), p += *p == '\n')
        if (!strncmp(p, base, n) && p[n] == ':' && count < MAX_FILES * 4) lines[count++] = atoi(p + n + 1);
    c->no_subject[i] = count == 0;
    if (!count) return;
    if (c->state[i] == COMPILED) {
        c->state[i] = WRONG;
        c->ours[i] = NULL;
        add_problem(c, &c->errors, c->stem[i], "accepted", text(a, "\"stock has an error on line %d\"", lines[0]));
        return;
    }
    if (c->state[i] != REFUSED) return;
    for (int k = 0; k < c->error_count[i]; k++) {
        bool found = false;
        for (int l = 0; l < count; l++) found |= lines[l] == c->error_line[i][k];
        if (found) same++;
        else if (!other) other = c->error_line[i][k];
    }
    if (same && !other) {
        c->state[i] = COMPILED;
        c->refusal[i] = NULL;
        c->refused--;
        c->native++;
    } else if (other) {
        c->refusal[i] = text(a, "rejected on line %d, stock on line %d", other, lines[0]);
    } else {
        c->refusal[i] = text(a, "wrong program, refused for another reason: %s", c->refusal[i]);
    }
}
