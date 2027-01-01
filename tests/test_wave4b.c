/*
 * test_wave4b.c — Builds a complete Swift 6.4.4 ABI module `Wave4B` using
 *                 codegen_type.{h,c} and writes macOS or iOS Simulator .o.
 */
#include "../src/codegen_type.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static bool emit_wave4b_module(const char *out_path, CgPlatform plat) {
    CgModule mod;
    cg_mod_init(&mod, "Wave4B");
    CgtRegistry reg;
    cgt_init(&reg, &mod);

    /* public var globalDeinitCount: Int = 0 */
    cgt_emit_global_int(&reg, "globalDeinitCount", true);

    /* public final class Node */
    CgtClassDesc node = {0};
    node.name = "Node";
    node.is_final = true;
    node.is_public = true;
    node.nfields = 1;
    node.fields[0] = (CgtField){ "tag", cgt_ty_int(), 0, true, false, false, 0 };
    node.ninit_params = 1;
    node.init_field_indices[0] = 0;
    node.deinit_inc_global = "globalDeinitCount";
    int node_idx = cgt_add_class(&reg, &node);

    /* public final class Counter */
    CgtClassDesc ctr = {0};
    ctr.name = "Counter";
    ctr.is_final = true;
    ctr.is_public = true;
    ctr.default_double = 1.0;
    ctr.default_bool = true;
    ctr.nfields = 7;
    ctr.fields[0] = (CgtField){ "count",  cgt_ty_int(),              0, true, false, false, 0 };
    ctr.fields[1] = (CgtField){ "label",  cgt_ty_string(),           0, true, false, false, 1 };
    ctr.fields[2] = (CgtField){ "ratio",  cgt_ty_double(),           0, true, false, false, 2 };
    ctr.fields[3] = (CgtField){ "scale",  cgt_ty_cgfloat(),          0, true, false, false, 3 };
    ctr.fields[4] = (CgtField){ "active", cgt_ty_bool(),             0, true, false, false, 4 };
    ctr.fields[5] = (CgtField){ "opt",    cgt_ty_opt_int(),          0, true, true,  false, 5 };
    ctr.fields[6] = (CgtField){ "child",  cgt_ty_opt_class(&reg, node_idx), 0, true, true, false, 6 };
    ctr.ninit_params = 2;
    ctr.init_field_indices[0] = 0;
    ctr.init_field_indices[1] = 1;
    ctr.deinit_inc_global = "globalDeinitCount";
    ctr.nmethods = 1;
    ctr.methods[0] = (CgtMethodDesc){
        .name = "increment",
        .nparams = 1,
        .params = { { "by", "delta", cgt_ty_int() } },
        .ret_ty = cgt_ty_int(),
        .is_public = true,
        .body_kind = CGT_BODY_SELF_FIELD_ADD_ASSIGN_RET,
        .field_name = "count",
    };
    int ctr_idx = cgt_add_class(&reg, &ctr);

    /* public class Base (non-final class with vtable dispatch) */
    CgtClassDesc base = {0};
    base.name = "Base";
    base.is_final = false;
    base.is_public = true;
    base.nfields = 1;
    base.fields[0] = (CgtField){ "value", cgt_ty_int(), 0, true, false, false, 0 };
    base.ninit_params = 1;
    base.init_field_indices[0] = 0;
    base.nmethods = 1;
    base.methods[0] = (CgtMethodDesc){
        .name = "compute",
        .nparams = 1,
        .params = { { "x", "x", cgt_ty_int() } },
        .ret_ty = cgt_ty_int(),
        .is_public = true,
        .body_kind = CGT_BODY_SELF_FIELD_ADD_PARAM0,
        .field_name = "value",
    };
    int base_idx = cgt_add_class(&reg, &base);

    /* Emit classes */
    if (!cgt_emit_class(&reg, node_idx) ||
        !cgt_emit_class(&reg, ctr_idx) ||
        !cgt_emit_class(&reg, base_idx)) {
        cg_mod_free(&mod);
        return false;
    }

    /* public struct Point2D: Sendable */
    CgtStructDesc pt = {0};
    pt.name = "Point2D";
    pt.is_public = true;
    pt.is_sendable = true;
    pt.nfields = 2;
    pt.fields[0] = (CgtField){ "x", cgt_ty_double(), 0, true, false, false, 0 };
    pt.fields[1] = (CgtField){ "y", cgt_ty_double(), 0, true, false, false, 1 };
    int pt_idx = cgt_add_struct(&reg, &pt);

    /* public struct RectBox: Sendable */
    CgtStructDesc rb = {0};
    rb.name = "RectBox";
    rb.is_public = true;
    rb.is_sendable = true;
    rb.nfields = 8;
    rb.fields[0] = (CgtField){ "size",   cgt_ty_cgsize(),     0, true, false, false, 0 };
    rb.fields[1] = (CgtField){ "origin", cgt_ty_cgpoint(),    0, true, false, false, 1 };
    rb.fields[2] = (CgtField){ "bounds", cgt_ty_cgrect(),     0, true, false, false, 2 };
    rb.fields[3] = (CgtField){ "optInt", cgt_ty_opt_int(),    0, true, true,  false, 3 };
    rb.fields[4] = (CgtField){ "optStr", cgt_ty_opt_string(), 0, true, true,  false, 4 };
    rb.fields[5] = (CgtField){ "date",   cgt_ty_date(),       0, true, false, false, 5 };
    rb.fields[6] = (CgtField){ "uuid",   cgt_ty_uuid(),       0, true, false, false, 6 };
    rb.fields[7] = (CgtField){ "pt",     cgt_ty_struct(&reg, pt_idx), 0, true, false, false, 7 };
    int rb_idx = cgt_add_struct(&reg, &rb);

    /* public struct Item: Identifiable, CustomStringConvertible, Sendable */
    CgtStructDesc item = {0};
    item.name = "Item";
    item.is_public = true;
    item.is_sendable = true;
    item.is_identifiable = true;
    item.id_field_name = "id";
    item.is_custom_string_convertible = true;
    item.nfields = 2;
    item.fields[0] = (CgtField){ "id",   cgt_ty_int(),    0, false, false, false, 0 };
    item.fields[1] = (CgtField){ "name", cgt_ty_string(), 0, true,  false, false, 1 };
    item.nprops = 1;
    item.props[0] = (CgtComputedPropDesc){
        .name = "description",
        .type = cgt_ty_string(),
        .is_public = true,
        .body_kind = CGT_BODY_RETURN_SELF_FIELD,
        .field_name = "name",
    };
    int item_idx = cgt_add_struct(&reg, &item);

    if (!cgt_emit_struct(&reg, pt_idx) ||
        !cgt_emit_struct(&reg, rb_idx) ||
        !cgt_emit_struct(&reg, item_idx)) {
        cg_mod_free(&mod);
        return false;
    }

    /* extension Item { public var doubledId: Int; public func shifted(by delta: Int) -> Int } */
    CgtComputedPropDesc ext_prop = {
        .name = "doubledId",
        .type = cgt_ty_int(),
        .is_public = true,
        .is_extension = true,
        .body_kind = CGT_BODY_SELF_FIELD_MUL_INT,
        .field_name = "id",
        .imm = 2,
    };
    CgtMethodDesc ext_meth = {
        .name = "shifted",
        .nparams = 1,
        .params = { { "by", "delta", cgt_ty_int() } },
        .ret_ty = cgt_ty_int(),
        .is_public = true,
        .is_extension = true,
        .body_kind = CGT_BODY_SELF_FIELD_ADD_PARAM0,
        .field_name = "id",
    };
    if (!cgt_emit_struct_extension_prop(&reg, item_idx, &ext_prop) ||
        !cgt_emit_struct_extension_method(&reg, item_idx, &ext_meth)) {
        cg_mod_free(&mod);
        return false;
    }

    bool ok = cg_mod_write_obj(&mod, out_path, plat);
    cg_mod_free(&mod);
    return ok;
}

int main(int argc, char **argv) {
    const char *plat_s = "macos";
    const char *out_path = NULL;
    int repeat = 1;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--platform") == 0 && i + 1 < argc) plat_s = argv[++i];
        else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out_path = argv[++i];
        else if (strcmp(argv[i], "--repeat") == 0 && i + 1 < argc) repeat = atoi(argv[++i]);
    }
    if (!out_path) {
        fprintf(stderr, "usage: %s --platform macos|ios-simulator --out FILE [--repeat N]\n", argv[0]);
        return 1;
    }
    CgPlatform plat = (strcmp(plat_s, "ios-simulator") == 0) ? CG_PLAT_IOS_SIM : CG_PLAT_MACOS;
    uint64_t t0 = now_ns();
    for (int i = 0; i < repeat; i++) {
        if (!emit_wave4b_module(out_path, plat)) {
            fprintf(stderr, "emit failed\n");
            return 1;
        }
    }
    uint64_t elapsed_ns = now_ns() - t0;
    double ms_per_iter = (double)elapsed_ns / 1e6 / (double)repeat;
    printf("emitted %s (%s) x%d in %.3f ms/iter\n", out_path, plat_s, repeat, ms_per_iter);
    return 0;
}
