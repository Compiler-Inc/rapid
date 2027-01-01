/*
 * compare.h: reading, printing and comparing IR, for the test programs of this folder.
 */
#ifndef P07_COMPARE_H
#define P07_COMPARE_H

#include "../../P01/check.h"
#include "world.h"

#include <stdlib.h>
#include <time.h>

static inline char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot read %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    char *text = calloc(1, (size_t)size + 1);
    if (fread(text, 1, (size_t)size, f) != (size_t)size) exit(2);
    fclose(f);
    return text;
}

static inline IrModule *read_text(OneCx *cx, const char *text) {
    const char *why = NULL;
    IrModule *m = ir_parse(cx, text, &why);
    if (!m) fprintf(stderr, "not read: %s\n", why ? why : "without a reason");
    return m;
}
static inline const char *print_text(OneCx *cx, const IrModule *m) {
    OneText t = {.arena = cx->arena};
    ir_print(&t, m);
    return t.items;
}

static inline void first_difference(const char *want, const char *got) {
    uint32_t line = 1;
    const char *a = want, *b = got;
    for (; *want && *want == *got; want++, got++) if (*want == '\n') { line++; a = want + 1; b = got + 1; }
    if (!*want && !*got) return;
    fprintf(stderr, "line %u\n  want %.*s\n  got  %.*s\n", line, (int)strcspn(a, "\n"), a, (int)strcspn(b, "\n"), b);
}

/* ---- Equality by structure: both modules live in one context, so types, signatures and declarations are pointers. */

static inline bool same_value(const IrValue *a, const IrValue *b) {
    return a->ty == b->ty && a->is_addr == b->is_addr && a->own == b->own && a->id == b->id && a->uses == b->uses &&
           a->index == b->index && (a->def == NULL) == (b->def == NULL) && (a->var == NULL) == (b->var == NULL);
}
static inline bool same_attrs(const IrAttrs *a, const IrAttrs *b) {
    if (a->ty != b->ty || a->ty2 != b->ty2 || a->subs != b->subs || a->sig != b->sig || a->number != b->number ||
        a->index != b->index || a->flags != b->flags || a->conf_count != b->conf_count ||
        a->case_count != b->case_count || a->succ_count != b->succ_count || !sv_eq(a->text, b->text)) {
        return false;
    }
    bool same_decl = a->decl == b->decl || (a->decl && b->decl && dcl_is_local(a->decl) && dcl_is_local(b->decl) &&
                                            sv_eq(a->decl->name, b->decl->name));
    if (!same_decl || (a->func ? strcmp(a->func->symbol, b->func->symbol) : b->func != NULL)) return false;
    if (a->func2 ? strcmp(a->func2->symbol, b->func2->symbol) : b->func2 != NULL) return false;
    if (a->global ? strcmp(a->global->symbol, b->global->symbol) : b->global != NULL) return false;
    for (uint32_t i = 0; i < a->conf_count; i++) if (a->confs[i] != b->confs[i]) return false;
    for (uint32_t i = 0; i < a->case_count; i++) {
        if (a->cases[i].decl != b->cases[i].decl || a->cases[i].number != b->cases[i].number ||
            a->cases[i].is_default != b->cases[i].is_default) return false;
    }
    for (uint32_t i = 0; i < a->succ_count; i++) {
        if (a->succs[i].first != b->succs[i].first || a->succs[i].count != b->succs[i].count) return false;
    }
    return true;
}
static inline bool same_inst(const IrInst *a, const IrInst *b) {
    if (a->op != b->op || a->operand_count != b->operand_count || a->result_count != b->result_count) return false;
    for (uint32_t i = 0; i < a->operand_count; i++) if (a->operands[i]->id != b->operands[i]->id) return false;
    for (uint32_t i = 0; i < a->result_count; i++) if (!same_value(a->results[i], b->results[i])) return false;
    return same_attrs(&a->at, &b->at);
}
static inline bool same_func(const IrFunc *a, const IrFunc *b) {
    if (strcmp(a->symbol, b->symbol) || a->sig != b->sig || a->linkage != b->linkage || a->decl != b->decl ||
        a->generics != b->generics || a->stage != b->stage || a->is_declaration != b->is_declaration ||
        a->is_thunk != b->is_thunk || a->is_transparent != b->is_transparent || a->value_count != b->value_count ||
        a->opened_count != b->opened_count || a->blocks.count != b->blocks.count) {
        return false;
    }
    for (uint32_t n = 0; n < a->blocks.count; n++) {
        const IrInst *i = a->blocks.items[n]->first, *j = b->blocks.items[n]->first;
        for (; i && j; i = i->next, j = j->next) {
            if (same_inst(i, j)) continue;
            fprintf(stderr, "%s: %s differs\n", a->symbol, ir_op_info[i->op].name);
            return false;
        }
        if (i || j) return false;
    }
    return true;
}

#endif
