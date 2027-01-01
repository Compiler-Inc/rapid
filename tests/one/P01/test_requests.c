/* rq.c: one item per key, items that stay where they are, each run once. Uses only requests with names of their own. */
#include "check.h"

#include "em.h"

enum { MANY = 20000 };

static const char *selector(OneCx *cx, uint32_t i) {
    char name[32];                                 /* gone when the queue looks at it again */
    snprintf(name, sizeof(name), "do%u:", i);
    return rq_objc_selector(cx, sv_from_cstr(name), one_no_loc());
}

static void one_item_per_key(OneCx *cx) {
    Rq *q = cx->requests;
    uint32_t before = rq_count(q);
    const char *first = selector(cx, 0);
    const RqItem *item = rq_item(q, before);
    CHECK(first && item && item->symbol == first && item->state == RQ_WAITING);
    for (uint32_t i = 1; i < MANY; i++) selector(cx, i);
    CHECK(rq_count(q) == before + MANY);
    CHECK(rq_item(q, before) == item);
    CHECK_STR(item->key.text, "do0:");
    bool same = true;
    for (uint32_t i = 0; i < MANY; i++) same = same && selector(cx, i) == rq_item(q, before + i)->symbol;
    CHECK(same && rq_count(q) == before + MANY);
    CHECK(rq_item(q, rq_count(q)) == NULL);
}

static void keys_differ(OneCx *cx) {
    Dcl a = {.kind = DCL_CLASS}, b = {.kind = DCL_CLASS};
    Ty t = {.kind = TY_NOMINAL};
    const char *names[] = {
        rq_objc_class_ref(cx, &a, one_no_loc()), rq_objc_class_ref(cx, &b, one_no_loc()),
        rq_objc_protocol(cx, &a, one_no_loc()),  rq_box(cx, &t, NULL, one_no_loc()),
        rq_block_descriptor(cx, &t, NULL, NULL, one_no_loc()),
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        CHECK(names[i] != NULL);
        for (size_t k = 0; k < i; k++) CHECK(names[i] && names[k] && strcmp(names[i], names[k]) != 0);
    }
    CHECK(rq_objc_class_ref(cx, &a, one_no_loc()) == names[0]);
}

/* Closed, so that the queue refuses before it asks the real maker, which would want a real object. */
static void runs_once(OneCx *cx) {
    cx->cap_open[ONE_CAP_OBJC_CALLS] = cx->cap_open[ONE_CAP_CLOSURES] = 0;
    EmModule em = {.cx = cx};
    bool more = true;
    uint32_t mark = one_mark(cx), count = rq_count(cx->requests);
    CHECK(!rq_run_write(&em, &more) && !more);
    CHECK(one_mark(cx) == mark + count);
    bool failed = true;
    for (uint32_t i = 0; i < count; i++) failed = failed && rq_item(cx->requests, i)->state == RQ_FAILED;
    CHECK(failed);
    const OneRefusal *r = &cx->refusals.items[mark];
    CHECK(r->why == ONE_WHY_CLOSED && r->stage == ONE_DATA && r->symbol == rq_item(cx->requests, 0)->symbol);
    CHECK(rq_run_write(&em, &more) && one_mark(cx) == mark + count);
    CHECK(cx->symbol == NULL);
}

static void outside(OneCx *cx) {
    Rq *q = cx->requests;
    cx->requests = NULL;                           /* as in pipe_open */
    uint32_t mark = one_mark(cx);
    CHECK(selector(cx, 1) == NULL && !one_clean_since(cx, mark));
    cx->requests = q;
}

/* The names that one file asks for, in one text. `salt` changes what the file asks for. */
static const char *names_of_file(OneCx *cx, uint32_t salt) {
    OneText out = {.arena = cx->arena};
    for (uint32_t i = 0; i < 200; i++) one_text(&out, "%s\n", selector(cx, i * salt % 97));
    for (uint32_t i = 0; i < rq_count(cx->requests); i++)
        one_text(&out, "%s %s\n", rq_item(cx->requests, i)->symbol, rq_item(cx->requests, i)->key.text);
    return out.items;
}

/* A file is not changed by those that the same process compiled before it, or is compiling. */
static void files_do_not_mix(void) {
    OneCx *alone = one_test_cx("M"), *three[3];
    const char *want = names_of_file(alone, 3);
    for (uint32_t i = 0; i < 3; i++) three[i] = one_test_cx("M");
    (void)names_of_file(three[0], 5);
    (void)names_of_file(three[1], 7);
    CHECK_STR(names_of_file(three[2], 3), want);
    CHECK(strcmp(names_of_file(three[1], 11), want) != 0);
    for (uint32_t i = 0; i < 3; i++) one_test_cx_free(three[i]);
    one_test_cx_free(alone);
}

static void every_kind_has_a_maker(void) {
    for (uint32_t i = 0; i < RQ_KIND_COUNT; i++) {
        CHECK(!rq_makers[i].make_ir != !rq_makers[i].write);
        CHECK((rq_makers[i].make_ir != NULL) == (i < RQ_DISPATCH_THUNK));
    }
}

int main(void) {
    OneCx *cx = one_test_cx("M");
    one_item_per_key(cx);
    keys_differ(cx);
    runs_once(cx);
    outside(cx);
    every_kind_has_a_maker();
    files_do_not_mix();
    one_test_cx_free(cx);
    return check_done("requests");
}
