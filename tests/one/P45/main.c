/*
 * main.c: when does what was not moved go away? The programs and what they do were measured with the stock compiler
 * (probes/shapes.in, probes/order.swift); every way through each program has to do the same here.
 */
#include "shape.h"

typedef enum Type { SOLO, QUAD, OUTER, MIXED, TRIO, OBJ } Type;
#define WAYS 6
typedef struct Case {
    const char *text;
    Type type;
    const char *ways[WAYS];      /* all of them; "+" at the end: there are more */
} Case;

static const Case cases[] = {
    /* what a call throws is an object too, the 2nd one here */
    {"V(Ty|n)j}", SOLO, {"-1 y j", "n -1 j"}},
    {"V(Ty|n)j}", OBJ, {"-1 y j", "-1 n j"}},
    {"V(Ty|)ae}", SOLO, {"-1 y a e", "-1 a e"}},
    {"V[(Tt!|)b]a}", SOLO, {"-1 t a", "b -1 t a", "-1 a", "b -1 a", "+"}},
    {"V[(Tt!|)b]a}", OBJ, {"-1 t a", "b -1 t a", "-1 a", "b -1 a", "+"}},
    {"V(Tz|(1U2|o))j}", SOLO, {"-1 z j", "1 look 2 -1 j", "o -1 j"}},
    {"V(T|(1|2)3)j}", SOLO, {"-1 j", "1 3 -1 j", "2 3 -1 j"}},
    {"V(TtR|)m(i|)e}", SOLO, {"-1 t", "m i e -1", "m e -1"}},
    {"Va?bTc}e", SOLO, {"a -1 -2 k", "a b -1 c e"}},
    {"VaTb?c}e", SOLO, {"a -1 b -2 k", "a -1 b c e"}},
    {"V(Tt|)i}o", SOLO, {"-1 t i o", "-1 i o"}},
    {"V(T|Un)j}", SOLO, {"-1 j", "look n -1 j"}},
    {"V(|TgR)rUe}", SOLO, {"r look e -1", "-1 g"}},
    {"VV(Ty|n)j'Ue}", SOLO, {"-1 y j look e -2", "n -1 j look e -2"}},
    {"V(c(Td|)a|)j}", SOLO, {"-1 j", "c -1 a j", "c -1 d a j"}},
    {"V(Tt|)m?n}e", SOLO, {"-1 m n e", "-1 t m n e", "-1 m -2 k", "-1 t m -2 k"}},
    {"V(Tt|)m?n}e", OBJ, {"-1 m n e", "-1 t m n e", "-1 m -2 k", "-1 t m -2 k"}},
    /* a copyable variable goes in front of the last instruction, unless that ends a consume */
    {"VV(E'E|)e", OBJ, {"eat -1 eat -2 e", "-2 -1 e"}},
    {"VV(E'E|xy)e", OBJ, {"eat -1 eat -2 e", "x -1 -2 y e"}},
    {"VV(E|'E)e", OBJ, {"eat -1 -2 e", "eat -2 -1 e"}},
    {"V(E|xx(x|))e", OBJ, {"eat -1 e", "x x x -1 e", "x x -1 e"}},
    /* a new value */
    {"V(Ty|n)j=sUe}", SOLO, {"-1 y j s look -2 e", "n -1 j s look -2 e"}},
    {"V(Ty|n)j=sUe}", OBJ, {"-1 y j s look e -2", "-1 n j s look e -2"}},
    {"VTg=sUe}", SOLO, {"-1 g s look e -2"}},
    {"VTg=se}", SOLO, {"-1 g s e -2"}},
    {"VTg=se}", OBJ, {"-1 g s e -2"}},
    {"V(Tt=r|)aUe}", SOLO, {"-1 t r a look e -2", "a look e -1"}},
    {"V[(c^|)Tt=r]aUe}", SOLO, {"a look e -1", "c a look e -1", "-1 t r a look e -2", "+"}},
    {"V(=s|)aUe}", SOLO, {"-1 s a look e -2", "a look e -1"}},
    {"V(Tt|n)j(=iU2|x)e}", SOLO, {"-1 t j i look -2 2 e", "-1 t j x e", "n -1 j i look -2 2 e", "n -1 j x e"}},
    {"V[=UaTb=]d}", SOLO, {"d -1", "-1 look a -2 b d -3", "+"}},
    {"V(Tt|)j=s(i|)e}", SOLO, {"-1 t j -2 s i e", "-1 t j -2 s e", "-1 j -2 s i e", "-1 j -2 s e"}},
    {"V(Tt|)j=s(i|)e}", OBJ, {"-1 t j s i e -2", "-1 t j s e -2", "-1 j s i e -2", "-1 j s e -2"}},
    {"V(Tt|)j=s(Ui|)e}", SOLO, {"-1 t j s look -2 i e", "-1 t j s -2 e", "-1 j s look -2 i e", "-1 j s -2 e"}},
    {"V(Tt|)j=Um=e}", SOLO, {"-1 t j look m -2 -3 e", "-1 j look m -2 -3 e"}},
    {"V(Tt|)j=Um=e}", OBJ, {"-1 t j look m -2 e -3", "-1 j look m -2 e -3"}},
    {"V(Tt|)j=Tm=Ue}", SOLO, {"-1 t j -2 m look -3 e", "-1 j -2 m look -3 e"}},
    {"V(Tt|)j=Tm=Ue}", OBJ, {"-1 t j -2 m look e -3", "-1 j -2 m look e -3"}},
    {"V(Tt=rUu|n)je}", SOLO, {"-1 t r look u j e -2", "n j e -1"}},
    /* the order */
    {"VV(E'E|n)j}", SOLO, {"eat -1 eat -2 j", "n -2 -1 j"}},
    {"VV('EE|n)j}", SOLO, {"eat -2 eat -1 j", "n -2 -1 j"}},
    {"VV(T'T|n)j}", OBJ, {"-1 -2 j", "-1 -2 n j"}},
    {"V.aEm}", QUAD, {"eat -1 m -2 -3 -4"}},
    {"V.bEm}", QUAD, {"eat -2 m -3 -4 -1"}},
    {"V.cEm}", QUAD, {"eat -3 m -4 -1 -2"}},
    {"V.dEm}", QUAD, {"eat -4 m -1 -2 -3"}},
    {"V.aE.cEm}", QUAD, {"eat -1 eat -3 m -4 -2"}},
    {"V.bE.dEm}", QUAD, {"eat -2 eat -4 m -3 -1"}},
    {"V.dE.cE.bE.aEm}", QUAD, {"eat -4 eat -3 eat -2 eat -1 m"}},
    {"V(E|n)j}", QUAD, {"eat -1 -2 -3 -4 j", "n -1 -2 -3 -4 j"}},
    {"V(.aE.cE|n)j}", QUAD, {"eat -1 eat -3 j -4 -2", "n -3 -1 j -4 -2"}},
    {"V(.aE.bE|n.bE)j}", QUAD, {"eat -1 eat -2 j -3 -4", "n eat -2 -1 j -3 -4"}},
    {"V.bEm=s}", QUAD, {"eat -2 m -3 -4 -1 s -5 -6 -7 -8"}},
    {"V.q.bEm}", OUTER, {"eat -2 m -3 -4 -5 -1"}},
    {"V.qEm}", OUTER, {"eat -1 -2 -3 -4 m -5"}},
    /* the start of what is behind a branch */
    {"V.cE(R|x)e", QUAD, {"eat -3 -1 -2 -4", "eat -3 x e -4 -1 -2"}},
    {"V.cE(yR|x)e", QUAD, {"eat -3 y -4 -1 -2", "eat -3 x e -4 -1 -2"}},
    {"V(.aE.cE|)e", QUAD, {"eat -1 eat -3 e -4 -2", "-1 -3 e -4 -2"}},
    {"V(.aE.cE|?)e", QUAD, {"eat -1 eat -3 e -4 -2", "-3 -1 e -4 -2", "-2 -4 -3 -1 -5 k"}},
    {"V(.q.bE.zE|(R|))e", OUTER, {"eat -2 eat -5 e -3 -4 -1", "-5 -2 e -3 -4 -1", "-1 -3 -4 -5 -2"}},
    {"V(.q.bE.zE|(xR|))e", OUTER, {"eat -2 eat -5 e -3 -4 -1", "-2 -5 e -3 -4 -1", "x -1 -2 -3 -4 -5"}},
    {"V(.q.bE.q.dE|(x|))e", OUTER, {"eat -2 eat -4 e -5 -3 -1", "-4 -2 e -5 -3 -1", "x -4 -2 e -5 -3 -1"}},
    {"V(.q.bE.q.dE|.q.aE?)e", OUTER, {"eat -2 eat -4 -1 e -5 -3", "eat -1 -4 -2 e -5 -3", "eat -1 -3 -5 -4 -2 -6 k"}},
    {"VV(.q.bE.zE'.q.aE'.q.cE|)e", OUTER, {"eat -2 eat -5 eat -6 eat -8 e -9 -10 -7 -3 -4 -1", "-6 -8 -5 -2 e -9 -10 -7 -3 -4 -1"}},
    {"V.aEm}", MIXED, {"eat -1 m -2 -3"}},
    {"V.bEm}", MIXED, {"eat -3 m -1 -2"}},
    {"V.aE.bUm}", QUAD, {"eat -1 look m -2 -3 -4"}},
};

/* Lent for a while: what is not touched may go. Behind a branch that moved it, a value set again goes when it is given back. */
static const Case lent[] = {
    {"VLUGe}", SOLO, {"look e -1"}}, {"VLGEe}", SOLO, {"eat -1 e"}}, {"V.aL.bEGm}", QUAD, {"eat -2 m -3 -4 -1"}},
    {"VTj=LxGe}", SOLO, {"-1 j x e -2"}}, {"VTj=CxGe}", SOLO, {"-1 j x e -2"}}, {"VCGEe}", SOLO, {"eat -1 e"}},
    {"V(Tt|)j=CxGe}", SOLO, {"-1 t j x -2 e", "-1 j x -2 e"}},
};

/* The first value comes later: there is no old one that it takes the place of. */
static const Case late[] = {
    {"D=Um}", SOLO, {"look m -1"}}, {"D(=|=)Um}", SOLO, {"look m -1"}}, {"D(=|=)Em}", SOLO, {"eat -1 m"}},
    {"Dm}", SOLO, {"m"}}, {"D=(E=|)U}", SOLO, {"eat -1 look -2", "look -1"}},
    {"D=U=m}", SOLO, {"look -1 m -2"}}, {"D=Um}", QUAD, {"look m -1 -2 -3 -4"}}, {"D(=|=)Um}", OBJ, {"look m -1"}},
};

/* Inside a deinit: self has none any more and may be taken apart. */
static const Case dropped[] = {
    {"Vm}", TRIO, {"m -1 -2 -3"}},
    {"V.bEm}", TRIO, {"eat -2 m -1 -3"}},
    {"V(.bE|n)m}", TRIO, {"eat -2 m -1 -3", "n -2 m -1 -3"}},
};

static const Case wrong[] = {
    {"VTU}", SOLO, {0}}, {"VTU}", OBJ, {0}}, {"V(T|)U}", SOLO, {0}}, {"V(T|)T}", OBJ, {0}}, {"V[T]}", SOLO, {0}},
    {"V[(T|)b]}", SOLO, {0}}, {"V.aE.aU}", QUAD, {0}}, {"V.aEE}", QUAD, {0}}, {"VE.aU}", QUAD, {0}}, {"V.aE.a=}", QUAD, {0}},
    {"V.aE}", TRIO, {0}}, {"DU}", SOLO, {0}}, {"DE}", SOLO, {0}}, {"D(=|)U}", SOLO, {0}}, {"D(=U|)m}", SOLO, {0}}, {"D(=E|)m}", SOLO, {0}}, {"D(=E|)=U}", SOLO, {0}}, {"D[=E]}", SOLO, {0}}, {"D[=]U}", QUAD, {0}}, {"V.q.aE.qU}", OUTER, {0}},
    {"VLEG}", SOLO, {0}}, {"VCEG}", SOLO, {0}}, {"VL(E|)G}", SOLO, {0}}, {"VC(|T)G}", SOLO, {0}}, {"VCLEGG}", SOLO, {0}}, {"VVC'LEGG}", SOLO, {0}},
    {"V.aLEG}", QUAD, {0}}, {"VL.bEG}", QUAD, {0}}, {"V.q.aL.qEG}", OUTER, {0}}, {"VC.aEG}", QUAD, {0}},
};

static bool canonical(World *w, IrFunc *f) {
    return ir_verify_func(w->m, f) && ir_move_pass(w->m, f) && ir_init_pass(w->m, f) && ir_verify_func(w->m, f);
}

/* A self without its deinit must not go as a whole: that would run the deinit. The traces do not show it. */
static bool goes_in_parts(const IrFunc *f, const Ty *whole) {
    for (uint32_t b = 0; b < f->blocks.count; b++)
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next)
            if (i->op == IR_DESTROY_ADDR_OP && i->operands[0]->ty == whole) return false;
    return true;
}

static const Ty *type_of(const World *w, const Types *t, Type type) {
    const Ty *const types[] = {t->Solo, t->Quad, t->Outer, t->Mixed, t->Trio, w->Obj};
    return types[type];
}

static bool print_wrong(World *w, const Case *c, const IrFunc *f, const char *text, const char *trace) {
    OneText out = {.arena = w->cx->arena};
    ir_print_func(&out, f);
    printf("%s: %s: %s\n%s\n", c->text, text, trace, out.items);
    return false;
}

static bool one_case(World *w, const Types *t, const Case *c, ShapeOf of) {
    uint32_t before = w->cx->refusals.count, seen = 0, count = 0;
    IrFunc *f = shape_func(w, c->text, type_of(w, t, c->type), of);
    bool more = false, ok = true;
    if (!canonical(w, f)) { print_refusals(w, before); return print_wrong(w, c, f, "refused", ""); }
    if (of == OF_DROPPED && !goes_in_parts(f, type_of(w, t, c->type))) return print_wrong(w, c, f, "goes as a whole", "");
    while (count < WAYS && c->ways[count]) count++;
    if (*c->ways[count - 1] == '+') { more = true; count--; }
    for (uint64_t seed = 0; ok && seed < 200; seed++) {
        char *trace = shape_run(w, f, seed);
        uint32_t k = 0;
        if (!trace) return print_wrong(w, c, f, "failed", "");
        while (k < count && strcmp(trace, c->ways[k])) k++;
        if (k == count && !more) ok = print_wrong(w, c, f, "another way", trace);
        else if (k < count) seen |= 1u << k;
        free(trace);
    }
    for (uint32_t k = 0; ok && k < count; k++) if (!(seen >> k & 1)) ok = print_wrong(w, c, f, "never seen", c->ways[k]);
    return ok;
}

static bool one_wrong(World *w, const Types *t, const Case *c, ShapeOf of) {
    uint32_t before = w->cx->refusals.count;
    IrFunc *f = shape_func(w, c->text, type_of(w, t, c->type), of);
    if (!canonical(w, f) && refused_with(w, before, ONE_WHY_SOURCE)) return true;
    print_refusals(w, before);
    return print_wrong(w, c, f, "not refused", "");
}

/* Memory of the caller: it may be empty for a while, but not at the end. A borrowed one never. */
static bool parameters(World *w, const Types *t) {
    static const struct { IrConv conv; bool leaves, sets, ok; } ways[] = {
        {IR_INDIRECT_INOUT, true, true, true}, {IR_INDIRECT_INOUT, true, false, false}, {IR_INDIRECT_INOUT, false, false, true},
        {IR_INDIRECT_IN, true, false, true}, {IR_INDIRECT_IN_GUARANTEED, true, false, false},
    };
    bool ok = true;
    for (uint32_t n = 0; n < sizeof ways / sizeof *ways; n++) {
        uint32_t before = w->cx->refusals.count;
        const IrSig *sig = make_sig(w, &(SigText){.rep = IR_REP_THIN, .params = {slot(t->Solo, ways[n].conv)}});
        IrB b = begin(w, one_printf(w->cx->arena, "p%u", n), sig, NULL);
        bool borrowed = ways[n].conv == IR_INDIRECT_IN_GUARANTEED;
        IrValue *x = OP(&b, IR_CHECK_NONCOPYABLE_OP, AT(.number = borrowed ? IR_MOVE_NONE : IR_MOVE_ALL), param(&b, 0));
        if (ways[n].leaves) irb_destroy(&b, irb_load(&b, x, IR_F_TAKE));
        if (ways[n].sets) irb_assign(&b, CALL0(&b, declare(w, "makeSolo", make_sig(w, &(SigText){.rep = IR_REP_THIN, .results = {slot(t->Solo, IR_OUT_OWNED)}}), NULL)), x);
        irb_return(&b, NULL);
        bool good = canonical(w, b.f);
        if (good == ways[n].ok && (good || refused_with(w, before, ONE_WHY_SOURCE))) continue;
        ok = print_wrong(w, &cases[0], b.f, "parameter", "");
        print_refusals(w, before);
    }
    return ok;
}

/* test_all [programs [seed]]; test_all swift FOLDER PROGRAMS SEED; test_all texts FOLDER TEXT... */
int main(int argc, char **argv) {
    if (argc == 5 && !strcmp(argv[1], "swift")) return !write_swift(argv[2], (uint32_t)strtoul(argv[3], NULL, 10), strtoull(argv[4], NULL, 10));
    if (argc > 3 && !strcmp(argv[1], "texts")) return !write_swift_texts(argv[2], argv + 3, (uint32_t)argc - 3);
    World *w = world_new();
    const Types t = types_new(w);
    uint32_t bad = 0;
    for (size_t n = 0; n < sizeof cases / sizeof *cases; n++) bad += !one_case(w, &t, &cases[n], cases[n].type == OBJ ? OF_COPYABLE : OF_NONCOPYABLE);
    for (size_t n = 0; n < sizeof late / sizeof *late; n++) bad += !one_case(w, &t, &late[n], late[n].type == OBJ ? OF_COPYABLE : OF_NONCOPYABLE);
    for (size_t n = 0; n < sizeof dropped / sizeof *dropped; n++) bad += !one_case(w, &t, &dropped[n], OF_DROPPED);
    for (size_t n = 0; n < sizeof wrong / sizeof *wrong; n++) bad += !one_wrong(w, &t, &wrong[n], OF_NONCOPYABLE);
    bad += !one_wrong(w, &t, &(Case){"VLEG}", OBJ, {0}}, OF_COPYABLE);
    for (size_t n = 0; n < sizeof lent / sizeof *lent; n++) bad += !one_case(w, &t, &lent[n], OF_NONCOPYABLE);
    bad += !one_wrong(w, &t, &(Case){"VT}", SOLO, {0}}, OF_FIXED);
    bad += !parameters(w, &t);
    world_free(w);
    bad += !random_shapes(argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 10) : 3000, argc > 2 ? strtoull(argv[2], NULL, 10) : 1);
    printf("%s\n", bad ? "FAILED" : "ok");
    return bad != 0;
}
