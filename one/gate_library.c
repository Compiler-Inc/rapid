/*
 * gate_library.c: whether a library or a module of the same build that this module can link has a symbol, and since when.
 * The image of the SDK has the complete list of each library, the image of a module what its declarations promise. NO is
 * said only when the lists of everything that the module imports are complete.
 */
#include "dcl_image.h"
#include "gate_expected.h"
#include "module_image.h"
#include "../sdk/target.h"

#include <string.h>

/* "arm64-apple-ios27.3-simulator". 0: not understood. */
static uint32_t platform_of(const char *target, uint32_t *version) {
    const SdkPlatform *p = sdk_platform_from_system(sdk_target_system(target));
    *version = sdk_target_version(target);
    return p ? p->id : 0;
}

/* Whether the image knows all symbols of all that is imported. */
static bool is_complete(OneCx *cx, const SdkImage *sdk) {
    const OneOptions *o = cx->options;
    if (o->module_map_count || o->bridging_header || !dcl_image_has_all_imports(cx)) return false;
    for (SdkModuleId id = 1; id <= sdk_module_count(sdk); id++) {
        SdkModule m;
        if (dcl_image_is_linked(cx, id) && (!sdk_module(sdk, id, &m) || !(m.flags & SDK_MOD_EXPORTS))) return false;
    }
    return true;
}

/* What a header declares is promised, as with its functions: the linker looks for the object that has it. */
static bool is_class_of_header(OneCx *cx, const char *symbol) {
    static const char *const prefixes[] = {"OBJC_CLASS_$_", "OBJC_METACLASS_$_"};
    for (size_t i = 0; i < 2; i++) {
        const size_t n = strlen(prefixes[i]);
        if (!strncmp(symbol, prefixes[i], n)) return dcl_header_has_class(cx, sv_from_cstr(symbol + n));
    }
    return false;
}

GateExport gate_library_symbol(OneCx *cx, const char *symbol, uint32_t *introduced) {
    if (is_class_of_header(cx, symbol)) return GATE_EXPORT_YES;
    const SdkImage *sdk = dcl_sdk_image(cx);
    uint32_t version = 0;
    if (!sdk || !dcl_image_scope(cx) || platform_of(sdk_image_target(sdk), &version) != cx->options->platform) return GATE_EXPORT_UNKNOWN;
    SdkExport e;
    const char *name = one_printf(cx->scratch, "_%s", symbol);
    const SdkExportAnswer answer = sdk_export(sdk, sv_from_cstr(name), &e);
    if (answer == SDK_EXPORT_DAMAGED) return GATE_EXPORT_UNKNOWN;
    if (answer == SDK_EXPORT_YES) {
        for (uint32_t i = 0; i < e.modules.count; i++) {
            if (!dcl_image_is_linked(cx, e.modules.ids[i])) continue;
            /* Of a symbol without a known version it is certain only that this SDK has it. */
            *introduced = e.is_version_known ? e.introduced : version;
            return GATE_EXPORT_YES;
        }
    }
    /* A module built here can supply a symbol also listed by an unlinked library. Use the availability of the actual provider. */
    const ModuleDefines built = dcl_module_defines(cx, symbol, introduced);
    if (built == MODULE_DEFINES_YES) return GATE_EXPORT_YES;
    return answer == SDK_EXPORT_NO && built == MODULE_DEFINES_NO && is_complete(cx, sdk) ? GATE_EXPORT_NO : GATE_EXPORT_UNKNOWN;
}

bool gate_library_lists(OneCx *cx, const char *symbol) {
    const SdkImage *sdk = dcl_sdk_image(cx);
    SdkExport e;
    return !sdk || sdk_export(sdk, sv_from_cstr(one_printf(cx->scratch, "_%s", symbol)), &e) != SDK_EXPORT_NO;
}
