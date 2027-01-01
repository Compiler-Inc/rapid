/*
 * random.c: random programs of shape.h. Each is refused if and only if some way through it uses a value that is not there, or if
 * a variable has had its first value on some ways to a place only, and what is accepted destroys every object exactly once.
 * swift.c writes the same programs as Swift, to compare them with the stock compiler.
 */
#include "shape.h"

/* ---- Making them ---- */

uint32_t roll(Dice *d, uint32_t sides) {
    d->state = d->state * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    return (uint32_t)(d->state >> 33) % sides;
}

typedef struct Text { char items[SHAPE_TEXT]; uint32_t count; } Text;
static void put(Text *t, const char *s) { while (*s && t->count + 1 < sizeof t->items) t->items[t->count++] = *s++; }

typedef struct Making { Text text; Dice *dice; Kind kind; bool two; } Making;

static void a_use(Making *m) {
    static const char *const uses[] = {"T", "E", "U", "="};
    static const char *const of_quad[] = {".a", ".b", ".c", ".d"}, *const of_outer[] = {".q", ".z", ".q.a", ".q.b", ".q.c", ".q.d"};
    if (m->two && !roll(m->dice, 3)) put(&m->text, "'");
    if (m->kind == KIND_QUAD && roll(m->dice, 3)) put(&m->text, of_quad[roll(m->dice, 4)]);
    if (m->kind == KIND_OUTER && roll(m->dice, 4)) put(&m->text, of_outer[roll(m->dice, 6)]);
    put(&m->text, uses[roll(m->dice, 4)]);
}

static void a_block(Making *m, uint32_t depth, bool in_loop) {
    for (uint32_t n = 1 + roll(m->dice, 3); n && m->text.count < 200; n--) {
        const uint32_t kind = roll(m->dice, depth ? 9 : 6);
        if (kind < 4) a_use(m);
        else if (kind == 4) put(&m->text, "x");
        else if (kind == 5) put(&m->text, "?");
        else if (kind < 8) {
            put(&m->text, "(");
            a_block(m, depth - 1, in_loop);
            if (!roll(m->dice, 4)) put(&m->text, in_loop ? (roll(m->dice, 2) ? "!" : "^") : "R");
            put(&m->text, "|");
            if (roll(m->dice, 2)) a_block(m, depth - 1, in_loop);
            put(&m->text, ")");
        } else {
            put(&m->text, "[");
            a_block(m, depth - 1, true);
            put(&m->text, "]");
        }
    }
}

Sample random_sample(Dice *d) {
    static const Kind kinds[] = {KIND_SOLO, KIND_OBJ, KIND_QUAD, KIND_OUTER};
    Making m = {.dice = d, .kind = kinds[roll(d, 4)]};
    Sample s = {.kind = m.kind};
    m.two = roll(d, 2);
    s.count = m.two ? 2 : 1;
    for (uint32_t k = 0; k < s.count; k++) put(&m.text, m.kind == KIND_OBJ || roll(d, 4) ? "V" : "D");
    a_block(&m, 3, false);
    put(&m.text, "e");
    memcpy(s.text, m.text.items, sizeof s.text);
    return s;
}

/* ---- What they mean: one way through the text ---- */

enum { LEAVES = 5 };                                             /* a, b, c, d in q, and z */

/* What the ways to one place of the text have found, a bit for each variable. */
typedef struct Seen { uint8_t given, empty; } Seen;
typedef struct Way {
    const char *text, *at;
    Seen *seen;
    Dice dice;
    bool set[2][LEAVES], given[2], bad;
    uint32_t count, steps, which, first, end;
} Way;
typedef enum End { END_ON = 0, END_BREAK, END_AGAIN, END_ALL } End;

static const char *behind(const char *at) {                      /* at the end of the group that `at` is in */
    for (int depth = 0; *at; at++) {
        if (*at == '(' || *at == '[') depth++;
        if ((*at == ')' || *at == ']') && !depth--) return at;
        if (*at == '|' && !depth) return at;
    }
    return at;
}

/* A value is replaced or destroyed at `at`. */
static void note(Way *w, const char *at, uint32_t from, uint32_t to) {
    Seen *seen = &w->seen[at - w->text];
    for (uint32_t k = from; k < to; k++) *(w->given[k] ? &seen->given : &seen->empty) |= (uint8_t)(1u << k);
    w->bad |= (seen->given & seen->empty) != 0;
}

static void step_into(Way *w, char part) {
    if (part == 'q') { w->end = 4; return; }
    w->first = part == 'z' ? 4 : (uint32_t)(part - 'a');
    w->end = w->first + 1;
}

/* A part can be replaced only while it is there. */
static void step_use(Way *w, char c) {
    const bool fills = c == '=' && w->end - w->first == LEAVES;
    bool *set = w->set[w->which];
    if (fills) {
        note(w, w->at, w->which, w->which + 1);
        w->given[w->which] = true;
    }
    for (uint32_t k = w->first; k < w->end; k++) {
        w->bad |= !fills && !set[k];
        set[k] = c == '=' || c == 'U';
    }
    w->which = w->first = 0;
    w->end = LEAVES;
}

static End follow_way(Way *w) {
    for (;;) {
        char c = *w->at;
        if (!c || c == '|' || c == ')' || c == ']') return END_ON;
        w->at++;
        if (++w->steps > 400) return END_ALL;
        if (c == '\'') w->which = 1;
        else if (c == '.') step_into(w, *w->at++);
        else if (c == 'T' || c == 'E' || c == 'U' || c == '=') step_use(w, c);
        else if (c == '?') { if (roll(&w->dice, 2)) { note(w, w->at, 0, w->count); return END_ALL; } }
        else if (c == '!') return END_BREAK;
        else if (c == '^') return END_AGAIN;
        else if (c == 'R') { note(w, w->at, 0, w->count); return END_ALL; }
        else if (c == '(') {
            bool yes = roll(&w->dice, 2);
            const char *other = behind(w->at), *end = behind(other + 1);
            if (!yes) w->at = other + 1;
            End how = follow_way(w);
            if (how != END_ON) return how;
            w->at = end + 1;
        } else if (c == '[') {
            const char *body = w->at, *end = behind(body);
            while (roll(&w->dice, 2)) {
                w->at = body;
                End how = follow_way(w);
                if (how == END_ALL) return how;
                if (how == END_BREAK) break;
            }
            w->at = end + 1;
        }
    }
}

bool sample_is_wrong(const Sample *s, uint64_t tries) {
    Seen seen[SHAPE_TEXT + 1] = {{0}};
    for (uint64_t n = 0; n < tries; n++) {
        Way w = {.text = s->text, .at = s->text + s->count, .seen = seen, .count = s->count, .end = LEAVES,
                 .dice = {n * UINT64_C(0x9e3779b97f4a7c15) + 1}};
        for (uint32_t k = 0; k < s->count; k++) {
            w.given[k] = s->text[k] == 'V';
            memset(w.set[k], w.given[k], sizeof w.set[k]);
        }
        if (follow_way(&w) == END_ON) note(&w, w.at, 0, s->count);
        if (w.bad) return true;
    }
    return false;
}

/* ---- Both ---- */

static bool complain(World *w, const IrFunc *f, const char *text, const char *what) {
    OneText out = {.arena = w->cx->arena};
    ir_print_func(&out, f);
    printf("%s: %s\n%s\n", text, what, out.items);
    return false;
}

static bool one_program(Dice *d, uint32_t *accepted) {
    World *w = world_new();
    const Types t = types_new(w);
    const Ty *const types[] = {[KIND_SOLO] = t.Solo, [KIND_OBJ] = w->Obj, [KIND_QUAD] = t.Quad, [KIND_OUTER] = t.Outer};
    const Sample s = random_sample(d);
    bool ok = true;
    IrFunc *f = shape_func(w, s.text, types[s.kind], s.kind == KIND_OBJ ? OF_COPYABLE : OF_NONCOPYABLE);
    bool good = ir_verify_func(w->m, f) && ir_move_pass(w->m, f) && ir_init_pass(w->m, f), wrong = sample_is_wrong(&s, good ? 600 : 400000);
    if (good && !ir_verify_func(w->m, f)) { print_refusals(w, 0); ok = complain(w, f, s.text, "not valid any more"); }
    if (ok && good == wrong && (wrong || refused_with(w, 0, ONE_WHY_SOURCE))) ok = complain(w, f, s.text, wrong ? "accepted" : "refused");
    if (ok && !good && !refused_with(w, 0, ONE_WHY_SOURCE)) { print_refusals(w, 0); ok = complain(w, f, s.text, "no error of the program"); }
    for (uint64_t seed = 0; ok && good && seed < 40; seed++) {
        char *trace = shape_run(w, f, seed);
        if (!trace) ok = complain(w, f, s.text, "failed");
        free(trace);
    }
    *accepted += good;
    world_free(w);
    return ok;
}

bool random_shapes(uint32_t programs, uint64_t seed) {
    Dice d = {seed};
    uint32_t accepted = 0;
    for (uint32_t n = 0; n < programs; n++) if (!one_program(&d, &accepted)) return false;
    printf("%u random programs, %u accepted\n", programs, accepted);
    return true;
}
