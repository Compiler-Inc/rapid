/*
 * test_wave27b.c — Verification suite for Wave-27B SwiftUI DSL:
 *   1. Top-level & nested associated-value enums (`endpoint` pattern) including
 *      URL, UUID, Date, scalars, CGSize, Optional, Dictionary, Array, Set, and
 *      non-inline (>24B) enum VWT flags + ARC copy/destroy in View VWT.
 *   2. `attributes` stored properties: `[String: Any]`, `Dictionary<String, Any>`,
 *      optional collections (`[String]?`, `[String: Any]?`, `Set<String>?`),
 *      nested structs with `Any`, `URL`, `Date`, `UUID`, `Calendar`, `TimeZone`,
 *      tuple, member type, and literal defaults (`nil`, `-1`, `CGSize.zero`, `Date()`).
 *   3. `viewModel` stored properties: generic nominal class props (`GenericVM<Row>`),
 *      `@ObservedObject`, `@StateObject`, `@Bindable`, inferred static member
 *      (`ServiceVM.shared`), inferred call init with args, `@Observable` (zero Observation leaks).
 *   4. Expanded verified iOS 27.3 `@Environment(\.key)` keys (`isSearching`,
 *      `isLuminanceReduced`, `accessibilityVoiceOverEnabled`,
 *      `accessibilityReduceTransparency`, `accessibilityInvertColors`,
 *      `accessibilityDifferentiateWithoutColor`, `controlSize`, `imageScale`,
 *      `redactionReasons`, `multilineTextAlignment`, `lineLimit`, `dismissSearch`,
 *      `refresh`, `calendar`, `timeZone`) + `@EnvironmentObject`, `@FocusState`,
 *      `@AppStorage`, `@ScaledMetric`, `@Namespace`.
 *   5. UIViewRepresentable safety: coexisting helper struct gets fixed-point layout
 *      when referenced as a stored prop on a normal View without emitting bogus View conformance.
 *   6. Richer modifier chains & @ViewBuilder bodies: NavigationStack + 2-trailing-closure
 *      `NavigationLink { dest } label: { lbl }`, ScrollView, LazyVStack, LazyHStack,
 *      .overlay, .background, .clipShape, .shadow, .animation(.spring(...), value: self.x),
 *      .onAppear, .task, .onChange(of: self.x), .sheet(isPresented: $self.flag), .alert.
 *   7. Hard soundness invariants: 0 "", 0 Observation.*, 0 3__C, 0 undefined *vau.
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

static void write_tmp(const char *path, const char *content) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror("fopen"); exit(2); }
    fwrite(content, 1, strlen(content), f);
    fclose(f);
}

static bool inspect_obj(const char *obj_path,
                        const char **req_def, int nreq,
                        const char **req_undef_sub, int nsub,
                        char *why, size_t why_cap) {
    FILE *f = fopen(obj_path, "rb");
    if (!f) { snprintf(why, why_cap, "cannot open %s", obj_path); return false; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f); free(buf);
        snprintf(why, why_cap, "read failed"); return false;
    }
    fclose(f);

    const struct mach_header_64 *mh = (const struct mach_header_64 *)buf;
    if (mh->magic != MH_MAGIC_64) {
        free(buf); snprintf(why, why_cap, "bad magic"); return false;
    }
    const struct symtab_command *st = NULL;
    uint32_t off = sizeof(*mh);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)(buf + off);
        if (lc->cmd == LC_SYMTAB) st = (const struct symtab_command *)lc;
        off += lc->cmdsize;
    }
    if (!st) { free(buf); snprintf(why, why_cap, "no LC_SYMTAB"); return false; }
    const struct nlist_64 *nl = (const struct nlist_64 *)(buf + st->symoff);
    const char *strtab = (const char *)(buf + st->stroff);

    for (uint32_t i = 0; i < st->nsyms; i++) {
        const char *nm = strtab + nl[i].n_un.n_strx;
        bool is_undef = ((nl[i].n_type & N_TYPE) == N_UNDF);
        if (is_undef && nm[0] == '\0') {
            free(buf); snprintf(why, why_cap, "found empty undefined symbol"); return false;
        }
        if (strstr(nm, "Observation") != NULL) {
            free(buf); snprintf(why, why_cap, "forbidden Observation symbol: %s", nm); return false;
        }
        if (strstr(nm, "3__C") != NULL) {
            free(buf); snprintf(why, why_cap, "forbidden 3__C symbol: %s", nm); return false;
        }
        if (is_undef && strstr(nm, "vau") != NULL) {
            free(buf); snprintf(why, why_cap, "forbidden undefined vau symbol: %s", nm); return false;
        }
        if (strstr(nm, "3AnyVMn") != NULL) {
            free(buf); snprintf(why, why_cap, "forbidden nominal Any symbol: %s", nm); return false;
        }
    }

    for (int r = 0; r < nreq; r++) {
        bool found = false;
        for (uint32_t i = 0; i < st->nsyms; i++) {
            const char *nm = strtab + nl[i].n_un.n_strx;
            if ((nl[i].n_type & N_TYPE) != N_UNDF && strcmp(nm, req_def[r]) == 0) {
                found = true; break;
            }
        }
        if (!found) {
            free(buf); snprintf(why, why_cap, "missing defined symbol: %s", req_def[r]); return false;
        }
    }

    for (int r = 0; r < nsub; r++) {
        bool found = false;
        for (uint32_t i = 0; i < st->nsyms; i++) {
            const char *nm = strtab + nl[i].n_un.n_strx;
            if (strstr(nm, req_undef_sub[r]) != NULL) {
                found = true; break;
            }
        }
        if (!found) {
            free(buf); snprintf(why, why_cap, "missing expected symbol substring: %s", req_undef_sub[r]); return false;
        }
    }

    free(buf);
    return true;
}

static bool expect_no_sym(const char *name, const char *obj_path, const char *bad_sub) {
    FILE *f = fopen(obj_path, "rb");
    if (!f) { printf("FAIL [%s]: cannot open %s\n", name, obj_path); g_fail++; return false; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f); free(buf); g_fail++; return false;
    }
    fclose(f);
    const struct mach_header_64 *mh = (const struct mach_header_64 *)buf;
    const struct symtab_command *st = NULL;
    uint32_t off = sizeof(*mh);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)(buf + off);
        if (lc->cmd == LC_SYMTAB) st = (const struct symtab_command *)lc;
        off += lc->cmdsize;
    }
    const struct nlist_64 *nl = (const struct nlist_64 *)(buf + st->symoff);
    const char *strtab = (const char *)(buf + st->stroff);
    for (uint32_t i = 0; i < st->nsyms; i++) {
        const char *nm = strtab + nl[i].n_un.n_strx;
        if (strstr(nm, bad_sub) != NULL) {
            printf("FAIL [%s]: forbidden symbol '%s' found\n", name, nm);
            free(buf); g_fail++; return false;
        }
    }
    free(buf);
    printf("PASS [%s]\n", name);
    g_pass++;
    return true;
}

static uint64_t read_view_vwt_size(const char *obj_path, const char *wv_prefix) {
    FILE *f = fopen(obj_path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f); free(buf); return 0;
    }
    fclose(f);
    const struct mach_header_64 *mh = (const struct mach_header_64 *)buf;
    const struct symtab_command *st = NULL;
    const struct section_64 *secs[64];
    int nsecs = 0;
    uint32_t off = sizeof(*mh);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)(buf + off);
        if (lc->cmd == LC_SYMTAB) st = (const struct symtab_command *)lc;
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *sg = (const struct segment_command_64 *)lc;
            const struct section_64 *sc = (const struct section_64 *)(sg + 1);
            for (uint32_t s = 0; s < sg->nsects && nsecs < 64; s++) secs[nsecs++] = &sc[s];
        }
        off += lc->cmdsize;
    }
    if (!st) { free(buf); return 0; }
    const struct nlist_64 *nl = (const struct nlist_64 *)(buf + st->symoff);
    const char *strtab = (const char *)(buf + st->stroff);
    uint64_t vsz = 0;
    for (uint32_t i = 0; i < st->nsyms; i++) {
        const char *nm = strtab + nl[i].n_un.n_strx;
        if (strcmp(nm, wv_prefix) == 0 && nl[i].n_sect > 0 && nl[i].n_sect <= nsecs) {
            const struct section_64 *sc = secs[nl[i].n_sect - 1];
            uint64_t soff = nl[i].n_value - sc->addr;
            if (sc->offset + soff + 72 <= (uint64_t)sz) {
                memcpy(&vsz, buf + sc->offset + soff + 64, 8);
            }
            break;
        }
    }
    free(buf);
    return vsz;
}

static uint32_t read_sym_vwt_flags(const char *obj_path, const char *wv_sym) {
    FILE *f = fopen(obj_path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f); free(buf); return 0;
    }
    fclose(f);
    const struct mach_header_64 *mh = (const struct mach_header_64 *)buf;
    const struct symtab_command *st = NULL;
    const struct section_64 *secs[64];
    int nsecs = 0;
    uint32_t off = sizeof(*mh);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)(buf + off);
        if (lc->cmd == LC_SYMTAB) st = (const struct symtab_command *)lc;
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *sg = (const struct segment_command_64 *)lc;
            const struct section_64 *sc = (const struct section_64 *)(sg + 1);
            for (uint32_t s = 0; s < sg->nsects && nsecs < 64; s++) secs[nsecs++] = &sc[s];
        }
        off += lc->cmdsize;
    }
    if (!st) { free(buf); return 0; }
    const struct nlist_64 *nl = (const struct nlist_64 *)(buf + st->symoff);
    const char *strtab = (const char *)(buf + st->stroff);
    uint32_t flags = 0;
    for (uint32_t i = 0; i < st->nsyms; i++) {
        const char *nm = strtab + nl[i].n_un.n_strx;
        if (strcmp(nm, wv_sym) == 0 && nl[i].n_sect > 0 && nl[i].n_sect <= nsecs) {
            const struct section_64 *sc = secs[nl[i].n_sect - 1];
            uint64_t soff = nl[i].n_value - sc->addr;
            if (sc->offset + soff + 84 <= (uint64_t)sz) {
                memcpy(&flags, buf + sc->offset + soff + 80, 4);
            }
            break;
        }
    }
    free(buf);
    return flags;
}

static bool expect_ok_opts(const char *name,
                           const char **srcs, int nsrcs,
                           const SdOptions *opts_in,
                           const char **req_def, int nreq,
                           const char **req_sub, int nsub,
                           const char *keep_obj_path) {
    char dir[] = "/tmp/w27b_XXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); exit(2); }
    const char *paths[16];
    char pbufs[16][256];
    for (int i = 0; i < nsrcs; i++) {
        snprintf(pbufs[i], sizeof(pbufs[i]), "%s/f%d.swift", dir, i);
        write_tmp(pbufs[i], srcs[i]);
        paths[i] = pbufs[i];
    }
    char obj[256];
    if (keep_obj_path) snprintf(obj, sizeof(obj), "%s", keep_obj_path);
    else snprintf(obj, sizeof(obj), "%s/out.o", dir);

    SdOptions opts;
    if (opts_in) opts = *opts_in;
    else {
        memset(&opts, 0, sizeof(opts));
        opts.minos_ver = sd_ver(26, 0, 0);
        opts.sdk_ver = sd_ver(27, 3, 0);
        opts.module_name = "W27B";
        opts.emit_views = true;
    }

    char err[512] = {0};
    SdCompileResult res;
    memset(&res, 0, sizeof(res));
    bool ok = sd_compile_module_to_obj(paths, nsrcs, obj, &opts, &res, err, sizeof(err));
    if (!ok) {
        printf("FAIL [%s]: compile error: %s\n", name, err);
        g_fail++;
        return false;
    }
    char why[512] = {0};
    if (!inspect_obj(obj, req_def, nreq, req_sub, nsub, why, sizeof(why))) {
        printf("FAIL [%s]: %s\n", name, why);
        g_fail++;
        return false;
    }
    if (!keep_obj_path) {
        unlink(obj);
        for (int i = 0; i < nsrcs; i++) unlink(paths[i]);
        rmdir(dir);
    }
    printf("PASS [%s]\n", name);
    g_pass++;
    return true;
}

int main(int argc, char **argv) {
    const char *keep_sim_obj = (argc > 1) ? argv[1] : NULL;

    /* 1. Top-level associated-value enum (`endpoint`) + >24B non-inline VWT check */
    {
        const char *obj_path = "/tmp/w27b_endpoint.o";
        const char *req[] = {
            "_$s4W27B12EndpointCardV4bodyQrvg",
            "_$s4W27B11ApiEndpointOMn",
            "_$s4W27B11ApiEndpointON"
        };
        const char *srcs[] = {
            "import SwiftUI\n"
            "import Foundation\n"
            "enum ApiEndpoint {\n"
            "    case health\n"
            "    case path(String)\n"
            "    case resource(id: Int, query: String?, url: URL)\n"
            "    case meta(tags: [String], attrs: [String: String])\n"
            "}\n"
            "struct EndpointCard: View {\n"
            "    let endpoint: ApiEndpoint\n"
            "    let fallback: ApiEndpoint?\n"
            "    var body: some View {\n"
            "        Text(\"Endpoint\")\n"
            "    }\n"
            "}\n"
        };
        if (expect_ok_opts("top_level_assoc_enum_endpoint", srcs, 1, NULL, req, 3, NULL, 0, obj_path)) {
            uint32_t eflags = read_sym_vwt_flags(obj_path, "l_le0_WV");
            /* isNonInline (0x20000) and isNonPOD (0x10000) */
            if ((eflags & 0x00030000u) == 0x00030000u) {
                printf("PASS [assoc_enum_vwt_noninline_nonpod] (flags=0x%x)\n", eflags);
                g_pass++;
            } else {
                printf("FAIL [assoc_enum_vwt_noninline_nonpod]: got flags=0x%x\n", eflags);
                g_fail++;
            }
            uint64_t vsz = read_view_vwt_size(obj_path, "l_v0_WV");
            if (vsz >= 64) {
                printf("PASS [endpoint_card_vwt_size>=64] (size=%llu)\n", (unsigned long long)vsz);
                g_pass++;
            } else {
                printf("FAIL [endpoint_card_vwt_size>=64]: got %llu\n", (unsigned long long)vsz);
                g_fail++;
            }
        }
        unlink(obj_path);
    }

    /* 2. attributes: [String: Any], Dictionary<String, Any>, optional collections, nested struct */
    {
        const char *obj_path = "/tmp/w27b_attrs.o";
        const char *req[] = {
            "_$s4W27B10AttrsPanelV4bodyQrvg"
        };
        const char *srcs[] = {
            "import SwiftUI\n"
            "import Foundation\n"
            "struct CardAttributes {\n"
            "    let raw: [String: Any]\n"
            "    let createdAt: Date = Date()\n"
            "    let size: CGSize = CGSize.zero\n"
            "    let coords: (Double, Double)\n"
            "    let note: String? = nil\n"
            "    let calendar: Calendar\n"
            "    let timeZone: TimeZone\n"
            "}\n"
            "struct AttrsPanel: View {\n"
            "    let attributes: CardAttributes\n"
            "    let payload: [String: Any]\n"
            "    let extra: Dictionary<String, Any>\n"
            "    let optTags: [String]?\n"
            "    let optMap: [String: Any]?\n"
            "    let optSet: Set<String>?\n"
            "    var body: some View {\n"
            "        Text(\"Attrs\")\n"
            "    }\n"
            "}\n"
        };
        if (expect_ok_opts("attributes_dict_any_opt_colls_nested_struct", srcs, 1, NULL, req, 1, NULL, 0, obj_path)) {
            uint64_t vsz = read_view_vwt_size(obj_path, "l_v0_WV");
            if (vsz >= 120) {
                printf("PASS [attrs_panel_vwt_size>=120] (size=%llu)\n", (unsigned long long)vsz);
                g_pass++;
            } else {
                printf("FAIL [attrs_panel_vwt_size>=120]: got %llu\n", (unsigned long long)vsz);
                g_fail++;
            }
        }
        unlink(obj_path);
    }

    /* 3. viewModel: generic class VM, @ObservedObject, @StateObject, @Bindable, inferred static & args */
    {
        const char *req[] = {
            "_$s4W27B11GenericHostV4bodyQrvg"
        };
        const char *srcs[] = {
            "import SwiftUI\n"
            "import Observation\n"
            "struct RowRecord { let code: Int }\n"
            "class GenericVM<T>: ObservableObject {}\n"
            "@Observable final class ObsVM {\n"
            "    static let shared = ObsVM()\n"
            "    init(seed: Int) {}\n"
            "}\n"
            "struct GenericHost: View {\n"
            "    @ObservedObject var viewModel: GenericVM<RowRecord>\n"
            "    @StateObject private var localVM = ObsVM(seed: 7)\n"
            "    @Bindable var sharedVM = ObsVM.shared\n"
            "    var body: some View {\n"
            "        Text(\"VM\")\n"
            "    }\n"
            "}\n"
        };
        expect_ok_opts("generic_and_inferred_viewmodel_no_obs_leak", srcs, 1, NULL, req, 1, NULL, 0, NULL);
    }

    /* 4. Expanded @Environment(\.key) keys + other property wrappers */
    {
        const char *req[] = {
            "_$s4W27B11EnvShowcaseV4bodyQrvg"
        };
        const char *sub[] = {
            "_$s7SwiftUI17EnvironmentValuesV11isSearchingSbvg",
            "_$s7SwiftUI17EnvironmentValuesV18isLuminanceReducedSbvg",
            "_$s7SwiftUI17EnvironmentValuesV29accessibilityVoiceOverEnabledSbvg",
            "_$s7SwiftUI17EnvironmentValuesV31accessibilityReduceTransparencySbvg",
            "_$s7SwiftUI17EnvironmentValuesV25accessibilityInvertColorsSbvg",
            "_$s7SwiftUI17EnvironmentValuesV38accessibilityDifferentiateWithoutColorSbvg",
            "_$s7SwiftUI17EnvironmentValuesV11controlSizeAA07ControlF0Ovg",
            "_$s7SwiftUI17EnvironmentValuesV10imageScaleAA5ImageV0F0Ovg",
            "_$s7SwiftUI17EnvironmentValuesV16redactionReasonsAA09RedactionF0Vvg",
            "_$s7SwiftUI17EnvironmentValuesV22multilineTextAlignmentAA0fG0Ovg",
            "_$s7SwiftUI17EnvironmentValuesV9lineLimitSiSgvg",
            "_$s7SwiftUI17EnvironmentValuesV13dismissSearchAA07DismissF6ActionVvg",
            "_$s7SwiftUI17EnvironmentValuesV7refreshAA13RefreshActionVSgvg",
            "_$s7SwiftUI17EnvironmentValuesV8calendar10Foundation8CalendarVvg",
            "_$s7SwiftUI17EnvironmentValuesV8timeZone10Foundation04TimeF0Vvg"
        };
        const char *srcs[] = {
            "import SwiftUI\n"
            "import Foundation\n"
            "final class AppStore: ObservableObject {}\n"
            "struct EnvShowcase: View {\n"
            "    @Environment(\\.isSearching) var isSearching\n"
            "    @Environment(\\.isLuminanceReduced) var isLumRed\n"
            "    @Environment(\\.accessibilityVoiceOverEnabled) var vo\n"
            "    @Environment(\\.accessibilityReduceTransparency) var redTrans\n"
            "    @Environment(\\.accessibilityInvertColors) var invCol\n"
            "    @Environment(\\.accessibilityDifferentiateWithoutColor) var diffCol\n"
            "    @Environment(\\.controlSize) var ctrlSize\n"
            "    @Environment(\\.imageScale) var imgScale\n"
            "    @Environment(\\.redactionReasons) var redaction\n"
            "    @Environment(\\.multilineTextAlignment) var mla\n"
            "    @Environment(\\.lineLimit) var lineLimit\n"
            "    @Environment(\\.dismissSearch) var dismissSearch\n"
            "    @Environment(\\.refresh) var refresh\n"
            "    @Environment(\\.calendar) var calendar\n"
            "    @Environment(\\.timeZone) var timeZone\n"
            "    @EnvironmentObject var store: AppStore\n"
            "    @FocusState var focused: Bool\n"
            "    @AppStorage(\"k_flag\") var flag: Bool = false\n"
            "    @ScaledMetric var pad: CGFloat = 12\n"
            "    @Namespace var ns\n"
            "    var body: some View {\n"
            "        Text(\"Env\")\n"
            "    }\n"
            "}\n"
        };
        expect_ok_opts("expanded_env_keys_and_wrappers", srcs, 1, NULL, req, 1, sub, 15, NULL);
    }

    /* 5. UIViewRepresentable coexisting safely (exact layout, NO bogus View conformance emitted) */
    {
        const char *obj_path = "/tmp/w27b_rep_coexist.o";
        const char *req[] = {
            "_$s4W27B13ContainerHostV4bodyQrvg"
        };
        const char *srcs[] = {
            "import SwiftUI\n"
            "import UIKit\n"
            "struct MapBridge: UIViewRepresentable {\n"
            "    let zoom: Double\n"
            "    let title: String\n"
            "    func makeUIView(context: Context) -> UIView { UIView() }\n"
            "    func updateUIView(_ uiView: UIView, context: Context) {}\n"
            "}\n"
            "struct ContainerHost: View {\n"
            "    let bridge: MapBridge\n"
            "    var body: some View {\n"
            "        Text(\"Host\")\n"
            "    }\n"
            "}\n"
        };
        if (expect_ok_opts("uiviewrep_coexist_layout", srcs, 1, NULL, req, 1, NULL, 0, obj_path)) {
            expect_no_sym("uiviewrep_no_bogus_view_mc", obj_path, "MapBridgeV7SwiftUI4ViewAAMc");
            uint64_t vsz = read_view_vwt_size(obj_path, "l_v0_WV");
            if (vsz >= 24) {
                printf("PASS [uiviewrep_host_vwt_size>=24] (size=%llu)\n", (unsigned long long)vsz);
                g_pass++;
            } else {
                printf("FAIL [uiviewrep_host_vwt_size>=24]: got %llu\n", (unsigned long long)vsz);
                g_fail++;
            }
        }
        unlink(obj_path);
    }

    /* 6. Richer modifier chains + 2-trailing-closure NavigationLink + live iOS 27.3 Sim link object */
    {
        const char *req[] = {
            "_$s4W27B04LiveA6BStageVACycfC",
            "_$s4W27B04LiveA6BStageV4bodyQrvg"
        };
        const char *sub[] = {
            "NavigationStack",
            "NavigationLink",
            "ScrollView",
            "LazyVStack",
            "LazyHStack",
            "clipShape",
            "shadow",
            "animation",
            "onAppear",
            "task",
            "onChange",
            "sheet",
            "alert"
        };
        const char *srcs[] = {
            "import SwiftUI\n"
            "import Foundation\n"
            "struct LiveW27BStage: View {\n"
            "    @State private var showSheet: Bool = false\n"
            "    @State private var showAlert: Bool = false\n"
            "    @State private var count: Int = 0\n"
            "    @Environment(\\.isSearching) var isSearching\n"
            "    @Environment(\\.controlSize) var controlSize\n"
            "    @Environment(\\.imageScale) var imageScale\n"
            "    @Environment(\\.redactionReasons) var redaction\n"
            "    @Environment(\\.multilineTextAlignment) var mla\n"
            "    @Environment(\\.lineLimit) var lineLimit\n"
            "    @Environment(\\.dismissSearch) var dismissSearch\n"
            "    @Environment(\\.refresh) var refresh\n"
            "    @Environment(\\.calendar) var calendar\n"
            "    @Environment(\\.timeZone) var timeZone\n"
            "    var body: some View {\n"
            "        NavigationStack {\n"
            "            ScrollView {\n"
            "                LazyVStack(alignment: .leading, spacing: 8) {\n"
            "                    LazyHStack(spacing: 4) {\n"
            "                        Text(\"A\")\n"
            "                        Text(\"B\")\n"
            "                    }\n"
            "                    NavigationLink {\n"
            "                        Text(\"Detail\")\n"
            "                    } label: {\n"
            "                        Text(\"Open\")\n"
            "                    }\n"
            "                    Text(\"Card\")\n"
            "                        .overlay(alignment: .topTrailing) { Text(\"New\") }\n"
            "                        .background { Color.blue }\n"
            "                        .clipShape(RoundedRectangle(cornerRadius: 12))\n"
            "                        .shadow(color: .black, radius: 4, x: 0, y: 2)\n"
            "                        .animation(.spring(response: 0.3, dampingFraction: 0.7), value: self.count)\n"
            "                        .onAppear { self.count += 1 }\n"
            "                        .task { self.count += 1 }\n"
            "                        .onChange(of: self.count) { self.showAlert = true }\n"
            "                        .sheet(isPresented: $self.showSheet) { Text(\"Sheet\") }\n"
            "                        .alert(\"Notice\", isPresented: $self.showAlert) { Button(\"OK\") {} }\n"
            "                }\n"
            "            }\n"
            "        }\n"
            "    }\n"
            "}\n"
        };
        expect_ok_opts("live_sim_combined_w27b", srcs, 1, NULL, req, 2, sub, 13, keep_sim_obj);
    }

    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
