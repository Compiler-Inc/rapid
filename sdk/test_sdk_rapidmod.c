#define _POSIX_C_SOURCE 200809L

#include "rapidmod.h"
#include "sdk_swift.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_failures = 0;

#define CHECK(cond, ...) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s:%d: ", __FILE__, __LINE__); \
        fprintf(stderr, __VA_ARGS__); \
        fprintf(stderr, "\n"); \
        g_failures++; \
    } \
} while (0)

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static unsigned char *read_all(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    if (sz < 0) { fclose(fp); return NULL; }
    fseek(fp, 0, SEEK_SET);
    unsigned char *buf = (unsigned char *)malloc((size_t)sz);
    if (!buf) { fclose(fp); return NULL; }
    size_t got = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (got != (size_t)sz) { free(buf); return NULL; }
    *out_len = (size_t)sz;
    return buf;
}

static void test_sdk(const char *sdk_path) {
    printf("=== SDK test: %s ===\n", sdk_path);

    /* First open (measure wall time) */
    double t0 = now_ms();
    SdkSwift *sdk = sdk_open(sdk_path);
    double first_open_ms = now_ms() - t0;
    CHECK(sdk != NULL, "sdk_open(%s) failed", sdk_path);
    if (!sdk) return;

    printf("  SDK:     iPhoneSimulator %s (Swift %s, %s)\n",
           sdk_str(sdk, sdk->hdr->sdk_ver_off),
           sdk_str(sdk, sdk->hdr->swift_ver_off),
           sdk_str(sdk, sdk->hdr->target_off));
    printf("  Counts:  modules=%u reexports=%u types=%u members=%u funcs=%u abi=%u\n",
           sdk->hdr->nmodules, sdk->hdr->nreexports, sdk->hdr->ntypes,
           sdk->hdr->nmembers, sdk->hdr->nfuncs, sdk->hdr->nabi);
    printf("  Open:    first=%.4f ms", first_open_ms);
    sdk_close(sdk);

    /* Warm average over 100 open/close cycles */
    double min_ms = 1e9, sum_ms = 0.0;
    const int iters = 100;
    for (int i = 0; i < iters; i++) {
        double s = now_ms();
        SdkSwift *tmp = sdk_open(sdk_path);
        double dt = now_ms() - s;
        if (!tmp) { CHECK(0, "warm sdk_open failed"); break; }
        if (dt < min_ms) min_ms = dt;
        sum_ms += dt;
        sdk_close(tmp);
    }
    double avg_ms = sum_ms / (double)iters;
    printf(", warm avg=%.4f ms, min=%.4f ms\n", avg_ms, min_ms);
    CHECK(first_open_ms < 0.2 || avg_ms < 0.2,
          "mmap open too slow: first=%.4f ms avg=%.4f ms", first_open_ms, avg_ms);
    CHECK(avg_ms < 0.2, "warm avg open >= 0.2 ms: %.4f ms", avg_ms);

    sdk = sdk_open(sdk_path);
    CHECK(sdk != NULL, "reopen failed");
    if (!sdk) return;

    /* Required type lookups */
    const struct {
        const char *mod;
        const char *name;
        SdkTypeKind expected_kind;
    } req_types[] = {
        { "Swift",        "Int",              SDK_TYPE_STRUCT },
        { "Swift",        "String",           SDK_TYPE_STRUCT },
        { "Swift",        "Array",            SDK_TYPE_STRUCT },
        { "Foundation",   "Date",             SDK_TYPE_STRUCT },
        { "Foundation",   "UUID",             SDK_TYPE_STRUCT },
        { "CoreGraphics", "CGFloat",          SDK_TYPE_STRUCT },
        { "SwiftUI",      "Text",             SDK_TYPE_STRUCT },
        { "SwiftUI",      "VStack",           SDK_TYPE_STRUCT },
        { "SwiftUI",      "Button",           SDK_TYPE_STRUCT },
        { "SwiftUI",      "State",            SDK_TYPE_STRUCT },
        { "SwiftUI",      "WindowGroup",      SDK_TYPE_STRUCT },
        { "SwiftUI",      "View",             SDK_TYPE_PROTOCOL },
        { "SwiftUI",      "App",              SDK_TYPE_PROTOCOL },
        { "UIKit",        "UIView",           SDK_TYPE_CLASS },
        { "Combine",      "ObservableObject", SDK_TYPE_PROTOCOL },
    };

    double l0 = now_ms();
    for (size_t i = 0; i < sizeof(req_types) / sizeof(req_types[0]); i++) {
        const SdkType *t = sdk_find_type(sdk, req_types[i].mod, req_types[i].name);
        CHECK(t != NULL, "missing type %s.%s", req_types[i].mod, req_types[i].name);
        if (t) {
            CHECK(t->kind == (uint32_t)req_types[i].expected_kind,
                  "%s.%s kind=%u expected=%u",
                  req_types[i].mod, req_types[i].name, t->kind,
                  (unsigned)req_types[i].expected_kind);
            printf("  [OK] %-12s . %-16s kind=%u orig_mod=%-12s members=%u generics=%s\n",
                   req_types[i].mod, req_types[i].name, t->kind,
                   sdk_type_orig_module(sdk, t), t->member_count,
                   sdk_str(sdk, t->generic_params_off));
        }
    }
    double l_ms = now_ms() - l0;
    printf("  15 type lookups: %.4f ms\n", l_ms);

    /* Key member lookups */
    const struct {
        const char *mod;
        const char *type_name;
        const char *member_name;
    } req_members[] = {
        { "SwiftUI", "Text",        "init" },
        { "SwiftUI", "Button",      "init" },
        { "SwiftUI", "VStack",      "init" },
        { "SwiftUI", "WindowGroup", "init" },
        { "SwiftUI", "State",       "init" },
        { "SwiftUI", "State",       "wrappedValue" },
        { "SwiftUI", "State",       "projectedValue" },
        { "SwiftUI", "View",        "body" },
        { "SwiftUI", "App",         "main" },
        { "SwiftUI", "App",         "body" },
        { "Swift",   "String",      "append" },
        { "Swift",   "Array",       "append" },
        { "Swift",   "Array",       "count" },
        { "Foundation", "Date",     "init" },
        { "Foundation", "UUID",     "uuidString" },
    };
    for (size_t i = 0; i < sizeof(req_members) / sizeof(req_members[0]); i++) {
        size_t cnt = 0;
        const SdkMember *m = sdk_find_members(
            sdk, req_members[i].mod, req_members[i].type_name,
            req_members[i].member_name, &cnt);
        CHECK(m != NULL && cnt >= 1, "missing member %s.%s.%s",
              req_members[i].mod, req_members[i].type_name, req_members[i].member_name);
        if (m) {
            const SdkMember *m1 = sdk_find_member(
                sdk, req_members[i].mod, req_members[i].type_name,
                req_members[i].member_name);
            CHECK(m1 == m, "sdk_find_member mismatch for %s.%s.%s",
                  req_members[i].mod, req_members[i].type_name, req_members[i].member_name);
            printf("  [OK] %s.%s.%s (%zu overload%s) first=(%s) -> %s flags=0x%x\n",
                   req_members[i].mod, req_members[i].type_name, req_members[i].member_name,
                   cnt, cnt == 1 ? "" : "s",
                   sdk_str(sdk, m->param_labels_off),
                   sdk_str(sdk, m->return_type_off),
                   m->flags);
        }
    }

    /* Check free func lookup */
    size_t pcnt = 0;
    const SdkFunc *pf = sdk_find_funcs(sdk, "Swift", "print", &pcnt);
    CHECK(pf != NULL && pcnt >= 1, "missing Swift.print");
    if (pf) {
        CHECK(sdk_find_func(sdk, "Swift", "print") == pf, "sdk_find_func mismatch");
        printf("  [OK] Swift.print (%zu overload%s)\n", pcnt, pcnt == 1 ? "" : "s");
    }

    /* Check verified ABI symbols */
    const char *req_abi[] = {
        "SwiftUI.Text.init",
        "SwiftUI.Text.init(verbatim:)",
        "SwiftUI.Button.init(action:label:)",
        "SwiftUI.VStack.init(alignment:spacing:content:)",
        "SwiftUI.WindowGroup.init(content:)",
        "SwiftUI.State.init(wrappedValue:)",
        "SwiftUI.State.wrappedValue.get",
        "SwiftUI.State.wrappedValue.set",
        "SwiftUI.View.body.thunk",
        "SwiftUI.App.main",
        "Swift.String.metadata",
        "Swift.Int.metadata",
        "CoreGraphics.CGFloat.metadata",
    };
    for (size_t i = 0; i < sizeof(req_abi) / sizeof(req_abi[0]); i++) {
        const SdkAbiEntry *e = sdk_find_abi(sdk, req_abi[i]);
        CHECK(e != NULL, "missing ABI entry %s", req_abi[i]);
        if (e) {
            CHECK(e->verified == 1, "ABI entry not verified in symmap: %s -> %s",
                  req_abi[i], sdk_str(sdk, e->sym_off));
            printf("  [ABI] %-46s = %s (verified=%u)\n",
                   req_abi[i], sdk_str(sdk, e->sym_off), e->verified);
        }
    }

    /* Negative lookups */
    CHECK(sdk_find_type(sdk, "SwiftUI", "__NoSuchType__") == NULL, "unexpected hit for bogus type");
    CHECK(sdk_find_member(sdk, "SwiftUI", "Text", "__noSuchMember__") == NULL, "unexpected hit for bogus member");
    CHECK(sdk_find_func(sdk, "Swift", "__noSuchFunc__") == NULL, "unexpected hit for bogus func");
    CHECK(sdk_find_abi(sdk, "SwiftUI.__NoSuch__.sym") == NULL, "unexpected hit for bogus abi");

    sdk_close(sdk);
}

static void test_rapidmod(void) {
    printf("\n=== rapidmod RMOD1 round-trip test ===\n");

    const char *imports[] = { "Swift", "Foundation" };

    const RModFieldSpec count_fields[] = {
        { "value", "Swift.Int",    0, 8, 8, false },
        { "step",  "Swift.Int",    8, 8, 8, true  },
        { "label", "Swift.String", 16, 16, 8, false },
    };
    const RModStructSpec structs[] = {
        {
            .name = "Count",
            .size = 32,
            .align = 8,
            .stride = 32,
            .extra_inhabitants = 2147483647u,
            .flags = 0,
            .vwt_sym = "_$s5Model5CountVWV",
            .nominal_sym = "_$s5Model5CountVMn",
            .metadata_sym = "_$s5Model5CountVN",
            .conformances = "Swift.Equatable,Swift.Sendable",
            .fields = count_fields,
            .field_count = 3,
        },
    };

    const RModEnumCaseSpec metrics_cases[] = {
        { "active", "Swift.Int",    "", 0, true,  8 },
        { "error",  "Swift.String", "", 1, true,  16 },
        { "idle",   "",             "", 2, false, 0 },
    };
    const RModEnumCaseSpec unit_cases[] = {
        { "count", "", "count", 0, false, 0 },
        { "ms",    "", "ms",    1, false, 0 },
    };
    const RModEnumSpec enums[] = {
        {
            .name = "Metrics",
            .raw_type = "",
            .size = 17,
            .align = 8,
            .stride = 24,
            .extra_inhabitants = 253,
            .tag_kind = RMOD_TAG_MULTI_PYLD,
            .tag_byte_offset = 16,
            .tag_size = 1,
            .num_payload_cases = 2,
            .num_empty_cases = 1,
            .flags = RMOD_ENUM_FLAG_FROZEN,
            .vwt_sym = "_$s5Model7MetricsOWV",
            .nominal_sym = "_$s5Model7MetricsOMn",
            .metadata_sym = "_$s5Model7MetricsON",
            .conformances = "Swift.Sendable",
            .cases = metrics_cases,
            .case_count = 3,
        },
        {
            .name = "Unit",
            .raw_type = "Swift.String",
            .size = 1,
            .align = 1,
            .stride = 1,
            .extra_inhabitants = 254,
            .tag_kind = RMOD_TAG_NO_PAYLOAD,
            .tag_byte_offset = 0,
            .tag_size = 1,
            .num_payload_cases = 0,
            .num_empty_cases = 2,
            .flags = RMOD_ENUM_FLAG_HAS_RAW_TYPE,
            .vwt_sym = "_$s5Model4UnitOWV",
            .nominal_sym = "_$s5Model4UnitOMn",
            .metadata_sym = "_$s5Model4UnitON",
            .conformances = "Swift.RawRepresentable,Swift.Equatable",
            .cases = unit_cases,
            .case_count = 2,
        },
    };

    const RModParamSpec title_params[] = {
        { "for", "count", "Model.Count", 0 },
    };
    const RModFuncSpec funcs[] = {
        {
            .name = "title",
            .return_type = "Swift.String",
            .mangled_sym = "_$s5Model5title3forSSAA5CountV_tF",
            .flags = 0,
            .params = title_params,
            .param_count = 1,
        },
    };

    const RModConstSpec consts[] = {
        {
            .name = "defaultStep",
            .type = "Swift.Int",
            .value = "1",
            .mangled_sym = "_$s5Model11defaultStepSivp",
            .flags = 0,
        },
    };

    RModSpec spec = {
        .module_name = "Model",
        .platform = "ios-simulator",
        .minos = "17.0",
        .imports = imports,
        .import_count = 2,
        .structs = structs,
        .struct_count = 1,
        .enums = enums,
        .enum_count = 2,
        .funcs = funcs,
        .func_count = 1,
        .consts = consts,
        .const_count = 1,
    };

    const char *path_a = "/tmp/test_model_a.rmod";
    const char *path_b = "/tmp/test_model_b.rmod";
    uint64_t expected_hash = rmod_compute_hash(&spec);

    CHECK(rmod_write(path_a, &spec) == 0, "rmod_write(a) failed");
    CHECK(rmod_write(path_b, &spec) == 0, "rmod_write(b) failed");

    /* Byte-for-byte determinism check */
    size_t la = 0, lb = 0;
    unsigned char *ba = read_all(path_a, &la);
    unsigned char *bb = read_all(path_b, &lb);
    CHECK(ba && bb && la == lb && memcmp(ba, bb, la) == 0,
          "RMOD1 output not deterministic (len %zu vs %zu)", la, lb);
    free(ba);
    free(bb);
    remove(path_b);

    /* Reload and verify every single field */
    double t0 = now_ms();
    RMod *m = rmod_open(path_a);
    double open_ms = now_ms() - t0;
    CHECK(m != NULL, "rmod_open failed");
    if (!m) return;

    printf("  rmod_open: %.4f ms (size=%zu bytes)\n", open_ms, la);
    CHECK(strcmp(rmod_str(m, m->hdr->mod_name_off), "Model") == 0, "mod name mismatch");
    CHECK(strcmp(rmod_str(m, m->hdr->platform_off), "ios-simulator") == 0, "platform mismatch");
    CHECK(strcmp(rmod_str(m, m->hdr->minos_off), "17.0") == 0, "minos mismatch");
    CHECK(m->hdr->content_hash == expected_hash, "content_hash mismatch");
    CHECK(m->hdr->nimports == 2, "nimports mismatch");
    CHECK(strcmp(rmod_str(m, m->imports[0]), "Swift") == 0, "import[0] mismatch");
    CHECK(strcmp(rmod_str(m, m->imports[1]), "Foundation") == 0, "import[1] mismatch");

    const RModDeclRef *dc = rmod_find_decl(m, "Count");
    CHECK(dc && dc->kind == RMOD_DECL_STRUCT, "Count decl lookup failed");
    if (dc && dc->kind == RMOD_DECL_STRUCT) {
        const RModStruct *s = &m->structs[dc->index];
        CHECK(s->size == 32 && s->align == 8 && s->stride == 32, "Count layout mismatch");
        CHECK(s->extra_inhabitants == 2147483647u, "Count xi mismatch");
        CHECK(strcmp(rmod_str(m, s->vwt_sym_off), "_$s5Model5CountVWV") == 0, "Count vwt mismatch");
        CHECK(strcmp(rmod_str(m, s->nominal_sym_off), "_$s5Model5CountVMn") == 0, "Count nominal mismatch");
        CHECK(strcmp(rmod_str(m, s->metadata_sym_off), "_$s5Model5CountVN") == 0, "Count metadata mismatch");
        CHECK(strcmp(rmod_str(m, s->conformances_off), "Swift.Equatable,Swift.Sendable") == 0, "Count conformances mismatch");
        CHECK(s->field_count == 3, "Count field_count mismatch");
        for (uint32_t i = 0; i < s->field_count; i++) {
            const RModField *f = &m->fields[s->field_start + i];
            CHECK(strcmp(rmod_str(m, f->name_off), count_fields[i].name) == 0, "field[%u] name", i);
            CHECK(strcmp(rmod_str(m, f->type_off), count_fields[i].type) == 0, "field[%u] type", i);
            CHECK(f->byte_offset == count_fields[i].byte_offset, "field[%u] offset", i);
            CHECK(f->size == count_fields[i].size && f->align == count_fields[i].align, "field[%u] layout", i);
            CHECK(f->is_let == (count_fields[i].is_let ? 1u : 0u), "field[%u] is_let", i);
        }
    }

    const RModDeclRef *dm = rmod_find_decl(m, "Metrics");
    CHECK(dm && dm->kind == RMOD_DECL_ENUM, "Metrics decl lookup failed");
    if (dm && dm->kind == RMOD_DECL_ENUM) {
        const RModEnum *e = &m->enums[dm->index];
        CHECK(e->size == 17 && e->align == 8 && e->stride == 24, "Metrics layout mismatch");
        CHECK(e->extra_inhabitants == 253, "Metrics xi mismatch");
        CHECK(e->tag_kind == RMOD_TAG_MULTI_PYLD, "Metrics tag_kind mismatch");
        CHECK(e->tag_byte_offset == 16 && e->tag_size == 1, "Metrics tag offset/size mismatch");
        CHECK(e->num_payload_cases == 2 && e->num_empty_cases == 1, "Metrics case counts mismatch");
        CHECK(strcmp(rmod_str(m, e->vwt_sym_off), "_$s5Model7MetricsOWV") == 0, "Metrics vwt mismatch");
        CHECK(strcmp(rmod_str(m, e->nominal_sym_off), "_$s5Model7MetricsOMn") == 0, "Metrics nominal mismatch");
        CHECK(e->case_count == 3, "Metrics case_count mismatch");
        for (uint32_t i = 0; i < e->case_count; i++) {
            const RModEnumCase *c = &m->enum_cases[e->case_start + i];
            CHECK(strcmp(rmod_str(m, c->name_off), metrics_cases[i].name) == 0, "case[%u] name", i);
            CHECK(strcmp(rmod_str(m, c->payload_type_off), metrics_cases[i].payload_type) == 0, "case[%u] payload", i);
            CHECK(c->tag == metrics_cases[i].tag, "case[%u] tag", i);
            CHECK(c->has_payload == (metrics_cases[i].has_payload ? 1u : 0u), "case[%u] has_payload", i);
            CHECK(c->payload_size == metrics_cases[i].payload_size, "case[%u] payload_size", i);
        }
    }

    const RModDeclRef *du = rmod_find_decl(m, "Unit");
    CHECK(du && du->kind == RMOD_DECL_ENUM, "Unit decl lookup failed");
    if (du && du->kind == RMOD_DECL_ENUM) {
        const RModEnum *e = &m->enums[du->index];
        CHECK(strcmp(rmod_str(m, e->raw_type_off), "Swift.String") == 0, "Unit raw_type mismatch");
        CHECK(strcmp(rmod_str(m, m->enum_cases[e->case_start + 1].raw_value_off), "ms") == 0, "Unit raw_value mismatch");
    }

    const RModDeclRef *dt = rmod_find_decl(m, "title");
    CHECK(dt && dt->kind == RMOD_DECL_FUNC, "title decl lookup failed");
    if (dt && dt->kind == RMOD_DECL_FUNC) {
        const RModFunc *f = &m->funcs[dt->index];
        CHECK(strcmp(rmod_str(m, f->return_type_off), "Swift.String") == 0, "title return mismatch");
        CHECK(strcmp(rmod_str(m, f->mangled_sym_off), "_$s5Model5title3forSSAA5CountV_tF") == 0, "title sym mismatch");
        CHECK(f->param_count == 1, "title param_count mismatch");
        const RModParam *p = &m->params[f->param_start];
        CHECK(strcmp(rmod_str(m, p->label_off), "for") == 0, "title param label mismatch");
        CHECK(strcmp(rmod_str(m, p->name_off), "count") == 0, "title param name mismatch");
        CHECK(strcmp(rmod_str(m, p->type_off), "Model.Count") == 0, "title param type mismatch");
    }

    const RModDeclRef *dk = rmod_find_decl(m, "defaultStep");
    CHECK(dk && dk->kind == RMOD_DECL_CONST, "defaultStep decl lookup failed");
    if (dk && dk->kind == RMOD_DECL_CONST) {
        const RModConst *c = &m->consts[dk->index];
        CHECK(strcmp(rmod_str(m, c->type_off), "Swift.Int") == 0, "const type mismatch");
        CHECK(strcmp(rmod_str(m, c->value_off), "1") == 0, "const value mismatch");
    }

    CHECK(rmod_find_decl(m, "NonExistent") == NULL, "unexpected hit for NonExistent");

    rmod_dump(m, stdout);
    rmod_close(m);

    /* ABI early-cutoff sensitivity check */
    RModFieldSpec mutated_fields[3] = {
        count_fields[0],
        { "step", "Swift.Int", 12, 8, 8, true }, /* changed byte_offset 8 -> 12 */
        count_fields[2],
    };
    RModStructSpec mutated_structs[1] = { structs[0] };
    mutated_structs[0].fields = mutated_fields;
    RModSpec mutated_spec = spec;
    mutated_spec.structs = mutated_structs;
    uint64_t mutated_hash = rmod_compute_hash(&mutated_spec);
    CHECK(mutated_hash != expected_hash, "content_hash did not change on ABI mutation!");
    printf("  [OK] early-cutoff hash orig=0x%016" PRIx64 " mutated=0x%016" PRIx64 "\n",
           expected_hash, mutated_hash);

    remove(path_a);
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--dump") == 0) {
        RMod *m = rmod_open(argv[2]);
        if (!m) {
            fprintf(stderr, "error: failed to open %s\n", argv[2]);
            return 1;
        }
        rmod_dump(m, stdout);
        rmod_close(m);
        return 0;
    }

    const char *sdk_path = (argc >= 2) ? argv[1] : "ios_sim_swift_sdk.bin";
    test_sdk(sdk_path);
    test_rapidmod();

    if (g_failures == 0) {
        printf("\nALL TESTS PASSED (0 failures)\n");
        return 0;
    }
    fprintf(stderr, "\nFAILED (%d failure%s)\n", g_failures, g_failures == 1 ? "" : "s");
    return 1;
}
