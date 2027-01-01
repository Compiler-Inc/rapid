/*
 * dcl_image.h: what only an image knows about its declarations, for those who name symbols or compile library bodies.
 * Everything else is answered by the functions of dcl.h.
 */
#ifndef RAPIDC_ONE_DCL_IMAGE_H
#define RAPIDC_ONE_DCL_IMAGE_H

#include "dcl.h"
#include "sdk_image.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The declaration with that id. NULL: it cannot be read. */
const Dcl *dcl_image_decl(OneCx *cx, SdkDeclId id);
/* The open image, which the checker reads the same declarations from. NULL without one. */
SdkImage *dcl_sdk_image(OneCx *cx);
/* The image mapped early for `#if canImport(...)`, without entering modules or reporting errors. NULL without one. */
SdkImage *dcl_peek_sdk_image(OneCx *cx);
/* The modules that any file of the module being compiled imports, with what those re-export. NULL without an image. */
const SdkScope *dcl_image_scope(OneCx *cx);
/* Whether the libraries of that module are linked: it is in the scope, or something there imports it. */
bool dcl_image_imports_part(OneCx *cx, SdkModuleId id);     /* `import M.S` in a file of the module being compiled */
bool dcl_image_is_linked(OneCx *cx, SdkModuleId id);
/* Whether `d` is of a module of the SDK whose symbols the image knows all. A symbol of it that no library has is nowhere. */
bool dcl_image_has_exports_of(OneCx *cx, const Dcl *d);
/* Whether the module of the first can name what the module of the second declares. Both come from an image. */
bool dcl_image_sees(OneCx *cx, const Dcl *from, const Dcl *d);
/* The folder that an image describes: <platform>/Developer with its SDKs and the modules beside them, such as those for
 * tests, or the SDK when it lies somewhere else. NULL: there is no such SDK. */
const char *dcl_platform_folder(Arena *arena, const char *sdk);
/* Whether everything that is imported comes from the image. */
bool dcl_image_has_all_imports(OneCx *cx);
/* The name in the library, without the leading underscore of the object format. For an accessor `kind` SDK_SYM_ENTITY is
 * the accessor itself. NULL: not from an image, or the library does not export it. */
const char *dcl_image_symbol(OneCx *cx, const Dcl *d, SdkSymbolKind kind);
const char *dcl_image_entity(OneCx *cx, const Dcl *d);      /* what stock names it, exported or not; NULL: not known */
/* The function that makes the default of that parameter, likewise. NULL unless DclParam.def is DCL_DEF_GENERATOR. */
const char *dcl_image_default_symbol(OneCx *cx, const Dcl *d, uint32_t param);
/* The modules whose libraries this module may need, directly or through what it imports. False: the image is damaged. The
 * list lives as long as the scratch memory. */
bool dcl_image_modules(OneCx *cx, SdkIds *out);
/* The mapped files are closed; nothing about their declarations may be asked afterwards. */
void dcl_close_images(OneModule *module);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_DCL_IMAGE_H */
