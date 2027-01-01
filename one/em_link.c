/*
 * em_link.c: an object names the libraries that it needs, so that whoever links it does not have to know them.
 *
 * A library that is named but not used costs nothing: the linker leaves it out of the program. Some have to be loaded
 * all the same, since only the runtime asks for what they hold, such as the conformances of a class. For those the
 * object keeps a pointer to a symbol that is there for this purpose.
 */
#include "em_internal.h"
#include "dcl_image.h"
#include "../sdk/target.h"

/* Without this record the runtime does not look at the types and conformances of the program that this object is in. */
static bool write_image_info(EmModule *em) {
    enum { SIMULATED = 0x20, OF_THE_COMPILER = 0x06040740 };     /* Swift 6.4, ABI 7, class properties */
    const int section = em->cg->secs.objc_imageinfo;
    const MeSec *s = me_section(em->me, section);
    if (!s || s->len) return s != NULL;
    me_emit_u32(em->me, section, 0);
    const SdkPlatform *platform = sdk_platform(em->cx->options->platform);
    me_emit_u32(em->me, section, OF_THE_COMPILER | (platform && platform->simulator ? SIMULATED : 0u));
    return me_ok(em->me);
}

/* Every object of the module has this pointer, and the program keeps one. */
static bool write_forced(EmModule *em, const char *library) {
    OneCx *cx = em->cx;
    const int section = em->cg->secs.data_const;
    const char *target = one_printf(cx->arena, "__swift_FORCE_LOAD_$_%s", library);
    const char *name = one_printf(cx->arena, "%s_$_%s", target, cx->options->module_name);
    uint32_t start;
    if (me_find_sym(em->me, name) >= 0) return true;
    if (!em_define_symbol(em, one_no_loc(), name, IR_SHARED, section, 3, &start)) return false;
    me_emit_ptr(em->me, section, target);
    const int own = me_find_sym(em->me, name), other = me_find_sym(em->me, target);
    if (own < 0 || other < 0 || !me_ok(em->me)) return em_object_error(cx, em->me, one_no_loc());
    em->me->syms[own].is_kept = true;
    em->me->syms[other].is_weak_ref = true;
    return em_range(em, (EmRange){.kind = EM_RANGE_DATA, .section = section, .start = start, .end = start + 8,
                                  .symbol = name});
}

static bool is_among(SdkIds modules, SdkModuleId id) {
    for (uint32_t i = 0; i < modules.count; i++)
        if (modules.ids[i] == id) return true;
    return false;
}

static bool link_module(EmModule *em, const SdkImage *image, SdkIds modules, SdkModuleId id) {
    SdkLink link;
    for (uint32_t i = 0; sdk_module_link(image, id, i, &link); i++) {
        if ((link.flags & SDK_LINK_PART) && !dcl_image_imports_part(em->cx, id)) continue;
        if (link.through && is_among(modules, link.through)) continue;
        if (link.flags & SDK_LINK_FRAMEWORK) me_add_framework(em->me, link.name);
        else me_add_library(em->me, link.name);
        if ((link.flags & SDK_LINK_FORCED) && !write_forced(em, link.name)) return false;
    }
    return true;
}

bool em_link(EmModule *em) {
    if (!write_image_info(em))
        return one_refuse(em->cx, ONE_EMIT, ONE_WHY_BUG, ONE_CAP_BASE, one_no_loc(), "the record of the image cannot be written");
    SdkImage *image = dcl_sdk_image(em->cx);
    SdkIds modules;
    if (!image) return true;
    if (!dcl_image_modules(em->cx, &modules))
        return one_refuse(em->cx, ONE_EMIT, ONE_WHY_UNKNOWN, ONE_CAP_BASE, one_no_loc(),
                          "what is imported cannot be read from the image");
    for (uint32_t i = 0; i < modules.count; i++)
        if (!link_module(em, image, modules, modules.ids[i])) return false;
    me_add_library(em->me, "objc");                             /* objects are counted through it */
    return me_ok(em->me) || em_object_error(em->cx, em->me, one_no_loc());
}
