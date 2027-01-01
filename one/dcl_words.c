/* dcl_words.c: what a declaration writes about its actor and about being Sendable, and where. See dcl_sendable.h. */
#include "dcl_in.h"

#include "dcl_sendable.h"

#include <string.h>

static bool in_word(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

/* Modifiers have no places in the tree. The word stands in front of the name, and closer to it than to any other. */
static SrcLoc word_before(OneCx *cx, const Dcl *d, const char *word) {
    const uint32_t length = (uint32_t)strlen(word);
    if (d->file >= cx->module->file_count) return d->loc;
    const StrView text = cx->module->files[d->file].text;
    if (d->loc.offset > text.len) return d->loc;
    uint32_t line = d->loc.line;
    for (uint32_t at = d->loc.offset; at > 0;) {
        at--;
        if (text.ptr[at] == '\n') line--;
        if (at + length > d->loc.offset || memcmp(text.ptr + at, word, length)) continue;
        if ((at && in_word(text.ptr[at - 1])) || in_word(text.ptr[at + length])) continue;
        uint32_t start = at;
        while (start && text.ptr[start - 1] != '\n') start--;
        return (SrcLoc){.offset = at, .len = length, .line = line, .col = at - start + 1};
    }
    return d->loc;
}

bool dcl_iso_words(OneCx *cx, const Dcl *d, DclIsoWords *out) {
    *out = (DclIsoWords){0};
    if (!d->ast || d->image) return true;
    const AstAttrList attrs = dcl_attrs(d);
    out->nonisolated = (dcl_mods(d) & MOD_NONISOLATED) != 0;
    if (out->nonisolated) out->nonisolated_at = word_before(cx, d, "nonisolated");
    for (uint32_t i = 0; i < attrs.count; i++) {
        const AstAttr *a = &attrs.items[i];
        const Dcl *meant = NULL;
        if (sv_eq_cstr(a->name, "@Sendable")) { out->sendable = true; out->sendable_at = a->loc; continue; }
        const DclAttr role = dcl_attr(cx, a, d->parent, d->file, &meant);
        if (role == DCL_ATTR_UNKNOWN) return false;
        if (role == DCL_ATTR_WRAPPER) out->wrapped = true;
        if (role == DCL_ATTR_GLOBAL_ACTOR) out->actors++;
    }
    if (!out->wrapped && d->kind == DCL_VAR) {
        const AstAccessor *accs = NULL;
        uint32_t count = 0;
        if (dcl_storage_ast(d, &accs, &count, NULL, NULL)) {
            for (uint32_t i = 0; i < count; i++) {
                if (accs[i].of_wrapper) { out->wrapped = true; break; }
            }
        }
    }
    return true;
}
