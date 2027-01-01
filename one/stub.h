/*
 * stub.h: how the *_stubs.c files define a function that nobody has written yet, and how one_test finds those that are
 * still open. For these files only.
 *
 * A stub is weak: a strong definition anywhere takes its place, and nothing else has to change. It refuses with
 * ONE_WHY_TODO and its own name where it can reach a context, and answers "not known". Its code lies in a section of its
 * own and every stub leaves a record, so a function is open exactly if its address is in that section.
 */
#ifndef RAPIDC_ONE_STUB_H
#define RAPIDC_ONE_STUB_H

#include "one.h"

#define ONE_STUB_CODE "__one_stub"
#define ONE_STUB_LIST "__one_stubs"

typedef struct OneStub {
    const char *name;
    void (*func)(void);
} OneStub;

/* STUB(result type, name, (parameters)) { body }   The prototype comes from the header. */
#define STUB(type, name, params) \
    __attribute__((used, no_sanitize("address"), section("__DATA," ONE_STUB_LIST))) \
    static const OneStub one_stub_##name = {#name, (void (*)(void))name}; \
    __attribute__((weak, section("__TEXT," ONE_STUB_CODE ",regular,pure_instructions"))) \
    type name params

/* Stubs do not use their parameters. */
#pragma clang diagnostic ignored "-Wunused-parameter"

#endif /* RAPIDC_ONE_STUB_H */
