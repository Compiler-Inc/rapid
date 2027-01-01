/*
 * test_wave25b.c — Verification suite for Wave-25B:
 *   1. Zero undefined `vau` refs for Float/Double/CGFloat/Int/Bool/String static let tokens
 *      (inlined from same-file, multi-file, RMOD2; unresolved tokens safely rejected).
 *   2. Generalized SwiftUI View stored properties from same-module structs/enums/classes,
 *      extra_layouts (POD, non-POD, >32B indirect, resilient, Optional, class ref),
 *      RMOD2 deps, sdk/sdk_catalog.h (So... ObjC/C types), arbitrary optional closures,
 *      and @State / @Binding / @Environment / @ObservedObject / @Bindable / @StateObject.
 *   3. Multi-statement @ViewBuilder bodies: local lets, guard let shorthand, if/else,
 *      multi-pattern switch cases, and safe rejection of UIViewRepresentable / makeUIView / sizeThatFits.
 *   4. Hard soundness invariants: 0 "", 0 Observation.*, 0 3__C, 0 undefined *vau.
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
                        const char **req_substr_def, int nreq_sub,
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
            free(buf);
            snprintf(why, why_cap, "soundness violation: empty symbol name");
            return false;
        }
        if (strstr(sn, "Observation") != NULL) {
            free(buf);
            snprintf(why, why_cap, "soundness violation: Observation symbol '%s'", sn);
            return false;
        }
        if (strstr(sn, "3__C") != NULL) {
            free(buf);
            snprintf(why, why_cap, "soundness violation: bogus 3__C symbol '%s'", sn);
            return false;
        }
        if (is_undef && has_suffix(sn, "vau")) {
            free(buf);
            snprintf(why, why_cap, "soundness violation: undefined vau symbol '%s'", sn);
            return false;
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
            free(buf);
            snprintf(why, why_cap, "missing defined symbol '%s'", req_def[ri]);
            return false;
        }
    }

    for (int ri = 0; ri < nreq_sub; ri++) {
        bool found = false;
        for (uint32_t i = 0; i < st->nsyms; i++) {
            if (syms[i].n_type & N_STAB) continue;
            const char *sn = strtab + syms[i].n_un.n_strx;
            if (strstr(sn, req_substr_def[ri]) != NULL && (syms[i].n_type & N_TYPE) != N_UNDF) {
                found = true; break;
            }
        }
        if (!found) {
            free(buf);
            snprintf(why, why_cap, "missing defined symbol containing '%s'", req_substr_def[ri]);
            return false;
        }
    }

    free(buf);
    return true;
}

static bool expect_ok_opts(const char *name, const char **srcs, int nsrcs,
                           const SdOptions *opts_in,
                           const char **req_def, int nreq_def,
                           const char **req_sub, int nreq_sub,
                           const char *keep_obj_path) {
    char paths[8][128];
    const char *ptrs[8];
    for (int i = 0; i < nsrcs; i++) {
        snprintf(paths[i], sizeof(paths[i]), "/tmp/w25b_%s_%d.swift", name, i);
        write_tmp(paths[i], srcs[i]);
        ptrs[i] = paths[i];
    }
    char ob[256];
    if (keep_obj_path) snprintf(ob, sizeof(ob), "%s", keep_obj_path);
    else snprintf(ob, sizeof(ob), "/tmp/w25b_%s.o", name);

    SdOptions opts;
    if (opts_in) opts = *opts_in;
    else {
        memset(&opts, 0, sizeof(opts));
        opts.minos_ver = sd_ver(26, 0, 0);
        opts.sdk_ver = sd_ver(27, 3, 0);
        opts.module_name = "W25B";
        opts.emit_views = true;
        opts.emit_app = true;
    }

    SdCompileResult res;
    memset(&res, 0, sizeof(res));
    char err[512] = {0};
    bool ok = sd_compile_module_to_obj(ptrs, nsrcs, ob, &opts, &res, err, sizeof(err));
    for (int i = 0; i < nsrcs; i++) unlink(paths[i]);
    if (!ok) {
        printf("FAIL [%s]: compile error: %s\n", name, err);
        g_fail++;
        return false;
    }
    char why[512] = {0};
    if (!inspect_obj(ob, req_def, nreq_def, req_sub, nreq_sub, why, sizeof(why))) {
        printf("FAIL [%s]: %s\n", name, why);
        if (!keep_obj_path) unlink(ob);
        g_fail++;
        return false;
    }
    if (!keep_obj_path) unlink(ob);
    printf("PASS [%s]\n", name);
    g_pass++;
    return true;
}

static void expect_reject(const char *name, const char **srcs, int nsrcs, const SdOptions *opts_in) {
    char paths[8][128];
    const char *ptrs[8];
    for (int i = 0; i < nsrcs; i++) {
        snprintf(paths[i], sizeof(paths[i]), "/tmp/w25b_%s_%d.swift", name, i);
        write_tmp(paths[i], srcs[i]);
        ptrs[i] = paths[i];
    }
    char ob[256];
    snprintf(ob, sizeof(ob), "/tmp/w25b_%s.o", name);
    SdOptions opts;
    if (opts_in) opts = *opts_in;
    else {
        memset(&opts, 0, sizeof(opts));
        opts.minos_ver = sd_ver(26, 0, 0);
        opts.sdk_ver = sd_ver(27, 3, 0);
        opts.module_name = "W25B";
        opts.emit_views = true;
    }
    char err[512] = {0};
    bool ok = sd_compile_module_to_obj(ptrs, nsrcs, ob, &opts, NULL, err, sizeof(err));
    for (int i = 0; i < nsrcs; i++) unlink(paths[i]);
    unlink(ob);
    if (ok) {
        printf("FAIL [%s]: expected rejection, but succeeded\n", name);
        g_fail++;
    } else {
        printf("PASS [%s] (rejected: %s)\n", name, err);
        g_pass++;
    }
}

/* Read VWT size/stride/flags for a named View struct symbol prefix `l_v0_WV` (first View in obj). */
static bool check_view_vwt_layout(const char *obj_path, uint64_t min_size,
                                  bool expect_non_pod, char *why, size_t why_cap) {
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
                    free(buf);
                    return false;
                }
                if (vstride < vsize) {
                    snprintf(why, why_cap, "VWT stride=%llu < size=%llu",
                             (unsigned long long)vstride, (unsigned long long)vsize);
                    free(buf);
                    return false;
                }
                if (expect_non_pod && !is_non_pod) {
                    snprintf(why, why_cap, "VWT expected IsNonPOD flag set, flags=0x%x", vflags);
                    free(buf);
                    return false;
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

int main(int argc, char **argv) {
    const char *keep_sim_obj = (argc > 1) ? argv[1] : NULL;

    /* 1. Float/Double/CGFloat/Int/Bool/String static let tokens in same file (0 undefined vau) */
    {
        const char *req[] = { "_$s4W25B9MeterViewVACycfC", "_$s4W25B9MeterViewV4bodyQrvg" };
        const char *srcs[] = {
            "import SwiftUI\n"
            "enum WaveMetrics {\n"
            "    static let silence: Float = 0.04\n"
            "    static let gap: CGFloat = 6\n"
            "    static let opacity: Double = 0.48\n"
            "    static let slots: Int = 40\n"
            "    static let enabled: Bool = true\n"
            "    static let title: String = \"Wave\"\n"
            "}\n"
            "struct MeterView: View {\n"
            "    static let pad: CGFloat = 8\n"
            "    var body: some View {\n"
            "        VStack(spacing: WaveMetrics.gap) {\n"
            "            Text(WaveMetrics.title)\n"
            "                .opacity(WaveMetrics.opacity)\n"
            "        }\n"
            "        .padding(Self.pad)\n"
            "    }\n"
            "}\n"
        };
        expect_ok_opts("static_tokens_inlined_no_vau", srcs, 1, NULL, req, 2, NULL, 0, NULL);
    }

    /* 2. Unresolved cross-file static spacing token MUST be rejected (never emit undefined vau) */
    {
        const char *srcs[] = {
            "import SwiftUI\n"
            "struct UnresolvedSpacingView: View {\n"
            "    var body: some View {\n"
            "        VStack(spacing: MissingMetrics.gap) {\n"
            "            Text(\"No vau\")\n"
            "        }\n"
            "    }\n"
            "}\n"
        };
        expect_reject("reject_unresolved_spacing_no_vau", srcs, 1, NULL);
    }

    /* 3. Multi-file static Float/CGFloat/String tokens */
    {
        const char *req[] = { "_$s4W25B12TokenRowViewVACycfC", "_$s4W25B12TokenRowViewV4bodyQrvg" };
        const char *srcs[] = {
            "import SwiftUI\n"
            "public enum MetricDefs {\n"
            "    public static let silence: Float = 0.05\n"
            "    public static let rowGap: CGFloat = 10\n"
            "    public static let corner: Double = 12\n"
            "}\n",
            "import SwiftUI\n"
            "struct TokenRowView: View {\n"
            "    var body: some View {\n"
            "        HStack(spacing: MetricDefs.rowGap) {\n"
            "            Text(\"Ready\")\n"
            "        }\n"
            "        .cornerRadius(MetricDefs.corner)\n"
            "    }\n"
            "}\n"
        };
        expect_ok_opts("multifile_float_cgfloat_tokens", srcs, 2, NULL, req, 2, NULL, 0, NULL);
    }

    /* 4. Same-module non-Identifiable struct exact layout (Int + String = 24 bytes, non-POD) */
    {
        const char *ob = "/tmp/w25b_local_struct_layout.o";
        const char *req[] = { "_$s4W25B11SummaryCardV4bodyQrvg" };
        const char *sub[] = { "SummaryCardV", "4meta" };
        const char *srcs[] = {
            "import SwiftUI\n"
            "struct CardMeta {\n"
            "    let count: Int\n"
            "    let title: String\n"
            "}\n"
            "struct SummaryCard: View {\n"
            "    let meta: CardMeta\n"
            "    let title: String\n"
            "    var body: some View {\n"
            "        VStack(spacing: 6) {\n"
            "            Text(title)\n"
            "        }\n"
            "    }\n"
            "}\n"
        };
        if (expect_ok_opts("same_module_struct_exact_layout", srcs, 1, NULL, req, 1, sub, 2, ob)) {
            char why[256] = {0};
            if (check_view_vwt_layout(ob, 40, true, why, sizeof(why))) {
                printf("PASS [same_module_struct_vwt_size>=40_nonpod]\n");
                g_pass++;
            } else {
                printf("FAIL [same_module_struct_vwt_size>=40_nonpod]: %s\n", why);
                g_fail++;
            }
            unlink(ob);
        }
    }

    /* 5. extra_layouts: POD (12B), non-POD (24B), >32B indirect (40B), resilient, Optional, class ref */
    {
        SdTypeLayout layouts[] = {
            { "Pod12",      "ExtMod", 'V', 12, 4, false, false },
            { "Payload24",  "ExtMod", 'V', 24, 8, true,  false },
            { "BigStruct",  "ExtMod", 'V', 40, 8, false, false },
            { "ResAttr",    "ExtMod", 'V', 16, 8, true,  true  },
            { "Endpoint",   "ExtMod", 'O',  8, 8, false, false },
            { "PanelModel", "ExtMod", 'C',  8, 8, true,  false },
        };
        SdOptions opts;
        memset(&opts, 0, sizeof(opts));
        opts.minos_ver = sd_ver(26, 0, 0);
        opts.sdk_ver = sd_ver(27, 3, 0);
        opts.module_name = "W25B";
        opts.emit_views = true;
        opts.extra_layouts = layouts;
        opts.num_extra_layouts = sizeof(layouts) / sizeof(layouts[0]);

        const char *ob = "/tmp/w25b_extra_layouts.o";
        const char *req[] = { "_$s4W25B11GeneralViewV4bodyQrvg" };
        const char *sub[] = { "9viewModel", "10attributes", "8endpoint" };
        const char *srcs[] = {
            "import SwiftUI\n"
            "import ExtMod\n"
            "struct GeneralView: View {\n"
            "    @ObservedObject var viewModel: PanelModel\n"
            "    let attributes: ResAttr\n"
            "    let endpoint: Endpoint\n"
            "    let pod: Pod12\n"
            "    let payload: Payload24?\n"
            "    let big: BigStruct\n"
            "    let optModel: PanelModel?\n"
            "    var body: some View {\n"
            "        Text(\"General\")\n"
            "    }\n"
            "}\n"
        };
        if (expect_ok_opts("extra_layouts_arbitrary_props", srcs, 1, &opts, req, 1, sub, 3, ob)) {
            char why[256] = {0};
            /* 16 (ObservedObject) + 16 (ResAttr) + 8 (Endpoint) + 12 (Pod12) + 25 (Payload24?) + 40 (BigStruct) + 8 (PanelModel?) >= 120 */
            if (check_view_vwt_layout(ob, 120, true, why, sizeof(why))) {
                printf("PASS [extra_layouts_vwt_size>=120_nonpod]\n");
                g_pass++;
            } else {
                printf("FAIL [extra_layouts_vwt_size>=120_nonpod]: %s\n", why);
                g_fail++;
            }
            unlink(ob);
        }
    }

    /* 6. RMOD2 cross-module types (struct, enum, class) + Float token */
    {
        mkdir("/tmp/w25b_mods", 0755);
        const char *rmod_path = "/tmp/w25b_mods/SharedUI.rapidmod";
        RModConstSpec consts[] = {
            { "ChipMetrics.silence", "Float", "0.04", "", RMOD_CONST_FLAG_STATIC },
            { "ChipMetrics.spacing", "CGFloat", "8", "", RMOD_CONST_FLAG_STATIC },
        };
        RModStructSpec structs[] = {
            { "ChipAttrs", 24, 24, 8, 0x7FFFFFFFu, 0, "", "", "", "", NULL, 0 },
        };
        RMod2ClassSpec classes[] = {
            { "ChipStore", NULL, "", "_$s8SharedUI9ChipStoreCMn", "_$s8SharedUI9ChipStoreCN",
              16, 8, RMOD2_FLAG_OBSERVABLE, NULL, 0, NULL, NULL, 0, NULL, 0 },
        };
        RMod2Spec sp2;
        memset(&sp2, 0, sizeof(sp2));
        sp2.base.module_name = "SharedUI";
        sp2.base.platform = "iossim";
        sp2.base.minos = "26.0";
        sp2.base.consts = consts;
        sp2.base.const_count = 2;
        sp2.base.structs = structs;
        sp2.base.struct_count = 1;
        sp2.classes = classes;
        sp2.class_count = 1;
        if (rmod2_write(rmod_path, &sp2) != 0) {
            printf("FAIL [rmod2_props_and_float_token]: rmod2_write failed\n");
            g_fail++;
        } else {
            setenv("RAPID_MOD_PATH", "/tmp/w25b_mods", 1);
            SdOptions opts;
            memset(&opts, 0, sizeof(opts));
            opts.minos_ver = sd_ver(26, 0, 0);
            opts.sdk_ver = sd_ver(27, 3, 0);
            opts.module_name = "W25B";
            opts.emit_views = true;
            opts.dep_modules[opts.num_dep_modules++] = "SharedUI";
            const char *req[] = {
                "_$s4W25B8ChipViewV4bodyQrvg",
                "_$s4W25B8ChipViewV5store5attrsAC8SharedUI0B5StoreC_AF0B5AttrsVtcfC"
            };
            const char *srcs[] = {
                "import SwiftUI\n"
                "import SharedUI\n"
                "struct ChipView: View {\n"
                "    @Bindable var store: ChipStore\n"
                "    let attrs: ChipAttrs\n"
                "    var body: some View {\n"
                "        HStack(spacing: ChipMetrics.spacing) {\n"
                "            Text(\"Chip\")\n"
                "        }\n"
                "    }\n"
                "}\n"
            };
            expect_ok_opts("rmod2_props_and_float_token", srcs, 1, &opts, req, 2, NULL, 0, NULL);
            unsetenv("RAPID_MOD_PATH");
            unlink(rmod_path);
        }
        rmdir("/tmp/w25b_mods");
    }

    /* 7. sdk_catalog.h ObjC/C & framework types (UIEdgeInsets, AVPlayer?) */
    {
        const SdkCatalogEntry *e_insets = sdk_catalog_find("UIKit", "UIEdgeInsets");
        const SdkCatalogEntry *e_player = sdk_catalog_find("AVFoundation", "AVPlayer");
        if (!e_insets || !e_player) {
            printf("FAIL [sdk_catalog_lookup]: missing UIEdgeInsets or AVPlayer\n");
            g_fail++;
        } else {
            const char *ob = "/tmp/w25b_sdk_catalog.o";
            const char *req[] = { "_$s4W25B11MediaBannerV4bodyQrvg" };
            const char *sub[] = { "So12UIEdgeInsetsV", "So8AVPlayerCSg" };
            const char *srcs[] = {
                "import SwiftUI\n"
                "import UIKit\n"
                "import AVFoundation\n"
                "struct MediaBanner: View {\n"
                "    let insets: UIEdgeInsets\n"
                "    let player: AVPlayer?\n"
                "    var body: some View {\n"
                "        Text(\"Media\")\n"
                "    }\n"
                "}\n"
            };
            if (expect_ok_opts("sdk_catalog_uiedgeinsets_avplayer", srcs, 1, NULL, req, 1, sub, 2, ob)) {
                char why[256] = {0};
                if (check_view_vwt_layout(ob, 40, true, why, sizeof(why))) {
                    printf("PASS [sdk_catalog_vwt_size>=40_nonpod]\n");
                    g_pass++;
                } else {
                    printf("FAIL [sdk_catalog_vwt_size>=40_nonpod]: %s\n", why);
                    g_fail++;
                }
                unlink(ob);
            }
        }
    }

    /* 8. Generalized optional closures ((Int) -> Void)?, ((String) -> String)?, (() -> Void)? */
    {
        const char *req[] = { "_$s4W25B11ClosureCardV4bodyQrvg" };
        const char *sub[] = { "ySicSg", "S2ScSg" };
        const char *srcs[] = {
            "import SwiftUI\n"
            "struct ClosureCard: View {\n"
            "    let onTap: (() -> Void)?\n"
            "    let onSelect: ((Int) -> Void)?\n"
            "    let format: ((String) -> String)?\n"
            "    var body: some View {\n"
            "        Text(\"Actions\")\n"
            "    }\n"
            "}\n"
        };
        expect_ok_opts("general_optional_closures", srcs, 1, NULL, req, 1, sub, 2, NULL);
    }

    /* 9. Multi-statement @ViewBuilder: local let, guard let shorthand, if/else, multi-pattern switch */
    {
        const char *req[] = {
            "_$s4W25B10MultiStageV5title5stage6activeACSSSg_AA0C0OSbtcfC",
            "_$s4W25B10MultiStageV4bodyQrvg"
        };
        const char *srcs[] = {
            "import SwiftUI\n"
            "enum Stage {\n"
            "    case idle\n"
            "    case paused\n"
            "    case running\n"
            "}\n"
            "struct MultiStage: View {\n"
            "    let title: String?\n"
            "    let stage: Stage\n"
            "    let active: Bool\n"
            "    @State private var count: Int = 0\n"
            "    @Environment(\\.dismiss) private var dismiss\n"
            "    var body: some View {\n"
            "        let pad: CGFloat = 12\n"
            "        let fallback: String = \"Fallback\"\n"
            "        guard let title else {\n"
            "            return Text(fallback)\n"
            "        }\n"
            "        VStack(spacing: 6) {\n"
            "            Text(title)\n"
            "            switch stage {\n"
            "            case .idle, .paused:\n"
            "                Text(\"Waiting\")\n"
            "            case .running:\n"
            "                Text(\"Active\")\n"
            "            }\n"
            "            if active {\n"
            "                Text(\"On\")\n"
            "            } else {\n"
            "                Text(\"Off\")\n"
            "            }\n"
            "        }\n"
            "        .padding(pad)\n"
            "    }\n"
            "}\n"
        };
        expect_ok_opts("multistmt_guard_shorthand_multipatt_switch", srcs, 1, NULL, req, 2, NULL, 0, keep_sim_obj);
    }

    /* 10. UIViewRepresentable & View with makeUIView/sizeThatFits safely rejected (zero bad syms) */
    {
        const char *srcs[] = {
            "import SwiftUI\n"
            "struct RepWrapper: UIViewRepresentable {\n"
            "    func makeUIView(context: Context) -> UIView { UIView() }\n"
            "    func updateUIView(_ uiView: UIView, context: Context) {}\n"
            "}\n"
        };
        expect_reject("reject_uiviewrepresentable", srcs, 1, NULL);
    }
    {
        const char *srcs[] = {
            "import SwiftUI\n"
            "struct HybridStub: View {\n"
            "    func makeUIView(context: Context) -> UIView { UIView() }\n"
            "    func sizeThatFits(proposal: ProposedViewSize, uiView: UIView, context: Context) -> CGSize { .zero }\n"
            "    var body: some View { Text(\"Hi\") }\n"
            "}\n"
        };
        expect_reject("reject_view_with_makeuiview_sizethatfits", srcs, 1, NULL);
    }

    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
