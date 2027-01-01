/* Contraction of floating-point products and sums in preprocessed C. */
#ifndef RAPIDC_ONE_C_FP_H
#define RAPIDC_ONE_C_FP_H

#include "arena.h"

#include <ctype.h>

/* The text after "#pragma ". Reassociation alone leaves contraction unchanged.
 * Return false if another floating-point setting would have to be modeled. */
static inline bool c_fp_pragma(StrView s, bool *apart) {
    static const char standard[] = "STDC FP_CONTRACT ", clauses[] = "clang fp ";
    if (sv_starts_with_cstr(s, standard)) {
        s.ptr += sizeof standard - 1;
        s.len -= sizeof standard - 1;
        while (s.len && isspace((unsigned char)*s.ptr)) { s.ptr++; s.len--; }
        while (s.len && isspace((unsigned char)s.ptr[s.len - 1])) s.len--;
        if (sv_eq_cstr(s, "OFF")) *apart = true;
        else if (sv_eq_cstr(s, "ON") || sv_eq_cstr(s, "DEFAULT")) *apart = false;
        else return false;
        return true;
    }
    if (!sv_starts_with_cstr(s, clauses)) return false;
    s.ptr += sizeof clauses - 1;
    s.len -= sizeof clauses - 1;
    bool any = false;
    while (s.len) {
        while (s.len && isspace((unsigned char)*s.ptr)) { s.ptr++; s.len--; }
        if (!s.len) break;
        const char *start = s.ptr;
        while (s.len && !isspace((unsigned char)*s.ptr)) { s.ptr++; s.len--; }
        const StrView clause = sv_make(start, (uint32_t)(s.ptr - start));
        if (sv_eq_cstr(clause, "contract(on)") || sv_eq_cstr(clause, "contract(fast)")) *apart = false;
        else if (sv_eq_cstr(clause, "contract(off)")) *apart = true;
        else if (!sv_eq_cstr(clause, "reassociate(on)")) return false;
        any = true;
    }
    return any;
}

#endif
