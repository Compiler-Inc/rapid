/*
 * pipe_options.c: from the driver's settings to OneOptions, and the hook that sema_emit_file calls before it looks at
 * any older result. The only file of the new path that knows sema.h. sema.c has weak forms of the four functions, for
 * programs that are linked without the new path.
 */
#include "sema.h"

#include "availability_macro.h"
#include "pipe.h"
#include "pipe_run.h"

#include <mach-o/loader.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct SemaOne {
    Arena arena;
    OneOptions options;
    OneModule *module;                 /* NULL: not opened, `why` says why */
    const char *why;
};

_Static_assert((int)SEMA_ONE_AUTO == (int)ONE_MODE_AUTO && (int)SEMA_ONE_ONLY == (int)ONE_MODE_ONLY &&
               (int)SEMA_ONE_SHADOW == (int)ONE_MODE_SHADOW, "the driver and pipe.h count the modes alike");

/* Every file uses `base`, so nothing can pass while it is closed. Then the module is not even read. */
static bool can_anything_pass(const SemaOneOptions *o) {
    enum { CLOSED = 0, OPEN = 1 };
    static const uint8_t state[ONE_CAP_COUNT] = {
#define ONE_CAP(id, name, state) state,
#include "one_caps.def"
#undef ONE_CAP
    };
    if (state[ONE_CAP_BASE] == OPEN) return true;
    for (size_t i = 0; i < o->open_cap_count; i++)
        if (!strcmp(o->open_caps[i], "all") || !strcmp(o->open_caps[i], one_cap_name(ONE_CAP_BASE))) return true;
    return false;
}

/* A misspelled name would open nothing, and a test would seem to show something. */
static bool caps_exist(const SemaOneOptions *o) {
    for (size_t i = 0; i < o->open_cap_count; i++) {
        bool found = !strcmp(o->open_caps[i], "all");
        for (uint32_t c = 0; !found && c < ONE_CAP_COUNT; c++) found = !strcmp(o->open_caps[i], one_cap_name((OneCap)c));
        if (!found) return false;
    }
    return true;
}

static const char *target_triple(Arena *arena, uint32_t platform, uint32_t min_os) {
    const char *os = sdk_system_name(platform);
    const char *suffix = sdk_platform(platform)->simulator ? "-simulator" : "";
    return one_printf(arena, "arm64-apple-%s%u.%u%s", os, min_os >> 16, (min_os >> 8) & 0xffu, suffix);
}

static uint32_t platform_of(const SemaOptions *o) {
    if (o->target != SEMA_TARGET_IOS_SIM) return (uint32_t)o->target;
    bool device = o->target_env && !*o->target_env;
    return device ? PLATFORM_IOS : PLATFORM_IOSSIMULATOR;
}

/* The features that the new path obeys, or that change only what the stock compiler reports. Any other one that is turned
 * on may change code, and then no file is compiled. */
static bool obeys(const char *feature) {
    static const char *const k_obeyed[] = {
        "BareSlashRegexLiterals", "ConciseMagicFile", "DisableOutwardActorInference", "ForwardTrailingClosures",
        "GlobalActorIsolatedTypesUsability", "ImplicitOpenExistentials", "InferIsolatedConformances", "InferSendableFromCaptures",
        "IsolatedDefaultValues", "MemberImportVisibility", "NonisolatedNonsendingByDefault",
        /* Addressable value layouts are tracked in sym_bridge.c, rt_layout.c, tl_sig.c, lw_core.c, and own_use.c. */
        "AddressableTypes",
        "SuppressedAssociatedTypes",
        /* Source dependencies are checked or refused by written_check.c and own_decl.c. */
        "Lifetimes", "LifetimeDependence",
        "BuiltinModule", /* imports are file-local, and the supported source types are checked in written_check.c */
        "DebugDescriptionMacro", /* the macro, wherever it stands, answers for itself */
        /* Members of C classes that are only announced: the image has none in either case, see sdk/extract_clang.c. */
        "ImportObjcForwardDeclarations",
        /* C header macro aliases to declarations are imported in dcl_headers.c when this feature is on. */
        "ImportMacroAliases",
        /* reports only: InternalImportsByDefault asks for `public import` where a public declaration shows a module */
        "InternalImportsByDefault", "AccessLevelOnImport",
        /* checked in dcl_source.c and ck_access.c for @_implementationOnly without library evolution */
        "CheckImplementationOnly",
        "DeprecateApplicationMain", "ExistentialAny", "GlobalConcurrency", "ImmutableWeakCaptures",
        "NonfrozenEnumExhaustivity", "RegionBasedIsolation", "StrictConcurrency", "StrictMemorySafety",
    };
    for (size_t i = 0; i < sizeof(k_obeyed) / sizeof(k_obeyed[0]); i++) if (!strcmp(feature, k_obeyed[i])) return true;
    AvailabilityMacro macro;
    return availability_macro_read(feature, &macro);
}

static void find_unknown_features(struct SemaOne *one) {
    OneOptions *o = &one->options;
    const char **unknown = ONE_NEW_N(&one->arena, const char *, o->feature_count + 1);
    for (uint32_t i = 0; i < o->feature_count; i++)
        if (!obeys(o->features[i])) unknown[o->unknown_flag_count++] = o->features[i];
    o->unknown_flags = unknown;
}

static void fill_options(struct SemaOne *one, const SemaOptions *o) {
    uint32_t platform = platform_of(o);
    one->options = (OneOptions){
        .module_name = o->module_name,
        .package_name = o->package_name,
        .target = target_triple(&one->arena, platform, o->minos_ver),
        .platform = platform,
        .min_os = o->minos_ver,
        .sdk_version = o->sdk_ver,
        .sdk_path = o->one.sdk_root,
        .sdk_image_path = o->one.sdk_image,
        .sdk_table_path = o->sdk_table_path,
        .defines = o->defines,
        .define_count = (uint32_t)o->define_count,
        .bridging_header = o->bridging_header,
        .import_underlying_module = o->one.import_underlying_module,
        .c_args = o->one.c_args,
        .c_arg_count = (uint32_t)o->one.c_arg_count,
        .module_maps = o->clang_modulemaps,
        .module_map_count = (uint32_t)o->clang_modulemap_count,
        .include_dirs = o->include_dirs,
        .include_dir_count = (uint32_t)o->include_dir_count,
        .framework_dirs = o->framework_dirs,
        .framework_dir_count = (uint32_t)o->framework_dir_count,
        /* Not told: the older path takes part, and it knows no other mode. Where it does not, the driver has said 5. */
        .language_mode = o->language_mode ? o->language_mode : 6,
        .language_mode_minor = o->language_mode ? o->language_mode_minor : 0,
        .default_main_actor = o->one.default_main_actor,
        .features = o->one.features,
        .feature_count = (uint32_t)o->one.feature_count,
        .plugins = o->one.plugins,
        .plugin_count = (uint32_t)o->one.plugin_count,
        .plugins_unconfined = o->one.plugins_unconfined,
        .module_images = o->one.module_images,
        .module_image_count = (uint32_t)o->one.module_image_count,
        .implicit_imports = o->one.implicit_imports,
        .implicit_import_count = (uint32_t)o->one.implicit_import_count,
        .module_aliases = o->one.module_aliases,
        .module_alias_count = (uint32_t)o->one.module_alias_count,
        .module_image_out = o->one.module_image_out,
        .optimize = (OneLevel)o->one.optimize,
        .whole_module = o->one.whole_module,
        .split_objects = o->one.split_objects,
        .lazy_bodies = o->one.lazy_bodies,
        .testable = o->enable_testing,
        .evolution = o->one.evolution,
        .app_extension = o->one.app_extension,
        .parse_as_library = o->one.library,
        .entry_name = o->one.entry_name,
        .debug_lines = o->one.debug_lines,
        .debug_variables = o->one.debug_variables,
        .verify_each = o->one.verify_each,
        .warnings_as_errors = o->one.warnings_as_errors,
        .suppress_warnings = o->one.suppress_warnings,
        .paths = o->one.paths,
        .open_caps = o->one.open_caps,
        .open_cap_count = (uint32_t)o->one.open_cap_count,
        .shadow = o->one.mode == SEMA_ONE_SHADOW,
    };
    find_unknown_features(one);
}

/* A misspelled capability counts: sema_one_open says so, and the older path must not hide it. */
bool sema_one_opens(const SemaOneOptions *o) {
    return o->mode == SEMA_ONE_ONLY || o->mode == SEMA_ONE_SHADOW ||
           (o->mode == SEMA_ONE_AUTO && (can_anything_pass(o) || !caps_exist(o)));
}

void sema_one_open(SemaContext *ctx) {
    const SemaOneOptions *o = &ctx->opts.one;
    if (ctx->one || o->mode == SEMA_ONE_OFF) return;
    struct SemaOne *one = ctx->one = calloc(1, sizeof(*one));
    if (!one) return;
    if (!caps_exist(o)) {
        one->why = "--one-open names a capability that does not exist";
        fprintf(stderr, "%s\n", one->why);
        return;
    }
    if (!sema_one_opens(o)) {
        one->why = "no capability is open";
        return;
    }
    arena_init(&one->arena, 4096);
    fill_options(one, &ctx->opts);
    OneInput *files = ONE_NEW_N(&one->arena, OneInput, ctx->file_count ? ctx->file_count : 1);
    for (size_t i = 0; i < ctx->file_count; i++)
        files[i] = (OneInput){ctx->files[i].path, ctx->files[i].src, ctx->files[i].src_len};
    one->module = pipe_open(&one->options, files, (uint32_t)ctx->file_count, &one->why);
    if (!one->module) return;
    if (sema_one_decides(o)) pipe_module(one->module)->keep_going = true; /* all reasons are wanted */
    if (o->report && !pipe_report_to(one->module, o->report))
        fprintf(stderr, "cannot write the report %s\n", o->report);
}

void sema_one_prepare_partitions(SemaContext *ctx) {
    if (ctx->one && ctx->one->module) pipe_prepare_partitions(ctx->one->module);
}

void sema_one_close(SemaContext *ctx) {
    struct SemaOne *one = ctx->one;
    if (!one) return;
    pipe_close(one->module);
    arena_free(&one->arena);
    free(one);
    ctx->one = NULL;
}

static SemaOneResult refuse_file(SemaContext *ctx, size_t file, const char *why, char *reason, size_t reason_cap) {
    if (reason && reason_cap) snprintf(reason, reason_cap, "%s", why && *why ? why : "refused without a reason");
    snprintf(ctx->files[file].fallback_reason, sizeof(ctx->files[file].fallback_reason), "%s", why ? why : "");
    return SEMA_ONE_REFUSED;
}

SemaOneResult sema_one_emit(SemaContext *ctx, size_t file, const char *out_path, char *reason, size_t reason_cap) {
    ctx->one_diagnostic_file = file;
    /* What is refused here stays refused, whatever the reason: a gap of ours and a wrong program look alike, and the older
     * path writes many a wrong one. */
    const bool decides = sema_one_decides(&ctx->opts.one);
    if (!decides && ctx->opts.one.mode != SEMA_ONE_SHADOW) return SEMA_ONE_GO_ON;
    sema_one_open(ctx);
    struct SemaOne *one = ctx->one;
    if (!one || !one->module)
        return decides ? refuse_file(ctx, file, one ? one->why : "out of memory", reason, reason_cap) : SEMA_ONE_GO_ON;
    if (out_path && !strcmp(out_path, "/dev/null")) out_path = NULL;
    char why[2048];
    ctx->one_writing = true;
    PipeResult result = pipe_emit_file(one->module, (uint32_t)file, out_path, why, sizeof(why));
    ctx->one_writing = false;
    if (ctx->opts.one.report) (void)pipe_report_to(one->module, ctx->opts.one.report);
    if (!decides) return SEMA_ONE_GO_ON;
    if (result != PIPE_WRITTEN) {
        ctx->one_diagnostic_file = pipe_module(one->module)->diagnostic_file;
        return refuse_file(ctx, ctx->one_diagnostic_file, why, reason, reason_cap);
    }
    const bool combined = one->options.whole_module && !one->options.split_objects;
    const size_t count = combined ? ctx->file_count : 1;
    for (size_t i = 0; i < count; i++) {
        SemaFile *f = &ctx->files[combined ? i : file];
        if (!f->lowered) ctx->lowered_count++;
        f->lowered = true;
        f->lower_backend = "one";
    }
    return SEMA_ONE_WRITTEN;
}
