/*
 * random.c: makes programs by chance, each twice: as a typed tree for test_paths and as source for the stock compiler.
 *
 *     random <first seed> <functions> <out.tt> <out.swift>
 *
 * Every function gets an Obj and may throw. Its statements call what ../prelude.swift and h.swift declare.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Text ---- */

typedef struct Text { char *ptr; size_t len, cap; } Text;

static void add(Text *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void add(Text *t, const char *fmt, ...) {
    va_list args, again;
    va_start(args, fmt);
    va_copy(again, args);
    size_t need = (size_t)vsnprintf(NULL, 0, fmt, args) + 1;
    if (t->len + need > t->cap) {
        t->cap = 2 * (t->len + need);
        t->ptr = realloc(t->ptr, t->cap);
        if (!t->ptr) abort();
    }
    vsnprintf(t->ptr + t->len, need, fmt, again);
    t->len += need - 1;
    va_end(args);
    va_end(again);
}

static uint64_t state;
static uint32_t pick(uint32_t n) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return (uint32_t)((state >> 20) % n);
}

/* ---- Types ---- */

typedef enum Ty { OBJ, SUB, INT, PLAIN, SHAPE, MAYBE, MAYBE_SHAPE, TREE, PAIR, MIXED, ANY, EITHER, BAD, ERROR, BOTH, ELEM, EITHER_T, PAIR_T, TY_COUNT } Ty;
static const struct { const char *tt, *swift, *make; } types[TY_COUNT] = {
    [OBJ] = {"H.Obj", "Obj", "make"}, [SUB] = {"H.Sub", "Sub", NULL}, [INT] = {"Swift.Int", "Int", "makeInt"},
    [PLAIN] = {"H.Plain", "Plain", "makePlain"}, [SHAPE] = {"H.Shape", "Shape", "makeShape"},
    [MAYBE] = {"Swift.Optional<H.Obj>", "Obj?", "makeMaybe"},
    [MAYBE_SHAPE] = {"Swift.Optional<H.Shape>", "Shape?", "makeMaybeShape"},
    [TREE] = {"H.Tree", "Tree", "makeTree"}, [PAIR] = {"(H.Shape, H.Shape)", "(Shape, Shape)", "makePair"},
    [MIXED] = {"(Swift.Optional<H.Shape>, H.Plain)", "(Shape?, Plain)", "makeMixed"},
    [ANY] = {"Any", "Any", "makeAny"},
    [EITHER] = {"H.Either<Swift.Optional<H.Obj>, (H.Shape, H.Obj)>", "Either<Obj?, (Shape, Obj)>", "makeNest"},
    [BAD] = {"H.Bad", "Bad", "makeBad"}, [ERROR] = {"any Swift.Error", "any Error", NULL},
    [BOTH] = {"(H.Obj, H.Obj)", "(Obj, Obj)", NULL},
    [ELEM] = {"$0_0", "T", NULL}, [EITHER_T] = {"H.Either<$0_0, H.Obj>", "Either<T, Obj>", "makeEither"},
    [PAIR_T] = {"(H.Either<$0_0, H.Obj>, H.Either<$0_0, H.Obj>)", "(Either<T, Obj>, Either<T, Obj>)", "pairOf"},
};
/* The parts of a tuple type, or of the values of a case. */
typedef struct Case { const char *tt, *swift; uint32_t count; Ty parts[3]; } Case;
static const Case shape_cases[] = {{"H.Shape.empty", "empty", 0, {0}}, {"H.Shape.one", "one", 1, {OBJ}},
    {"H.Shape.two", "two", 2, {OBJ, OBJ}}, {"H.Shape.num", "num", 1, {INT}}};
static const Case plain_cases[] = {{"H.Plain.red", "red", 0, {0}}, {"H.Plain.green", "green", 0, {0}}, {"H.Plain.blue", "blue", 0, {0}}};
static const Case maybe_cases[] = {{"Swift.Optional.none", "none", 0, {0}}, {"Swift.Optional.some", "some", 1, {OBJ}}};
static const Case maybe_shape_cases[] = {{"Swift.Optional.none", "none", 0, {0}}, {"Swift.Optional.some", "some", 1, {SHAPE}}};
static const Case tree_cases[] = {{"H.Tree.leaf", "leaf", 0, {0}}, {"H.Tree.node", "node", 3, {TREE, OBJ, TREE}}};
static const Case either_cases[] = {{"H.Either.left", "left", 1, {MAYBE}}, {"H.Either.right", "right", 1, {0}}};
static const Case either_t_cases[] = {{"H.Either.left", "left", 1, {ELEM}}, {"H.Either.right", "right", 1, {OBJ}}};
static const Case bad_cases[] = {{"H.Bad.small", "small", 0, {0}}, {"H.Bad.large", "large", 1, {OBJ}}};

/* ---- Patterns ---- */

typedef enum Kind { P_ANY, P_VAR, P_CASE, P_TUPLE, P_KEY, P_IS } Kind;
typedef struct Pat Pat;
struct Pat {
    Kind kind;
    Ty ty, to;                   /* to: of a cast */
    const Case *of;
    bool bare;                   /* a case without its values */
    bool is_var;
    uint32_t name;
    Pat *subs[3];
    uint32_t count;
};
typedef struct Var { uint32_t name; Ty ty; bool is_var; uint32_t version; } Var;
typedef struct Vars { Var items[64]; uint32_t count; } Vars;

static bool with_keys, with_casts, simple, generic, loops;

static Pat *new_pat(Kind kind, Ty ty) {
    Pat *p = calloc(1, sizeof *p);
    if (!p) abort();
    p->kind = kind;
    p->ty = ty;
    return p;
}

static Pat *random_pat(Ty ty, uint32_t depth);

static Pat *case_pat(Ty ty, const Case *cases, uint32_t count, uint32_t depth) {
    Pat *p = new_pat(P_CASE, ty);
    p->of = &cases[pick(count)];
    if (ty == EITHER && p->of == &either_cases[1]) {
        p->count = 1;
        if (pick(4) == 0) { p->count = 0; p->bare = true; return p; }
        Pat *both = new_pat(P_TUPLE, PAIR);                  /* (Shape, Obj) */
        both->to = EITHER;
        both->count = 2;
        both->subs[0] = random_pat(SHAPE, depth + 1);
        both->subs[1] = random_pat(OBJ, depth + 1);
        p->subs[0] = both;
        return p;
    }
    p->bare = p->of->count && pick(5) == 0;
    if (p->bare) return p;
    p->count = p->of->count;
    if (ty == SHAPE && p->of == &shape_cases[2] && pick(6) == 0) {
        p->count = 1;
        p->subs[0] = new_pat(P_VAR, BOTH);
        return p;
    }
    for (uint32_t i = 0; i < p->count; i++) p->subs[i] = random_pat(p->of->parts[i], depth + 1);
    return p;
}

static Pat *cast_pat(Ty ty) {
    static const Ty from_any[] = {OBJ, SHAPE, INT, SHAPE, SUB};
    Pat *p = new_pat(P_IS, ty);
    p->to = ty == ANY ? from_any[pick(5)] : ty == ERROR ? BAD : SUB;
    if (pick(3) == 0) return p;
    p->count = 1;
    p->subs[0] = (p->to == SHAPE || p->to == BAD) && pick(3) ? case_pat(p->to, p->to == SHAPE ? shape_cases : bad_cases, p->to == SHAPE ? 4 : 2, 3)
                                                 : new_pat(P_VAR, p->to);
    return p;
}

static Pat *random_pat(Ty ty, uint32_t depth) {
    uint32_t n = pick(8);
    if (n < 1 + (depth > 1)) return new_pat(P_ANY, ty);
    if (n < 3 + (depth > 1)) {
        Pat *p = new_pat(P_VAR, ty);
        p->is_var = ty == OBJ && pick(6) == 0;
        return p;
    }
    Pat *p;
    switch (ty) {
    case SHAPE: return case_pat(ty, shape_cases, 4, depth);
    case PLAIN: return case_pat(ty, plain_cases, 3, depth);
    case MAYBE: return case_pat(ty, maybe_cases, 2, depth);
    case MAYBE_SHAPE: return case_pat(ty, maybe_shape_cases, 2, depth);
    case TREE: return case_pat(ty, tree_cases, 2, depth);
    case EITHER: return case_pat(ty, either_cases, 2, depth);
    case BAD: return case_pat(ty, bad_cases, 2, depth);
    case EITHER_T: return case_pat(ty, either_t_cases, 2, depth);
    case PAIR: case MIXED: case PAIR_T:
        p = new_pat(P_TUPLE, ty);
        p->count = 2;
        p->subs[0] = random_pat(ty == PAIR ? SHAPE : ty == PAIR_T ? EITHER_T : MAYBE_SHAPE, depth + 1);
        p->subs[1] = random_pat(ty == PAIR ? SHAPE : ty == PAIR_T ? EITHER_T : PLAIN, depth + 1);
        return p;
    case OBJ:
        if (with_keys && pick(3) == 0) return new_pat(P_KEY, ty);
        if (with_casts && pick(3) == 0) return cast_pat(ty);
        return new_pat(pick(2) ? P_ANY : P_VAR, ty);
    case ANY: case ERROR: return cast_pat(ty);
    default: return new_pat(P_ANY, ty);
    }
}

static void find_vars(Pat *p, Pat **out, uint32_t *count) {
    if (p->kind == P_VAR) out[(*count)++] = p;
    for (uint32_t i = 0; i < p->count; i++) find_vars(p->subs[i], out, count);
}

static void write_pat(const Pat *p, uint32_t version, Text *t, Text *s, bool top);

static uint32_t holes, names, ids;

static const char *numbered(char *to, uint32_t version) {
    if (version > 1) snprintf(to, 16, "~%u", version);
    else *to = '\0';
    return to;
}

static void write_case(const Pat *p, uint32_t version, Text *t, Text *s, const char *type) {
    bool some = (p->ty == MAYBE || p->ty == MAYBE_SHAPE) && p->of->count && !p->bare;
    if (some) add(t, "(some ty=\"%s\"", types[p->ty].tt);
    else add(t, "(case ty=\"%s\" ref=@\"%s\"", types[p->ty].tt, p->of->tt);
    add(s, "%s.%s", type, p->of->swift);
    if (p->count) add(s, "(");
    for (uint32_t i = 0; i < p->count; i++) {
        add(t, " ");
        if (i) add(s, ", ");
        write_pat(p->subs[i], version, t, s, false);
    }
    if (p->count) add(s, ")");
    add(t, ")");
}

static void write_pat(const Pat *p, uint32_t version, Text *t, Text *s, bool top) {
    char v[16];
    const char *ty = p->kind == P_TUPLE && p->to == EITHER ? "(H.Shape, H.Obj)" : types[p->ty].tt;
    (void)top;
    switch (p->kind) {
    case P_ANY: add(t, "(any ty=\"%s\")", ty); add(s, "_"); break;
    case P_VAR:
        add(t, "(var ty=\"%s\" %s @\"v%u%s\")", ty, p->is_var ? "var" : "let", p->name, numbered(v, version));
        add(s, "%s v%u", p->is_var ? "var" : "let", p->name);
        break;
    case P_CASE: write_case(p, version, t, s, ""); break;
    case P_TUPLE:
        add(t, "(tuple ty=\"%s\"", ty);
        add(s, "(");
        for (uint32_t i = 0; i < p->count; i++) {
            add(t, " ");
            if (i) add(s, ", ");
            write_pat(p->subs[i], version, t, s, false);
        }
        add(t, ")");
        add(s, ")");
        break;
    case P_KEY:
        holes++;
        add(t, "(expr ty=\"H.Obj\" hole=%u (call ty=\"Swift.Bool\" ref=@\"H.same(_:_:)\" func=\"(H.Obj, H.Obj) -> Swift.Bool\" "
               "(var ty=\"H.Obj\" ref=@\"key\") (placeholder ty=\"H.Obj\" hole=%u)))", holes, holes);
        add(s, "Key(o: key)");
        break;
    case P_IS:
        add(t, "(is ty=\"%s\" to=\"%s\"", ty, types[p->to].tt);
        if (!p->count) add(s, "is %s", types[p->to].swift);
        if (p->count) {
            add(t, " ");
            if (p->subs[0]->kind == P_CASE) {
                write_case(p->subs[0], version, t, s, types[p->to].swift);
            } else {
                write_pat(p->subs[0], version, t, s, false);
                add(s, " as %s", types[p->to].swift);
            }
        }
        add(t, ")");
        break;
    }
}

/* ---- Statements ---- */

typedef struct Label { uint32_t id; bool loop; } Label;
typedef struct Scope { Vars vars; Label labels[32]; uint32_t label_count; bool throws, in_defer; uint32_t depth; } Scope;

static bool statements(const Scope *outer, uint32_t count, Text *t, Text *s);

static void trace(Text *t, Text *s) {
    char c = "abcd"[pick(4)];
    add(t, "(expr (call ty=\"()\" ref=@\"H.%c()\" func=\"() -> ()\")) ", c);
    add(s, "%c(); ", c);
}

static void ask(const char *name, Text *t, Text *s) {
    add(t, "(call ty=\"Swift.Bool\" ref=@\"H.%s()\" func=\"() -> Swift.Bool\")", name);
    add(s, "%s()", name);
}

static void write_var(const Var *v, Text *t, Text *s) {
    char n[16];
    const char *ty = types[v->ty].tt;
    numbered(n, v->version);
    if (v->is_var) add(t, "(load ty=\"%s\" (var ty=\"%s\" lvalue ref=@\"v%u%s\"))", ty, ty, v->name, n);
    else add(t, "(var ty=\"%s\" ref=@\"v%u%s\")", ty, v->name, n);
    add(s, "v%u", v->name);
}

static const Var *var_of(const Scope *c, Ty ty) {
    const Var *found = NULL;
    uint32_t seen = 0;
    for (uint32_t i = 0; i < c->vars.count; i++) if (c->vars.items[i].ty == ty && !pick(++seen)) found = &c->vars.items[i];
    return found;
}

static void use(const Scope *c, Text *t, Text *s) {
    if (generic && pick(2)) {
        const Var *any = var_of(c, ELEM);
        add(t, "(expr (call ty=\"()\" ref=@\"H.useAny(_:)\" subs=\"<$0_0>\" func=\"($0_0) -> ()\" ");
        add(s, "useAny(");
        if (any) write_var(any, t, s);
        else { add(t, "(var ty=\"$0_0\" ref=@\"key\")"); add(s, "key"); }
        add(t, ")) ");
        add(s, "); ");
        return;
    }
    const Var *v = var_of(c, OBJ);
    if (generic && !v) { trace(t, s); return; }
    if (!v || (!generic && pick(8) == 0)) v = &(Var){0, OBJ, false, 0};
    add(t, "(expr (call ty=\"()\" ref=@\"H.use(_:)\" func=\"(H.Obj) -> ()\" ");
    add(s, "use(");
    if (v->name) write_var(v, t, s);
    else { add(t, "(var ty=\"H.Obj\" ref=@\"key\")"); add(s, "key"); }
    add(t, ")) ");
    add(s, "); ");
}

static void condition(const Scope *c, Text *t, Text *s) {
    const Var *v = pick(3) ? var_of(c, OBJ) : NULL;
    if (!v) { ask(pick(2) ? "yes" : "no", t, s); return; }
    add(t, "(call ty=\"Swift.Bool\" ref=@\"H.check(_:)\" func=\"(H.Obj) -> Swift.Bool\" ");
    add(s, "check(");
    write_var(v, t, s);
    add(t, ")");
    add(s, ")");
}

static void value(const Scope *c, Ty ty, Text *t, Text *s) {
    const Var *v = pick(4) == 0 ? var_of(c, ty) : NULL;
    if (v) { write_var(v, t, s); return; }
    if (ty == OBJ && pick(5) == 0) {
        add(t, "(ternary ty=\"H.Obj\" ");
        add(s, "(");
        condition(c, t, s);
        add(t, " ");
        add(s, " ? ");
        value(c, ty, t, s);
        add(t, " ");
        add(s, " : ");
        value(c, ty, t, s);
        add(t, ")");
        add(s, ")");
        return;
    }
    if (ty == EITHER_T || ty == PAIR_T) {
        add(t, "(call ty=\"%s\" ref=@\"H.%s(_:)\" subs=\"<$0_0>\" func=\"($0_0) -> %s\" (var ty=\"$0_0\" ref=@\"key\"))", types[ty].tt, types[ty].make, types[ty].tt);
        add(s, "%s(key)", types[ty].make);
        return;
    }
    const char *make = ty == OBJ && with_casts ? "makeOne" : types[ty].make;
    add(t, "(call ty=\"%s\" ref=@\"H.%s()\" func=\"() -> %s\")", types[ty].tt, make, types[ty].tt);
    add(s, "%s()", make);
}

static void add_vars(Scope *c, Pat **vars, uint32_t count, uint32_t version) {
    for (uint32_t i = 0; i < count && c->vars.count < 64; i++) {
        c->vars.items[c->vars.count++] = (Var){vars[i]->name, vars[i]->ty, vars[i]->is_var, version};
    }
}

static void name_vars(Pat **vars, uint32_t count) { for (uint32_t i = 0; i < count; i++) vars[i]->name = ++names; }

/* A pattern with the same variables: tried until one comes by chance. */
static Pat *similar(Ty ty, Pat *const *vars, uint32_t count) {
    for (uint32_t n = 0; n < 300; n++) {
        Pat *p = random_pat(ty, 0), *mine[64];
        uint32_t found = 0;
        bool used[64] = {false}, all = true;
        if (p->kind == P_ANY && pick(3)) continue;
        find_vars(p, mine, &found);
        if (found != count) continue;
        for (uint32_t i = 0; i < count && all; i++) {
            all = false;
            for (uint32_t k = 0; k < count && !all; k++) {
                if (used[k] || vars[k]->ty != mine[i]->ty || vars[k]->is_var != mine[i]->is_var) continue;
                used[k] = all = true;
                mine[i]->name = vars[k]->name;
            }
        }
        if (all) return p;
    }
    return NULL;
}

/* True if the end of the clause is reached. Falls into a next clause with the same variables if `next` is not NULL. */
static void clauses(const Scope *outer, Ty ty, bool is_catch, Text *t, Text *s) {
    uint32_t count = 1 + pick(5), version = 1, shared_count = 0;
    Pat *shared[64], *first = NULL;
    bool falls = false;
    for (uint32_t i = 0; i < count; i++) {
        Pat *vars[64], *p = falls ? first : random_pat(ty, 0);
        uint32_t var_count = 0;
        if (!falls) {
            find_vars(p, vars, &var_count);
            name_vars(vars, var_count);
            version = 1;
        } else {
            memcpy(vars, shared, sizeof vars);
            var_count = shared_count;
            version++;
        }
        Scope c = *outer;
        add_vars(&c, vars, var_count, version);
        add(t, "\n (clause ");
        add(s, is_catch ? " catch " : "\n case ");
        for (uint32_t k = 0; k < 3 && p; k++) {
            if (k) add(s, ", ");
            add(t, "pat=");
            write_pat(p, version, t, s, true);
            if (pick(3) == 0) {
                add(t, " where=");
                add(s, " where ");
                condition(&c, t, s);
            }
            add(t, " ");
            p = pick(4) == 0 ? similar(ty, vars, var_count) : NULL;
        }
        first = !is_catch && i + 1 < count && pick(4) == 0 ? similar(ty, vars, var_count) : NULL;
        falls = false;
        add(t, "do={ ");
        add(s, is_catch ? " { " : ": ");
        if (statements(&c, 1 + pick(3), t, s) && first) {
            falls = true;
            shared_count = var_count;
            memcpy(shared, vars, sizeof vars);
            add(t, "(fallthrough to=%u) ", i + 1);
            add(s, "fallthrough");
        }
        add(t, "})");
        if (is_catch) add(s, "}");
    }
    if (is_catch && pick(2) && outer->throws) return;
    add(t, is_catch ? "\n (clause pat=(any ty=\"any Swift.Error\") do={ " : "\n (clause default do={ ");
    add(s, is_catch ? " catch _ { " : "\n default: ");
    (void)statements(outer, 1 + pick(2), t, s);
    add(t, "})");
    if (is_catch) add(s, "}");
}

static void conditions(Scope *c, const char *word, Text *t, Text *s) {
    add(t, "(%s ", word);
    for (uint32_t i = 0, count = 1 + pick(3); i < count; i++) {
        if (i) add(s, ", ");
        if (pick(3) == 0) {
            add(t, "cond=");
            condition(c, t, s);
            add(t, " ");
            continue;
        }
        static const Ty from[] = {MAYBE, SHAPE, PAIR, MAYBE_SHAPE, EITHER, TREE, MIXED, OBJ, ANY, PLAIN};
        Ty ty = generic && pick(3) ? (pick(2) ? EITHER_T : PAIR_T) : from[pick(with_casts ? 10 : 8)];
        Pat *vars[64], *p = random_pat(ty, 0);
        uint32_t count2 = 0;
        find_vars(p, vars, &count2);
        name_vars(vars, count2);
        add(t, "cond=(match pat=");
        add(s, "case ");
        write_pat(p, 1, t, s, true);
        add(t, " ");
        add(s, " = ");
        value(c, ty, t, s);
        add(t, ") ");
        add_vars(c, vars, count2, 1);
    }
}

static void push_label(Scope *c, uint32_t id, bool loop) { if (c->label_count < 32) c->labels[c->label_count++] = (Label){id, loop}; }

/* False: nothing behind it is reached. */
static bool jump(const Scope *c, Text *t, Text *s) {
    uint32_t n = pick(4);
    if (n == 0 && c->throws) {
        add(t, "(throw (convert ty=\"any Swift.Error\" how=error confs={\"H.Bad: Swift.Error\"} (call ty=\"H.Bad\" ref=@\"H.makeBad()\" func=\"() -> H.Bad\"))) ");
        add(s, "throw makeBad(); ");
        return false;
    }
    if (n == 1 && !c->in_defer) { add(t, "(return) "); add(s, "return; "); return false; }
    if (!c->label_count) return true;
    const Label *l = &c->labels[pick(c->label_count)];
    bool on = l->loop && pick(2);
    add(t, "(%s to=%u) ", on ? "continue" : "break", l->id);
    add(s, "%s L%u; ", on ? "continue" : "break", l->id);
    return false;
}

static void block(const Scope *c, uint32_t count, const char *word, Text *t, Text *s) {
    add(t, "%s{ ", word);
    add(s, "{ ");
    (void)statements(c, count, t, s);
    add(t, "} ");
    add(s, "} ");
}

static void loop(Scope c, Text *t, Text *s) {
    uint32_t id = ++ids, kind = pick(3);
    push_label(&c, id, true);
    if (kind == 0) {
        add(s, "L%u: while ", id);
        Text open = {0};
        conditions(&c, "while", &open, s);
        add(t, "(while id=%u %s", id, open.ptr + sizeof "(while" );
        free(open.ptr);
        add(s, " ");
        block(&c, 1 + pick(3), "do=", t, s);
    } else if (kind == 1) {
        add(s, "L%u: repeat ", id);
        Text cond = {0}, asked = {0};
        ask(pick(2) ? "yes" : "no", &cond, &asked);
        add(t, "(repeat id=%u cond=%s ", id, cond.ptr);
        block(&c, 1 + pick(3), "do=", t, s);
        add(s, "while %s", asked.ptr);
        free(cond.ptr);
        free(asked.ptr);
    } else {
        holes++;
        Pat *p = random_pat(OBJ, 0), *vars[64];
        uint32_t count = 0;
        find_vars(p, vars, &count);
        name_vars(vars, count);
        add(t, "(for_in id=%u iterator=(call ty=\"H.Items\" ref=@\"H.makeItems()\" func=\"() -> H.Items\") hole=%u "
               "next=(call ty=\"Swift.Optional<H.Obj>\" ref=@\"H.Items.next()\" func=\"() -> Swift.Optional<H.Obj>\" base=(placeholder ty=\"H.Items\" lvalue hole=%u)) pat=", id, holes, holes);
        add(s, "L%u: for case ", id);
        write_pat(p, 1, t, s, true);
        add(s, " in List() ");
        add_vars(&c, vars, count, 1);
        add(t, " ");
        if (pick(3) == 0) {
            add(t, "where=");
            add(s, "where ");
            condition(&c, t, s);
            add(t, " ");
            add(s, " ");
        }
        block(&c, 1 + pick(3), "do=", t, s);
    }
    add(t, ") ");
    add(s, "; ");
}

static void choose(Scope c, Text *t, Text *s) {
    static const Ty from[] = {SHAPE, PAIR, PLAIN, MAYBE, MAYBE_SHAPE, TREE, EITHER, MIXED, SHAPE, PAIR, OBJ, ANY, ANY};
    Ty ty = generic && pick(6) ? (pick(2) ? EITHER_T : PAIR_T) : from[pick(with_casts ? 13 : with_keys ? 11 : 10)];
    uint32_t id = ++ids;
    add(t, "(switch id=%u subject=", id);
    add(s, "L%u: switch ", id);
    value(&c, ty, t, s);
    push_label(&c, id, false);
    add(s, " {");
    clauses(&c, ty, false, t, s);
    add(t, ") ");
    add(s, "}; ");
}

static void attempt(Scope c, Text *t, Text *s) {
    uint32_t id = ++ids;
    Scope inner = c;
    push_label(&inner, id, false);
    inner.throws = true;
    Text body = {0}, body_s = {0}, rest = {0}, rest_s = {0};
    block(&inner, 1 + pick(3), "do=", &body, &body_s);
    Scope behind = c;
    push_label(&behind, id, false);
    clauses(&behind, ERROR, true, &rest, &rest_s);
    bool all = strstr(rest_s.ptr, "catch _ {") != NULL;
    add(t, "(do id=%u thrown=\"any Swift.Error\" %s%s%s) ", id, all ? "exhaustive " : "", body.ptr, rest.ptr);
    add(s, "L%u: do %s%s; ", id, body_s.ptr, rest_s.ptr);
    free(body.ptr);
    free(body_s.ptr);
    free(rest.ptr);
    free(rest_s.ptr);
}

static void let_var(Scope *c, Text *t, Text *s) {
    static const Ty from[] = {OBJ, OBJ, SHAPE, MAYBE, TREE, PAIR};
    Ty ty = generic && pick(3) ? (pick(2) ? EITHER_T : PAIR_T) : from[pick(6)];
    Var v = {++names, ty, ty == OBJ && pick(4) == 0, 1};
    add(t, "(let_var pat=(var ty=\"%s\" %s @\"v%u\") init=", types[ty].tt, v.is_var ? "var" : "let", v.name);
    add(s, "%s v%u = ", v.is_var ? "var" : "let", v.name);
    if (ty == OBJ && c->throws && pick(3) == 0) {
        add(t, "(try ty=\"H.Obj\" (call ty=\"H.Obj\" ref=@\"H.mayFail()\" func=\"() throws -> H.Obj\" throws))");
        add(s, "try mayFail()");
    } else {
        value(c, ty, t, s);
    }
    add(t, ") ");
    add(s, "; ");
    if (c->vars.count < 64) c->vars.items[c->vars.count++] = v;
}

static void deferred(const Scope *outer, Text *t, Text *s) {
    Scope c = *outer;
    c.label_count = 0;
    c.throws = false;
    c.in_defer = true;
    add(s, "defer ");
    add(t, "(defer ");
    block(&c, 1 + pick(2), "", t, s);
    add(t, ") ");
    add(s, "; ");
}

static void fail(Text *t, Text *s) {
    const char *name = pick(2) ? "fail" : "failBad";
    add(t, "(expr (try ty=\"()\" (call ty=\"()\" ref=@\"H.%s()\" func=\"() throws -> ()\" throws))) ", name);
    add(s, "try %s(); ", name);
}

static bool statement(Scope *c, Text *t, Text *s) {
    Scope inner = *c;
    inner.depth++;
    uint32_t n = pick(c->depth > 2 ? 7 : 16);
    if (simple && n == 6) n = 0;
    switch (n) {
    case 0: case 1: trace(t, s); return true;
    case 2: case 3: use(c, t, s); return true;
    case 4: let_var(c, t, s); return true;
    case 5: if (c->throws) fail(t, s); else trace(t, s); return true;
    case 6: return jump(c, t, s);
    case 7: case 8:
        add(s, "if ");
        conditions(&inner, "if", t, s);
        add(s, " ");
        block(&inner, 1 + pick(2), "then=", t, s);
        if (pick(2)) {
            Scope other = *c;
            other.depth++;
            add(s, "else ");
            block(&other, 1 + pick(2), "else=", t, s);
        }
        add(t, ") ");
        add(s, "; ");
        return true;
    case 9: loop(inner, t, s); return true;
    case 10: attempt(inner, t, s); return true;
    case 11: deferred(&inner, t, s); return true;
    case 12: if (c->in_defer) return true;
        add(s, "guard ");
        inner = *c;
        conditions(c, "guard", t, s);
        add(s, " else ");
        inner.depth++;
        add(t, "else={ ");
        add(s, "{ ");
        trace(t, s);
        add(t, "(return) }) ");
        add(s, "return }; ");
        return true;
    default: choose(inner, t, s); return true;
    }
}

static bool statements(const Scope *outer, uint32_t count, Text *t, Text *s) {
    Scope c = *outer;
    for (uint32_t i = 0; i < count; i++) if (!statement(&c, t, s)) return false;
    trace(t, s);
    return true;
}

int main(int argc, char **argv) {
    if (argc < 5) return 2;
    uint32_t seed = (uint32_t)atoi(argv[1]), count = (uint32_t)atoi(argv[2]);
    Text t = {0}, s = {0}, runs = {0};
    with_keys = argc > 5 && strchr(argv[5], 'k');
    with_casts = argc > 5 && strchr(argv[5], 'c');
    simple = argc > 5 && strchr(argv[5], 's');
    generic = argc > 5 && strchr(argv[5], 'g');
    loops = argc > 5 && strchr(argv[5], 'l');
    const char *of = generic ? "<T>" : "", *takes = generic ? "$0_0" : "H.Obj";
    with_keys &= !generic;
    add(&t, "decls {\n");
    for (uint32_t i = 0; i < count; i++) add(&t, "  func r%u%s(_ key: %s) throws\n", seed + i, of, generic ? "T" : takes);
    add(&t, "}\n");
    add(&s, "import Darwin\nfunc ~= (_ key: Key, _ o: Obj) -> Bool { same(key.o, o) }\nstruct Key { let o: Obj }\n"
            "struct List: Sequence { func makeIterator() -> Walk { Walk(items: makeItems()) } }\n"
            "struct Walk: IteratorProtocol { var items: Items; mutating func next() -> Obj? { items.next() } }\n"
            "func with(_ body: (Obj) throws -> Void) {\n    let o = Obj()\n    do { try body(o); leave() } catch { say(\"throw \" + text(error)); quiet = true; print() }\n"
            "    fflush(stdout); _exit(0)\n}\n");
    for (uint32_t i = 0; i < count; i++) {
        state = (seed + i) * 0x9E3779B97F4A7C15u + 12345;
        for (int k = 0; k < 5; k++) (void)pick(2);
        Scope c = {.throws = true, .depth = simple ? 3 : 0};
        holes = names = ids = 0;
        add(&t, "body @\"M.r%u(_:)\" { ", seed + i);
        add(&s, "func r%u%s(_ key: %s) throws { ", seed + i, of, generic ? "T" : "Obj");
        if (!loops) {
            choose(c, &t, &s);
        } else if (pick(2)) {
            loop(c, &t, &s);
        } else {
            Scope inner = c;
            add(&s, "if ");
            conditions(&inner, "if", &t, &s);
            add(&s, " ");
            block(&inner, 1 + pick(2), "then=", &t, &s);
            add(&t, ") ");
            add(&s, "; ");
        }
        if (simple) trace(&t, &s);
        else (void)statements(&c, 1 + pick(2), &t, &s);
        add(&t, "}\n");
        add(&s, "}\n");
        add(&runs, "run(\"r%u\") { with(r%u) }\n", seed + i, seed + i);
    }
    FILE *f = fopen(argv[3], "w");
    if (!f) return 1;
    fwrite(t.ptr, 1, t.len, f);
    fclose(f);
    f = fopen(argv[4], "w");
    if (!f) return 1;
    fwrite(s.ptr, 1, s.len, f);
    fwrite(runs.ptr, 1, runs.len, f);
    fclose(f);
    return 0;
}
