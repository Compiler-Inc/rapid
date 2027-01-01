/*
 * sil_to_ir_test.c: tests tools/sil_to_ir.c, which is part of this program so that no process has to be started.
 *
 *     sil_to_ir_test [--write] DIR [FILE.sil ...] [FILE.ir ...]
 *
 * DIR is this folder. forms.sil is stock output that converts as a whole; refused.sil is written by hand, one function
 * for each kind of reason. Both must give exactly the text next to them; --write replaces that text, for a look at the
 * difference. FILE.sil: one more case like refused.sil, with FILE.ir and its report next to it. FILE.ir: output for other
 * files, which only goes through the checks below.
 *
 * The checks need no parser of the text form and no types: values are numbered without gaps and stand behind their
 * definition; blocks exist and get as many arguments as they have parameters; `return` has one value for each direct
 * result; every instruction is in ir_ops.def; no name of a type is short.
 *
 * To make forms.sil anew from forms.swift, see the first lines of sil_to_ir.c; functions that are refused were taken out.
 */
#define main sil_to_ir_main
#include "../../../../tools/sil_to_ir.c"
#undef main

typedef struct Check {
    Arena arena;
    Map ops;
    const char *path;
    StrView symbol;
    ONE_VEC(uint32_t) params;       /* by block; 1 + number */
    ONE_VEC(uint32_t) wanted_block, wanted_count;
    uint32_t next, results, line, errors, funcs;
} Check;

static void wrong(Check *c, const char *what, StrView at) {
    if (c->errors++ < 20)
        fprintf(stderr, "%s:%u: %s: %.*s\n   in %.*s\n", c->path, c->line, what, (int)(at.len < 120 ? at.len : 120), at.ptr,
                (int)c->symbol.len, c->symbol.ptr);
}

/* The end of a string or symbol that starts at `p`, or `p` itself. */
static const char *behind_quiet(const char *p, const char *end) {
    if (*p == '"') return behind_match(p, end);
    if (*p != '@') return p;
    if (end - p > 1 && p[1] == '"') return behind_match(p + 1, end);
    if (end - p > 2 && p[1] == '$' && p[2] == 's') while (p < end && is_word_char(*p)) p++;
    return p;
}

/* Swift.Int, M.Box.Part, $0_0.[Swift.Sequence]Element: a word that starts with a capital belongs to a dot. */
static void check_names(Check *c, StrView text) {
    const char *end = text.ptr + text.len;
    for (const char *p = text.ptr; p < end;) {
        const char *q = behind_quiet(p, end);
        if (q > p) { p = q; continue; }
        if (!is_word_char(*p)) { p++; continue; }
        while (q < end && is_word_char(*q)) q++;
        bool qualified = (p > text.ptr && p[-1] == '@' && (end - q < 3 || *q != '(')) || (p > text.ptr && strchr(".]#", p[-1])) || (q < end && (*q == '.' || *q == ':'));
        if ((unsigned char)*p >= 0x80) wrong(c, "letter of SIL", sv_range(p, end));
        if (isupper((unsigned char)*p) && !qualified && !in_list("Any AnyObject Pack", sv_range(p, q))) wrong(c, "short name", sv_range(p, end));
        p = q;
    }
}

/* Values in an operand list; returns how many commas separate them. */
static void check_values(Check *c, StrView text) {
    const char *end = text.ptr + text.len;
    for (const char *p = text.ptr; p < end; p++) {
        const char *q = behind_quiet(p, end);
        if (q > p) { p = q - 1; continue; }
        if (*p == '%' && p + 1 < end && isdigit((unsigned char)p[1]) && strtoul(p + 1, NULL, 10) >= c->next)
            wrong(c, "value without definition", sv_range(p, end));
    }
}

static uint32_t count_items(StrView in_brackets) {   /* what stands between them, by commas on the first level */
    const char *p = in_brackets.ptr, *end = p + in_brackets.len;
    if (!sv_trim(in_brackets).len) return 0;
    uint32_t n = 1;
    while (p < end) {
        if (strchr("([{<\"", *p)) { p = behind_match(p, end); continue; }
        n += *p++ == ',';
    }
    return n;
}

static void define_next(Check *c, const char *p, StrView line) {
    if (strtoul(p + 1, NULL, 10) != c->next) wrong(c, "number of a value", line);
    c->next++;
}

static void check_targets(Check *c, StrView text) {   /* bb1, bb2(%3, %4) */
    const char *end = text.ptr + text.len;
    for (const char *p = text.ptr; p < end;) {
        const char *q = behind_quiet(p, end);
        if (q > p) { p = q; continue; }
        if (!is_word_char(*p)) { p++; continue; }
        while (q < end && is_word_char(*q)) q++;
        bool block = q - p > 2 && p[0] == 'b' && p[1] == 'b' && isdigit((unsigned char)p[2]) && (p == text.ptr || p[-1] != '.');
        if (block) {
            *ONE_PUSH(&c->arena, &c->wanted_block) = (uint32_t)strtoul(p + 2, NULL, 10);
            bool args = q < end && *q == '(';
            const char *close = args ? behind_match(q, end) : q;
            *ONE_PUSH(&c->arena, &c->wanted_count) = args ? count_items(sv_range(q + 1, close - 1)) : UINT32_MAX;
            q = close;
        }
        p = q;
    }
}

static void check_block(Check *c, StrView line) {
    const char *end = line.ptr + line.len, *open = memchr(line.ptr, '(', line.len);
    uint32_t block = (uint32_t)strtoul(line.ptr + 2, NULL, 10), count = 0;
    if (open) {
        StrView inside = sv_range(open + 1, behind_match(open, end) - 1);
        count = count_items(inside);
        for (const char *p = inside.ptr; p < inside.ptr + inside.len; p++)
            if (*p == '%') define_next(c, p, line);
    }
    while (c->params.count <= block) ONE_PUSH(&c->arena, &c->params);
    if (c->params.items[block]) wrong(c, "block twice", line);
    c->params.items[block] = 1 + count;
}

static void check_instruction(Check *c, StrView line) {
    const char *end = line.ptr + line.len, *p = line.ptr;
    uint32_t defined = 0;
    const char *equals = NULL;
    if (*p == '%' || *p == '(')
        for (const char *q = p; q + 2 < end && !equals; q++) if (memcmp(q, " = ", 3) == 0) equals = q;
    const char *op = equals ? equals + 3 : p, *op_end = op;
    while (op_end < end && is_word_char(*op_end)) op_end++;
    StrView name = sv_range(op, op_end), rest = sv_range(op_end, end);
    if (!map_get(&c->ops, name)) wrong(c, "no such instruction", line);
    check_values(c, rest);
    for (; equals && p < equals; p++) if (*p == '%') define_next(c, p, line), defined++;
    if (equals && !defined) wrong(c, "no result", line);
    if (sv_eq_cstr(name, "return") && count_items(rest) != c->results) wrong(c, "results", line);
    if (!in_list("apply begin_apply class_method witness_method function_ref keypath", name)) check_targets(c, rest);
}

/* Direct results of the signature in `sil .. @x : $<..> (..) -> ..`. */
static uint32_t results_of(StrView head) {
    const char *end = head.ptr + head.len, *arrow = NULL;
    for (const char *p = head.ptr; p + 4 < end;) {
        if (!arrow && memcmp(p, " -> ", 4) == 0) arrow = p + 4;
        p = strchr("([{<\"", *p) ? behind_match(p, end) : p + 1;
    }
    if (!arrow) return 0;
    StrView all = sv_trim(sv_range(arrow, end));
    if (all.len && *all.ptr == '(') all = sv_range(all.ptr + 1, behind_match(all.ptr, end) - 1);
    uint32_t n = 0;
    const char *from = all.ptr, *stop = all.ptr + all.len;
    for (const char *p = from; p <= stop; p++) {
        if (p < stop && *p != ',') {
            if (strchr("([{<\"", *p)) p = behind_match(p, stop) - 1;
            continue;
        }
        StrView one = sv_trim(sv_range(from, p));
        if (sv_starts_with_cstr(one, "@sil_sending ")) one = sv_range(one.ptr + 13, p);
        bool indirect = sv_starts_with_cstr(one, "@out ") || sv_starts_with_cstr(one, "@pack_out ")
            || sv_starts_with_cstr(one, "@error") || sv_starts_with_cstr(one, "@yields ");
        n += one.len && !indirect;
        from = p + 1;
    }
    return n;
}

static void begin_function(Check *c, StrView line) {
    const char *at = memchr(line.ptr, '@', line.len), *end = line.ptr + line.len;
    const char *space_at = at ? memchr(at, ' ', (size_t)(end - at)) : NULL;
    c->symbol = space_at ? sv_range(at, space_at) : line;
    c->results = results_of(sv_make(line.ptr, line.len - 2));
    c->next = c->params.count = c->wanted_block.count = c->wanted_count.count = 0;
    c->params.items = NULL;
    c->params.cap = 0;
    c->funcs++;
}

static void end_function(Check *c) {
    for (uint32_t i = 0; i < c->wanted_block.count; i++) {
        uint32_t block = c->wanted_block.items[i], count = c->wanted_count.items[i];
        uint32_t has = block < c->params.count ? c->params.items[block] : 0;
        if (!has) wrong(c, "block does not exist", c->symbol);
        else if (count != UINT32_MAX && has != 1 + count) wrong(c, "number of arguments", c->symbol);
    }
}

static void check_text(Check *c, const char *path, StrView text) {
    c->path = path;
    c->line = 0;
    bool inside = false;
    StrView line;
    for (Lines l = {text.ptr, text.ptr + text.len}; next_line(&l, &line);) {
        c->line++;
        bool head = sv_starts_with_cstr(line, "sil ") || sv_starts_with_cstr(line, "sil_global ");
        if (head || inside) check_names(c, line);
        if (head && line.ptr[line.len - 1] == '{') inside = true, begin_function(c, line);
        else if (inside && sv_eq_cstr(line, "}")) inside = false, end_function(c);
        else if (inside && sv_starts_with_cstr(line, "bb")) check_block(c, line);
        else if (inside) check_instruction(c, sv_trim(line));
    }
    if (inside) wrong(c, "end of the text in a function", c->symbol);
}

static char *in_dir(Arena *a, const char *dir, const char *name) { return one_printf(a, "%s/%s", dir, name); }

/* Converts <at>/<name>.sil and compares text and, if `reasons`, the first part of the report. */
static bool run_case(Check *c, const char *dir, const char *at, const char *name, bool reasons, bool write) {
    Arena *a = &c->arena;
    Program pg;
    memset(&pg, 0, sizeof pg);
    arena_init(&pg.arena, 1u << 16);
    pg.module = sv_from_cstr("M");
    read_tables(&pg);
    read_names(&pg, in_dir(a, dir, "sdk.names"));
    StrView sil = read_file(a, in_dir(a, at, one_printf(a, "%s.sil", name)));
    OneText out = {a, NULL, 0, 0};
    const char *short_path = one_printf(a, "%s.sil", name);
    convert_file(&pg, short_path, sil, &out);
    if (reasons) {
        FILE *f = tmpfile();
        if (!f) die("temporary file", strerror(errno));
        report(&pg, f);
        long size = ftell(f);
        char *text = arena_alloc(a, (size_t)size + 1, 1);
        rewind(f);
        if (fread(text, 1, (size_t)size, f) != (size_t)size) die("temporary file", "cannot be read");
        fclose(f);
        put(&out, sv_from_cstr("\n// ---- report ----\n"));
        put(&out, sv_make(text, (uint32_t)size));
    }
    const char *path = in_dir(a, at, one_printf(a, "%s.ir", name));
    bool same = true;
    if (write) {
        FILE *f = fopen(path, "wb");
        if (!f || fwrite(out.items, 1, out.count, f) != out.count || fclose(f) != 0) die(path, strerror(errno));
    } else {
        same = sv_eq(read_file(a, path), sv_make(out.items, out.count));
        if (!same) fprintf(stderr, "%s: not what %s.sil gives now\n", path, name);
    }
    check_text(c, path, sv_make(out.items, out.count));
    if (!reasons && pg.converted != pg.funcs) {
        fprintf(stderr, "%s: %u of %u functions converted\n", short_path, pg.converted, pg.funcs);
        same = false;
    }
    arena_free(&pg.arena);
    return same;
}

static void known_ops(Check *c) {
    static const char *const names[] = {
#define IR_OP(ID, name, operands, results, attributes, flags) #name,
#include "ir_ops.def"
    };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) map_put(&c->arena, &c->ops, sv_from_cstr(names[i]), c);
}

int main(int argc, char **argv) {
    int first = 1;
    bool write = first < argc && !strcmp(argv[first], "--write");
    first += write;
    if (first >= argc) die("usage", "sil_to_ir_test [--write] DIR [FILE.ir ...]");
    Check c;
    memset(&c, 0, sizeof c);
    arena_init(&c.arena, 1u << 20);
    known_ops(&c);
    const char *dir = argv[first];
    bool good = run_case(&c, dir, dir, "forms", false, write);
    good &= run_case(&c, dir, dir, "refused", true, write);
    for (int i = first + 1; i < argc; i++) {
        const char *slash = strrchr(argv[i], '/'), *name = slash ? slash + 1 : argv[i];
        StrView stem = sv_from_cstr(name);
        if (sv_ends_with(stem, ".sil"))
            good &= run_case(&c, dir, slash ? one_printf(&c.arena, "%.*s", (int)(slash - argv[i]), argv[i]) : ".",
                             one_printf(&c.arena, "%.*s", (int)stem.len - 4, stem.ptr), true, write);
        else check_text(&c, argv[i], read_file(&c.arena, argv[i]));
    }
    good &= c.errors == 0;
    printf("sil_to_ir: %u functions checked, %u errors, %s\n", c.funcs, c.errors, good ? "ok" : "FAILED");
    arena_free(&c.arena);
    return good ? 0 : 1;
}
