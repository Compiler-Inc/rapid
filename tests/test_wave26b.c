/*
 * test_wave26b.c — Verification suite for Wave-26B SwiftUI DSL:
 *   1. @ObservedObject, @StateObject, @Bindable, and plain stored let/var viewModel
 *      class properties (same-file class with unknown fields, cross-file RMOD2 class).
 *   2. Same-file non-View structs (attributes) with nested structs, enums, classes,
 *      AttributedString, LocalizedStringKey, and literal defaults via fixed-point layout.
 *   3. String / AttributedString / LocalizedStringKey / Optional<String> /
 *      Optional<AttributedString> / Optional<LocalizedStringKey> title/subtitle props
 *      with default values in memberwise init + Text(title).
 *   4. @ViewBuilder func helper methods (0-arg and parameterized), multi-statement bodies
 *      with let bindings + early-exit if / guard let (including local alias),
 *      and ForEach over stored [Item] arrays.
 *   5. Hard soundness invariants: 0 "", 0 Observation.*, 0 3__C, 0 undefined *vau.
 */
#include "../swiftui/swiftui_dsl.h"
#include "../sdk/rapidmod.h"
#include "../sdk/sdk_catalog.h"

#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

static void write_tmp(const char *path, const char *src) {
    FILE *f = fopen(path, "w");
    if (!f) { perror("fopen"); exit(2); }
    fputs(src, f);
    fclose(f);
}

static bool has_suffix(const char *s, const char *suf) {
    size_t sl = strlen(s), fl = strlen(suf);
    return sl >= fl && strcmp(s + sl - fl, suf) == 0;
}

static bool inspect_obj(const char *obj_path,
                        const char **req_def, int nreq_def,
                        const char **req_sub, int nreq_sub,
                        char *why, size_t why_cap) {
    FILE *f = fopen(obj_path, "rb");
    if (!f) { snprintf(why, why_cap, "cannot open %s", obj_path); return false; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f); free(buf); snprintf(why, why_cap, "read failed"); return false;
    }
    fclose(f);

    const struct mach_header_64 *mh = (const struct mach_header_64 *)buf;
    if (mh->magic != MH_MAGIC_64) {
        free(buf); snprintf(why, why_cap, "not MH_MAGIC_64"); return false;
    }
    const struct symtab_command *st = NULL;
    const uint8_t *p = buf + sizeof(*mh);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_SYMTAB) st = (const struct symtab_command *)lc;
        p += lc->cmdsize;
    }
    if (!st) { free(buf); snprintf(why, why_cap, "missing LC_SYMTAB"); return false; }

    const struct nlist_64 *syms = (const struct nlist_64 *)(buf + st->symoff);
    const char *strtab = (const char *)(buf + st->stroff);

    for (uint32_t i = 0; i < st->nsyms; i++) {
        if (syms[i].n_type & N_STAB) continue;
        const char *sn = strtab + syms[i].n_un.n_strx;
        bool is_undef = ((syms[i].n_type & N_TYPE) == N_UNDF);
        if (sn[0] == '\0') {
            free(buf); snprintf(why, why_cap, "soundness violation: empty symbol name"); return false;
        }
        if (strstr(sn, "Observation") != NULL) {
            free(buf); snprintf(why, why_cap, "soundness violation: Observation symbol '%s'", sn); return false;
        }
        if (strstr(sn, "3__C") != NULL) {
            free(buf); snprintf(why, why_cap, "soundness violation: bogus 3__C symbol '%s'", sn); return false;
        }
        if (is_undef && has_suffix(sn, "vau")) {
            free(buf); snprintf(why, why_cap, "soundness violation: undefined vau symbol '%s'", sn); return false;
        }
    }

    for (int ri = 0; ri < nreq_def; ri++) {
        bool found = false;
        for (uint32_t i = 0; i < st->nsyms; i++) {
            if (syms[i].n_type & N_STAB) continue;
            const char *sn = strtab + syms[i].n_un.n_strx;
            if (strcmp(sn, req_def[ri]) == 0 && (syms[i].n_type & N_TYPE) != N_UNDF) {
                found = true; break;
            }
        }
        if (!found) {
            free(buf); snprintf(why, why_cap, "missing defined symbol '%s'", req_def[ri]); return false;
        }
    }

    for (int ri = 0; ri < nreq_sub; ri++) {
        bool found = false;
        for (uint32_t i = 0; i < st->nsyms; i++) {
            if (syms[i].n_type & N_STAB) continue;
            const char *sn = strtab + syms[i].n_un.n_strx;
            if (strstr(sn, req_sub[ri]) != NULL) {
                found = true; break;
            }
        }
        if (!found) {
            free(buf); snprintf(why, why_cap, "missing symbol substring '%s'", req_sub[ri]); return false;
        }
    }

    free(buf);
    return true;
}

static bool check_vwt_layout(const char *obj_path, uint64_t min_size, bool expect_non_pod,
                             char *why, size_t why_cap) {
    FILE *f = fopen(obj_path, "rb");
    if (!f) { snprintf(why, why_cap, "cannot open %s", obj_path); return false; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f); free(buf); snprintf(why, why_cap, "read failed"); return false;
    }
    fclose(f);
    const struct mach_header_64 *mh = (const struct mach_header_64 *)buf;
    const struct symtab_command *st = NULL;
    const struct segment_command_64 *seg = NULL;
    const uint8_t *p = buf + sizeof(*mh);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_SYMTAB) st = (const struct symtab_command *)lc;
        else if (lc->cmd == LC_SEGMENT_64) seg = (const struct segment_command_64 *)lc;
        p += lc->cmdsize;
    }
    if (!st || !seg) { free(buf); snprintf(why, why_cap, "missing LC_SYMTAB/LC_SEGMENT_64"); return false; }
    const struct nlist_64 *syms = (const struct nlist_64 *)(buf + st->symoff);
    const char *strtab = (const char *)(buf + st->stroff);
    const struct section_64 *secs = (const struct section_64 *)((const uint8_t *)seg + sizeof(*seg));
    bool found = false;
    for (uint32_t i = 0; i < st->nsyms; i++) {
        if (syms[i].n_type & N_STAB) continue;
        const char *sn = strtab + syms[i].n_un.n_strx;
        if (strcmp(sn, "l_v0_WV") == 0 && (syms[i].n_type & N_TYPE) == N_SECT && syms[i].n_sect >= 1) {
            const struct section_64 *sc = &secs[syms[i].n_sect - 1];
            uint64_t rel = syms[i].n_value - sc->addr;
            if (rel + 88 <= sc->size) {
                uint64_t vsize = 0, vstride = 0;
                uint32_t vflags = 0;
                memcpy(&vsize, buf + sc->offset + rel + 64, 8);
                memcpy(&vstride, buf + sc->offset + rel + 72, 8);
                memcpy(&vflags, buf + sc->offset + rel + 80, 4);
                bool is_non_pod = (vflags & 0x00010000u) != 0;
                if (vsize < min_size) {
                    snprintf(why, why_cap, "VWT size=%llu < expected min=%llu",
                             (unsigned long long)vsize, (unsigned long long)min_size);
                    free(buf); return false;
                }
                if (vstride < vsize) {
                    snprintf(why, why_cap, "VWT stride=%llu < size=%llu",
                             (unsigned long long)vstride, (unsigned long long)vsize);
                    free(buf); return false;
                }
                if (expect_non_pod && !is_non_pod) {
                    snprintf(why, why_cap, "VWT expected IsNonPOD, flags=0x%x", vflags);
                    free(buf); return false;
                }
                found = true;
            }
            break;
        }
    }
    free(buf);
    if (!found) snprintf(why, why_cap, "l_v0_WV not found");
    return found;
}

static bool expect_ok_opts(const char *name, const char **srcs, int nsrcs,
                           const SdOptions *opts_in,
                           const char **req_def, int nreq_def,
                           const char **req_sub, int nreq_sub,
                           const char *keep_obj) {
    char paths[8][128];
    const char *ptrs[8];
    for (int i = 0; i < nsrcs; i++) {
        snprintf(paths[i], sizeof(paths[i]), "/tmp/w26b_%s_%d.swift", name, i);
        write_tmp(paths[i], srcs[i]);
        ptrs[i] = paths[i];
    }
    char out_obj[160];
    if (keep_obj) snprintf(out_obj, sizeof(out_obj), "%s", keep_obj);
    else snprintf(out_obj, sizeof(out_obj), "/tmp/w26b_%s.o", name);

    SdOptions opts;
    if (opts_in) opts = *opts_in;
    else {
        memset(&opts, 0, sizeof(opts));
        opts.minos_ver = sd_ver(26, 0, 0);
        opts.sdk_ver = sd_ver(27, 3, 0);
        opts.module_name = "W26B";
        opts.emit_views = true;
    }
    SdCompileResult res;
    memset(&res, 0, sizeof(res));
    char err[512] = {0};
    bool ok = sd_compile_module_to_obj(ptrs, nsrcs, out_obj, &opts, &res, err, sizeof(err));
    for (int i = 0; i < nsrcs; i++) unlink(paths[i]);
    if (!ok) {
        printf("FAIL [%s]: compile failed: %s\n", name, err);
        g_fail++;
        return false;
    }
    char why[512] = {0};
    if (!inspect_obj(out_obj, req_def, nreq_def, req_sub, nreq_sub, why, sizeof(why))) {
        printf("FAIL [%s]: %s\n", name, why);
        if (!keep_obj) unlink(out_obj);
        g_fail++;
        return false;
    }
    if (!keep_obj) unlink(out_obj);
    printf("PASS [%s]\n", name);
    g_pass++;
    return true;
}

static bool expect_reject(const char *name, const char **srcs, int nsrcs, const SdOptions *opts_in) {
    char paths[8][128];
    const char *ptrs[8];
    for (int i = 0; i < nsrcs; i++) {
        snprintf(paths[i], sizeof(paths[i]), "/tmp/w26b_%s_%d.swift", name, i);
        write_tmp(paths[i], srcs[i]);
        ptrs[i] = paths[i];
    }
    char out_obj[160];
    snprintf(out_obj, sizeof(out_obj), "/tmp/w26b_%s.o", name);
    SdOptions opts;
    if (opts_in) opts = *opts_in;
    else {
        memset(&opts, 0, sizeof(opts));
        opts.minos_ver = sd_ver(26, 0, 0);
        opts.sdk_ver = sd_ver(27, 3, 0);
        opts.module_name = "W26B";
        opts.emit_views = true;
    }
    char err[512] = {0};
    bool ok = sd_compile_module_to_obj(ptrs, nsrcs, out_obj, &opts, NULL, err, sizeof(err));
    for (int i = 0; i < nsrcs; i++) unlink(paths[i]);
    unlink(out_obj);
    if (ok) {
        printf("FAIL [%s]: expected rejection but succeeded\n", name);
        g_fail++;
        return false;
    }
    printf("PASS [%s] (rejected: %s)\n", name, err);
    g_pass++;
    return true;
}

int main(int argc, char **argv) {
    const char *keep_sim_obj = (argc > 1) ? argv[1] : NULL;

    /* 1. Plain stored let/var + @ObservedObject + @StateObject + @Bindable viewModel class
     *    with unknown field types treated as opaque 8B retained pointer. */
    {
        const char *ob = "/tmp/w26b_vm_all.o";
        const char *req[] = {
            "_$s4W26B13DashboardViewV4bodyQrvg",
            "_$s4W26B13DashboardViewV9viewModel5obsVM04bindG0AcA10PlainStoreC_AA06OpaqueG0CAJtcfC"
        };
        const char *sub[] = { "10PlainStoreC", "6Opaque" };
        const char *srcs[] = {
            "import SwiftUI\n"
            "import Combine\n"
            "final class OpaqueVM: ObservableObject {\n"
            "    var unknownBag: SomeFutureExternalType?\n"
            "    init() {}\n"
            "}\n"
            "final class PlainStore {\n"
            "    let token: UnresolvedBackendToken\n"
            "    init() {}\n"
            "}\n"
            "struct DashboardView: View {\n"
            "    let viewModel: PlainStore\n"
            "    @ObservedObject var obsVM: OpaqueVM\n"
            "    @StateObject private var stateVM = OpaqueVM()\n"
            "    @Bindable var bindVM: OpaqueVM\n"
            "    var body: some View {\n"
            "        Text(\"Dashboard\")\n"
            "    }\n"
            "}\n"
        };
        if (expect_ok_opts("viewmodel_all_wrappers_unknown_fields", srcs, 1, NULL, req, 2, sub, 2, ob)) {
            char why[256] = {0};
            /* 8 (let) + 16 (ObservedObject) + 17 (StateObject, aligned 8 -> 24) + 8 (Bindable) = 56B */
            if (check_vwt_layout(ob, 49, true, why, sizeof(why))) {
                printf("PASS [viewmodel_vwt_size>=49_nonpod]\n"); g_pass++;
            } else {
                printf("FAIL [viewmodel_vwt_size>=49_nonpod]: %s\n", why); g_fail++;
            }
            unlink(ob);
        }
    }

    /* 2. Cross-file RMOD2 class viewModel (let + @ObservedObject + @Bindable) */
    {
        mkdir("/tmp/w26b_mods", 0755);
        const char *rmod_path = "/tmp/w26b_mods/SharedVM.rapidmod";
        RMod2ClassSpec classes[] = {
            { "ProfileVM", NULL, "", "_$s8SharedVM9ProfileVMMn", "_$s8SharedVM9ProfileVMN",
              16, 8, RMOD2_FLAG_OBSERVABLE, NULL, 0, NULL, NULL, 0, NULL, 0 },
        };
        RMod2Spec sp2;
        memset(&sp2, 0, sizeof(sp2));
        sp2.base.module_name = "SharedVM";
        sp2.base.platform = "iossim";
        sp2.base.minos = "26.0";
        sp2.classes = classes;
        sp2.class_count = 1;
        if (rmod2_write(rmod_path, &sp2) != 0) {
            printf("FAIL [rmod2_viewmodel]: rmod2_write failed\n"); g_fail++;
        } else {
            setenv("RAPID_MOD_PATH", "/tmp/w26b_mods", 1);
            SdOptions opts;
            memset(&opts, 0, sizeof(opts));
            opts.minos_ver = sd_ver(26, 0, 0);
            opts.sdk_ver = sd_ver(27, 3, 0);
            opts.module_name = "W26B";
            opts.emit_views = true;
            opts.dep_modules[opts.num_dep_modules++] = "SharedVM";
            const char *req[] = {
                "_$s4W26B11ProfileCardV4bodyQrvg"
            };
            const char *sub[] = { "ProfileCardV9viewModel", "SharedVM" };
            const char *srcs[] = {
                "import SwiftUI\n"
                "import SharedVM\n"
                "struct ProfileCard: View {\n"
                "    let viewModel: ProfileVM\n"
                "    var body: some View {\n"
                "        Text(\"Profile\")\n"
                "    }\n"
                "}\n"
            };
            expect_ok_opts("rmod2_plain_let_viewmodel", srcs, 1, &opts, req, 1, sub, 2, NULL);
            unsetenv("RAPID_MOD_PATH");
            unlink(rmod_path);
        }
        rmdir("/tmp/w26b_mods");
    }

    /* 3. Same-file non-View nested struct/class/enum/AttributedString/LocalizedStringKey/inferred literal fixed-point layout */
    {
        const char *ob = "/tmp/w26b_nested_attrs.o";
        const char *req[] = { "_$s4W26B10AttrsBadgeV4bodyQrvg" };
        const char *sub[] = { "10attributes" };
        const char *srcs[] = {
            "import SwiftUI\n"
            "import Foundation\n"
            "struct CardAttributes {\n"
            "    let inner: InnerMetrics\n"
            "    let vm: AttrsVM\n"
            "    let heading: LocalizedStringKey\n"
            "    let rich: AttributedString\n"
            "    let count = 0\n"
            "}\n"
            "struct InnerMetrics {\n"
            "    let width: CGFloat\n"
            "    let label: String\n"
            "}\n"
            "class AttrsVM {\n"
            "    let secret: MysteryDependency\n"
            "    init() {}\n"
            "}\n"
            "struct AttrsBadge: View {\n"
            "    let attributes: CardAttributes\n"
            "    var body: some View {\n"
            "        Text(\"Attrs\")\n"
            "    }\n"
            "}\n"
        };
        if (expect_ok_opts("same_file_nested_struct_fixed_point_layout", srcs, 1, NULL, req, 1, sub, 1, ob)) {
            char why[256] = {0};
            /* InnerMetrics(24) + AttrsVM(8) + LSK(32) + AttrStr(8) + count(8) = 80B, non-POD */
            if (check_vwt_layout(ob, 80, true, why, sizeof(why))) {
                printf("PASS [nested_attrs_vwt_size>=80_nonpod]\n"); g_pass++;
            } else {
                printf("FAIL [nested_attrs_vwt_size>=80_nonpod]: %s\n", why); g_fail++;
            }
            unlink(ob);
        }
    }

    /* 4. String / AttributedString / LocalizedStringKey / Optional<String> / Optional<LSK> / Optional<AttrStr>
     *    with default values in memberwise init + Text(title) */
    {
        const char *req[] = {
            "_$s4W26B13TitleDefaultsVACycfC",
            "_$s4W26B13TitleDefaultsV4bodyQrvg"
        };
        const char *sub[] = {
            "_$s7SwiftUI18LocalizedStringKeyV13stringLiteralACSS_tcfC",
            "_$s10Foundation16AttributedStringV13stringLiteralACSS_tcfC",
            "_$s7SwiftUI4TextV_9tableName6bundle7commentAcA18LocalizedStringKeyV_SSSgSo8NSBundleCSgs06StaticI0VSgtcfC",
            "_$s7SwiftUI4TextVyAC10Foundation16AttributedStringVcfC"
        };
        const char *srcs[] = {
            "import SwiftUI\n"
            "import Foundation\n"
            "struct TitleDefaults: View {\n"
            "    let title: String = \"Welcome\"\n"
            "    let subtitle: String? = \"Subtitle\"\n"
            "    let optEmpty: String? = nil\n"
            "    let lskTitle: LocalizedStringKey = \"Localized\"\n"
            "    let lskOpt: LocalizedStringKey? = nil\n"
            "    let attrTitle: AttributedString = \"Rich\"\n"
            "    let attrOpt: AttributedString? = nil\n"
            "    var body: some View {\n"
            "        VStack(spacing: 4) {\n"
            "            Text(title)\n"
            "            Text(lskTitle)\n"
            "            Text(attrTitle)\n"
            "            Text(lskOpt)\n"
            "            Text(attrOpt)\n"
            "        }\n"
            "    }\n"
            "}\n"
        };
        expect_ok_opts("title_types_defaults_and_text", srcs, 1, NULL, req, 2, sub, 4, NULL);
    }

    /* 5. Required AttributedString / LocalizedStringKey / Optional<String> props + Text(title) */
    {
        const char *req[] = { "_$s4W26B14RequiredTitlesV4bodyQrvg" };
        const char *sub[] = {
            "_$s7SwiftUI4TextV_9tableName6bundle7commentAcA18LocalizedStringKeyV_SSSgSo8NSBundleCSgs06StaticI0VSgtcfC",
            "_$s7SwiftUI4TextVyAC10Foundation16AttributedStringVcfC",
            "10Foundation16AttributedStringV",
            "7SwiftUI18LocalizedStringKeyV"
        };
        const char *srcs[] = {
            "import SwiftUI\n"
            "import Foundation\n"
            "struct RequiredTitles: View {\n"
            "    let title: String\n"
            "    let subtitle: String?\n"
            "    let lsk: LocalizedStringKey\n"
            "    let rich: AttributedString\n"
            "    var body: some View {\n"
            "        VStack {\n"
            "            Text(title)\n"
            "            Text(subtitle)\n"
            "            Text(lsk)\n"
            "            Text(rich)\n"
            "        }\n"
            "    }\n"
            "}\n"
        };
        expect_ok_opts("required_title_lsk_attr_props", srcs, 1, NULL, req, 1, sub, 4, NULL);
    }

    /* 6. @ViewBuilder func helper methods (0-arg & parameterized), early-exit if, guard let alias */
    {
        const char *req[] = { "_$s4W26B11HelperPanelV4bodyQrvg" };
        const char *srcs[] = {
            "import SwiftUI\n"
            "struct HelperPanel: View {\n"
            "    let title: String\n"
            "    let subtitle: String?\n"
            "    let showBanner: Bool\n"
            "    @ViewBuilder func badge(text: String) -> some View {\n"
            "        HStack(spacing: 4) {\n"
            "            Text(text)\n"
            "        }\n"
            "    }\n"
            "    @ViewBuilder func fallbackView() -> some View {\n"
            "        Text(\"Fallback\")\n"
            "    }\n"
            "    var body: some View {\n"
            "        let alias = subtitle\n"
            "        if showBanner {\n"
            "            return badge(text: \"Banner\")\n"
            "        }\n"
            "        guard let sub = alias else {\n"
            "            return fallbackView()\n"
            "        }\n"
            "        VStack {\n"
            "            Text(title)\n"
            "            Text(sub)\n"
            "        }\n"
            "    }\n"
            "}\n"
        };
        expect_ok_opts("viewbuilder_helpers_early_if_guard_alias", srcs, 1, NULL, req, 1, NULL, 0, NULL);
    }

    /* 7. Recursive @ViewBuilder func helper MUST be cleanly rejected */
    {
        const char *srcs[] = {
            "import SwiftUI\n"
            "struct RecHelper: View {\n"
            "    @ViewBuilder func loop(label: String) -> some View {\n"
            "        self.loop(label: label)\n"
            "    }\n"
            "    var body: some View {\n"
            "        loop(label: \"x\")\n"
            "    }\n"
            "}\n"
        };
        expect_reject("reject_recursive_viewbuilder_helper", srcs, 1, NULL);
    }

    /* 8. ForEach over stored [Item] array with UUID, String, Int, Bool, Double fields */
    {
        const char *req[] = { "_$s4W26B8ItemListV4bodyQrvg" };
        const char *sub[] = { "ForEach" };
        const char *srcs[] = {
            "import SwiftUI\n"
            "import Foundation\n"
            "struct RowItem: Identifiable {\n"
            "    let id: Int\n"
            "    let title: String\n"
            "    let score: Int\n"
            "    let active: Bool\n"
            "    let ratio: Double\n"
            "    let token: UUID\n"
            "}\n"
            "struct ItemList: View {\n"
            "    let items: [RowItem]\n"
            "    var body: some View {\n"
            "        VStack(spacing: 8) {\n"
            "            ForEach(items) { item in\n"
            "                HStack {\n"
            "                    Text(item.title)\n"
            "                    Text(item.score)\n"
            "                }\n"
            "            }\n"
            "        }\n"
            "    }\n"
            "}\n"
        };
        expect_ok_opts("foreach_stored_identifiable_items", srcs, 1, NULL, req, 1, sub, 1, NULL);
    }

    /* 9. Combined live iOS 27.3 Sim dylib link target (real SwiftUI + Foundation + defaults + helper + early-if + guard + ForEach) */
    {
        const char *req[] = {
            "_$s4W26B04LiveA6BStageVACycfC",
            "_$s4W26B04LiveA6BStageV4bodyQrvg"
        };
        const char *srcs[] = {
            "import SwiftUI\n"
            "import Foundation\n"
            "struct EntryRow: Identifiable {\n"
            "    let id: Int\n"
            "    let label: String\n"
            "}\n"
            "struct LiveW26BStage: View {\n"
            "    let title: String = \"Wave 26B\"\n"
            "    let subtitle: String? = \"Ready\"\n"
            "    let lsk: LocalizedStringKey = \"Localized Key\"\n"
            "    let rich: AttributedString = \"Attributed Title\"\n"
            "    let showAlt: Bool = false\n"
            "    let entries: [EntryRow] = [EntryRow(id: 1, label: \"Alpha\"), EntryRow(id: 2, label: \"Beta\")]\n"
            "    @ViewBuilder func header(text: String) -> some View {\n"
            "        Text(text)\n"
            "    }\n"
            "    var body: some View {\n"
            "        if showAlt {\n"
            "            return header(text: \"Alt\")\n"
            "        }\n"
            "        guard let subtitle else {\n"
            "            return Text(\"Empty\")\n"
            "        }\n"
            "        VStack(spacing: 6) {\n"
            "            Text(title)\n"
            "            Text(subtitle)\n"
            "            Text(lsk)\n"
            "            Text(rich)\n"
            "            ForEach(entries) { entry in\n"
            "                Text(entry.label)\n"
            "            }\n"
            "        }\n"
            "    }\n"
            "}\n"
        };
        expect_ok_opts("live_sim_combined_w26b", srcs, 1, NULL, req, 2, NULL, 0, keep_sim_obj);
    }

    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
