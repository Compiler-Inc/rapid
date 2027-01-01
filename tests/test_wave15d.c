/*
 * test_wave15d.c — Verification suite for Wave-15D swiftui_dsl fixes.
 *
 * Tests:
 *   1. Unresolved cross-module type/symbol regression tests (dep_modules[0] = "Observation"):
 *      NEVER fabricates Observation.* / dep_modules[0] symbols and NEVER emits "" empty symbols.
 *   2. Label(prop, systemImage:) dynamic String title lowering (prop, @State, optional/coalesce,
 *      local let, ForEach string elem) + literal regression + invalid-arg clean error.
 *   3. ObjC & @Observable class stored properties (kind == 'C' via extra_layouts and local class):
 *      uses _swift_unknownObjectRetain/_swift_unknownObjectRelease and So<len><name>C for ObjC.
 *   4. Multi-statement body (multiple let bindings, guard let with fallback/bare return, guard cond)
 *      + .sheet(item:content:) with local Identifiable struct + clean fallback for non-Identifiable.
 */
#include "../swiftui/swiftui_dsl.h"

#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

static void write_tmp(const char *path, const char *src) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror("fopen"); exit(2); }
    fputs(src, f);
    fclose(f);
}

static uint8_t *slurp_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf); fclose(f); return NULL;
    }
    buf[sz] = 0;
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

/* Scan emitted arm64 Mach-O MH_OBJECT symbol table (LC_SYMTAB). */
static bool check_macho_symtab(const char *obj_path,
                               const char *forbid_substr,
                               const char *require_substr,
                               char *why, size_t why_cap) {
    size_t len = 0;
    uint8_t *buf = slurp_file(obj_path, &len);
    if (!buf || len < sizeof(struct mach_header_64)) {
        free(buf);
        snprintf(why, why_cap, "cannot read Mach-O header");
        return false;
    }
    const struct mach_header_64 *hdr = (const struct mach_header_64 *)buf;
    if (hdr->magic != MH_MAGIC_64) {
        free(buf);
        snprintf(why, why_cap, "bad Mach-O magic 0x%x", hdr->magic);
        return false;
    }
    const struct symtab_command *st = NULL;
    size_t off = sizeof(struct mach_header_64);
    for (uint32_t i = 0; i < hdr->ncmds; i++) {
        if (off + sizeof(struct load_command) > len) break;
        const struct load_command *lc = (const struct load_command *)(buf + off);
        if (lc->cmd == LC_SYMTAB && lc->cmdsize >= sizeof(struct symtab_command)) {
            st = (const struct symtab_command *)lc;
            break;
        }
        if (lc->cmdsize == 0) break;
        off += lc->cmdsize;
    }
    if (!st) {
        free(buf);
        snprintf(why, why_cap, "missing LC_SYMTAB");
        return false;
    }
    if (st->stroff >= len || st->symoff + (size_t)st->nsyms * sizeof(struct nlist_64) > len) {
        free(buf);
        snprintf(why, why_cap, "corrupt LC_SYMTAB bounds");
        return false;
    }
    const struct nlist_64 *syms = (const struct nlist_64 *)(buf + st->symoff);
    const char *strs = (const char *)(buf + st->stroff);
    size_t str_max = len - st->stroff;
    bool found_req = (require_substr == NULL || require_substr[0] == '\0');
    for (uint32_t i = 0; i < st->nsyms; i++) {
        uint32_t so = syms[i].n_un.n_strx;
        if (so >= str_max) {
            free(buf);
            snprintf(why, why_cap, "symbol %u has out-of-bounds strx %u", i, so);
            return false;
        }
        const char *sname = strs + so;
        if (sname[0] == '\0') {
            free(buf);
            snprintf(why, why_cap, "FOUND EMPTY \"\" SYMBOL at index %u", i);
            return false;
        }
        if (forbid_substr && forbid_substr[0] && strstr(sname, forbid_substr)) {
            snprintf(why, why_cap, "FOUND FORBIDDEN SYMBOL '%s' matching '%s'", sname, forbid_substr);
            free(buf);
            return false;
        }
        if (require_substr && require_substr[0] && strstr(sname, require_substr)) {
            found_req = true;
        }
    }
    free(buf);
    if (!found_req) {
        snprintf(why, why_cap, "missing required symbol substring '%s'", require_substr);
        return false;
    }
    return true;
}

/* Search raw object bytes for an ASCII substring (e.g., __swift5_typeref entries). */
static bool check_obj_contains_bytes(const char *obj_path, const char *needle) {
    size_t len = 0;
    uint8_t *buf = slurp_file(obj_path, &len);
    if (!buf) return false;
    size_t nlen = strlen(needle);
    bool found = false;
    if (nlen > 0 && len >= nlen) {
        for (size_t i = 0; i <= len - nlen; i++) {
            if (memcmp(buf + i, needle, nlen) == 0) { found = true; break; }
        }
    }
    free(buf);
    return found;
}

static void expect_fail(const char *name, const char *swift_src, const SdOptions *opts, const char *must_contain) {
    const char *src_path = "w15d_test_in.swift";
    const char *obj_path = "w15d_test_out.o";
    unlink(obj_path);
    write_tmp(src_path, swift_src);
    char err[512] = {0};
    bool ok = sd_compile_file_to_obj(src_path, obj_path, opts, err, sizeof(err));
    if (ok) {
        fprintf(stderr, "FAIL [%s]: expected clean error, got success!\n", name);
        g_fail++;
    } else if (must_contain && !strstr(err, must_contain)) {
        fprintf(stderr, "FAIL [%s]: error '%s' missing '%s'\n", name, err, must_contain);
        g_fail++;
    } else if (access(obj_path, F_OK) == 0) {
        fprintf(stderr, "FAIL [%s]: failed compile left stale output .o behind!\n", name);
        g_fail++;
    } else {
        printf("PASS [%s]: cleanly rejected (%s)\n", name, err);
        g_pass++;
    }
    unlink(src_path);
    unlink(obj_path);
}

static void expect_ok_sym(const char *name, const char *swift_src, const SdOptions *opts,
                          const char *forbid_sym, const char *req_sym, const char *req_bytes) {
    const char *src_path = "w15d_test_in.swift";
    const char *obj_path = "w15d_test_out.o";
    unlink(obj_path);
    write_tmp(src_path, swift_src);
    char err[512] = {0};
    bool ok = sd_compile_file_to_obj(src_path, obj_path, opts, err, sizeof(err));
    if (!ok) {
        fprintf(stderr, "FAIL [%s]: unexpected error: %s\n", name, err);
        g_fail++;
        unlink(src_path);
        unlink(obj_path);
        return;
    }
    char why[512] = {0};
    if (!check_macho_symtab(obj_path, forbid_sym, req_sym, why, sizeof(why))) {
        fprintf(stderr, "FAIL [%s]: symtab check failed: %s\n", name, why);
        g_fail++;
    } else if (req_bytes && !check_obj_contains_bytes(obj_path, req_bytes)) {
        fprintf(stderr, "FAIL [%s]: object missing bytes '%s'\n", name, req_bytes);
        g_fail++;
    } else {
        printf("PASS [%s]: symtab clean%s%s\n",
               name,
               req_sym ? " + req sym ok" : "",
               req_bytes ? " + req bytes ok" : "");
        g_pass++;
    }
    unlink(src_path);
    unlink(obj_path);
}

int main(void) {
    SdOptions base = {0};
    base.module_name = "W15DTest";
    base.emit_views = true;
    base.emit_app = true;

    /* =====================================================================
     * 1. Unresolved cross-module type / Observation.* / "" symbol regression
     * ===================================================================== */
    SdOptions obs_dep = base;
    obs_dep.dep_modules[0] = "Observation";
    obs_dep.num_dep_modules = 1;

    expect_fail("unresolved_prop_no_obs_fabricate",
        "import SwiftUI\nimport Observation\n"
        "struct V: View {\n"
        "    let item: KitElement\n"
        "    var body: some View { Text(\"Hi\") }\n"
        "}\n",
        &obs_dep, "unresolved module");

    expect_fail("unresolved_opt_prop_no_obs_fabricate",
        "import SwiftUI\nimport Observation\n"
        "struct V: View {\n"
        "    let item: PropElement?\n"
        "    var body: some View { Text(\"Hi\") }\n"
        "}\n",
        &obs_dep, "unresolved module");

    expect_fail("unresolved_array_prop_no_obs_fabricate",
        "import SwiftUI\nimport Observation\n"
        "struct V: View {\n"
        "    let items: [PropValue]\n"
        "    var body: some View { Text(\"Hi\") }\n"
        "}\n",
        &obs_dep, "unresolved module");

    expect_fail("unresolved_dict_val_no_obs_fabricate",
        "import SwiftUI\nimport Observation\n"
        "struct V: View {\n"
        "    let map: [String: PropValue]\n"
        "    var body: some View { Text(\"Hi\") }\n"
        "}\n",
        &obs_dep, "unresolved module");

    expect_fail("unresolved_set_no_obs_fabricate",
        "import SwiftUI\nimport Observation\n"
        "struct V: View {\n"
        "    let s: Set<KitElement>\n"
        "    var body: some View { Text(\"Hi\") }\n"
        "}\n",
        &obs_dep, "unresolved module");

    expect_fail("unresolved_func_type_no_obs_fabricate",
        "import SwiftUI\nimport Observation\n"
        "struct V: View {\n"
        "    let fn: (KitElement) -> PropValue\n"
        "    var body: some View { Text(\"Hi\") }\n"
        "}\n",
        &obs_dep, "unresolved type");

    expect_fail("unresolved_child_view_no_obs_fabricate",
        "import SwiftUI\nimport Observation\n"
        "struct V: View {\n"
        "    var body: some View { MissingChildView() }\n"
        "}\n",
        &obs_dep, "unresolved module");

    expect_fail("unresolved_spacing_no_obs_fabricate",
        "import SwiftUI\nimport Observation\n"
        "struct V: View {\n"
        "    var body: some View { VStack(spacing: UnknownMetrics.pad) { Text(\"Hi\") } }\n"
        "}\n",
        &obs_dep, "unresolved static spacing token");

    expect_fail("unresolved_app_root_no_obs_fabricate",
        "import SwiftUI\nimport Observation\n"
        "@main struct TestApp: App {\n"
        "    var body: some Scene { WindowGroup { MissingRootView() } }\n"
        "}\n",
        &obs_dep, "unresolved module");

    /* Empty value in type_module_vals must also be rejected */
    SdOptions empty_mod_opt = base;
    empty_mod_opt.type_module_keys[0] = "KitElement";
    empty_mod_opt.type_module_vals[0] = "";
    empty_mod_opt.num_type_modules = 1;
    expect_fail("empty_type_module_val_rejected",
        "import SwiftUI\n"
        "struct V: View {\n"
        "    let k: KitElement\n"
        "    var body: some View { Text(\"Hi\") }\n"
        "}\n",
        &empty_mod_opt, "unresolved module");

    /* Valid extra_layouts type with dep_modules[0] = "Observation" must NOT emit Observation.* or "" */
    SdTypeLayout mykit_layouts[] = {
        { "TokenBox", "ExtKit", 'V', 8, 8, false, false },
    };
    SdOptions obs_valid = obs_dep;
    obs_valid.extra_layouts = mykit_layouts;
    obs_valid.num_extra_layouts = 1;
    expect_ok_sym("valid_extra_layout_ignores_obs_dep",
        "import SwiftUI\nimport Observation\n"
        "struct V: View {\n"
        "    let tok: TokenBox\n"
        "    var body: some View { Text(\"OK\") }\n"
        "}\n",
        &obs_valid, "Observation", "6ExtKit8TokenBoxV", NULL);

    /* =====================================================================
     * 2. Label(prop, systemImage:) dynamic title lowering
     * ===================================================================== */
    const char *k_label_dyn_sym =
        "_$s7SwiftUI5LabelVA2A4TextVRszAA5ImageVRs_rlE_06systemE0ACyAeGGqd___SStcSyRd__lufC";

    expect_ok_sym("label_dynamic_prop_title",
        "import SwiftUI\n"
        "struct LabelView: View {\n"
        "    var title: String\n"
        "    @State var stateTitle: String = \"Live\"\n"
        "    var optTitle: String? = nil\n"
        "    var tags: [String] = [\"One\", \"Two\"]\n"
        "    var body: some View {\n"
        "        let localTitle = optTitle ?? \"Fallback\"\n"
        "        VStack {\n"
        "            Label(\"Static\", systemImage: \"circle\")\n"
        "            Label(title, systemImage: \"star.fill\")\n"
        "            Label(stateTitle, systemImage: \"bolt.fill\")\n"
        "            Label(optTitle ?? \"None\", systemImage: \"questionmark\")\n"
        "            Label(localTitle, systemImage: \"bookmark\")\n"
        "            ForEach(tags, id: \\.self) { tag in\n"
        "                Label(tag, systemImage: \"tag\")\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n",
        &base, "Observation", k_label_dyn_sym, NULL);

    expect_fail("label_invalid_int_title",
        "import SwiftUI\n"
        "struct V: View {\n"
        "    var count: Int = 3\n"
        "    var body: some View { Label(count, systemImage: \"number\") }\n"
        "}\n",
        &base, "Label title");

    /* =====================================================================
     * 3. ObjC & @Observable class stored properties (kind == 'C')
     * ===================================================================== */
    SdTypeLayout cls_layouts[] = {
        { "MyViewModel", "ModelKit", 'C', 8, 8, true, false },
        { "UIImage",     "UIKit",    'C', 8, 8, true, false },
    };
    SdOptions cls_opts = base;
    cls_opts.extra_layouts = cls_layouts;
    cls_opts.num_extra_layouts = sizeof(cls_layouts) / sizeof(cls_layouts[0]);

    expect_ok_sym("class_props_observable_and_objc",
        "import SwiftUI\n"
        "struct ClassHost: View {\n"
        "    let vm: MyViewModel\n"
        "    let icon: UIImage\n"
        "    let optIcon: UIImage?\n"
        "    var body: some View { Text(\"Class OK\") }\n"
        "}\n",
        &cls_opts, "Observation", "_swift_unknownObjectRetain", "So7UIImageCSg");

    expect_ok_sym("class_props_unknown_release",
        "import SwiftUI\n"
        "struct ClassHost2: View {\n"
        "    let vm: MyViewModel\n"
        "    let icon: UIImage\n"
        "    var body: some View { Text(\"Class OK\") }\n"
        "}\n",
        &cls_opts, "Observation", "_swift_unknownObjectRelease", "So7UIImageC");

    /* Forward-referenced local @Observable class (declared AFTER the View!) */
    expect_ok_sym("local_forward_observable_class",
        "import SwiftUI\n"
        "struct HolderView: View {\n"
        "    let localVM: LocalVM\n"
        "    var body: some View { Text(\"Local VM OK\") }\n"
        "}\n"
        "@Observable final class LocalVM {\n"
        "    var count: Int = 0\n"
        "}\n",
        &base, "Observation", "_swift_unknownObjectRetain", NULL);

    /* =====================================================================
     * 4. Multi-statement body (multiple let, guard let) & .sheet(item:content:)
     * ===================================================================== */
    expect_ok_sym("multi_let_and_guard_let_body",
        "import SwiftUI\n"
        "struct MultiStmtView: View {\n"
        "    var optTitle: String?\n"
        "    var isReady: Bool = true\n"
        "    var body: some View {\n"
        "        let prefix = \"Status:\"\n"
        "        let badge = isReady ? \"OK\" : \"Wait\"\n"
        "        guard isReady else {\n"
        "            Text(\"Loading...\")\n"
        "            return\n"
        "        }\n"
        "        guard let title = optTitle else {\n"
        "            Text(\"No title\")\n"
        "            return\n"
        "        }\n"
        "        VStack {\n"
        "            Text(prefix)\n"
        "            Text(badge)\n"
        "            Label(title, systemImage: \"checkmark.circle.fill\")\n"
        "        }\n"
        "    }\n"
        "}\n",
        &base, "Observation", k_label_dyn_sym, NULL);

    expect_ok_sym("guard_let_bare_return",
        "import SwiftUI\n"
        "struct GuardBareView: View {\n"
        "    var optMsg: String?\n"
        "    var body: some View {\n"
        "        guard let msg = optMsg else { return }\n"
        "        Text(msg)\n"
        "    }\n"
        "}\n",
        &base, "Observation", NULL, NULL);

    const char *k_sheet_item_sym =
        "_$s7SwiftUI4ViewPAAE5sheet4item9onDismiss7contentQrAA7BindingVyqd__SgG_yycSgqd_0_qd__cts12IdentifiableRd__AaBRd_0_r0_lF";
    expect_ok_sym("sheet_item_local_identifiable",
        "import SwiftUI\n"
        "struct SheetItem: Identifiable {\n"
        "    let id: Int\n"
        "    let name: String\n"
        "}\n"
        "struct SheetHost: View {\n"
        "    @State var selected: SheetItem? = nil\n"
        "    var body: some View {\n"
        "        Text(\"Open\")\n"
        "            .sheet(item: $selected) { item in\n"
        "                Text(item.name)\n"
        "            }\n"
        "    }\n"
        "}\n",
        &base, "Observation", k_sheet_item_sym, NULL);

    expect_fail("sheet_item_non_identifiable_rejected",
        "import SwiftUI\n"
        "struct SheetBad: View {\n"
        "    @State var selected: String? = nil\n"
        "    var body: some View {\n"
        "        Text(\"Bad\")\n"
        "            .sheet(item: $selected) { item in\n"
        "                Text(\"Nope\")\n"
        "            }\n"
        "    }\n"
        "}\n",
        &base, "local Identifiable struct");

    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
