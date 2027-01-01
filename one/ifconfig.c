/*
 * ifconfig.c: conditional compilation. Every `#if` is replaced by the branch that counts, wherever it stands: among
 * declarations, statements and switch cases, and inside a chain of members. What is not chosen is never looked at.
 * `#warning` goes as well, `#error` in a chosen branch refuses the file.
 *
 * See tests/one/P42/conditions.txt for platform and feature conditions.
 */
#include "expand_internal.h"
#include "../sdk/target.h"

#include <string.h>

/* ---- Versions ---- */

typedef ONE_VEC(uint32_t) Version;

/* The language version that `swift(>=N)` compares with, and the version of the compiler for `compiler(>=N)`. */
static const uint32_t k_swift_4[] = {4, 1, 50};
static const uint32_t k_swift_4_2[] = {4, 2};
static const uint32_t k_swift_5[] = {5, 10};
static const uint32_t k_swift_6[] = {6, 4, 4};

static bool add_components(OneCx *cx, Version *v, StrView digits) {
    uint32_t value = 0;
    bool any = false;
    for (uint32_t i = 0; i <= digits.len; i++) {
        if (i == digits.len || digits.ptr[i] == '.') {
            if (!any) return false;
            *ONE_PUSH(cx->arena, v) = value;
            value = 0;
            any = false;
            continue;
        }
        char c = digits.ptr[i];
        if (c < '0' || c > '9' || value > (UINT32_MAX - 9) / 10) return false;
        value = value * 10 + (uint32_t)(c - '0');
        any = true;
    }
    return true;
}

/* `6`, `6.4` and `6.4.4` are an integer, a floating literal and a member of one. */
static bool read_version(OneCx *cx, const AstExpr *e, Version *v) {
    if (!e) return false;
    if (e->kind == EXPR_INT || e->kind == EXPR_FLOAT) return add_components(cx, v, e->as.lit);
    return e->kind == EXPR_MEMBER && read_version(cx, e->as.member.base, v) &&
           add_components(cx, v, e->as.member.member.name);
}

/* Components that are missing count as 0. */
static int compare_versions(const uint32_t *a, uint32_t a_count, const uint32_t *b, uint32_t b_count) {
    for (uint32_t i = 0; i < a_count || i < b_count; i++) {
        uint32_t x = i < a_count ? a[i] : 0, y = i < b_count ? b[i] : 0;
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}

static IfAnswer answer(bool yes) { return yes ? IF_YES : IF_NO; }

static IfAnswer check_version(OneCx *cx, const AstExpr *e, const uint32_t *have, uint32_t have_count,
                              const char **why) {
    Version want = {0};
    if (e->kind == EXPR_PREFIX && read_version(cx, e->as.op_expr.rhs, &want)) {
        int order = compare_versions(have, have_count, want.items, want.count);
        if (sv_eq_cstr(e->as.op_expr.op, ">=")) return answer(order >= 0);
        if (sv_eq_cstr(e->as.op_expr.op, "<")) return answer(order < 0);
    }
    *why = "a version check that is not understood";
    return IF_UNKNOWN;
}

/* ---- Features and attributes ---- */

static int compare_names(StrView a, const char *b) {
    size_t n = strlen(b);
    int order = memcmp(a.ptr, b, a.len < n ? a.len : n);
    return order ? order : (a.len > n) - (a.len < n);
}

static bool is_among(StrView name, const char *const *sorted, size_t count) {
    size_t low = 0, high = count;
    while (low < high) {
        size_t middle = (low + high) / 2;
        int order = compare_names(name, sorted[middle]);
        if (order == 0) return true;
        if (order < 0) high = middle;
        else low = middle + 1;
    }
    return false;
}
#define IS_AMONG(name, list) is_among((name), (list), sizeof(list) / sizeof((list)[0]))

/* On in every language mode. All lists are sorted by byte. Measured by asking for every name that occurs in the stock
 * compiler, so a name that is in none of them is no feature: its condition is false. */
static const char *const k_always_on[] = {
    "ABIAttributeSE0479", "Actors", "AddressOfProperty2", "AlwaysInheritActorContext", "AnyAppleOSAvailability",
    "AssociatedTypeAvailability", "AssociatedTypeImplements", "AsyncAwait", "AsyncExecutionBehaviorAttributes",
    "AsyncSequenceFailure", "AttachedMacros", "BitwiseCopyable", "BitwiseCopyable2", "BodyMacros",
    "BorrowAndMutateAccessors", "BorrowInout", "BorrowingForLoop", "BorrowingSequence", "BorrowingSwitch",
    "BuiltinAddTaskLocalValue", "BuiltinAddressOfRawLayout", "BuiltinAssumeAlignment",
    "BuiltinBuildComplexEqualityExecutor", "BuiltinBuildExecutor", "BuiltinBuildMainExecutor",
    "BuiltinBuildTaskExecutorRef", "BuiltinConcurrencyStackNesting", "BuiltinContinuation",
    "BuiltinContinuationNonCopyableSuccess", "BuiltinCreateAsyncDiscardingTaskInGroup",
    "BuiltinCreateAsyncDiscardingTaskInGroupWithExecutor", "BuiltinCreateAsyncTaskInGroup",
    "BuiltinCreateAsyncTaskInGroupWithExecutor", "BuiltinCreateAsyncTaskName",
    "BuiltinCreateAsyncTaskOwnedTaskExecutor", "BuiltinCreateAsyncTaskWithExecutor", "BuiltinCreateTask",
    "BuiltinCreateTaskGroupWithFlags", "BuiltinEmplaceTypedThrows", "BuiltinExecutor", "BuiltinHopToActor",
    "BuiltinIntLiteralAccessors", "BuiltinInterleave", "BuiltinJob", "BuiltinMarkDependence", "BuiltinSelect",
    "BuiltinStackAlloc", "BuiltinStoreRaw", "BuiltinTaskCancellationShield", "BuiltinTaskGroupWithArgument",
    "BuiltinTaskRunInline", "BuiltinUnprotectedAddressOf", "BuiltinUnprotectedStackAlloc", "BuiltinVectorsExternC",
    "CAttribute", "ClosureLifetimes", "ConcurrentFunctions", "ConformanceSuppression", "EffectfulProp",
    "ExcludePrivateFromMemberwiseInit", "ExpressionMacroDefaultArguments", "ExtensionMacroAttr", "ExtensionMacros",
    "FreestandingExpressionMacros", "FreestandingMacros", "GeneralizedIsSameMetaTypeBuiltin", "GlobalActors",
    "ImplicitSelfCapture", "InheritActorContext", "InlineAlways", "InlineArrayTypeSugar", "InoutLifetimeDependence",
    "IsolatedAny", "IsolatedAny2", "IsolatedConformances", "IsolatedDeinit", "LayoutPrespecialization",
    "LexicalLifetimes", "LifetimeDependenceMutableAccessors", "Macros", "MarkerProtocol", "MemorySafetyAttributes",
    "ModuleSelector", "MoveOnly", "MoveOnlyPartialConsumption", "MoveOnlyResilientTypes",
    "NewCxxMethodSafetyHeuristics", "NoAsyncAvailability", "NoncopyableGenerics", "NoncopyableGenerics2",
    "NonescapableAccessorOnTrivial", "NonescapableTypes", "NonexhaustiveAttribute", "NonfrozenEnumExhaustivity",
    "ObjCImplementation", "OptionalIsolatedParameters", "ParameterPacks", "PrimaryAssociatedTypes2", "RawIdentifiers",
    "RethrowsProtocol", "RetroactiveAttribute", "Sendable", "SendableCompletionHandlers", "SendingArgsAndResults",
    "SourceWarningControl", "SpecializeAttributeWithAvailability", "SuppressedAssociatedTypesWithDefaults",
    "TildeSendable", "TypedThrows", "UnavailableFromAsync", "UnsafeInheritExecutor", "ValueGenerics",
    "ValueGenericsNameLookup",
};

/* Off, but on in language mode 6. */
static const char *const k_on_in_6[] = {
    "BareSlashRegexLiterals", "ConciseMagicFile", "DeprecateApplicationMain", "DisableOutwardActorInference",
    "DynamicActorIsolation", "ForwardTrailingClosures", "GlobalActorIsolatedTypesUsability", "GlobalConcurrency",
    "ImplicitOpenExistentials", "ImportObjcForwardDeclarations", "InferSendableFromCaptures", "IsolatedDefaultValues",
    "RegionBasedIsolation", "StrictConcurrency",
};

/* Off unless a flag turns them on, in every mode. */
static const char *const k_on_by_flag[] = {
    "AccessLevelOnImport", "AddressableParameters", "AddressableTypes", "AllowRuntimeSymbolDeclarations",
    "AssumeResilientCxxTypes", "BuiltinModule", "CheckImplementationOnly", "ClosureBodyMacro", "ClosureIsolation",
    "CompileTimeValues", "ConcurrencySyntaxSugar", "ConsumeSelfInDeinit", "CoroutineAccessors", "CustomAvailability",
    "DebugDescriptionMacro", "DeferredCodeGen", "Embedded", "EmbeddedDynamicExclusivity", "EnforceSPIOperatorGroup",
    "ExistentialAny", "Extern", "ImmutableWeakCaptures", "ImportCxxMembersLazily", "ImportMacroAliases",
    "ImportNonPublicCxxMembers", "InferIsolatedConformances", "InternalImportsByDefault", "LayoutStringValueWitnesses",
    "LayoutStringValueWitnessesInstantiation", "LifetimeDependence", "Lifetimes", "LiteralExpressions",
    "MacrosOnImports", "ManualOwnership", "MemberImportVisibility", "MoveOnlyClasses", "MoveOnlyEnumDeinits",
    "MoveOnlyPartialReinitialization", "MoveOnlyTuples", "NoExplicitNonIsolated", "NoImplicitCopy",
    "NonisolatedNonsendingByDefault", "ObjCImplementationWithResilientStorage", "OldOwnershipOperatorSpellings",
    "OpaqueTypeErasure", "PlaygroundExtendedCallbacks", "PreInverseGenericsExcept", "RawLayout", "ReferenceBindings",
    "Reparenting", "SafeInteropWrappers", "SafeInteropWrappersNullAsEmptySpan", "Sensitive",
    "StandaloneSwiftAvailability", "StaticExclusiveOnly", "StrictAccessControl", "StrictMemorySafety",
    "StructLetDestructuring", "SuppressedAssociatedTypes", "SwiftRuntimeAvailability", "TypedAllocation",
    "UnderscoreOwned", "Volatile",
};

/* Those that `hasAttribute` knows. It does not know most of the ones that begin with `_`, nor `testable`. */
static const char *const k_attributes[] = {
    "GKInspectable", "IBAction", "IBDesignable", "IBInspectable", "IBOutlet", "IBSegueAction", "NSApplicationMain",
    "NSCopying", "NSManaged", "Sendable", "UIApplicationMain", "_addressable", "_extern", "_lifetime", "_local",
    "_noMetadata", "_opaqueReturnTypeOf", "_owned", "abi", "attached", "autoclosure", "available", "backDeployed", "c",
    "concurrent", "const", "constInitialized", "convention", "derivative", "diagnose", "differentiable",
    "discardableResult", "dynamicCallable", "dynamicMemberLookup", "escaping", "exclusivity", "export", "frozen",
    "globalActor", "inlinable", "inline", "isolated", "lifetime", "main", "noDerivative", "nonexhaustive",
    "nonisolated", "nonobjc", "objc", "objcMembers", "preconcurrency", "propertyWrapper", "reasync", "reparented",
    "requires_stored_property_inits", "resultBuilder", "retroactive", "storageRestrictions", "transpose", "unchecked",
    "unsafe", "usableFromInline", "warn_unqualified_access",
};

static bool has_feature(const OneOptions *o, StrView name) {
    if (IS_AMONG(name, k_always_on)) return true;
    if (sv_eq_cstr(name, "LibraryEvolution")) return o->evolution;
    bool newer = IS_AMONG(name, k_on_in_6);
    if (newer && o->language_mode >= 6) return true;
    if (!newer && !IS_AMONG(name, k_on_by_flag)) return false;
    char text[128];
    if (name.len < sizeof(text)) {
        memcpy(text, name.ptr, name.len);
        text[name.len] = 0;
        if (one_feature(o, text)) return true;
    }
    return sv_eq_cstr(name, "SwiftRuntimeAvailability") && one_feature(o, "StandaloneSwiftAvailability");
}

/* ---- The platform ---- */

enum {
    TARGET_MAC = 1u << SDK_MACOS,
    ON_IOS = (1u << SDK_IOS) | (1u << SDK_IOS_SIM),
    ON_TVOS = (1u << SDK_TVOS) | (1u << SDK_TVOS_SIM),
    TARGET_SIMULATOR = (1u << SDK_IOS_SIM) | (1u << SDK_TVOS_SIM),
    EVERYWHERE = ON_IOS | ON_TVOS | TARGET_MAC
};

typedef struct IfFact {
    const char *function, *argument;
    uint32_t targets;       /* where it holds */
} IfFact;

/* A known function with any other argument is false. */
static const IfFact k_platform[] = {
    {"os", "tvOS", ON_TVOS},
    {"os", "iOS", ON_IOS}, {"os", "macOS", TARGET_MAC}, {"os", "OSX", TARGET_MAC}, {"os", "anyAppleOS", EVERYWHERE},
    {"targetEnvironment", "simulator", TARGET_SIMULATOR}, {"arch", "arm64", EVERYWHERE},
    {"_endian", "little", EVERYWHERE}, {"_pointerBitWidth", "_64", EVERYWHERE}, {"_runtime", "_ObjC", EVERYWHERE},
    {"_runtime", "_multithreaded", EVERYWHERE}, {"_ptrauth", "_none", EVERYWHERE},
    {"objectFormat", "MachO", EVERYWHERE}, {"_hasAtomicBitWidth", "_8", EVERYWHERE},
    {"_hasAtomicBitWidth", "_16", EVERYWHERE}, {"_hasAtomicBitWidth", "_32", EVERYWHERE},
    {"_hasAtomicBitWidth", "_64", EVERYWHERE}, {"_hasAtomicBitWidth", "_128", EVERYWHERE},
};

static uint32_t target_of(const OneOptions *o) {
    if (!o->target || strncmp(o->target, "arm64-", 6)) return 0;
    const SdkPlatform *p = sdk_platform_from_system(sdk_target_system(o->target));
    return p ? 1u << p->id : 0;
}

static IfAnswer check_platform(OneCx *cx, StrView function, StrView argument, const char **why) {
    bool known = false, yes = false;
    uint32_t target = target_of(cx->options);
    for (size_t i = 0; i < sizeof(k_platform) / sizeof(k_platform[0]); i++) {
        if (!sv_eq_cstr(function, k_platform[i].function)) continue;
        known = true;
        yes |= (k_platform[i].targets & target) && sv_eq_cstr(argument, k_platform[i].argument);
    }
    if (known && target) return answer(yes);
    *why = known ? "a platform condition for a target that nobody has measured" : "a condition that is not understood";
    return IF_UNKNOWN;
}

/* ---- Modules ---- */

/* `A.B.C` as text. */
static bool add_path(OneText *out, const AstExpr *e) {
    if (e && e->kind == EXPR_IDENT) {
        one_text_sv(out, e->as.ident.name);
        return true;
    }
    if (!e || e->kind != EXPR_MEMBER || !add_path(out, e->as.member.base)) return false;
    one_text(out, ".");
    one_text_sv(out, e->as.member.member.name);
    return true;
}

/* A quoted version string such as "54" or "1.2.3", accepted in `canImport(..., _version:)`. */
static bool read_version_text(OneCx *cx, const AstExpr *e, Version *v) {
    if (!e || e->kind != EXPR_STRING || e->as.lit.len < 2) return false;
    StrView s = e->as.lit;
    if (s.ptr[0] != '"' || s.ptr[s.len - 1] != '"') return false;
    return add_components(cx, v, sv_make(s.ptr + 1, s.len - 2));
}

/* The second argument, `_version: 1.2` or `_underlyingVersion: 1.2`, as text without leading zeros. */
static const char *wanted_version(OneCx *cx, const AstCallArg *arg, bool *underlying) {
    Version v = {0};
    *underlying = sv_eq_cstr(arg->label, "_underlyingVersion");
    if ((!*underlying && !sv_eq_cstr(arg->label, "_version")) ||
        (!read_version(cx, arg->value, &v) && !read_version_text(cx, arg->value, &v))) return NULL;
    OneText text = {.arena = cx->arena};
    for (uint32_t i = 0; i < v.count; i++) one_text(&text, "%s%u", i ? "." : "", v.items[i]);
    return text.items;
}

static IfAnswer check_import(OneCx *cx, const AstExpr *call, const char **why) {
    const AstCallArg *args = call->as.call.args;
    uint32_t count = call->as.call.arg_count;
    OneText path = {.arena = cx->arena};
    bool underlying = false, yes = false;
    const char *version = count == 2 ? wanted_version(cx, &args[1], &underlying) : NULL;
    if (count > 2 || (count == 2 && !version) || !add_path(&path, args[0].value)) {
        *why = "a check for a module that is not understood";
        return IF_UNKNOWN;
    }
    StrView name = sv_from_cstr(path.items);
    if (!version && sv_eq_cstr(name, cx->options->module_name)) return IF_YES;
    if (dcl_can_import(cx, name, version, underlying, &yes)) return answer(yes);
    *why = "whether a module can be imported is not known";
    return IF_UNKNOWN;
}

/* ---- All of it, for the plugins of macros ---- */

#define COUNT(list) (sizeof(list) / sizeof((list)[0]))

/* `,"a","b"`: with a comma in front of each, to be used behind a first one. */
static void put_more(OneText *t, const char *const *names, size_t count) {
    for (size_t i = 0; i < count; i++) one_text(t, ",\"%s\"", names[i]);
}

static void put_list(OneText *t, const char *what, const char *const *names, size_t count) {
    one_text(t, ",\"%s\":[", what);
    if (count) one_text(t, "\"%s\"", names[0]);
    if (count) put_more(t, names + 1, count - 1);
    one_text(t, "]");
}

static void put_features(OneText *t, const OneOptions *o, const char *const *names, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (has_feature(o, sv_from_cstr(names[i]))) put_more(t, &names[i], 1);
    }
}

/* The stock compiler sends its names in no order that anybody could rely on. */
void one_put_build_configuration(const OneOptions *o, OneText *t) {
    static const char *const k_simulator[] = {"simulator"}, *const k_ios[] = {"anyAppleOS", "iOS"};
    static const char *const k_macos[] = {"OSX", "anyAppleOS", "macOS"};
    const SdkPlatform *platform = sdk_platform(o->platform);
    const char *const mobile[] = { k_ios[0], platform ? platform->name : k_ios[1] };
    const bool macos = o->platform == SDK_MACOS;
    one_text(t, "{\"attributes\":[\"rethrows\"");                 /* which `hasAttribute` cannot be asked for */
    put_more(t, k_attributes, COUNT(k_attributes));
    one_text(t, "],\"compilerVersion\":{\"components\":[6,4,4]},\"endianness\":\"little\"");
    put_list(t, "customConditions", o->defines, o->define_count);
    one_text(t, ",\"features\":[\"%s\"", k_always_on[0]);
    put_more(t, k_always_on + 1, COUNT(k_always_on) - 1);
    put_features(t, o, k_on_in_6, COUNT(k_on_in_6));
    put_features(t, o, k_on_by_flag, COUNT(k_on_by_flag));
    const char *mode_text = o->language_mode == 4 ? (o->language_mode_minor == 2 ? "4,2" : "4,1,50")
                          : o->language_mode == 5 ? "5,10"
                                                  : "6,4,4";
    one_text(t, "],\"languageMode\":{\"components\":[%s]},\"targetArchitectures\":[\"arm64\"],"
                "\"targetAtomicBitWidths\":[8,16,32,64,128]", mode_text);
    put_list(t, "targetEnvironments", k_simulator, platform && platform->simulator);
    put_list(t, "targetOSs", macos ? k_macos : mobile, macos ? COUNT(k_macos) : COUNT(mobile));
    one_text(t, ",\"targetObjectFileFormats\":[\"MachO\"],\"targetPointerAuthenticationSchemes\":[\"_none\"],"
                "\"targetPointerBitWidth\":64,\"targetRuntimes\":[\"_ObjC\",\"_multithreaded\"]}");
}

/* ---- Conditions ---- */

static IfAnswer check_call(OneCx *cx, const AstExpr *e, const char **why) {
    const AstExpr *callee = e->as.call.callee;
    const AstExpr *first = e->as.call.arg_count > 0 ? e->as.call.args[0].value : NULL;
    if (callee && callee->kind == EXPR_IDENT && first) {
        StrView function = callee->as.ident.name;
        if (sv_eq_cstr(function, "canImport")) return check_import(cx, e, why);
        if (sv_eq_cstr(function, "compiler")) return check_version(cx, first, k_swift_6, 3, why);
        if (sv_eq_cstr(function, "swift")) {
            const OneOptions *o = cx->options;
            if (o->language_mode >= 6) return check_version(cx, first, k_swift_6, 3, why);
            if (o->language_mode == 4)
                return o->language_mode_minor == 2 ? check_version(cx, first, k_swift_4_2, 2, why)
                                                   : check_version(cx, first, k_swift_4, 3, why);
            return check_version(cx, first, k_swift_5, 2, why);
        }
        if (first->kind == EXPR_IDENT && e->as.call.arg_count == 1) {
            StrView argument = first->as.ident.name;
            if (sv_eq_cstr(function, "hasFeature")) return answer(has_feature(cx->options, argument));
            if (sv_eq_cstr(function, "hasAttribute")) return answer(IS_AMONG(argument, k_attributes));
            return check_platform(cx, function, argument, why);
        }
    }
    *why = "a condition that is not understood";
    return IF_UNKNOWN;
}

/* A name is a feature if it begins with `$`, and otherwise what `-D` defines. */
static bool is_defined(const OneOptions *o, StrView name) {
    if (name.len > 1 && name.ptr[0] == '$') return has_feature(o, sv_make(name.ptr + 1, name.len - 1));
    for (uint32_t i = 0; i < o->define_count; i++) {
        if (sv_eq_cstr(name, o->defines[i])) return true;
    }
    return false;
}

/* `a && b && c`: the operands of one operator, which lean to the left, in a loop: a generated condition can be long. One
 * operand decides alone if it is false for `&&`, or true for `||`; the reason is that of the last one that is not known. */
static IfAnswer check_chain(OneCx *cx, const AstExpr *e, const char **why) {
    StrView op = e->as.op_expr.op;
    IfAnswer decides = answer(sv_eq_cstr(op, "||")), all = answer(decides == IF_NO);
    if (decides == IF_NO && !sv_eq_cstr(op, "&&")) {
        *why = "a condition that is not understood";
        return IF_UNKNOWN;
    }
    ONE_VEC(const AstExpr *) operands = {0};
    for (; e && e->kind == EXPR_BINARY && sv_eq(e->as.op_expr.op, op); e = e->as.op_expr.lhs) {
        *ONE_PUSH(cx->scratch, &operands) = e->as.op_expr.rhs;
    }
    *ONE_PUSH(cx->scratch, &operands) = e;
    for (uint32_t i = operands.count; i-- > 0;) {
        IfAnswer one = one_if_condition(cx, operands.items[i], why);
        if (one == decides) return one;
        if (one == IF_UNKNOWN) all = one;
    }
    return all;
}

IfAnswer one_if_condition(OneCx *cx, const AstExpr *e, const char **why) {
    switch (e ? e->kind : EXPR_ERROR) {
        case EXPR_BOOL: return answer(e->as.bool_val);
        case EXPR_IDENT: return answer(is_defined(cx->options, e->as.ident.name));
        case EXPR_CALL: return check_call(cx, e, why);
        case EXPR_BINARY: return check_chain(cx, e, why);
        case EXPR_TUPLE:
            if (e->as.tuple.elem_count == 1) return one_if_condition(cx, e->as.tuple.elems[0].value, why);
            break;
        case EXPR_PREFIX:
            if (sv_eq_cstr(e->as.op_expr.op, "!")) {
                IfAnswer inner = one_if_condition(cx, e->as.op_expr.rhs, why);
                return inner == IF_UNKNOWN ? inner : answer(inner == IF_NO);
            }
            break;
        default: break;
    }
    *why = "a condition that is not understood";
    return IF_UNKNOWN;
}

/* ---- The walk ----
 * Lists are chosen first and then visited, so nothing in a branch that is dropped is ever reached, and nothing that
 * stays is reached twice. */

typedef struct Chooser {
    OneCx *cx;
    bool ok;
    bool loose_attrs;       /* the list that is being chosen holds attributes without their declaration */
} Chooser;

typedef ONE_VEC(AstDecl *) DeclList;
typedef ONE_VEC(AstStmt *) StmtList;
typedef ONE_VEC(AstSwitchCase) CaseList;

static void visit_decl(Chooser *c, AstDecl *d);
static void visit_stmt(Chooser *c, AstStmt *s);
static void visit_expr(Chooser *c, AstExpr **slot);
static void visit_type(Chooser *c, AstType *t);

static void refuse(Chooser *c, OneWhy reason, SrcLoc loc, const char *text) {
    c->ok = one_refuse(c->cx, ONE_DESUGAR, reason, ONE_CAP_BASE, loc, "%s", text);
}

/* NULL: no branch counts, or it was refused. */
static const AstIfConfigClause *choose(Chooser *c, const AstIfConfigClause *clauses, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const AstIfConfigClause *cl = &clauses[i];
        if (!cl->condition && sv_eq_cstr(cl->directive, "#else")) return cl;
        const char *why = "";
        IfAnswer a = one_if_condition(c->cx, cl->condition, &why);
        if (a == IF_YES) return cl;
        if (a == IF_UNKNOWN) {
            refuse(c, ONE_WHY_UNKNOWN, cl->loc, why);
            return NULL;
        }
    }
    return NULL;
}

bool one_is_unparsed_branch(const AstDecl *d) {
    return d->kind == DECL_MACRO && sv_eq_cstr(d->as.macro_decl.name.name, "unparsed #if branch");
}

static void refuse_unparsed(Chooser *c, SrcLoc loc) {
    refuse(c, ONE_WHY_UNSUPPORTED, loc, "a branch of a #if that could not be read");
}

static const AstDecl *stand_in_of(const AstDecl *d) {
    if (d->kind == DECL_STMT && d->as.stmt_decl.stmt && d->as.stmt_decl.stmt->kind == STMT_DECL) {
        d = d->as.stmt_decl.stmt->as.decl;
    }
    return one_is_unparsed_branch(d) ? d : NULL;
}

/* `#if X @a #endif func f()`: the parser leaves the attributes of a branch in a stand-in, which has nothing else but the
 * `#if` that continues them. NULL: `d` is something else. */
static const AstDecl *loose_attrs_of(const AstDecl *d) {
    d = stand_in_of(d);
    return d && d->attrs.count > 0 ? d : NULL;
}

/* `@a #if X @b #endif func f()`: the `#if` behind the attributes in a stand-in, or NULL. */
static AstDecl *more_attrs_of(const AstDecl *d) {
    d = stand_in_of(d);
    return d ? d->as.macro_decl.more_attrs : NULL;
}

/* Attributes that wait for the declaration they stand before. */
typedef struct Waiting {
    ONE_VEC(AstAttr) attrs;
    SrcLoc loc;
} Waiting;

static void wait_for_decl(Chooser *c, Waiting *w, const AstDecl *stand_in) {
    if (w->attrs.count == 0) w->loc = stand_in->loc;
    for (uint32_t i = 0; i < stand_in->attrs.count; i++) {
        *ONE_PUSH(c->cx->arena, &w->attrs) = stand_in->attrs.items[i];
    }
}

static void refuse_waiting(Chooser *c, const Waiting *w) {
    if (w->attrs.count > 0) refuse(c, ONE_WHY_SOURCE, w->loc, "attributes that no declaration follows");
}

/* The waiting attributes come before those of the declaration itself. `d` NULL: a statement that is no declaration. */
static void give_attrs(Chooser *c, Waiting *w, AstDecl *d) {
    if (w->attrs.count == 0) return;
    if (d && d->kind != DECL_STMT) {
        for (uint32_t i = 0; i < d->attrs.count; i++) *ONE_PUSH(c->cx->arena, &w->attrs) = d->attrs.items[i];
        d->attrs = (AstAttrList){w->attrs.items, w->attrs.count};
    } else {
        refuse_waiting(c, w);
    }
    *w = (Waiting){0};
}

bool one_is_directive(const AstExpr *e) {
    if (!e || e->kind != EXPR_POUND_EXPR) return false;
    StrView name = e->as.pound.name;
    return sv_eq_cstr(name, "#warning") || sv_eq_cstr(name, "#error") || sv_eq_cstr(name, "#sourceLocation");
}

static void obey_directive(Chooser *c, const AstExpr *e) {
    if (sv_eq_cstr(e->as.pound.name, "#error")) refuse(c, ONE_WHY_SOURCE, e->loc, "a #error in code that is compiled");
    if (sv_eq_cstr(e->as.pound.name, "#sourceLocation")) {
        refuse(c, ONE_WHY_UNSUPPORTED, e->loc, "#sourceLocation gives the lines another place");
    }
}

/* ---- Lists of declarations ---- */

static bool is_directive_stmt(const AstStmt *s) { return s && s->kind == STMT_EXPR && one_is_directive(s->as.expr); }

static bool decl_needs_choice(const AstDecl *d) {
    if (d->kind == DECL_IF_CONFIG || one_is_unparsed_branch(d)) return true;
    if (d->kind == DECL_POUND_EXPR) return one_is_directive(d->as.pound_decl.expr);
    if (d->kind != DECL_STMT || !d->as.stmt_decl.stmt) return false;
    const AstStmt *s = d->as.stmt_decl.stmt;
    return s->kind == STMT_IF_CONFIG || is_directive_stmt(s) || (s->kind == STMT_DECL && decl_needs_choice(s->as.decl));
}

static void add_stmts(Chooser *c, StmtList *out, AstStmt *const *stmts, uint32_t count);

/* The statements of a `#if` at file scope, each as a declaration again. */
static void add_file_stmt(Chooser *c, DeclList *out, AstStmt *s) {
    StmtList stmts = {0};
    add_stmts(c, &stmts, &s, 1);
    for (uint32_t i = 0; i < stmts.count; i++) {
        AstDecl *d = ONE_NEW(c->cx->arena, AstDecl);
        d->kind = DECL_STMT;
        d->loc = stmts.items[i]->loc;
        d->as.stmt_decl.stmt = stmts.items[i];
        *ONE_PUSH(c->cx->arena, out) = d;
    }
}

static void add_decls(Chooser *c, DeclList *out, AstDecl *const *decls, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        AstDecl *d = decls[i];
        if (!decl_needs_choice(d)) {
            *ONE_PUSH(c->cx->arena, out) = d;
        } else if (d->kind == DECL_IF_CONFIG) {
            const AstIfConfigClause *cl = choose(c, d->as.if_config.clauses, d->as.if_config.clause_count);
            if (cl) add_decls(c, out, cl->decls, cl->decl_count);
        } else if (d->kind == DECL_POUND_EXPR) {
            obey_directive(c, d->as.pound_decl.expr);
        } else if (loose_attrs_of(d)) {
            c->loose_attrs = true;
            *ONE_PUSH(c->cx->arena, out) = d;
            AstDecl *more = more_attrs_of(d);
            if (more) add_decls(c, out, &more, 1);
        } else if (d->kind == DECL_STMT) {
            add_file_stmt(c, out, d->as.stmt_decl.stmt);
        } else {
            refuse_unparsed(c, d->loc);
        }
    }
}

static void join_decl_attrs(Chooser *c, DeclList *list) {
    Waiting w = {0};
    uint32_t kept = 0;
    for (uint32_t i = 0; i < list->count; i++) {
        AstDecl *d = list->items[i];
        const AstDecl *stand_in = loose_attrs_of(d);
        if (stand_in) {
            wait_for_decl(c, &w, stand_in);
        } else {
            give_attrs(c, &w, d);
            list->items[kept++] = d;
        }
    }
    refuse_waiting(c, &w);
    list->count = kept;
}

static void choose_decls(Chooser *c, AstDecl ***list, uint32_t *count) {
    uint32_t i = 0;
    while (i < *count && !decl_needs_choice((*list)[i])) i++;
    if (i < *count) {
        DeclList out = {0};
        c->loose_attrs = false;
        add_decls(c, &out, *list, *count);
        if (c->loose_attrs) join_decl_attrs(c, &out);
        if (out.count > 0) *list = out.items;
        *count = out.count;
    }
    for (i = 0; i < *count; i++) visit_decl(c, (*list)[i]);
}

/* ---- Lists of statements ---- */

static bool stmt_needs_choice(const AstStmt *s) {
    return s->kind == STMT_IF_CONFIG || is_directive_stmt(s) || (s->kind == STMT_DECL && decl_needs_choice(s->as.decl));
}

static void add_local_decl(Chooser *c, StmtList *out, AstDecl *d) {
    DeclList decls = {0};
    add_decls(c, &decls, &d, 1);
    for (uint32_t i = 0; i < decls.count; i++) {
        AstStmt *s = ONE_NEW(c->cx->arena, AstStmt);
        s->kind = STMT_DECL;
        s->loc = decls.items[i]->loc;
        s->as.decl = decls.items[i];
        *ONE_PUSH(c->cx->arena, out) = s;
    }
}

static void add_stmts(Chooser *c, StmtList *out, AstStmt *const *stmts, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        AstStmt *s = stmts[i];
        if (!stmt_needs_choice(s)) {
            *ONE_PUSH(c->cx->arena, out) = s;
        } else if (s->kind == STMT_IF_CONFIG) {
            const AstIfConfigClause *cl = choose(c, s->as.if_config.clauses, s->as.if_config.clause_count);
            if (cl) add_stmts(c, out, cl->stmts, cl->stmt_count);
        } else if (s->kind == STMT_EXPR) {
            obey_directive(c, s->as.expr);
        } else {
            add_local_decl(c, out, s->as.decl);
        }
    }
}

static void join_stmt_attrs(Chooser *c, StmtList *list) {
    Waiting w = {0};
    uint32_t kept = 0;
    for (uint32_t i = 0; i < list->count; i++) {
        AstStmt *s = list->items[i];
        AstDecl *d = s->kind == STMT_DECL ? s->as.decl : NULL;
        const AstDecl *stand_in = d ? loose_attrs_of(d) : NULL;
        if (stand_in) {
            wait_for_decl(c, &w, stand_in);
        } else {
            give_attrs(c, &w, d);
            list->items[kept++] = s;
        }
    }
    refuse_waiting(c, &w);
    list->count = kept;
}

/* An empty list keeps its pointer: `else { }` differs from no `else` in nothing else. */
static void choose_stmts(Chooser *c, AstStmt ***list, uint32_t *count) {
    uint32_t i = 0;
    while (i < *count && !stmt_needs_choice((*list)[i])) i++;
    if (i < *count) {
        StmtList out = {0};
        c->loose_attrs = false;
        add_stmts(c, &out, *list, *count);
        if (c->loose_attrs) join_stmt_attrs(c, &out);
        if (out.count > 0) *list = out.items;
        *count = out.count;
    }
    for (i = 0; i < *count; i++) visit_stmt(c, (*list)[i]);
}

/* ---- Switch cases ---- */

static void add_cases(Chooser *c, CaseList *out, const AstSwitchCase *cases, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const AstSwitchCase *sc = &cases[i];
        if (sc->directive) {
            obey_directive(c, sc->directive);
        } else if (sc->if_config_count > 0) {
            const AstIfConfigClause *cl = choose(c, sc->if_config, sc->if_config_count);
            if (cl && cl->case_count == 0 && cl->stmt_count > 0) refuse_unparsed(c, cl->loc);
            else if (cl) add_cases(c, out, cl->cases, cl->case_count);
        } else {
            *ONE_PUSH(c->cx->arena, out) = *sc;
        }
    }
}

/* What the parser cannot see while the branches are open. */
static void check_cases(Chooser *c, const AstStmt *s) {
    const AstSwitchCase *cases = s->as.switch_stmt.cases;
    for (uint32_t i = 0; i + 1 < s->as.switch_stmt.case_count; i++) {
        if (cases[i].is_default) refuse(c, ONE_WHY_SOURCE, cases[i + 1].loc, "a case after the default one");
    }
}

/* A case needs a statement, but one that has none in the branches that count is accepted and does nothing. */
static void fill_case(Chooser *c, AstSwitchCase *sc) {
    AstStmt *s = ONE_NEW(c->cx->arena, AstStmt);
    s->kind = STMT_BREAK;
    s->loc = sc->loc;
    sc->stmts = ONE_NEW(c->cx->arena, AstStmt *);
    sc->stmts[0] = s;
    sc->stmt_count = 1;
}

static void choose_cases(Chooser *c, AstStmt *s) {
    AstSwitchCase *cases = s->as.switch_stmt.cases;
    uint32_t count = s->as.switch_stmt.case_count, i = 0;
    while (i < count && !cases[i].directive && cases[i].if_config_count == 0) i++;
    if (i == count) return;
    CaseList out = {0};
    bool was_ok = c->ok;
    c->ok = true;
    add_cases(c, &out, cases, count);
    s->as.switch_stmt.cases = out.items;
    s->as.switch_stmt.case_count = out.count;
    if (c->ok) check_cases(c, s);
    c->ok = c->ok && was_ok;
}

/* ---- Everything that can hold one of them ---- */

static void visit_exprs(Chooser *c, AstExpr **items, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) visit_expr(c, &items[i]);
}

static void visit_args(Chooser *c, AstCallArg *args, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) visit_expr(c, &args[i].value);
}

static void visit_types(Chooser *c, AstType *const *types, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) visit_type(c, types[i]);
}

/* The length of an inline array is the only expression in a type. */
static void visit_type(Chooser *c, AstType *t) {
    if (!t) return;
    switch (t->kind) {
        case TYPE_ERROR: case TYPE_SELF: case TYPE_ANY: return;
        case TYPE_NAMED:
            visit_type(c, t->as.named.base);
            visit_types(c, t->as.named.generic_args, t->as.named.generic_arg_count);
            return;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            visit_type(c, t->as.unary.inner);
            return;
        case TYPE_DICT:
            visit_type(c, t->as.dict.key);
            visit_type(c, t->as.dict.value);
            return;
        case TYPE_INLINE_ARRAY:
            visit_expr(c, &t->as.inline_array.count_expr);
            visit_type(c, t->as.inline_array.elem_type);
            return;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) visit_type(c, t->as.tuple.elems[i].type);
            return;
        case TYPE_FUNC:
            visit_types(c, t->as.func.params, t->as.func.param_count);
            visit_type(c, t->as.func.throws_type);
            visit_type(c, t->as.func.ret_type);
            return;
        case TYPE_COMPOSITION: visit_types(c, t->as.comp.types, t->as.comp.type_count); return;
        case TYPE_ATTRIBUTED: visit_type(c, t->as.attributed.inner); return;
        case TYPE_METATYPE: visit_type(c, t->as.metatype.base); return;
    }
}

static void visit_pattern(Chooser *c, AstPattern *p) {
    if (!p) return;
    switch (p->kind) {
        case PAT_ERROR: case PAT_WILDCARD: case PAT_IDENT: return;
        case PAT_VALUE_BINDING: visit_pattern(c, p->as.binding.inner); return;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) visit_pattern(c, p->as.tuple.elems[i].pat);
            return;
        case PAT_ENUM_CASE:
            visit_type(c, p->as.enum_case.type);
            visit_pattern(c, p->as.enum_case.sub_pat);
            return;
        case PAT_OPTIONAL: visit_pattern(c, p->as.optional.inner); return;
        case PAT_IS: visit_pattern(c, p->as.is_pat.sub); visit_type(c, p->as.is_pat.type); return;
        case PAT_EXPR: visit_expr(c, &p->as.expr_pat.expr); return;
    }
}

static void visit_trailers(Chooser *c, AstTrailingClosure *trailers, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) visit_expr(c, &trailers[i].closure);
}

static void visit_closure(Chooser *c, AstExpr *e) {
    for (uint32_t i = 0; i < e->as.closure.capture_count; i++) visit_expr(c, &e->as.closure.captures[i].init);
    for (uint32_t i = 0; i < e->as.closure.param_count; i++) visit_type(c, e->as.closure.params[i].type);
    visit_type(c, e->as.closure.throws_type);
    visit_type(c, e->as.closure.ret_type);
    choose_stmts(c, &e->as.closure.body, &e->as.closure.body_count);
}

/* `base #if X .a #endif` in place of the node: the base goes to the bottom of the branch that counts. An outer `#if` is
 * chosen before those in its base and its branch. */
static void choose_members(Chooser *c, AstExpr **slot) {
    AstExpr *e = *slot;
    const AstIfConfigClause *cl = choose(c, e->as.if_config.clauses, e->as.if_config.clause_count);
    if (cl && (!cl->chain || !cl->chain_base)) {
        refuse_unparsed(c, cl->loc);
        cl = NULL;
    }
    *slot = e->as.if_config.base;
    if (!cl || !*slot) return;
    *cl->chain_base = **slot;
    *slot = cl->chain;
}

/* The child on the left, as a slot. NULL: none. */
static AstExpr **left_slot(AstExpr *e) {
    switch (e->kind) {
        case EXPR_MEMBER: return &e->as.member.base;
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_AWAIT: case EXPR_UNSAFE: case EXPR_CONSUME:
        case EXPR_COPY: case EXPR_EACH: case EXPR_REPEAT: case EXPR_INOUT:
            return &e->as.unary.inner;
        case EXPR_TRY: return &e->as.try_expr.expr;
        case EXPR_CALL: case EXPR_SUBSCRIPT: return &e->as.call.callee;
        case EXPR_SPECIALIZE: return &e->as.specialize.base;
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN: return &e->as.op_expr.lhs;
        case EXPR_TERNARY: return &e->as.ternary.cond;
        case EXPR_CAST: return &e->as.cast.expr;
        default: return NULL;
    }
}

/* All children but the left one. */
static void visit_other_children(Chooser *c, AstExpr *e) {
    switch (e->kind) {
        case EXPR_STRING_INTERP: visit_exprs(c, e->as.interp.parts, e->as.interp.part_count); return;
        case EXPR_CALL: case EXPR_SUBSCRIPT:
            visit_args(c, e->as.call.args, e->as.call.arg_count);
            visit_trailers(c, e->as.call.trailers, e->as.call.trailer_count);
            return;
        case EXPR_SPECIALIZE: visit_types(c, e->as.specialize.type_args, e->as.specialize.type_arg_count); return;
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN:
            visit_expr(c, &e->as.op_expr.rhs);
            return;
        case EXPR_TERNARY:
            visit_expr(c, &e->as.ternary.then_expr);
            visit_expr(c, &e->as.ternary.else_expr);
            return;
        case EXPR_CAST: visit_type(c, e->as.cast.type); return;
        case EXPR_CLOSURE: visit_closure(c, e); return;
        case EXPR_TUPLE: visit_args(c, e->as.tuple.elems, e->as.tuple.elem_count); return;
        case EXPR_ARRAY: visit_exprs(c, e->as.array.elems, e->as.array.elem_count); return;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
                visit_expr(c, &e->as.dict.elems[i].key);
                visit_expr(c, &e->as.dict.elems[i].value);
            }
            return;
        case EXPR_KEYPATH:
            visit_type(c, e->as.keypath.root_type);
            for (uint32_t i = 0; i < e->as.keypath.comp_count; i++) {
                AstKeyPathComp *part = &e->as.keypath.comps[i];
                visit_args(c, part->args, part->arg_count);
                visit_types(c, part->type_args, part->type_arg_count);
            }
            return;
        case EXPR_POUND_EXPR:
            visit_args(c, e->as.pound.args, e->as.pound.arg_count);
            visit_trailers(c, e->as.pound.trailers, e->as.pound.trailer_count);
            return;
        case EXPR_IF: case EXPR_SWITCH: case EXPR_DO: visit_stmt(c, e->as.stmt_expr.stmt); return;
        case EXPR_TYPE: visit_type(c, e->as.type_expr.type); return;
        default: return;
    }
}

/* The members that a `#if` adds to a key path, and those that follow it, belong to the path: they become parts of it.
 * `top` is the slot of the whole chain, which ends in the path. */
static void join_key_path(Chooser *c, AstExpr **top) {
    ONE_VEC(AstExpr **) links = {0};
    Arena *arena = c->cx->arena;
    for (AstExpr **slot = top; slot && *slot; slot = left_slot(*slot)) *ONE_PUSH(arena, &links) = slot;
    const AstExpr *path = *links.items[links.count - 1];
    uint32_t have = path->as.keypath.comp_count;
    ONE_VEC(AstKeyPathComp) parts = {0};
    for (uint32_t i = 0; i < have; i++) *ONE_PUSH(arena, &parts) = path->as.keypath.comps[i];
    OneText text = {.arena = arena};
    one_text_sv(&text, path->as.keypath.path_raw);
    uint32_t at = links.count - 1;
    for (; at > 0; at--) {
        const AstExpr *e = *links.items[at - 1];
        AstKeyPathComp part = {.kind = KEYPATH_MEMBER, .loc = e->loc};
        if (e->kind == EXPR_MEMBER) {
            part.name = e->as.member.member;
            one_text(&text, ".");
            one_text_sv(&text, part.name.name);
        } else if (e->kind == EXPR_OPTIONAL_CHAIN || e->kind == EXPR_FORCE_UNWRAP) {
            part.kind = e->kind == EXPR_OPTIONAL_CHAIN ? KEYPATH_OPTIONAL_CHAIN : KEYPATH_FORCE_UNWRAP;
            one_text(&text, "%s", e->kind == EXPR_OPTIONAL_CHAIN ? "?" : "!");
        } else {
            break;
        }
        *ONE_PUSH(arena, &parts) = part;
    }
    /* The text of a path is still read by some, and the source of these is not at hand. */
    AstExprKind next = at > 0 ? (*links.items[at - 1])->kind : EXPR_ERROR;
    if (next == EXPR_SUBSCRIPT || next == EXPR_CALL || next == EXPR_SPECIALIZE) {
        refuse(c, ONE_WHY_UNSUPPORTED, path->loc, "a #if adds arguments to a key path");
        return;
    }
    AstExpr *joined = ONE_NEW(arena, AstExpr);
    *joined = *path;
    joined->as.keypath.comps = parts.items;
    joined->as.keypath.comp_count = parts.count;
    joined->as.keypath.path_raw = sv_make(text.items, text.count);
    *links.items[at] = joined;
}

static void visit_expr(Chooser *c, AstExpr **top) {
    bool chosen = false;
    const AstExpr *last = NULL;
    for (AstExpr **slot = top; slot && *slot; slot = left_slot(*slot)) {
        while (*slot && (*slot)->kind == EXPR_IF_CONFIG) {
            choose_members(c, slot);
            chosen = true;
        }
        last = *slot;
        if (!last) break;
        visit_other_children(c, *slot);
    }
    if (chosen && last && last->kind == EXPR_KEYPATH) join_key_path(c, top);
}

/* ---- Statements and declarations ---- */

static void visit_conditions(Chooser *c, AstCondition *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        visit_pattern(c, conds[i].pattern);
        visit_type(c, conds[i].type);
        visit_expr(c, &conds[i].expr);
    }
}

static void visit_labels(Chooser *c, AstPattern *const *patterns, AstExpr **wheres, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        visit_pattern(c, patterns[i]);
        if (wheres) visit_expr(c, &wheres[i]);
    }
}

static void visit_switch(Chooser *c, AstStmt *s) {
    visit_expr(c, &s->as.switch_stmt.subject);
    choose_cases(c, s);
    for (uint32_t i = 0; i < s->as.switch_stmt.case_count; i++) {
        AstSwitchCase *sc = &s->as.switch_stmt.cases[i];
        visit_labels(c, sc->patterns, sc->where_clauses, sc->pattern_count);
        bool had_some = sc->stmt_count > 0;
        choose_stmts(c, &sc->stmts, &sc->stmt_count);
        if (had_some && sc->stmt_count == 0) fill_case(c, sc);
    }
}

static void visit_do(Chooser *c, AstStmt *s) {
    visit_type(c, s->as.do_stmt.throws_type);
    choose_stmts(c, &s->as.do_stmt.body, &s->as.do_stmt.body_count);
    for (uint32_t i = 0; i < s->as.do_stmt.catch_count; i++) {
        AstCatchClause *cc = &s->as.do_stmt.catches[i];
        visit_labels(c, cc->patterns, cc->where_clauses, cc->pattern_count);
        choose_stmts(c, &cc->body, &cc->body_count);
    }
}

static void visit_stmt(Chooser *c, AstStmt *s) {
    while (s) {
        AstStmt *next = NULL; /* `else if` and labels: long chains take no stack */
        switch (s->kind) {
            case STMT_ERROR: case STMT_BREAK: case STMT_CONTINUE: case STMT_FALLTHROUGH: case STMT_IF_CONFIG: break;
            case STMT_DECL: if (s->as.decl) visit_decl(c, s->as.decl); break;
            case STMT_EXPR: case STMT_RETURN: case STMT_THROW: visit_expr(c, &s->as.expr); break;
            case STMT_DEFER: choose_stmts(c, &s->as.block.body, &s->as.block.body_count); break;
            case STMT_IF: case STMT_GUARD:
                visit_conditions(c, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
                choose_stmts(c, &s->as.if_stmt.then_body, &s->as.if_stmt.then_count);
                choose_stmts(c, &s->as.if_stmt.else_body, &s->as.if_stmt.else_count);
                next = s->as.if_stmt.else_if;
                break;
            case STMT_SWITCH: visit_switch(c, s); break;
            case STMT_FOR_IN:
                visit_pattern(c, s->as.for_in.pattern);
                visit_type(c, s->as.for_in.type);
                visit_expr(c, &s->as.for_in.sequence);
                visit_expr(c, &s->as.for_in.where_expr);
                choose_stmts(c, &s->as.for_in.body, &s->as.for_in.body_count);
                break;
            case STMT_WHILE:
                visit_conditions(c, s->as.while_stmt.conds, s->as.while_stmt.cond_count);
                choose_stmts(c, &s->as.while_stmt.body, &s->as.while_stmt.body_count);
                break;
            case STMT_REPEAT_WHILE:
                choose_stmts(c, &s->as.repeat_while.body, &s->as.repeat_while.body_count);
                visit_expr(c, &s->as.repeat_while.cond);
                break;
            case STMT_DO: visit_do(c, s); break;
            case STMT_LABELED: next = s->as.labeled.stmt; break;
        }
        s = next;
    }
}

static void visit_generics(Chooser *c, const AstGenericClause *g, const AstWhereClause *w) {
    for (uint32_t i = 0; i < g->param_count; i++) visit_type(c, g->params[i].constraint);
    for (uint32_t i = 0; i < w->req_count; i++) {
        visit_type(c, w->reqs[i].lhs);
        visit_type(c, w->reqs[i].rhs);
    }
}

static void visit_params(Chooser *c, AstParam *params, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        visit_type(c, params[i].type);
        visit_expr(c, &params[i].default_val);
    }
}

static void visit_accessors(Chooser *c, AstAccessor *accessors, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        visit_type(c, accessors[i].throws_type);
        choose_stmts(c, &accessors[i].body, &accessors[i].body_count);
    }
}

static void visit_func(Chooser *c, AstDecl *d) {
    visit_generics(c, &d->as.func_decl.generics, &d->as.func_decl.where_clause);
    visit_params(c, d->as.func_decl.params, d->as.func_decl.param_count);
    visit_type(c, d->as.func_decl.throws_type);
    visit_type(c, d->as.func_decl.ret_type);
    choose_stmts(c, &d->as.func_decl.body, &d->as.func_decl.body_count);
    visit_accessors(c, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
}

static void visit_var(Chooser *c, AstDecl *d) {
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        AstPatternBinding *b = &d->as.var_decl.bindings[i];
        visit_pattern(c, b->pattern);
        visit_type(c, b->type);
        visit_expr(c, &b->init);
        visit_accessors(c, b->accessors, b->accessor_count);
    }
}

static void visit_decl(Chooser *c, AstDecl *d) {
    switch (d->kind) {
        case DECL_ERROR: case DECL_IMPORT: case DECL_PRECEDENCEGROUP: case DECL_OPERATOR: case DECL_IF_CONFIG: return;
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION:
            visit_type(c, d->as.type_decl.ext_type);
            visit_generics(c, &d->as.type_decl.generics, &d->as.type_decl.where_clause);
            visit_types(c, d->as.type_decl.inherits, d->as.type_decl.inherit_count);
            choose_decls(c, &d->as.type_decl.members, &d->as.type_decl.member_count);
            return;
        case DECL_ENUM_CASE:
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++) {
                AstEnumCaseElem *el = &d->as.enum_case.elems[i];
                visit_params(c, el->assoc_params, el->assoc_count);
                visit_expr(c, &el->raw_value);
            }
            return;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT: visit_func(c, d); return;
        case DECL_VAR: case DECL_LET: visit_var(c, d); return;
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE:
            visit_generics(c, &d->as.alias_decl.generics, &d->as.alias_decl.where_clause);
            visit_types(c, d->as.alias_decl.inherits, d->as.alias_decl.inherit_count);
            visit_type(c, d->as.alias_decl.aliased_type);
            return;
        case DECL_MACRO:
            visit_generics(c, &d->as.macro_decl.generics, &d->as.macro_decl.where_clause);
            visit_params(c, d->as.macro_decl.params, d->as.macro_decl.param_count);
            visit_type(c, d->as.macro_decl.ret_type);
            visit_expr(c, &d->as.macro_decl.init);
            return;
        case DECL_POUND_EXPR: visit_expr(c, &d->as.pound_decl.expr); return;
        case DECL_STMT: visit_stmt(c, d->as.stmt_decl.stmt); return;
    }
}

bool one_choose_branches(OneCx *cx, SourceFile *file) {
    Chooser c = {.cx = cx, .ok = true};
    choose_decls(&c, &file->decls, &file->decl_count);
    return c.ok;
}
