/* ck.c: how a rule reports, and the rules for the declarations of one file. */
#include "ck.h"
#include "dcl_in.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

bool ck_error_at(OneCx *cx, const char *place, SrcLoc loc, const char *id, const char *fmt, ...) {
    char text[1024];
    va_list args;
    va_start(args, fmt);
    (void)vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    return one_refuse_at(cx, place, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_BASE, loc, "%s [%s]", text, id);
}

/* ---- The words in front of a declaration ---- */

static bool is_word_at(StrView text, uint32_t at, const char *word, size_t size) {
    return size <= text.len - at && !memcmp(text.ptr + at, word, size) && (at + size == text.len || !dcl_is_word_char(text.ptr[at + size]));
}

/* The tree keeps the words as bits. This finds one between the start of the declaration and its name: behind an attribute
 * it can stand on another line. */
SrcLoc ck_word(OneCx *cx, const AstDecl *d, const char *word) {
    const StrView text = cx->file == ONE_NO_FILE ? sv_make("", 0) : cx->module->files[cx->file].text;
    const char *paren = strchr(word, '(');
    const size_t size = paren ? (size_t)(paren - word) : strlen(word);
    SrcLoc at = d->loc;
    uint32_t depth = 0;
    for (uint32_t i = d->loc.offset; d->loc.line && i < text.len;) {
        const char c = text.ptr[i];
        const uint32_t from = i;
        if (c == '/' && i + 1 < text.len && text.ptr[i + 1] == '/') {
            while (i < text.len && text.ptr[i] != '\n') i++;
        } else if (c == '/' && i + 1 < text.len && text.ptr[i + 1] == '*') {
            uint32_t nested = 0;
            do {
                const bool opens = i + 1 < text.len && text.ptr[i] == '/' && text.ptr[i + 1] == '*';
                const bool closes = i + 1 < text.len && text.ptr[i] == '*' && text.ptr[i + 1] == '/';
                if (text.ptr[i] == '\n') { at.line++; at.col = 0; }
                nested = nested + opens - closes;
                i += opens || closes ? 2 : 1;
            } while (nested && i < text.len);
            at.col = 1;                                                      /* close enough: only the line counts there */
            continue;
        } else if (c == '"') {
            for (i++; i < text.len && text.ptr[i] != '"' && text.ptr[i] != '\n'; i++) i += text.ptr[i] == '\\';
            i++;
        } else if (c == '\n') {
            i++;
            at.line++;
            at.col = 1;
            continue;
        } else if (dcl_is_word_char(c)) {
            if (!depth && (!from || text.ptr[from - 1] != '@') && is_word_at(text, i, word, size)) {
                uint32_t p = i + (uint32_t)size;
                while (p < text.len && text.ptr[p] == ' ') p++;
                const bool has_paren = p < text.len && text.ptr[p] == '(';
                const bool sets = has_paren && is_word_at(text, p + 1, "set", 3);
                if (paren ? has_paren : !sets) return (SrcLoc){.offset = i, .len = (uint32_t)size, .line = at.line, .col = at.col};
            }
            while (i < text.len && dcl_is_word_char(text.ptr[i])) i++;
        } else {
            if (!depth && (c == '{' || c == '=')) break;
            depth += c == '(';
            depth -= c == ')' && depth;
            i++;
        }
        at.col += i - from;
    }
    return d->loc;
}

/* ---- The declarations of one file ---- */

/* Where stock says it: at the name, else at the word that such a declaration has instead. */
SrcLoc ck_loc(OneCx *cx, const Dcl *d) {
    switch (d->kind) {
        case DCL_INIT: return ck_word(cx, d->ast, "init");
        case DCL_DEINIT: return ck_word(cx, d->ast, "deinit");
        case DCL_SUBSCRIPT: return ck_word(cx, d->ast, "subscript");
        case DCL_EXTENSION: return ck_word(cx, d->ast, "extension");
        default: return d->loc;
    }
}

static bool stands_at(StrView text, SrcLoc loc, StrView word) {
    if (!loc.line || loc.offset >= text.len) return false;
    const uint32_t from = loc.offset + (text.ptr[loc.offset] == '`');
    return word.len <= text.len - from && !memcmp(text.ptr + from, word.ptr, word.len);
}

bool ck_stands_at(OneCx *cx, SrcLoc loc, StrView word) {
    return cx->file != ONE_NO_FILE && stands_at(cx->module->files[cx->file].text, loc, word);
}

/* Not made by an expansion or by the compiler: the name stands in the text of the file. */
bool ck_is_written(OneCx *cx, const Dcl *d) { return d->file == cx->file && ck_is_written_in(cx, d); }

bool ck_is_written_in(OneCx *cx, const Dcl *d) {
    if (!d->ast || (d->flags & DCL_F_IMPLICIT) || d->file >= cx->module->file_count) return false;
    const StrView text = cx->module->files[d->file].text;
    if (!text.len) return d->loc.line != 0;                                  /* the text is not at hand */
    if (d->kind == DCL_EXTENSION) {                                          /* the name of the type counts */
        const AstType *t = dcl_plain_type(d->ast->as.type_decl.ext_type);
        return t && t->kind == TYPE_NAMED && stands_at(text, t->as.named.name.loc, t->as.named.name.name);
    }
    const char *word = d->kind == DCL_INIT ? "init" : d->kind == DCL_DEINIT ? "deinit" : d->kind == DCL_SUBSCRIPT ? "subscript" : NULL;
    return stands_at(text, ck_loc(cx, d), word ? sv_from_cstr(word) : d->name);
}

/* The type that `d`, a type or an extension, adds members to, if this is the first place in the file that does. */
static const Dcl *type_met_here(OneCx *cx, const Dcl *d) {
    if (d->kind != DCL_EXTENSION) return dcl_is_type(d) || d->kind == DCL_PROTOCOL ? d : NULL;
    const Dcl *type = dcl_rec(d)->body->nominal;
    const DclBody *b = type && type->file != cx->file ? dcl_rec(type)->body : NULL;
    for (uint32_t i = 0; b && i < b->extensions.count; i++)
        if (b->extensions.items[i]->file == cx->file) return b->extensions.items[i] == d ? type : NULL;
    return NULL;
}

/* An alias or an associated type that nobody uses is asked for by nobody else. */
static bool is_understood(OneCx *cx, const Dcl *d) {
    const DclVec *protocols;
    const Ty *superclass;
    if (d->kind == DCL_ASSOC) return dcl_heritage(cx, d, &protocols, &superclass);
    return d->kind != DCL_TYPEALIAS || ty_known(dcl_type(cx, d));
}

static void check_dcl(OneCx *cx, const Dcl *d, bool *understood) {
    if (dcl_rec(d)->local) return;
    *understood = *understood && is_understood(cx, d);
    if (d->kind == DCL_OPERATOR || d->kind == DCL_PRECEDENCE) {
        if (d->ast) ck_check_operator_decl(cx, d);
        return;
    }
    const DclBody *b = dcl_rec(d)->body;
    if (ck_is_written(cx, d)) {
        ck_check_access(cx, d);
        if (b) ck_check_type(cx, d);
        else if (d->kind == DCL_TYPEALIAS) ck_check_alias(cx, d);
        else ck_check_member(cx, d);
        ck_check_function_words(cx, d);
        ck_check_selector(cx, d);
        if (d->parent->kind != DCL_MODULE) ck_check_override(cx, d);
        if (d->kind == DCL_CLASS) ck_check_required(cx, d);
        if (d->parent->kind != DCL_MODULE) ck_check_objc(cx, d);
        else ck_check_main(cx, d);
    }
    if (!b) return;
    const Dcl *type = type_met_here(cx, d);
    if (type) {
        ck_check_names(cx, type);
        ck_check_stated(cx, type);
        ck_check_selectors(cx, type);
        ck_check_conformances(cx, type);
    }
    for (uint32_t i = 0; i < b->members.count; i++) check_dcl(cx, b->members.items[i], understood);
}

bool ck_file(OneCx *cx) {
    const DclFile *f = dcl_file_of(cx, cx->file);
    bool understood = true;
    dcl_settle(cx);
    ck_check_names(cx, NULL);
    for (uint32_t i = 0; f && i < f->top.count; i++) check_dcl(cx, f->top.items[i], &understood);
    return understood;
}

