/*
 * standins.h: what lw_backdeploy.c gets from packages that are not there yet: the version of @backDeployed, the symbol of
 * the copy, and the typed trees of bodies in the library's interface, which come from a text here. It is compiled as part
 * of each test, so that these take the place of the real ones.
 */
#ifndef RAPIDC_ONE_P43_STANDINS_H
#define RAPIDC_ONE_P43_STANDINS_H

#include "open_stubs.h"
#include "tq.h"
#include "tt.h"

#include <stdlib.h>

#ifndef LIBRARY_HAS_IT_FROM
#define LIBRARY_HAS_IT_FROM (99u << 16)
#endif

#define tq_check_body checked_body
#define tt_build_body tree_of_body
const TqApi *checked_body(OneCx *cx, const Dcl *func);
TtBody *tree_of_body(OneCx *cx, const TqApi *tq, const Dcl *func);
#define dcl_back_deployed library_has_it_from
#define sym_back_deploy_copy symbol_of_copy
uint32_t library_has_it_from(OneCx *cx, const Dcl *func);
const char *symbol_of_copy(OneCx *cx, const Dcl *func);
#include "../../../one/lw_backdeploy.c"

uint32_t library_has_it_from(OneCx *cx, const Dcl *func) {
    (void)cx;
    return sv_eq_cstr(func->name, "early") ? 26u << 16 | 5u << 8 : LIBRARY_HAS_IT_FROM;
}

const char *symbol_of_copy(OneCx *cx, const Dcl *func) {
    const char *thunk = sym_back_deploy(cx, func);
    return thunk ? one_printf(cx->arena, "%.*sB", (int)strlen(thunk) - 1, thunk) : NULL;
}

/* The bodies by their declaration, in a hash table: the speed test has many. */
typedef struct Interface {
    TtBody **slots;
    uint32_t cap, trees_built;
} Interface;
static Interface interface;

static uint32_t interface_slot(const Dcl *func) {
    uint32_t at = (uint32_t)(((uintptr_t)func >> 4) * 2654435761u) & (interface.cap - 1);
    while (interface.slots[at] && interface.slots[at]->decl != func) at = (at + 1) & (interface.cap - 1);
    return at;
}

static inline void set_interface(OneCx *cx, const TtFile *file) {
    interface = (Interface){.cap = 16};
    while (interface.cap < file->bodies.count * 2) interface.cap *= 2;
    interface.slots = ONE_NEW_N(cx->arena, TtBody *, interface.cap);
    for (uint32_t i = 0; i < file->bodies.count; i++) {
        TtBody *body = file->bodies.items[i];
        interface.slots[interface_slot(body->decl)] = body;
    }
}

const TqApi *checked_body(OneCx *cx, const Dcl *func) {
    static const char checked = 0;                          /* only handed on */
    if (interface.cap && interface.slots[interface_slot(func)]) return (const TqApi *)(const void *)&checked;
    one_refuse(cx, ONE_CHECK, ONE_WHY_UNKNOWN, ONE_CAP_AVAILABILITY, one_no_loc(), "no body in the test");
    return NULL;
}

TtBody *tree_of_body(OneCx *cx, const TqApi *tq, const Dcl *func) {
    (void)cx; (void)tq;
    interface.trees_built++;
    return interface.slots[interface_slot(func)];
}

/* ---- Shared by the tests ---- */

static inline char *read_whole(Arena *arena, const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) { fprintf(stderr, "%s cannot be read; run this from the top of the tree\n", path); exit(1); }
    ONE_VEC(char) text = {0};
    for (int c; (c = getc(file)) != EOF;) *ONE_PUSH(arena, &text) = (char)c;
    *ONE_PUSH(arena, &text) = '\0';
    fclose(file);
    return text.items;
}

static inline void say_refusals(OneCx *cx, uint32_t from) {
    for (uint32_t i = from; i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        fprintf(stderr, "    %s, %s, %s: %s [%s]\n", one_stage_name(r->stage), one_why_name(r->why), one_cap_name(r->cap),
                r->text, r->place);
    }
}

/* Signatures need the ordered lists, calls need to know who defines a function. */
static bool can_run(void) {
    return !stub_is_open((void (*)(void))sym_link) && !stub_is_open((void (*)(void))dcl_cases) &&
           !stub_is_open((void (*)(void))dcl_fields);
}

#endif /* RAPIDC_ONE_P43_STANDINS_H */
