#ifndef EXTNAME_MOD_H
#define EXTNAME_MOD_H

#define EXT_CAT_IN(a, b) a##b
#define EXT_CAT(a, b) EXT_CAT_IN(a, b)
#define EXT_ADD_PFX(s) EXT_CAT(TestPfx, EXT_CAT(_, s))
#define EXT_ADD_ULP(s) EXT_CAT(__USER_LABEL_PREFIX__, EXT_ADD_PFX(s))

#if defined(__PRAGMA_REDEFINE_EXTNAME) && !defined(__ASSEMBLER__)
#pragma redefine_extname ext_add EXT_ADD_ULP(ext_add)
#pragma redefine_extname ext_tag EXT_ADD_ULP(ext_tag)
#else
#define ext_add EXT_ADD_PFX(ext_add)
#define ext_tag EXT_ADD_PFX(ext_tag)
#endif

int ext_add(int a, int b);
extern const int ext_tag;

/* Verify Translation Phase 2 splices backslash-newline inside block comments within #define. */
#define EXT_MAKE_CB(name, argtype) \
    /* multi-line comment inside a macro \
     * must not break the continuation. */ \
    typedef argtype (*ext_##name##_cb)(argtype);

EXT_MAKE_CB(int, int)

#endif
