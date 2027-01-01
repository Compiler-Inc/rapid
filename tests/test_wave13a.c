#define _POSIX_C_SOURCE 200809L

#include "../sdk/rapidmod.h"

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

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a, db = *(const double *)b;
    return (da > db) - (da < db);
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

static void test_rmod2_roundtrip(void) {
    printf("=== RMOD2 round-trip & API test ===\n");

    const char *imports[] = { "Swift", "Foundation", "Observation", "SwiftUI" };

    /* RMOD1 base structs + RMOD2 struct meta & SwiftUI View property layout */
    const RModFieldSpec box_fields[] = {
        { "primary",   "T", 0, 8, 8, true  },
        { "secondary", "U", 8, 8, 8, false },
    };
    const RModFieldSpec view_fields[] = {
        { "count", "Swift.Int",    0,  24, 8, false },
        { "theme", "App.Theme",    24, 16, 8, true  },
        { "title", "Swift.String", 40, 16, 8, true  },
        { "flag",  "Swift.Bool",   56, 24, 8, false },
    };
    const RModStructSpec structs[] = {
        {
            .name = "Box", .size = 16, .align = 8, .stride = 16,
            .extra_inhabitants = 0, .flags = 0,
            .vwt_sym = "_$s6ModKit3BoxVWV",
            .nominal_sym = "_$s6ModKit3BoxVMn",
            .metadata_sym = "_$s6ModKit3BoxVN",
            .conformances = "Swift.Equatable,Swift.Sendable",
            .fields = box_fields, .field_count = 2,
        },
        {
            .name = "CounterView", .size = 80, .align = 8, .stride = 80,
            .extra_inhabitants = 0, .flags = 0,
            .vwt_sym = "_$s6ModKit11CounterViewVWV",
            .nominal_sym = "_$s6ModKit11CounterViewVMn",
            .metadata_sym = "_$s6ModKit11CounterViewVN",
            .conformances = "SwiftUI.View",
            .fields = view_fields, .field_count = 4,
        },
    };

    const RMod2GenericParamSpec box_generics[] = {
        { "T", "Swift.Equatable", 0 },
        { "U", "Swift.Sendable",  0 },
    };
    const RMod2ViewPropSpec view_props[] = {
        { "count", "Swift.Int",    "State",       0,  24, 8, RMOD2_WRAP_STATE,       false },
        { "theme", "App.Theme",    "Environment", 24, 16, 8, RMOD2_WRAP_ENVIRONMENT, true  },
        { "title", "Swift.String", "",            40, 16, 8, RMOD2_WRAP_NONE,        true  },
        { "flag",  "Swift.Bool",   "Binding",     56, 24, 8, RMOD2_WRAP_BINDING,     false },
    };
    const RMod2MemberSpec box_members[] = {
        {
            .kind = RMOD2_MEMBER_FUNC, .name = "swap", .type_or_ret = "Swift.Void",
            .signature = "() -> Swift.Void",
            .mangled_sym = "_$s6ModKit3BoxV4swapyyF",
            .flags = RMOD2_FLAG_MUTATING,
        },
    };
    const RMod2StructMetaSpec struct_meta[] = {
        {
            .swift_flags = RMOD2_FLAG_SENDABLE,
            .generics = box_generics, .generic_count = 2,
            .where_clause = "T : Equatable",
            .members = box_members, .member_count = 1,
            .view_props = NULL, .view_prop_count = 0,
        },
        {
            .swift_flags = RMOD2_FLAG_IS_VIEW | RMOD2_FLAG_MAIN_ACTOR,
            .generics = NULL, .generic_count = 0,
            .where_clause = "",
            .members = NULL, .member_count = 0,
            .view_props = view_props, .view_prop_count = 4,
        },
    };

    /* RMOD1 top-level func + RMOD2 func meta */
    const RModParamSpec fetch_params[] = {
        { "from", "endpoint", "Swift.String", 0 },
    };
    const RMod2GenericParamSpec fetch_generics[] = {
        { "R", "Swift.Decodable,Swift.Sendable", 0 },
    };
    const RModFuncSpec funcs[] = {
        {
            .name = "fetch", .return_type = "R",
            .mangled_sym = "_$s6ModKit5fetch4fromxSS_tYaKlF",
            .flags = RMOD_FUNC_ASYNC | RMOD_FUNC_THROWING,
            .params = fetch_params, .param_count = 1,
        },
    };
    const RMod2FuncMetaSpec func_meta[] = {
        {
            .swift_flags = RMOD2_FLAG_ASYNC | RMOD2_FLAG_THROWS | RMOD2_FLAG_MAIN_ACTOR | RMOD2_FLAG_TYPED_THROWS,
            .generics = fetch_generics, .generic_count = 1,
            .where_clause = "R : Sendable",
            .throws_type = "ModKit.NetError",
        },
    };

    /* Protocols */
    const RMod2GenericParamSpec proto_req_g[] = {
        { "V", "Swift.Hashable", 0 },
    };
    const RModParamSpec proto_req_p[] = {
        { "_", "item", "Self.Item", 0 },
    };
    const RMod2ProtoReqSpec repo_reqs[] = {
        {
            .kind = RMOD2_MEMBER_ASSOC_TYPE, .name = "Item",
            .signature = "associatedtype Item : Identifiable",
            .req_sym = "_$s6ModKit10RepositoryP4ItemTl",
        },
        {
            .kind = RMOD2_MEMBER_FUNC, .name = "save",
            .signature = "(Self.Item) async throws -> Swift.Void",
            .return_type = "Swift.Void",
            .req_sym = "_$s6ModKit10RepositoryP4saveyy4ItemQzYaKFTj",
            .flags = RMOD2_FLAG_ASYNC | RMOD2_FLAG_THROWS | RMOD2_FLAG_MUTATING,
            .generics = proto_req_g, .generic_count = 1,
            .params = proto_req_p, .param_count = 1,
        },
    };
    const RMod2WitnessTableSpec repo_wts[] = {
        {
            .conforming_type = "ModKit.LocalStore",
            .protocol_name = "ModKit.Repository",
            .symbol = "_$s6ModKit10LocalStoreCAA10RepositoryAAMc",
            .where_clause = "",
            .flags = 0,
        },
    };
    const RMod2ProtocolSpec protos[] = {
        {
            .name = "Repository",
            .inherited = "Swift.Sendable,Swift.AnyObject",
            .associated_types = "Item",
            .descriptor_sym = "_$s6ModKit10RepositoryMp",
            .where_clause = "",
            .flags = RMOD2_FLAG_SENDABLE | RMOD2_FLAG_ANY_OBJECT | RMOD2_FLAG_MAIN_ACTOR,
            .reqs = repo_reqs, .req_count = 2,
            .witness_tables = repo_wts, .witness_table_count = 1,
        },
    };

    /* Classes with superclass & vtable slots */
    const RModFieldSpec store_fields[] = {
        { "items", "[Swift.String]", 16, 8, 8, false },
    };
    const RMod2VTableEntrySpec store_vtable[] = {
        {
            .slot_index = 0, .kind = RMOD2_MEMBER_INIT, .name = "init",
            .signature = "() -> LocalStore", .return_type = "LocalStore",
            .mangled_sym = "_$s6ModKit10LocalStoreCACycfC",
            .flags = RMOD2_FLAG_INIT_REQUIRED,
        },
        {
            .slot_index = 1, .kind = RMOD2_MEMBER_FUNC, .name = "reload",
            .signature = "() async throws -> Swift.Void", .return_type = "Swift.Void",
            .mangled_sym = "_$s6ModKit10LocalStoreC6reloadyyYaKFTj",
            .flags = RMOD2_FLAG_ASYNC | RMOD2_FLAG_THROWS | RMOD2_FLAG_OVERRIDE | RMOD2_FLAG_MAIN_ACTOR,
        },
        {
            .slot_index = 2, .kind = RMOD2_MEMBER_FUNC, .name = "reset",
            .signature = "() -> Swift.Void", .return_type = "Swift.Void",
            .mangled_sym = "_$s6ModKit10LocalStoreC5resetyyF",
            .flags = RMOD2_FLAG_FINAL,
        },
    };
    const RMod2ClassSpec classes[] = {
        {
            .name = "LocalStore",
            .superclass = "Foundation.NSObject",
            .conformances = "Observation.Observable,ModKit.Repository",
            .nominal_sym = "_$s6ModKit10LocalStoreCMn",
            .metadata_sym = "_$s6ModKit10LocalStoreCN",
            .class_size = 24, .class_align = 8,
            .flags = RMOD2_FLAG_OBSERVABLE | RMOD2_FLAG_MAIN_ACTOR | RMOD2_FLAG_OPEN,
            .fields = store_fields, .field_count = 1,
            .vtable = store_vtable, .vtable_count = 3,
        },
    };

    /* Extensions intentionally supplied UNSORTED to verify writer sorts for O(log E) lookup */
    const RMod2MemberSpec ext_str_members[] = {
        {
            .kind = RMOD2_MEMBER_VAR, .name = "isBlank", .type_or_ret = "Swift.Bool",
            .signature = "Swift.Bool",
            .mangled_sym = "_$sSS6ModKitE7isBlankSbvg",
            .flags = RMOD2_FLAG_COMPUTED | RMOD2_FLAG_HAS_GETTER,
        },
        {
            .kind = RMOD2_MEMBER_LET, .name = "emptyPlaceholder", .type_or_ret = "Swift.String",
            .signature = "Swift.String",
            .mangled_sym = "_$sSS6ModKitE16emptyPlaceholderSSvpZ",
            .value = "\"\"",
            .flags = RMOD2_FLAG_STATIC,
        },
    };
    const RMod2MemberSpec ext_box_members[] = {
        {
            .kind = RMOD2_MEMBER_FUNC, .name = "describe", .type_or_ret = "Swift.String",
            .signature = "() -> Swift.String",
            .mangled_sym = "_$s6ModKit3BoxV8describeSSyF",
            .flags = 0,
        },
    };
    const RMod2ExtensionSpec exts[] = {
        {
            .extended_type = "Swift.String",
            .conformances = "",
            .where_clause = "",
            .flags = 0,
            .members = ext_str_members, .member_count = 2,
        },
        {
            .extended_type = "ModKit.Box",
            .conformances = "Swift.CustomStringConvertible",
            .where_clause = "U : CustomStringConvertible",
            .flags = RMOD2_FLAG_CONDITIONAL,
            .members = ext_box_members, .member_count = 1,
        },
        {
            .extended_type = "Swift.String",
            .conformances = "ModKit.Tag",
            .where_clause = "",
            .flags = 0,
            .members = NULL, .member_count = 0,
        },
    };

    const RMod2WitnessTableSpec extra_wts[] = {
        {
            .conforming_type = "ModKit.Box",
            .protocol_name = "Swift.CustomStringConvertible",
            .symbol = "_$s6ModKit3BoxVs23CustomStringConvertibleAAMc",
            .where_clause = "U : CustomStringConvertible",
            .flags = RMOD2_WT_EXTENSION | RMOD2_WT_CONDITIONAL,
        },
    };

    RMod2Spec spec = {
        .base = {
            .module_name = "ModKit",
            .platform = "ios-simulator",
            .minos = "17.0",
            .imports = imports, .import_count = 4,
            .structs = structs, .struct_count = 2,
            .funcs = funcs, .func_count = 1,
        },
        .struct_meta = struct_meta,
        .func_meta = func_meta,
        .protocols = protos, .protocol_count = 1,
        .classes = classes, .class_count = 1,
        .extensions = exts, .extension_count = 3,
        .extra_witness_tables = extra_wts, .extra_witness_table_count = 1,
    };

    const char *p_a = "/tmp/w13a_test_a.rapidmod";
    const char *p_b = "/tmp/w13a_test_b.rapidmod";
    uint64_t hash0 = rmod2_compute_hash(&spec);
    CHECK(rmod2_write(p_a, &spec) == 0, "rmod2_write(a) failed");
    CHECK(rmod2_write(p_b, &spec) == 0, "rmod2_write(b) failed");

    size_t la = 0, lb = 0;
    unsigned char *ba = read_all(p_a, &la);
    unsigned char *bb = read_all(p_b, &lb);
    CHECK(ba && bb && la == lb && memcmp(ba, bb, la) == 0,
          "RMOD2 output not deterministic (%zu vs %zu)", la, lb);
    free(ba); free(bb); remove(p_b);

    /* Measure warm mmap open latency over 1000 cycles (after 50-iter warmup) */
    for (int i = 0; i < 50; i++) {
        RMod *warm = rmod_open(p_a);
        if (!warm) { CHECK(0, "warmup rmod_open failed"); break; }
        rmod_close(warm);
    }
    const int iters = 1000;
    double samples[1000];
    double sum_ms = 0.0, min_ms = 1e9;
    for (int i = 0; i < iters; i++) {
        double s = now_ms();
        RMod *tmp = rmod_open(p_a);
        double dt = now_ms() - s;
        if (!tmp) { CHECK(0, "rmod_open iter %d failed", i); break; }
        samples[i] = dt;
        if (dt < min_ms) min_ms = dt;
        sum_ms += dt;
        rmod_close(tmp);
    }
    qsort(samples, (size_t)iters, sizeof(double), cmp_double);
    double med_ms = samples[iters / 2];
    double avg_ms = sum_ms / (double)iters;
    printf("  rmod_open(RMOD2): avg=%.4f ms med=%.4f ms min=%.4f ms (size=%zu bytes)\n",
           avg_ms, med_ms, min_ms, la);
    CHECK(med_ms < 0.02, "warm rmod_open median >= 0.02 ms: %.4f ms", med_ms);

    RMod *m = rmod_open(p_a);
    CHECK(m != NULL && rmod_has_v2(m), "expected valid RMOD2");
    if (!m) { remove(p_a); return; }

    CHECK(m->hdr->content_hash == hash0, "hdr content_hash mismatch");
    CHECK(m->v2_hdr->v2_content_hash == hash0, "v2 content_hash mismatch");
    CHECK(strcmp(rmod_str(m, m->hdr->mod_name_off), "ModKit") == 0, "module name mismatch");

    /* Check Box generics & mutating inline member */
    const RModDeclRef *db = rmod_find_decl(m, "Box");
    CHECK(db && db->kind == RMOD_DECL_STRUCT, "Box lookup failed");
    if (db) {
        const RMod2StructMeta *sm = rmod_struct_meta(m, db->index);
        CHECK(sm && sm->generic_count == 2, "Box generic_count mismatch");
        if (sm && sm->generic_count == 2) {
            CHECK(strcmp(rmod_str(m, m->generic_params[sm->generic_start].name_off), "T") == 0, "g0 name");
            CHECK(strcmp(rmod_str(m, m->generic_params[sm->generic_start].constraints_off), "Swift.Equatable") == 0, "g0 cons");
            CHECK(strcmp(rmod_str(m, m->generic_params[sm->generic_start + 1].name_off), "U") == 0, "g1 name");
            CHECK(strcmp(rmod_str(m, m->generic_params[sm->generic_start + 1].constraints_off), "Swift.Sendable") == 0, "g1 cons");
            CHECK(sm->member_count == 1, "Box member_count");
            CHECK((m->members[sm->member_start].flags & RMOD2_FLAG_MUTATING) != 0, "swap mutating flag");
        }
    }

    /* Check CounterView SwiftUI View stored-property layouts */
    const RModDeclRef *dv = rmod_find_decl(m, "CounterView");
    CHECK(dv && dv->kind == RMOD_DECL_STRUCT, "CounterView lookup failed");
    if (dv) {
        const RMod2StructMeta *sm = rmod_struct_meta(m, dv->index);
        CHECK(sm && (sm->swift_flags & RMOD2_FLAG_IS_VIEW) && (sm->swift_flags & RMOD2_FLAG_MAIN_ACTOR), "View flags");
        CHECK(sm && sm->view_prop_count == 4, "View prop count");
        if (sm && sm->view_prop_count == 4) {
            const RMod2ViewProp *vp0 = &m->view_props[sm->view_prop_start + 0];
            const RMod2ViewProp *vp1 = &m->view_props[sm->view_prop_start + 1];
            const RMod2ViewProp *vp2 = &m->view_props[sm->view_prop_start + 2];
            const RMod2ViewProp *vp3 = &m->view_props[sm->view_prop_start + 3];
            CHECK(vp0->wrapper_kind == RMOD2_WRAP_STATE && vp0->byte_offset == 0 && vp0->size == 24, "State layout");
            CHECK(vp1->wrapper_kind == RMOD2_WRAP_ENVIRONMENT && vp1->byte_offset == 24 && vp1->is_let == 1, "Env layout");
            CHECK(vp2->wrapper_kind == RMOD2_WRAP_NONE && vp2->byte_offset == 40, "Plain prop layout");
            CHECK(vp3->wrapper_kind == RMOD2_WRAP_BINDING && vp3->byte_offset == 56, "Binding layout");
        }
    }

    /* Check func meta (async, throws, typed throws, @MainActor, generics) */
    const RModDeclRef *df = rmod_find_decl(m, "fetch");
    CHECK(df && df->kind == RMOD_DECL_FUNC, "fetch lookup failed");
    if (df) {
        const RMod2FuncMeta *fm = rmod_func_meta(m, df->index);
        CHECK(fm != NULL, "fetch meta NULL");
        if (fm) {
            uint32_t want = RMOD2_FLAG_ASYNC | RMOD2_FLAG_THROWS | RMOD2_FLAG_MAIN_ACTOR | RMOD2_FLAG_TYPED_THROWS;
            CHECK((fm->swift_flags & want) == want, "fetch swift_flags=0x%x", fm->swift_flags);
            CHECK(strcmp(rmod_str(m, fm->throws_type_off), "ModKit.NetError") == 0, "throws type");
            CHECK(fm->generic_count == 1, "fetch generic_count");
        }
    }

    /* Check protocol descriptor, requirements, witness table */
    const RMod2Protocol *pr = rmod_find_protocol(m, "Repository");
    CHECK(pr != NULL, "Repository protocol lookup failed");
    if (pr) {
        CHECK(strcmp(rmod_str(m, pr->descriptor_sym_off), "_$s6ModKit10RepositoryMp") == 0, "proto desc sym");
        CHECK(strcmp(rmod_str(m, pr->associated_types_off), "Item") == 0, "proto assoc type");
        CHECK(pr->req_count == 2, "proto req_count");
        CHECK(pr->wt_count == 1, "proto wt_count");
        CHECK((pr->flags & RMOD2_FLAG_MAIN_ACTOR) != 0, "proto MainActor");
    }

    const RMod2WitnessTable *wt = rmod_find_witness_table(m, "ModKit.LocalStore", "ModKit.Repository");
    CHECK(wt && strcmp(rmod_str(m, wt->symbol_off), "_$s6ModKit10LocalStoreCAA10RepositoryAAMc") == 0, "wt lookup");
    const RMod2WitnessTable *wt2 = rmod_find_witness_table(m, "ModKit.Box", "Swift.CustomStringConvertible");
    CHECK(wt2 && (wt2->flags & RMOD2_WT_CONDITIONAL) != 0, "conditional ext wt lookup");

    /* Check class superclass & vtable slots */
    const RMod2Class *cl = rmod_find_class(m, "LocalStore");
    CHECK(cl != NULL, "LocalStore class lookup failed");
    if (cl) {
        CHECK(strcmp(rmod_str(m, cl->superclass_off), "Foundation.NSObject") == 0, "superclass mismatch");
        CHECK((cl->flags & RMOD2_FLAG_OBSERVABLE) && (cl->flags & RMOD2_FLAG_MAIN_ACTOR), "class flags");
        CHECK(cl->field_count == 1 && cl->vtable_count == 3, "class field/vtable count");
        for (uint32_t i = 0; i < cl->vtable_count; i++) {
            const RMod2VTableEntry *ve = &m->vtable_entries[cl->vtable_start + i];
            CHECK(ve->slot_index == i, "vtable slot mismatch at %u (got %u)", i, ve->slot_index);
        }
        CHECK((m->vtable_entries[cl->vtable_start + 1].flags & RMOD2_FLAG_OVERRIDE) != 0, "reload override");
        CHECK((m->vtable_entries[cl->vtable_start + 2].flags & RMOD2_FLAG_FINAL) != 0, "reset final");
    }

    /* Check sorted O(log E) extension lookup */
    uint32_t str_ext_cnt = 0;
    const RMod2Extension *str_exts = rmod_find_extensions(m, "Swift.String", &str_ext_cnt);
    CHECK(str_exts != NULL && str_ext_cnt == 2, "Swift.String ext count=%u", str_ext_cnt);
    if (str_exts && str_ext_cnt == 2) {
        CHECK(str_exts[0].member_count == 2, "Swift.String ext[0] member_count");
        const RMod2Member *mb0 = &m->members[str_exts[0].member_start];
        const RMod2Member *mb1 = &m->members[str_exts[0].member_start + 1];
        CHECK((mb0->flags & RMOD2_FLAG_COMPUTED) != 0, "isBlank computed");
        CHECK((mb1->flags & RMOD2_FLAG_STATIC) != 0 && strcmp(rmod_str(m, mb1->value_off), "\"\"") == 0, "emptyPlaceholder static let");
    }
    uint32_t box_ext_cnt = 0;
    const RMod2Extension *box_exts = rmod_find_extensions(m, "ModKit.Box", &box_ext_cnt);
    CHECK(box_exts != NULL && box_ext_cnt == 1, "ModKit.Box ext count");
    CHECK(rmod_find_extensions(m, "NoSuch.Type", &box_ext_cnt) == NULL && box_ext_cnt == 0, "missing ext");

    rmod_close(m);

    /* Early-cutoff hash sensitivity checks */
    RMod2GenericParamSpec mut_g[] = {
        { "T", "Swift.Hashable", 0 }, /* Equatable -> Hashable */
        { "U", "Swift.Sendable", 0 },
    };
    RMod2StructMetaSpec mut_sm[2] = { struct_meta[0], struct_meta[1] };
    mut_sm[0].generics = mut_g;
    RMod2Spec mut_spec = spec;
    mut_spec.struct_meta = mut_sm;
    CHECK(rmod2_compute_hash(&mut_spec) != hash0, "generic constraint mutation did not change hash");

    RMod2VTableEntrySpec mut_vt[3] = { store_vtable[0], store_vtable[1], store_vtable[2] };
    mut_vt[2].slot_index = 7;
    RMod2ClassSpec mut_cl = classes[0];
    mut_cl.vtable = mut_vt;
    RMod2Spec mut_spec2 = spec;
    mut_spec2.classes = &mut_cl;
    CHECK(rmod2_compute_hash(&mut_spec2) != hash0, "vtable slot mutation did not change hash");

    /* Truncation / corruption rejection */
    FILE *fp = fopen(p_a, "r+b");
    CHECK(fp != NULL, "reopen for truncate test");
    if (fp) {
        int fd = fileno(fp);
        if (fd >= 0) {
            /* truncate into RMX2 header */
            if (fseek(fp, 0, SEEK_END) == 0) {
                long fsz = ftell(fp);
                if (fsz > 64) {
                    FILE *tf = fopen("/tmp/w13a_trunc.rapidmod", "wb");
                    size_t rsz = 0;
                    unsigned char *full = read_all(p_a, &rsz);
                    if (tf && full && rsz > 32) {
                        fwrite(full, 1, rsz - 32, tf);
                        fclose(tf);
                        CHECK(rmod_open("/tmp/w13a_trunc.rapidmod") == NULL, "truncated RMOD2 must fail open");
                        remove("/tmp/w13a_trunc.rapidmod");
                    } else if (tf) {
                        fclose(tf);
                    }
                    free(full);
                }
            }
        }
        fclose(fp);
    }

    remove(p_a);
    printf("  [OK] RMOD2 round-trip, O(log E) extensions, witness tables, vtable, View layout, hash sensitivity\n");
}

static void test_rmod1_backwards_compat(void) {
    printf("=== RMOD1 backwards compatibility test ===\n");
    const char *p = "/tmp/w13a_v1.rapidmod";
    RModFieldSpec f = { "x", "Swift.Int", 0, 8, 8, true };
    RModStructSpec s = {
        .name = "Legacy", .size = 8, .align = 8, .stride = 8,
        .nominal_sym = "_$s6LegacyVMn", .fields = &f, .field_count = 1,
    };
    RModSpec spec = {
        .module_name = "LegacyMod", .platform = "ios-simulator", .minos = "16.0",
        .structs = &s, .struct_count = 1,
    };
    CHECK(rmod_write(p, &spec) == 0, "rmod_write(v1) failed");
    RMod *m = rmod_open(p);
    CHECK(m != NULL, "rmod_open(v1) failed");
    if (m) {
        CHECK(!rmod_has_v2(m), "RMOD1 must report has_v2 == false");
        CHECK(memcmp(m->hdr->magic, RMOD_MAGIC, 5) == 0 && m->hdr->version == RMOD_VERSION, "v1 magic/version");
        CHECK(rmod_struct_meta(m, 0) == NULL, "v1 struct_meta must be NULL");
        CHECK(rmod_enum_meta(m, 0) == NULL, "v1 enum_meta must be NULL");
        CHECK(rmod_func_meta(m, 0) == NULL, "v1 func_meta must be NULL");
        CHECK(rmod_find_protocol(m, "Any") == NULL, "v1 find_protocol must be NULL");
        CHECK(rmod_find_class(m, "Any") == NULL, "v1 find_class must be NULL");
        uint32_t cnt = 99;
        CHECK(rmod_find_extensions(m, "Swift.Int", &cnt) == NULL && cnt == 0, "v1 find_extensions must be NULL");
        CHECK(rmod_find_witness_table(m, "Legacy", "Equatable") == NULL, "v1 find_wt must be NULL");
        CHECK(rmod_find_decl(m, "Legacy") != NULL, "v1 find_decl failed");
        rmod_close(m);
    }
    remove(p);
    printf("  [OK] RMOD1 files open cleanly with NULL v2 accessors\n");
}

static int inspect_file(const char *path) {
    /* Warm once, then measure 500 opens */
    RMod *m = rmod_open(path);
    if (!m) {
        fprintf(stderr, "error: rmod_open(%s) failed\n", path);
        return 1;
    }
    rmod_close(m);

    double sum_ms = 0.0, min_ms = 1e9;
    const int iters = 500;
    for (int i = 0; i < iters; i++) {
        double s = now_ms();
        RMod *tmp = rmod_open(path);
        double dt = now_ms() - s;
        if (!tmp) return 1;
        if (dt < min_ms) min_ms = dt;
        sum_ms += dt;
        rmod_close(tmp);
    }
    double avg_ms = sum_ms / (double)iters;

    m = rmod_open(path);
    if (!m) return 1;
    const RModHeader *h = m->hdr;
    const RMod2ExtHeader *v2 = m->v2_hdr;
    printf("INSPECT module=%s magic=%.5s has_v2=%d open_avg_ms=%.5f open_min_ms=%.5f hash=0x%016" PRIx64
           " imports=%u structs=%u enums=%u funcs=%u consts=%u"
           " protocols=%u proto_reqs=%u wt=%u classes=%u vtable=%u extensions=%u members=%u view_props=%u generics=%u\n",
           rmod_str(m, h->mod_name_off),
           h->magic,
           rmod_has_v2(m) ? 1 : 0,
           avg_ms, min_ms,
           h->content_hash,
           h->nimports, h->nstructs, h->nenums, h->nfuncs, h->nconsts,
           v2 ? v2->nprotocols : 0,
           v2 ? v2->nproto_reqs : 0,
           v2 ? v2->nwitness_tables : 0,
           v2 ? v2->nclasses : 0,
           v2 ? v2->nvtable_entries : 0,
           v2 ? v2->nextensions : 0,
           v2 ? v2->nmembers : 0,
           v2 ? v2->nview_props : 0,
           v2 ? v2->ngeneric_params : 0);

    if (rmod_has_v2(m) && v2) {
        for (uint32_t i = 0; i < h->nstructs; i++) {
            const RMod2StructMeta *sm = rmod_struct_meta(m, i);
            printf("  STRUCT %s generics=%u fields=%u view_props=%u flags=0x%x\n",
                   rmod_str(m, m->structs[i].name_off),
                   sm ? sm->generic_count : 0,
                   m->structs[i].field_count,
                   sm ? sm->view_prop_count : 0,
                   sm ? sm->swift_flags : 0);
        }
        for (uint32_t i = 0; i < v2->nprotocols; i++) {
            const RMod2Protocol *p = &m->protocols[i];
            printf("  PROTO %s reqs=%u desc=%s flags=0x%x\n",
                   rmod_str(m, p->name_off), p->req_count,
                   rmod_str(m, p->descriptor_sym_off), p->flags);
        }
        for (uint32_t i = 0; i < v2->nclasses; i++) {
            const RMod2Class *c = &m->classes[i];
            printf("  CLASS %s super=%s fields=%u vtable=%u flags=0x%x\n",
                   rmod_str(m, c->name_off),
                   rmod_str(m, c->superclass_off),
                   c->field_count, c->vtable_count, c->flags);
        }
        for (uint32_t i = 0; i < v2->nextensions; i++) {
            const RMod2Extension *e = &m->extensions[i];
            printf("  EXT %s confs=%s members=%u where=%s\n",
                   rmod_str(m, e->extended_type_off),
                   rmod_str(m, e->conformances_off),
                   e->member_count,
                   rmod_str(m, e->where_clause_off));
        }
        for (uint32_t i = 0; i < h->nfuncs; i++) {
            const RMod2FuncMeta *fm = rmod_func_meta(m, i);
            printf("  FUNC %s generics=%u flags=0x%x ret=%s\n",
                   rmod_str(m, m->funcs[i].name_off),
                   fm ? fm->generic_count : 0,
                   fm ? fm->swift_flags : 0,
                   rmod_str(m, m->funcs[i].return_type_off));
        }
    }
    rmod_close(m);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--inspect") == 0) {
        return inspect_file(argv[2]);
    }
    test_rmod2_roundtrip();
    test_rmod1_backwards_compat();
    if (g_failures == 0) {
        printf("\nWAVE 13A C TESTS PASSED (0 failures)\n");
        return 0;
    }
    fprintf(stderr, "\nWAVE 13A C TESTS FAILED (%d failure%s)\n",
            g_failures, g_failures == 1 ? "" : "s");
    return 1;
}
