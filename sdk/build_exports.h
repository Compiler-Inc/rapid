/* build_exports.h: every symbol that the libraries of the SDK export, for the image. */
#ifndef BUILD_EXPORTS_H
#define BUILD_EXPORTS_H

#include "sdk_build.h"

typedef struct SdkBuildExport {
    StrView name;                 /* with its underscore */
    SdkModuleId module;           /* one that links the library */
} SdkBuildExport;

/* <M>.symbols.tsv of all modules, after sdk_resolve. A module whose symbols are all known gets SDK_MOD_EXPORTS. */
bool sdk_load_exports(SdkBuild *b);
void sdk_build_add_export(SdkBuild *b, StrView name, SdkModuleId module);      /* the name is not copied */

/* The sections of the image. Lists of modules go to `ids`, which starts at `first_id` of IDS. */
typedef struct SdkExportSections { SdkBytes names, blocks, slots, places, ids; } SdkExportSections;
bool sdk_make_exports(SdkBuild *b, uint32_t first_id, SdkExportSections *out);

#endif
