/*
 * prelude_conf.h: conformances of the prelude's types, read from the lines that state them, until the reader of library
 * images answers for the prelude too. Weak: the real function takes its place without a change here. Conditions are not
 * looked at, which no fixture needs.
 */
#ifndef RAPIDC_P10_PRELUDE_CONF_H
#define RAPIDC_P10_PRELUDE_CONF_H

#include "dcl.h"

#include <string.h>

static const char *prelude;

/* Behind the colon of `protocol Name: `, or of `extension Name: ` and the like, if the line at `line` is one of these. */
static const char *stated_protocols(const char *line, size_t len, StrView name, bool of_protocol) {
    static const char *const words[] = {"protocol ", "extension ", "struct ", "class ", "enum "};
    for (uint32_t i = of_protocol ? 0 : 1; i < (of_protocol ? 1 : 5); i++) {
        const char *at = strnstr(line, words[i], len);
        if (!at) continue;
        at += strlen(words[i]);
        size_t left = len - (size_t)(at - line);
        if (left <= name.len || strncmp(at, name.ptr, name.len) != 0) continue;
        at += name.len;
        if (*at == '<') at += strcspn(at, ">\n") + 1;
        if (*at == ':') return at + 1;
    }
    return NULL;
}

/* Whether `name` states the protocol, itself or through one that inherits it. */
static bool states(StrView name, bool of_protocol, StrView proto, bool *implied) {
    const char *list;
    for (const char *line = prelude; *line; line += strcspn(line, "\n"), line += *line != 0) {
        if (!(list = stated_protocols(line, strcspn(line, "\n"), name, of_protocol))) continue;
        for (const char *p = list; *p && *p != '\n' && *p != '{' && strncmp(p, "where ", 6) != 0;) {
            size_t n = strspn(p, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_");
            StrView stated = sv_make(p, p[-1] == '~' ? 0 : (uint32_t)n);     /* `~Copyable` states nothing */
            if (stated.len && sv_eq(stated, proto)) return true;
            if (stated.len && states(stated, true, proto, implied)) return *implied = true;
            p += n ? n : 1;
        }
    }
    return false;
}

bool dcl_image_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl **where, bool *implied,
                           bool *unavailable);
__attribute__((weak)) bool dcl_image_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl **where,
                                                 bool *implied, bool *unavailable) {
    (void)cx;
    *implied = *unavailable = false;
    *where = states(type->name, false, proto->name, implied) ? type : NULL;
    return true;
}

#endif
