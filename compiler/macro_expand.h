#ifndef RAPIDC_MACRO_EXPAND_H
#define RAPIDC_MACRO_EXPAND_H

#include "arena.h"
#include "ast.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum MacroDiagKind {
    MACRO_DIAG_WARNING = 0,
    MACRO_DIAG_ERROR   = 1,
} MacroDiagKind;

typedef struct MacroDiag {
    MacroDiagKind kind;
    SrcLoc loc;
    StrView name;
    const char *msg;
} MacroDiag;

typedef void (*MacroDiagFn)(void *ctx, const MacroDiag *diag);
typedef bool (*MacroCanImportFn)(void *ctx, StrView module_name);

typedef struct MacroConfig {
    /* Source identity for #file / #fileID / #filePath / #function. In Swift 5 mode, where #file is the
     * path given to the compiler, set file_name to that path: #file always expands to file_name. */
    const char *file_path;
    const char *file_id;
    const char *file_name;
    const char *module_name;

    /* Target environment for #if conditional compilation */
    const char *os;          /* "macOS", "iOS", "watchOS", "tvOS", "Linux", "visionOS", ... */
    const char *arch;        /* "arm64", "x86_64", "i386", "arm", "arm64_32", "wasm32" */
    const char *target_env;  /* "simulator", "macCatalyst", or NULL/"" for device */
    int swift_major;
    int swift_minor;
    int swift_patch;

    /* Conditional compilation defines (-D flags, e.g. "DEBUG") */
    const char *const *defines;
    uint32_t define_count;

    /* Modules available for canImport(Module) */
    const char *const *importable_modules;
    uint32_t importable_count;
    MacroCanImportFn can_import_cb;
    MacroCanImportFn import_unknown_cb; /* optional: may the module exist although can_import_cb says no? */
    void *can_import_ctx;

    /* Optional extra macro names explicitly flagged as unsupported errors */
    const char *const *unsupported_macros;
    uint32_t unsupported_macro_count;

    /* `#Preview` is a macro like all others, which another stage expands. Without it, the older path takes each away,
     * unless the file declares a macro of that name. */
    bool previews_belong;

    /* Later stages find the type of a made property without annotation, from its first value or its getter. Without it, one
     * whose type the syntax does not tell is left as it is. */
    bool infers_types;
    /* Optional, with infers_types: DsFacts.type_into_value (desugar.h). */
    void (*type_into_value)(void *ctx, const AstDecl *owner, AstPatternBinding *b);
    void *type_ctx;

    /* Behavior toggles */
    bool keep_preview_stubs; /* false: strip #Preview entirely; true: leave an empty private stub func */
    bool emit_observable_helpers;
    bool emit_entry_modify; /* the full path lowers changes in place through a generated _modify accessor */
    bool warn_unknown_attrs; /* without effect: an unknown attribute always gives a warning */
    bool flag_unknown_attrs_as_error;

    /* Diagnostic hook (optional) */
    MacroDiagFn on_diag;
    void *on_diag_ctx;
} MacroConfig;

typedef struct MacroExpandStats {
    uint32_t if_configs_evaluated;
    uint32_t if_configs_taken_branches;
    uint32_t if_configs_dropped_branches;
    uint32_t pound_exprs_expanded;
    uint32_t previews_stripped;
    uint32_t observable_classes_expanded;
    uint32_t observable_props_rewritten;
    uint32_t unsupported_macros;
    uint32_t entry_props_expanded;
    uint32_t option_sets_expanded;
    uint32_t option_set_cases_synthesized;
    /* Uses the resulting AST does not represent faithfully; each has a warning. If nonzero, the
     * file must be compiled by the reference compiler: lowering the AST would drop behavior. */
    uint32_t unexpanded_uses;
} MacroExpandStats;

typedef struct MacroExpandResult {
    bool ok;
    MacroDiag *diags;
    uint32_t diag_count;
    uint32_t warning_count;
    uint32_t error_count;
    MacroExpandStats stats;
} MacroExpandResult;

/* Initialize MacroConfig to sensible host defaults (macOS/arm64, Swift 6.0). */
void macro_config_init_defaults(MacroConfig *cfg);

/* Evaluate a single #if / #elseif condition expression against cfg.
 * Returns true if the expression was recognized and evaluated; sets *out_result. */
bool macro_eval_if_config(const MacroConfig *cfg, const AstExpr *cond, bool *out_result);

/* True if d is a class that is observable: either it still carries @Observable or @Model, or it was
 * already expanded, or it conforms to Observable by itself. Expansion strips the attribute, so later
 * passes must use this rather than looking for the attribute. */
bool macro_decl_is_observable(const AstDecl *d);

/* Run the AST-to-AST macro & conditional compilation expansion pass in-place.
 * Zero swift-plugin-server dependency; all new AST nodes are allocated in arena.
 *
 * Expanded macros:
 *   @Observable class      var x -> private stored _x + computed x (get, set, _modify), registrar,
 *                          helpers (access, withMutation, shouldNotifyObservers; not those that the
 *                          class declares itself), conformance
 *   @Entry var             in extensions of EnvironmentValues / Transaction / ContainerValues /
 *                          FocusedValues -> private struct __Entry_<name> + computed property
 *   @OptionSet<Raw> struct nested enum Options with an integer raw type or none -> let rawValue,
 *                          init(rawValue:), static constants
 *   #Preview               stripped (see keep_preview_stubs)
 *
 * In an initializer of an @Observable class, assignments that initialize a property go to its
 * backing storage; those made after self is fully initialized go through the setter.
 *
 * Errors are reported only for code the language itself rejects, and on request: for attributes in
 * unsupported_macros, or with flag_unknown_attrs_as_error for all that are not known, unless the file
 * declares the name itself. @attached and @freestanding are accepted on a macro declaration.
 *
 * A use that may be valid but cannot be expanded here is left untouched, attribute included. In an
 * otherwise expanded @Observable class, an initializer that cannot be analyzed is left as written, a
 * property whose type is not certain gets no annotation or an incomplete one, and a conformance is added
 * if it is not certain that there is one. An unrecognized #if condition is taken as false; a postfix #if,
 * cases under #if, #sourceLocation, a literal like #line that is a default argument, and freestanding and
 * attached macros that are not listed above (#Predicate, #Expression, @Model, @Query, @Test, ...) stay as they
 * are. So do a '#' expression in the text of a key path or of attribute arguments, attributes continued by an
 * #if, and an attribute, on a declaration, a parameter or a type, that is not known and not declared here: it may
 * be a macro, or a property wrapper, result builder or global actor of another file. The wrappers of the system
 * libraries that no later stage lowers (@Published, @GestureState, @SceneStorage, ...) count as not known. All of
 * these give a warning and count in stats.unexpanded_uses.
 *
 * Only this file is visible. A name it does not declare is taken to be declared elsewhere, as a
 * complete type; an @Observable class whose superclass may be declared elsewhere gets its own Observable
 * conformance and, unless that superclass is a known class of the library, such a warning. */
bool macro_expand_file(Arena *arena, SourceFile *sf, const MacroConfig *cfg,
                       MacroExpandResult *out_result);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_MACRO_EXPAND_H */
