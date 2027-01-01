/*
 * main.c: writes an object with one function per operation and type. Each takes two addresses, to and from, does a few
 * instructions and returns a word. values.swift calls them and compares with what stock code does.
 */
#include "model.h"

#include <time.h>
#include <unistd.h>

typedef bool (*Handler)(EmFn *e, const IrInst *i);
static const Handler handlers[] = {
#define IR_OP(ID, name, operands, results, attributes, flags) [IR_##ID##_OP] = em_op_##name,
#include "ir_ops.def"
};
static EmFn *e;
static IrValue *to, *from;

static void begin(const char *what, const char *type) {
    frame_begin(e, one_printf(e->cx->arena, "_%s %s", what, type));
    static IrValue ends[2];
    ends[0] = (IrValue){.id = 0, .is_addr = true};
    ends[1] = (IrValue){.id = 1, .is_addr = true};
    to = &ends[0];
    from = &ends[1];
}
static void end(void) { frame_end(e); }

static uint32_t op_count;
static void run(IrInst i) {
    op_count++;
    frame_room(e, em_value_needs(e, &i));
    if (!handlers[i.op](e, &i) && em_ok(e)) one_todo(e->cx, ONE_EMIT, ONE_CAP_BASE, one_no_loc(), "a handler said no without a reason");
}

static void op(IrOp h, IrValue *a, IrValue *b, IrValue *result, IrAttrs at) {
    IrValue *operands[] = {a, b}, *results[] = {result};
    run((IrInst){.op = h, .operands = operands, .operand_count = b ? 2u : a ? 1u : 0u, .results = results,
                .result_count = result != NULL, .at = at});
}
#define AT(...) ((IrAttrs){__VA_ARGS__})
static IrValue *object(const char *type) { return frame_value(e, model(type), false); }
static IrValue *address(const char *type) { return frame_value(e, model(type), true); }
static IrValue *at(IrValue *a, const char *type) { a->ty = model(type); return a; }

static bool has_bits(const IrValue *v) { return e->homes[v->id].kind != EM_HOME_NONE; }

/* load and store belong to another package; here they are the value operations themselves. */
static IrValue *load(IrValue *a, const char *type, EmValueOp how) {
    IrValue *v = object(type);
    em_get_addr(e, 0, a);
    frame_room(e, em_value_op_needs(e, EM_COPY, v->ty));
    if (has_bits(v)) em_value_op(e, how, v->ty, em_home(e, v), (EmMem){0, 0});
    return v;
}
static void store(IrValue *v, IrValue *a) {
    em_get_addr(e, 0, a);
    if (has_bits(v)) em_value_op(e, EM_TAKE, v->ty, (EmMem){0, 0}, em_home(e, v));
}
static void answer(IrValue *v) { em_get(e, 9, v); em_store(e, 9, frame_result(), 8); }

/* ---- Every type ---- */

static void value_programs(const char *t, bool in_registers) {
    static const struct { const char *name; uint32_t flags; } ways[] = {
        {"copy", IR_F_INIT}, {"assign", 0}, {"take", IR_F_INIT | IR_F_TAKE}, {"takeAssign", IR_F_TAKE},
    };
    for (uint32_t i = 0; i < 4; i++) {
        begin(ways[i].name, t);
        op(IR_COPY_ADDR_OP, at(from, t), at(to, t), NULL, AT(.flags = ways[i].flags));
        end();
    }
    begin("destroy", t);
    op(IR_DESTROY_ADDR_OP, at(from, t), NULL, NULL, AT(0));
    end();
    begin("onStack", t);                                  /* through memory of the frame itself */
    IrValue *slot = frame_stack(e, model(t));
    if (((const Model *)(const void *)model(t))->info.fixed) {
        op(IR_COPY_ADDR_OP, at(from, t), slot, NULL, AT(.flags = IR_F_INIT));
        op(IR_COPY_ADDR_OP, slot, at(to, t), NULL, AT(.flags = IR_F_INIT));
        op(IR_DESTROY_ADDR_OP, slot, NULL, NULL, AT(0));
    }
    end();
    if (!in_registers) return;
    begin("pass", t);
    IrValue *v = load(from, t, EM_COPY), *copy = object(t);
    op(IR_COPY_VALUE_OP, v, NULL, copy, AT(0));
    op(IR_DESTROY_VALUE_OP, v, NULL, NULL, AT(0));
    store(copy, to);
    end();
}

/* ---- Structs and tuples ---- */

static void struct_programs(const char *t) {
    const Model *m = (const Model *)(const void *)model(t);
    IrOp make = ty_is(&m->ty, TY_TUPLE) ? IR_TUPLE_OP : IR_STRUCT_OP;
    IrOp split = ty_is(&m->ty, TY_TUPLE) ? IR_DESTRUCTURE_TUPLE_OP : IR_DESTRUCTURE_STRUCT_OP;
    IrValue *parts[MAX_PARTS], *whole;
    for (int extract = 0; extract < 2; extract++) {
        begin(extract ? "extract" : "rebuild", t);
        whole = load(from, t, EM_COPY);
        for (uint32_t i = 0; i < m->part_count; i++) {
            parts[i] = frame_value(e, m->parts[i], false);
            const Dcl *field = ty_is(&m->ty, TY_TUPLE) ? NULL : model_field(&m->ty, i);
            if (extract) op(field ? IR_STRUCT_EXTRACT_OP : IR_TUPLE_EXTRACT_OP, whole, NULL, parts[i], AT(.decl = field, .index = i));
        }
        if (!extract) run((IrInst){.op = split, .operands = &whole, .operand_count = 1, .results = parts, .result_count = m->part_count});
        IrValue *again = object(t);
        run((IrInst){.op = make, .operands = parts, .operand_count = m->part_count, .results = &again, .result_count = 1});
        store(again, to);
        end();
    }
    for (uint32_t i = 0; i < m->part_count; i++) {
        begin(one_printf(e->cx->arena, "address%u", i), t);
        IrValue *part = frame_value(e, m->parts[i], true);
        IrOp h = ty_is(&m->ty, TY_TUPLE) ? IR_TUPLE_ELEMENT_ADDR_OP : IR_STRUCT_ELEMENT_ADDR_OP;
        op(h, at(from, t), NULL, part, AT(.decl = ty_is(&m->ty, TY_TUPLE) ? NULL : model_field(&m->ty, i), .index = i));
        answer(part);
        end();
    }
}

/* ---- Enums ---- */

static void enum_programs(const char *t) {
    const Model *m = (const Model *)(const void *)model(t);
    const uint32_t n = m->case_count;
    IrCase cases[MAX_CASES];
    for (uint32_t i = 0; i < n; i++) cases[i] = (IrCase){.decl = model_case(&m->ty, i)};
    begin("tag", t);
    frame_room(e, (EmNeeds){0, 1});
    em_get_addr(e, 13, from);
    em_enum_tag(e, &m->ty, (EmMem){13, 0}, 9);
    em_store(e, 9, frame_result(), 8);
    end();
    for (uint32_t i = 0; i < n; i++) {
        const Ty *p = m->cases[i].payload;
        const IrAttrs decl = {.decl = cases[i].decl};
        begin(one_printf(e->cx->arena, "inject%u", i), t);      /* `from`: the payload, taken */
        at(to, t);
        if (p) {
            IrValue *room = frame_value(e, p, true);
            op(IR_INIT_ENUM_DATA_ADDR_OP, to, NULL, room, decl);
            from->ty = p;
            op(IR_COPY_ADDR_OP, from, room, NULL, AT(.flags = IR_F_INIT | IR_F_TAKE));
        }
        op(IR_INJECT_ENUM_ADDR_OP, to, NULL, NULL, decl);
        end();
        if (p) {
            begin(one_printf(e->cx->arena, "take%u", i), t);    /* `from`: the enum, taken apart */
            IrValue *room = frame_value(e, p, true);
            op(IR_TAKE_ENUM_DATA_ADDR_OP, at(from, t), NULL, room, decl);
            to->ty = p;
            op(IR_COPY_ADDR_OP, room, to, NULL, AT(.flags = IR_F_INIT | IR_F_TAKE));
            end();
        }
        if (m->dynamic) continue;
        begin(one_printf(e->cx->arena, "make%u", i), t);
        IrValue *payload = p ? load(from, ((const Model *)(const void *)p)->name, EM_TAKE) : NULL, *v = object(t);
        op(IR_ENUM_OP, payload, NULL, v, AT(.ty = &m->ty, .decl = cases[i].decl));
        store(v, to);
        end();
        if (!p) continue;
        begin(one_printf(e->cx->arena, "data%u", i), t);
        IrValue *whole = load(from, t, EM_TAKE), *data = frame_value(e, p, false);
        op(IR_UNCHECKED_ENUM_DATA_OP, whole, NULL, data, decl);
        store(data, to);
        end();
    }
    for (uint32_t only = 0; only <= n; only++) {                /* all cases; or one and a default */
        IrCase some[2] = {cases[only % n], {.is_default = true}};
        uint32_t count = only == n ? n : n == 1 ? 1 : 2;
        const IrCase *list = only == n ? cases : some;
        const char *which = only == n ? "" : one_printf(e->cx->arena, "%u", only);
        IrBlock blocks[MAX_CASES];
        IrSucc succs[MAX_CASES];
        int labels[MAX_CASES];
        for (int in_memory = m->dynamic; in_memory < 2; in_memory++) {
            begin(one_printf(e->cx->arena, "%s%s", in_memory ? "switchAddr" : "switch", which), t);
            IrValue *params[MAX_CASES][2], *v = in_memory ? at(from, t) : load(from, t, EM_COPY), *number = object("Int");
            em_const(e, 9, 1000);
            em_put(e, 9, number);
            e->labels = labels;
            for (uint32_t k = 0; k < count; k++) {
                const Ty *p = list[k].is_default ? &m->ty : m->cases[only == n ? k : only].payload;
                blocks[k] = (IrBlock){.id = k};
                uint32_t given = !in_memory && p;             /* the payload, then what the edge carries */
                if (given) params[k][0] = frame_value(e, p, false);
                params[k][given] = object("Int");
                blocks[k].params.items = params[k];
                blocks[k].params.count = given + 1;
                succs[k] = (IrSucc){&blocks[k], 1, 1};
                labels[k] = em_label(e);
            }
            int done = em_label(e);
            op(in_memory ? IR_SWITCH_ENUM_ADDR_OP : IR_SWITCH_ENUM_OP, v, number, NULL,
               AT(.cases = list, .case_count = count, .succs = succs, .succ_count = count));
            for (uint32_t k = 0; k < count; k++) {
                em_place(e, labels[k]);
                if (blocks[k].params.count == 2) store(params[k][0], to);
                em_get(e, 9, params[k][blocks[k].params.count - 1]);
                em_word(e, me_add_imm(9, 9, k + 1));
                em_store(e, 9, frame_result(), 8);
                em_jump(e, done);
            }
            em_place(e, done);
            end();
        }
    }
    begin("select", t);
    IrValue *operands[MAX_CASES + 1] = {at(from, t)}, *result = object("Int");
    for (uint32_t i = 0; i < n; i++) {
        operands[i + 1] = object("Int");
        em_const(e, 9, 100 + i);
        em_put(e, 9, operands[i + 1]);
    }
    run((IrInst){.op = IR_SELECT_ENUM_ADDR_OP, .operands = operands, .operand_count = n + 1, .results = &result, .result_count = 1,
                                        .at = {.cases = cases, .case_count = n}});
    answer(result);
    end();
}

/* ---- Existentials ---- */

static void exist_programs(void) {
    static const char *const values[] = {"Int", "Big", "T", "Vector", "S2", "HasWeak"};
    const Conf *p = &conf_p, *q = &conf_q, *error = &conf_error;
    for (uint32_t i = 0; i < 6; i++) {
        begin("intoP", values[i]);
        IrValue *room = address(values[i]);
        op(IR_INIT_EXISTENTIAL_ADDR_OP, at(to, "P"), NULL, room, AT(.ty = model(values[i]), .ty2 = model(values[i]), .confs = &p, .conf_count = 1));
        op(IR_COPY_ADDR_OP, at(from, values[i]), room, NULL, AT(.flags = IR_F_INIT));
        end();
        begin("room", values[i]);                         /* made and given back without a value */
        room = address(values[i]);
        op(IR_INIT_EXISTENTIAL_ADDR_OP, at(to, "Any"), NULL, room, AT(.ty = model(values[i]), .ty2 = model(values[i])));
        op(IR_DEINIT_EXISTENTIAL_ADDR_OP, to, NULL, NULL, AT(0));
        end();
    }
    for (uint32_t mutable = 0; mutable < 2; mutable++) {
        begin(mutable ? "openMutable" : "open", "P");
        IrValue *value = address("opened P");
        op(IR_OPEN_EXISTENTIAL_ADDR_OP, at(from, "P"), NULL, value, AT(.ty = value->ty, .flags = mutable ? IR_F_MUTABLE : 0));
        if (!mutable) op(IR_COPY_ADDR_OP, value, at(to, "opened P"), NULL, AT(.flags = IR_F_INIT));
        answer(value);
        end();
    }
    begin("intoQ", "C");
    IrValue *c = load(from, "C", EM_COPY), *box = object("Q");
    op(IR_INIT_EXISTENTIAL_REF_OP, c, NULL, box, AT(.ty = box->ty, .confs = &q, .conf_count = 1));
    store(box, to);
    end();
    begin("open", "Q");
    IrValue *v = load(from, "Q", EM_TAKE), *ref = object("opened Q"), *meta = object("Int");
    op(IR_OPEN_EXISTENTIAL_REF_OP, v, NULL, ref, AT(.ty = ref->ty));
    em_metadata(e, 9, ref->ty);
    em_put(e, 9, meta);
    answer(meta);
    end();
    begin("intoError", "E1");
    box = object("Error");
    IrValue *room = address("E1");
    op(IR_ALLOC_ERROR_BOX_OP, NULL, NULL, box, AT(.ty = model("Error"), .ty2 = model("E1"), .confs = &error, .conf_count = 1));
    op(IR_PROJECT_ERROR_BOX_OP, box, NULL, room, AT(.ty = room->ty));
    op(IR_COPY_ADDR_OP, at(from, "E1"), room, NULL, AT(.flags = IR_F_INIT));
    store(box, to);
    end();
    begin("room", "E1");
    box = object("Error");
    op(IR_ALLOC_ERROR_BOX_OP, NULL, NULL, box, AT(.ty = model("Error"), .ty2 = model("E1"), .confs = &error, .conf_count = 1));
    op(IR_DEALLOC_ERROR_BOX_OP, box, NULL, NULL, AT(.ty = model("E1")));
    end();
    begin("open", "Error");
    v = load(from, "Error", EM_TAKE);
    room = address("opened Error");
    op(IR_OPEN_ERROR_BOX_OP, v, NULL, room, AT(.ty = room->ty));
    op(IR_COPY_ADDR_OP, room, at(to, "opened Error"), NULL, AT(.flags = IR_F_INIT));
    end();

    static const char *const metas[][2] = {{"P", "P.Type"}, {"Any", "Any.Type"}, {"Q", "Q.Type"}, {"Error", "Error.Type"},
                                           {"C", "C.Type"}, {"NSObject", "NSObject.Type"}, {"C", "objc C.Type"}, {"T", "T.Type"}};
    for (uint32_t i = 0; i < 8; i++) {
        begin(i == 6 ? "objcTypeOf" : "typeOf", metas[i][0]);
        IrValue *type = object(metas[i][1]);
        op(i < 4 ? IR_EXISTENTIAL_METATYPE_OP : IR_VALUE_METATYPE_OP, at(from, metas[i][0]), NULL, type, AT(.ty = type->ty));
        store(type, to);
        end();
    }
    begin("intoMeta", "P");                               /* from C.Type; opened again */
    IrValue *type = load(from, "C.Type", EM_TAKE), *exist = object("P.Type"), *opened = object("opened P.Type");
    op(IR_INIT_EXISTENTIAL_META_OP, type, NULL, exist, AT(.ty = exist->ty, .confs = &p, .conf_count = 1));
    store(exist, to);
    op(IR_OPEN_EXISTENTIAL_META_OP, exist, NULL, opened, AT(.ty = opened->ty));
    em_metadata(e, 9, model("opened P"));
    em_store(e, 9, frame_result(), 8);
    end();
}

/* ---- Casts ---- */

static void cast_programs(void) {
    static const char *const pairs[][2] = {{"Any", "Int"}, {"Any", "C"}, {"Any", "P"}, {"Any", "String"}, {"Int", "Any"}, {"Any", "Big"}};
    static const char *const refs[][2] = {{"C", "D"}, {"AnyObject", "C"}, {"AnyObject", "Q"}, {"AnyObject", "String"}, {"Any.Type", "P.Type"},
                                          {"Error", "E1"}};
    static const char *const how[] = {"castAlways", "castOnSuccess", "castCopy"};
    IrBlock blocks[2];
    IrSucc succs[2] = {{&blocks[0], 2, 0}, {&blocks[1], 2, 0}};
    int labels[2];
    e->labels = labels;
    for (uint32_t i = 0; i < 6; i++) {
        const char *name = one_printf(e->cx->arena, "%s to %s", pairs[i][0], pairs[i][1]);
        const IrAttrs types = {.ty = model(pairs[i][0]), .ty2 = model(pairs[i][1])};
        begin("castMust", name);
        op(IR_UNCONDITIONAL_CAST_OP, at(from, pairs[i][0]), at(to, pairs[i][1]), NULL, types);
        end();
        for (uint32_t take = 0; take < 3; take++) {
            begin(how[take], name);
            blocks[0] = (IrBlock){.id = 0};
            blocks[1] = (IrBlock){.id = 1};
            labels[0] = em_label(e);
            labels[1] = em_label(e);
            IrAttrs a = types;
            a.number = take;
            a.succs = succs;
            a.succ_count = 2;
            op(IR_CHECKED_CAST_ADDR_BR_OP, at(from, pairs[i][0]), at(to, pairs[i][1]), NULL, a);
            em_place(e, labels[0]);
            em_const(e, 9, 1);
            em_store(e, 9, frame_result(), 8);
            em_place(e, labels[1]);
            end();
        }
    }
    succs[0].first = succs[1].first = 1;
    succs[0].count = succs[1].count = 1;
    for (uint32_t i = 0; i < 6; i++) {
        const char *name = one_printf(e->cx->arena, "%s to %s", refs[i][0], refs[i][1]);
        const IrAttrs types = {.ty = model(refs[i][0]), .ty2 = model(refs[i][1])};
        begin("mustRef", name);
        IrValue *v = load(from, refs[i][0], EM_COPY), *result = object(refs[i][1]);
        op(IR_UNCONDITIONAL_CAST_REF_OP, v, NULL, result, types);
        store(result, to);
        end();
        begin("castRef", name);                           /* on failure the operand is destroyed */
        v = load(from, refs[i][0], EM_COPY);
        IrValue *yes[] = {object(refs[i][1]), object("Int")}, *no[] = {object(refs[i][0]), object("Int")}, *number = object("Int");
        em_const(e, 9, 1);
        em_put(e, 9, number);
        blocks[0] = (IrBlock){.id = 0, .params = {.items = yes, .count = 2}};
        blocks[1] = (IrBlock){.id = 1, .params = {.items = no, .count = 2}};
        labels[0] = em_label(e);
        labels[1] = em_label(e);
        int done = em_label(e);
        IrAttrs a = types;
        a.succs = succs;
        a.succ_count = 2;
        op(IR_CHECKED_CAST_BR_OP, v, number, NULL, a);
        em_place(e, labels[0]);
        store(yes[0], to);
        answer(yes[1]);
        em_jump(e, done);
        em_place(e, labels[1]);
        op(IR_DESTROY_VALUE_OP, no[0], NULL, NULL, AT(0));
        em_place(e, done);
        end();
    }
    begin("toObjC", "C.Type");
    IrValue *meta = load(from, "C.Type", EM_TAKE), *cls = object("objc C.Type"), *back = object("C.Type");
    op(IR_THICK_TO_OBJC_META_OP, meta, NULL, cls, AT(.ty = cls->ty));
    op(IR_OBJC_TO_THICK_META_OP, cls, NULL, back, AT(.ty = back->ty));
    store(back, to);
    answer(cls);
    end();
    begin("plainActor", "Q?");
    IrValue *isolation = load(from, "ImplicitActor", EM_TAKE), *plain = object("Q?");
    op(IR_VALUE_CAST_OP, isolation, NULL, plain, AT(.ty = plain->ty));
    store(plain, to);
    end();
}

/* ---- References and classes ---- */

static void ref_programs(void) {
    static const char *const refs[][2] = {{"weak C", "C?"}, {"weak NSObject", "NSObject?"}, {"unowned C", "C"}, {"unowned NSObject", "NSObject"},
                                          {"unmanaged C", "C"}, {"weak Q", "Q?"}};
    for (uint32_t i = 0; i < 6; i++) {
        value_programs(refs[i][0], false);
        for (uint32_t take = 0; take < 2; take++) {
            begin(take ? "takeRef" : "loadRef", refs[i][0]);
            IrValue *v = object(refs[i][1]);
            op(IR_LOAD_REF_OP, at(from, refs[i][0]), NULL, v, AT(.flags = take ? IR_F_TAKE : 0));
            store(v, to);
            end();
        }
        for (uint32_t assign = 0; assign < 2; assign++) {
            begin(assign ? "assignRef" : "storeRef", refs[i][0]);
            IrValue *v = load(from, refs[i][1], EM_COPY);
            op(IR_STORE_REF_OP, v, at(to, refs[i][0]), NULL, AT(.flags = assign ? IR_F_ASSIGN : IR_F_INIT));
            op(IR_DESTROY_VALUE_OP, v, NULL, NULL, AT(0));
            end();
        }
    }
}

static void class_programs(void) {
    begin("alloc", "C");                                  /* fields from two words at `from` */
    IrValue *object_c = object("C"), *field = address("Int"), *second = address("Int");
    op(IR_ALLOC_REF_OP, NULL, NULL, object_c, AT(.ty = model("C")));
    op(IR_REF_ELEMENT_ADDR_OP, object_c, NULL, field, AT(.decl = model_field(model("C"), 0)));
    op(IR_COPY_ADDR_OP, at(from, "Int"), field, NULL, AT(.flags = IR_F_INIT));
    op(IR_REF_ELEMENT_ADDR_OP, object_c, NULL, second, AT(.decl = model_field(model("C"), 1)));
    op(IR_COPY_ADDR_OP, from, second, NULL, AT(.flags = IR_F_INIT));
    store(object_c, to);
    end();
    begin("allocAndFree", "C");
    IrValue *meta = load(from, "C.Type", EM_TAKE);
    object_c = object("C");
    op(IR_ALLOC_REF_DYNAMIC_OP, meta, NULL, object_c, AT(.ty = model("C")));
    op(IR_DEALLOC_REF_OP, object_c, NULL, NULL, AT(0));
    object_c = object("C");
    op(IR_ALLOC_REF_OP, NULL, NULL, object_c, AT(.ty = model("C")));
    op(IR_DEALLOC_PARTIAL_REF_OP, object_c, meta, NULL, AT(0));
    end();
    begin("alloc", "N");
    IrValue *n = object("N");
    op(IR_ALLOC_REF_OP, NULL, NULL, n, AT(.ty = n->ty, .flags = IR_F_OBJC));
    store(n, to);
    end();
    static const char *const elements[] = {"UInt8", "Int32", "S1", "Vector", "T"};
    for (uint32_t i = 0; i < 5; i++) {
        begin("allocTail", elements[i]);                  /* `from`: how many; answers where they start */
        IrValue *count = load(from, "Int", EM_COPY), *tail = object("Tail"), *first = address(elements[i]);
        op(IR_ALLOC_REF_OP, count, NULL, tail, AT(.ty = tail->ty, .ty2 = first->ty));
        op(IR_REF_TAIL_ADDR_OP, tail, NULL, first, AT(.ty = first->ty));
        store(tail, to);
        answer(first);
        end();
    }
    begin("project", "Tree");
    IrValue *whole = load(from, "Tree", EM_TAKE), *box = object("NativeObject"), *inside = address("Int");
    op(IR_UNCHECKED_ENUM_DATA_OP, whole, NULL, box, AT(.decl = model_case(model("Tree"), 0)));
    op(IR_PROJECT_ENUM_BOX_OP, box, NULL, inside, AT(.decl = model_case(model("Tree"), 0)));
    answer(inside);
    end();
    begin("same", "Block?");                              /* whether a copy is the same block */
    IrValue *block = load(from, "Block?", EM_TAKE), *copy = object("Block?");
    op(IR_COPY_VALUE_OP, block, NULL, copy, AT(0));
    store(copy, to);
    end();
}

static void type_programs(void) {
    static const char *const unique[] = {"C", "C?", "NSObject", "BridgeObject", "NativeObject", "AnyObject"};
    for (uint32_t i = 0; i < 6; i++) {
        begin("unique", unique[i]);
        IrValue *yes = object("Int1");
        op(IR_IS_UNIQUE_OP, at(from, unique[i]), NULL, yes, AT(0));
        answer(yes);
        end();
    }
    begin("metatype", "C");
    IrValue *thin = object("thin Int.Type"), *thick = object("C.Type"), *objc = object("objc C.Type"), *cls = object("objc C.Type");
    op(IR_METATYPE_OP, NULL, NULL, thin, AT(.ty = model("Int"), .number = TY_META_THIN));
    op(IR_METATYPE_OP, NULL, NULL, thick, AT(.ty = model("C"), .number = TY_META_THICK));
    op(IR_METATYPE_OP, NULL, NULL, objc, AT(.ty = model("C"), .number = TY_META_OBJC));
    op(IR_OBJC_CLASS_OP, NULL, NULL, cls, AT(.ty = model("C")));
    store(thick, to);
    store(objc, from);
    answer(cls);
    end();
    begin("allocAndFree", "Actor");
    IrValue *actor = object("Actor");
    op(IR_ALLOC_REF_OP, NULL, NULL, actor, AT(.ty = actor->ty));
    em_get(e, 0, actor);
    em_runtime(e, "swift_defaultActor_initialize");
    op(IR_DEALLOC_REF_OP, actor, NULL, NULL, AT(0));
    end();
}

/* A type the runtime alone can lay out: a tuple. */
static void dynamic_tuple_program(void) {
    for (uint32_t i = 0; i < 3; i++) {
        begin(one_printf(e->cx->arena, "address%u", i), "DynamicPair");
        IrValue *part = address("Int");
        op(IR_TUPLE_ELEMENT_ADDR_OP, at(from, "DynamicPair"), NULL, part, AT(.index = i));
        answer(part);
        end();
    }
}

static double seconds(void) { return (double)clock() / CLOCKS_PER_SEC; }

int main(int argc, char **argv) {
    static const char *const values[] = {
        "Int", "UInt8", "S1", "S2", "S3", "String", "Pair", "Big", "Fn", "Block", "C", "NSObject", "Q", "Error", "AnyObject", "Plain",
        "C?", "NSObject?", "String?", "Block?", "Q?", "Byte3", "Spare", "Tagged", "Nested", "Deep", "Unit", "Spare?", "Tree",
    };
    static const char *const in_memory[] = {"P", "Any", "T", "T?", "Generic", "HasWeak"};
    static const char *const structs[] = {"S1", "S2", "S3", "String", "Pair", "Big"};
    static const char *const enums[] = {"Plain", "C?", "String?", "Byte3", "Spare", "Tagged", "Nested", "Deep", "Unit", "Spare?", "T?", "Generic"};
    static CgModule cg;
    char path[] = "/tmp/one-p28.XXXXXX";              /* without an argument: only whether everything can be written */
    if (argc > 2 || (argc < 2 && mkstemp(path) < 0)) return 2;
    OneCx *cx = one_test_cx("P28");
    cg_mod_init(&cg, "P28");
    EmModule em = {.cx = cx, .cg = &cg, .me = &cg.me};
    model_all(cx);
    double start = seconds();
    e = frame_new(&em);
    for (uint32_t i = 0; i < sizeof values / sizeof *values; i++) value_programs(values[i], true);
    for (uint32_t i = 0; i < sizeof in_memory / sizeof *in_memory; i++) value_programs(in_memory[i], false);
    for (uint32_t i = 0; i < sizeof structs / sizeof *structs; i++) struct_programs(structs[i]);
    for (uint32_t i = 0; i < sizeof enums / sizeof *enums; i++) enum_programs(enums[i]);
    exist_programs();
    cast_programs();
    ref_programs();
    class_programs();
    type_programs();
    dynamic_tuple_program();
    double micros = (seconds() - start) * 1e6;
    frame_begin(e, "_tableAddress");
    me_emit_adr_sym(em.me, cg.secs.text, 9, "_p28_table");
    em_store(e, 9, frame_result(), 8);
    frame_end(e);
    me_align(em.me, cg.secs.data, 3);
    me_def_here(em.me, "_p28_table", cg.secs.data, true, false, false);
    for (uint32_t i = 0; i < SLOT_COUNT; i++) {                 /* "slot <type>": where its metadata goes */
        if (i < model_count) me_def_here_alt(em.me, one_printf(cx->arena, "_slot %s", models[i]->name), cg.secs.data, true, false, false);
        me_emit_u64(em.me, cg.secs.data, 0);
    }
    for (uint32_t i = 0; i < cx->refusals.count && i < 20; i++) {
        fprintf(stderr, "%s: %s\n", cx->refusals.items[i].place, cx->refusals.items[i].text);
    }
    printf("%zu bytes of code for %u instructions, %u refusals, %.0f us\n", em.me->secs[cg.secs.text].len, op_count, cx->refusals.count, micros);
    bool ok = !cx->refusals.count && me_ok(em.me) && me_write_obj_plat(em.me, argc > 1 ? argv[1] : path, PLATFORM_MACOS, 15u << 16, 15u << 16);
    if (me_error(em.me)) fprintf(stderr, "%s\n", me_error(em.me));
    if (argc < 2) unlink(path);
    cg_mod_free(&cg);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}
