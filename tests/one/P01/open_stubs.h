/* open_stubs.h: which functions of one/ nobody has written yet; see one/stub.h. */
#ifndef RAPIDC_ONE_OPEN_STUBS_H
#define RAPIDC_ONE_OPEN_STUBS_H

#include "stub.h"

#include <mach-o/getsect.h>
#include <mach-o/ldsyms.h>

static inline const OneStub *stub_list(size_t *count) {
    unsigned long size = 0;
    const uint8_t *list = getsectiondata(&_mh_execute_header, "__DATA", ONE_STUB_LIST, &size);
    *count = size / sizeof(OneStub);
    return (const OneStub *)(const void *)list;
}

/* The function that is linked is the stub. */
static inline bool stub_is_open(void (*func)(void)) {
    unsigned long size = 0;
    const uint8_t *code = getsectiondata(&_mh_execute_header, "__TEXT", ONE_STUB_CODE, &size);
    uintptr_t at = (uintptr_t)func, from = (uintptr_t)code;
    return code && at >= from && at < from + size;
}

#endif /* RAPIDC_ONE_OPEN_STUBS_H */
