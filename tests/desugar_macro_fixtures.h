#ifndef DESUGAR_MACRO_FIXTURES_H
#define DESUGAR_MACRO_FIXTURES_H

/* Standalone expansion tests supply just the declaration facts that their examples import. The tests of the
 * full pipeline use declaration lookup over source modules or the SDK image instead. */
#include "desugar_harness.h"

typedef struct DsTestMacro {
    const char *name, *implementation;
} DsTestMacro;

typedef struct DsTestModule {
    const char *name, *also;
    const DsTestMacro *macros;
} DsTestModule;

static const DsTestMacro ds_test_predicates[] = {
    { "#Predicate", "FoundationMacros.PredicateMacro" },
    { "#Expression", "FoundationMacros.ExpressionMacro" },
    { "#bundle", "FoundationMacros.BundleMacro" }, {0}
};

static const DsTestMacro ds_test_observation[] = {
    { "ObservationIgnored", "ObservationMacros.ObservationIgnoredMacro" }, {0}
};

static const DsTestModule ds_test_modules[] = {
    { NULL, NULL, (DsTestMacro[]){
        { "TaskLocal", "SwiftMacros.TaskLocalMacro" },
        { "DebugDescription", "SwiftMacros.DebugDescriptionMacro" }, {0} } },
    { "SwiftUI", NULL, (DsTestMacro[]){
        { "State", "SwiftUIMacros.StateMacro" },
        { "Animatable", "SwiftUIMacros.AnimatableValuesMacro" }, {0} } },
    { "SwiftData", "SwiftUI", (DsTestMacro[]){
        { "Query", "SwiftDataMacros.QueryMacro" }, {0} } },
    { "SwiftData", NULL, (DsTestMacro[]){
        { "Model", "SwiftDataMacros.PersistentModelMacro" },
        { "ModelActor", "SwiftDataMacros.PersistentModelActorMacro" },
        { "Attribute", "SwiftDataMacros.AttributePropertyMacro" },
        { "Relationship", "SwiftDataMacros.RelationshipPropertyMacro" },
        { "Transient", "SwiftDataMacros.TransientPropertyMacro" },
        { "#Unique", "SwiftDataMacros.UniqueConstraintsMacro" },
        { "#Index", "SwiftDataMacros.IndexMacro" }, {0} } },
    { "Foundation", NULL, ds_test_predicates },
    { "SwiftUI", NULL, ds_test_predicates },
    { "Observation", NULL, ds_test_observation },
    { "SwiftUI", NULL, ds_test_observation },
    { "Testing", NULL, (DsTestMacro[]){
        { "Test", "TestingMacros.TestDeclarationMacro" },
        { "Suite", "TestingMacros.SuiteDeclarationMacro" },
        { "Tag", "TestingMacros.TagMacro" },
        { "#expect", "TestingMacros.ExpectMacro" },
        { "#require", "TestingMacros.RequireMacro" },
        { "#_sourceLocation", "TestingMacros.SourceLocationMacro" }, {0} } },
    { "FoundationModels", NULL, (DsTestMacro[]){
        { "Generable", "FoundationModelsMacros.GenerableMacro" },
        { "Guide", "FoundationModelsMacros.GuideMacro" },
        { "SessionPropertyEntry", "FoundationModelsMacros.SessionPropertyEntryMacro" }, {0} } },
    { "StateReporting", NULL, (DsTestMacro[]){
        { "ReportableMetadata", "StateReportingMacros.ReportableMetadata" },
        { "ReportableMetadataKey", "StateReportingMacros.ReportableMetadataKey" },
        { "ReportableMetadataIgnored", "StateReportingMacros.ReportableMetadataIgnored" }, {0} } },
    { "Playgrounds", NULL, (DsTestMacro[]){
        { "#Playground", "PlaygroundMacros.Playground" }, {0} } },
    { "Distributed", NULL, (DsTestMacro[]){
        { "Resolvable", "SwiftMacros.DistributedResolvableMacro" }, {0} } },
    { "AppIntents", NULL, (DsTestMacro[]){
        { "AppIntent", "AppIntentsMacros.AppIntentMacro" },
        { "AppEntity", "AppIntentsMacros.AppEntityMacro" },
        { "AppEnum", "AppIntentsMacros.AppEnumMacro" },
        { "AssistantIntent", "AppIntentsMacros.AssistantIntentMacros" },
        { "AssistantEntity", "AppIntentsMacros.AssistantEntityMacros" },
        { "AssistantEnum", "AppIntentsMacros.AssistantEnumMacros" },
        { "UnionValue", "AppIntentsMacros._UnionValueMacro" }, {0} } },
    { "TipKit", NULL, (DsTestMacro[]){
        { "Parameter", "TipKitMacros.ParameterMacro" },
        { "#Rule", "TipKitMacros.RuleMacro" }, {0} } },
};

/* Other callbacks keep their original context for the file's own declarations. */
static _Thread_local const SourceFile *ds_test_file;

static bool ds_test_imports(const char *module) {
    if (!module) return true;
    for (uint32_t i = 0; i < ds_test_file->decl_count; ++i) {
        const AstDecl *d = ds_test_file->decls[i];
        if (d->kind != DECL_IMPORT || d->as.import_decl.import_kind.len) continue;
        if (sv_eq_cstr(d->as.import_decl.path, module)) return true;
    }
    return false;
}

static DsMacroAnswer ds_test_macro(void *ctx, const DsMacroUse *use, DsMacroImpls *out) {
    (void)ctx;
    for (uint32_t i = 0; i < DS_COUNT(ds_test_modules); ++i) {
        const DsTestModule *module = &ds_test_modules[i];
        if (use->module.len && !sv_eq_cstr(use->module, module->name)) continue;
        if (!ds_test_imports(module->name) || !ds_test_imports(module->also)) continue;
        for (const DsTestMacro *d = module->macros; d->name; ++d) {
            const bool pound = d->name[0] == '#';
            if (pound != (use->pound != NULL) || !sv_eq_cstr(use->name, d->name + pound)) continue;
            *out = (DsMacroImpls){ &d->implementation, 1, NULL };
            return DS_MACRO_KNOWN;
        }
    }
    return DS_MACRO_NONE;
}

static bool ds_test_macros(DsCtx *c, SourceFile *file) {
    const DsFacts *original = c->facts;
    if (original->macro_impl) return ds_macros(c, file);
    /* Cases declaring their own macros exercise the pass without a library provider. */
    for (uint32_t i = 0; i < file->decl_count; ++i) {
        if (file->decls[i]->kind == DECL_MACRO) return ds_macros(c, file);
    }
    DsFacts facts = *original;
    facts.macro_impl = ds_test_macro;
    const SourceFile *previous = ds_test_file;
    ds_test_file = file;
    c->facts = &facts;
    const bool ok = ds_macros(c, file);
    c->facts = original;
    ds_test_file = previous;
    return ok;
}

#endif
