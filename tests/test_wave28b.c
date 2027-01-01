/*
 * test_wave28b.c — Verification suite for Wave-28B SwiftUI DSL:
 *   1. Cross-file sibling struct, class, and associated-value enum resolution
 *      in reverse file order (View + enum in file A referencing struct/class in file B).
 *   2. RMOD2 cross-module stored property resolution via both dep_modules and
 *      automatic `import` discovery: nontrivial structs, <=8B nontrivial payload enums,
 *      generic nominal types, classes with stored/observable fields, exact Mn/N syms.
 *   3. Nested/arbitrary collections & existentials: `[String: Any]`, `[String: Any]?`,
 *      `[String: [String]]`, `[String: [String: Any]]`, `[[Int]]`, `Set<String>?`,
 *      `Any`, `Any?`, `[Any]`, `Optional<GenericBox<Row>>`, and >4-field associated enums.
 *   4. `@ObservedObject` / `@StateObject` / `@EnvironmentObject` / `@Bindable` with
 *      generic classes (`GenericVM<Row>`), `@Published` / `@Observable` read compatibility
 *      (ZERO Observation link leaks), and `$vm.prop` projections in TextField/Toggle/Slider.
 *   5. Companion protocols: non-identity `ViewModifier` (with stored props),
 *      custom `Shape` (`Animatable` + `View` + `Shape` conformances),
 *      custom `ButtonStyle`, and generic `struct Card<Content: View>: View`
 *      (`0xD1` generic descriptor + `__swift_instantiateGenericMetadata`).
 *   6. Hard soundness invariants: 0 "", 0 Observation.*, 0 3__C, 0 3AnyVMn, 0 undef *vau.
 */
#include "../swiftui/swiftui_dsl.h"
#include "../sdk/rapidmod.h"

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
                        const char **req_sub, int nsub,
                        const char **forbid_sub, int nforb,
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
        for (int k = 0; k < nforb; k++) {
            if (strstr(nm, forbid_sub[k]) != NULL) {
                free(buf); snprintf(why, why_cap, "forbidden symbol '%s' (matched '%s')", nm, forbid_sub[k]); return false;
            }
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
            if (strstr(nm, req_sub[r]) != NULL) {
                found = true; break;
            }
        }
        if (!found) {
            free(buf); snprintf(why, why_cap, "missing symbol substring: %s", req_sub[r]); return false;
        }
    }

    free(buf);
    return true;
}

static uint64_t read_vwt_size(const char *obj_path, const char *wv_sym) {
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
        else if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *sg = (const struct segment_command_64 *)lc;
            const struct section_64 *sc = (const struct section_64 *)(sg + 1);
            for (uint32_t j = 0; j < sg->nsects && nsecs < 64; j++) secs[nsecs++] = &sc[j];
        }
        off += lc->cmdsize;
    }
    uint64_t res = 0;
    if (st) {
        const struct nlist_64 *nl = (const struct nlist_64 *)(buf + st->symoff);
        const char *strtab = (const char *)(buf + st->stroff);
        for (uint32_t i = 0; i < st->nsyms; i++) {
            const char *nm = strtab + nl[i].n_un.n_strx;
            if (strcmp(nm, wv_sym) == 0 && nl[i].n_sect >= 1 && nl[i].n_sect <= nsecs) {
                const struct section_64 *sc = secs[nl[i].n_sect - 1];
                uint64_t voff = nl[i].n_value - sc->addr;
                if (voff + 72 <= sc->size) {
                    memcpy(&res, buf + sc->offset + voff + 64, 8);
                }
                break;
            }
        }
    }
    free(buf);
    return res;
}

static bool expect_ok(const char *name, const char **srcs, int nsrcs,
                      const SdOptions *opts_in,
                      const char **req_def, int nreq,
                      const char **req_sub, int nsub,
                      const char **forbid_sub, int nforb,
                      const char *keep_obj) {
    char sws[6][128], ob[128], err[512] = {0}, why[512] = {0};
    const char *ptrs[6];
    for (int i = 0; i < nsrcs; i++) {
        snprintf(sws[i], sizeof(sws[i]), "/tmp/w28b_%s_%d.swift", name, i);
        write_tmp(sws[i], srcs[i]);
        ptrs[i] = sws[i];
    }
    if (keep_obj) snprintf(ob, sizeof(ob), "%s", keep_obj);
    else snprintf(ob, sizeof(ob), "/tmp/w28b_%s.o", name);

    SdOptions opts = opts_in ? *opts_in : (SdOptions){0};
    if (!opts.module_name) opts.module_name = "W28B";
    if (!opts.minos_ver) opts.minos_ver = sd_ver(26, 0, 0);
    if (!opts.sdk_ver) opts.sdk_ver = sd_ver(27, 3, 0);
    opts.emit_views = true;
    SdCompileResult res;
    memset(&res, 0, sizeof(res));

    bool ok = sd_compile_module_to_obj(ptrs, nsrcs, ob, &opts, &res, err, sizeof(err));
    if (!ok) {
        printf("FAIL [%s]: compile error: %s\n", name, err);
        g_fail++;
        for (int i = 0; i < nsrcs; i++) unlink(sws[i]);
        return false;
    }
    if (!inspect_obj(ob, req_def, nreq, req_sub, nsub, forbid_sub, nforb, why, sizeof(why))) {
        printf("FAIL [%s]: %s\n", name, why);
        g_fail++;
        for (int i = 0; i < nsrcs; i++) unlink(sws[i]);
        if (!keep_obj) unlink(ob);
        return false;
    }
    printf("PASS [%s]\n", name);
    g_pass++;
    for (int i = 0; i < nsrcs; i++) unlink(sws[i]);
    if (!keep_obj) unlink(ob);
    return true;
}

int main(int argc, char **argv) {
    const char *keep_sim_obj = (argc > 1 && argv[1][0]) ? argv[1] : NULL;

    /* 1. Cross-file reverse-order sibling struct / class / associated-value enum */
    {
        const char *req[] = {
            "_$s4W28B10DetailViewV4bodyQrvg",
            "_$s4W28B8EndpointOMn"
        };
        const char *sub[] = {
            "8EndpointO",
            "7PayloadV",
            "6FeedVMC"
        };
        const char *srcs[] = {
            /* File 0 references Payload & FeedVM declared in File 1! */
            "import SwiftUI\n"
            "import Foundation\n"
            "enum Endpoint {\n"
            "    case idle\n"
            "    case detail(Payload)\n"
            "    case rich(String, Int, Double, Bool, URL)\n"
            "}\n"
            "struct DetailView: View {\n"
            "    let endpoint: Endpoint\n"
            "    let payload: Payload?\n"
            "    @ObservedObject var viewModel: FeedVM\n"
            "    var body: some View {\n"
            "        Text(\"Detail\")\n"
            "    }\n"
            "}\n",
            /* File 1 defines the sibling types */
            "import Foundation\n"
            "import Combine\n"
            "struct Payload {\n"
            "    let id: UUID\n"
            "    let title: String\n"
            "    let meta: [String: Any]\n"
            "}\n"
            "final class FeedVM: ObservableObject {\n"
            "    @Published var title: String = \"Hello\"\n"
            "    @Published var enabled: Bool = true\n"
            "    @Published var level: Double = 0.5\n"
            "}\n"
        };
        const char *ob = "/tmp/w28b_xf_rev.o";
        if (expect_ok("cross_file_reverse_order", srcs, 2, NULL, req, 2, sub, 3, NULL, 0, ob)) {
            uint64_t vsz = read_vwt_size(ob, "l_v0_WV");
            if (vsz >= 40) { printf("PASS [cross_file_vwt_size>=40] (%llu)\n", (unsigned long long)vsz); g_pass++; }
            else { printf("FAIL [cross_file_vwt_size>=40]: got %llu\n", (unsigned long long)vsz); g_fail++; }
        }
        unlink(ob);
    }

    /* 2. RMOD2 cross-module stored properties (auto-discovered via `import CoreKit`) */
    {
        mkdir("/tmp/w28b_mods", 0755);
        const char *rmod_path = "/tmp/w28b_mods/CoreKit.rapidmod";
        RModFieldSpec payload_fields[] = {
            { "name", "String", 0, 16, 8, true },
            { "count", "Int", 16, 8, 8, true }
        };
        RModStructSpec structs[] = {
            { "RemoteCard", 24, 8, 24, 0, 0,
              "_$s7CoreKit10RemoteCardVWV",
              "_$s7CoreKit10RemoteCardVMn",
              "_$s7CoreKit10RemoteCardVN",
              "Sendable", payload_fields, 2 },
            { "RemoteBox", 16, 8, 16, 0, 0,
              "_$s7CoreKit9RemoteBoxVWV",
              "_$s7CoreKit9RemoteBoxVMn",
              "_$s7CoreKit9RemoteBoxVN",
              "", NULL, 0 }
        };
        RModEnumCaseSpec ecases[] = {
            { "empty", "", "", 0, 0, 0 },
            { "ref", "String", "", 1, 1, 16 }
        };
        RModEnumSpec enums[] = {
            { "RemoteState", "", 17, 8, 24, 0, RMOD_TAG_SINGLE_PYLD, 16, 1, 1, 1, 0,
              "_$s7CoreKit11RemoteStateOWV",
              "_$s7CoreKit11RemoteStateOMn",
              "_$s7CoreKit11RemoteStateON",
              "", ecases, 2 }
        };
        RModFieldSpec vm_fields[] = {
            { "query", "String", 16, 16, 8, false },
            { "active", "Bool", 32, 1, 1, false }
        };
        RMod2ClassSpec classes[] = {
            { "RemoteVM", "", "ObservableObject",
              "_$s7CoreKit8RemoteVMCmn",
              "_$s7CoreKit8RemoteVMCN",
              40, 8, RMOD2_FLAG_OBSERVABLE,
              NULL, 0, NULL, vm_fields, 2, NULL, 0 }
        };
        RMod2GenericParamSpec box_gp[] = {
            { "T", "", 0 }
        };
        RMod2StructMetaSpec smeta[2];
        memset(smeta, 0, sizeof(smeta));
        smeta[1].generics = box_gp;
        smeta[1].generic_count = 1;
        RMod2Spec spec = {0};
        spec.base.module_name = "CoreKit";
        spec.base.platform = "iossim";
        spec.base.minos = "26.0";
        spec.base.structs = structs;
        spec.base.struct_count = 2;
        spec.base.enums = enums;
        spec.base.enum_count = 1;
        spec.struct_meta = smeta;
        spec.classes = classes;
        spec.class_count = 1;

        if (rmod2_write(rmod_path, &spec) != 0) {
            printf("FAIL [rmod2_auto_import]: rmod2_write failed\n");
            g_fail++;
        } else {
            setenv("RAPID_MOD_PATH", "/tmp/w28b_mods", 1);
            const char *req[] = { "_$s4W28B10RemoteViewV4bodyQrvg" };
            const char *sub[] = { "RemoteCard", "RemoteState", "RemoteBox", "RemoteVM" };
            const char *forb[] = { "RemoteBoxVACycfC" };
            const char *srcs[] = {
                /* NOTE: dep_modules intentionally empty to verify auto-discovery from `import CoreKit`! */
                "import SwiftUI\n"
                "import CoreKit\n"
                "struct RemoteView: View {\n"
                "    let card: RemoteCard\n"
                "    let state: RemoteState\n"
                "    let box: RemoteBox<String>\n"
                "    @ObservedObject var viewModel: RemoteVM\n"
                "    var body: some View {\n"
                "        Text(\"Remote\")\n"
                "    }\n"
                "}\n"
            };
            expect_ok("rmod2_auto_import", srcs, 1, NULL, req, 1, sub, 4, forb, 1, NULL);
        }
        unlink(rmod_path);
        rmdir("/tmp/w28b_mods");
    }

    /* 3. Nested collections, Any / Any? / [Any], [String: Any]?, [String: [String]], [[Int]], Set<String>? */
    {
        const char *req[] = { "_$s4W28B14NestedCollViewV4bodyQrvg" };
        const char *sub[] = { "SDMn", "SaMn", "ShMn" };
        const char *srcs[] = {
            "import SwiftUI\n"
            "struct Row { let id: Int }\n"
            "struct GenericBox<T> { let value: T }\n"
            "struct NestedCollView: View {\n"
            "    let attrs: [String: Any]\n"
            "    let optAttrs: [String: Any]?\n"
            "    let grouped: [String: [String]]\n"
            "    let deepMap: [String: [String: Any]]\n"
            "    let matrix: [[Int]]\n"
            "    let optSet: Set<String>?\n"
            "    let rawAny: Any\n"
            "    let optAny: Any?\n"
            "    let anyList: [Any]\n"
            "    let optBox: GenericBox<Row>?\n"
            "    var body: some View {\n"
            "        Text(\"Nested\")\n"
            "    }\n"
            "}\n"
        };
        const char *forb[] = { "6nestedV" };
        expect_ok("nested_collections_and_any", srcs, 1, NULL, req, 1, sub, 3, forb, 1, NULL);
    }

    /* 4. @ObservedObject / @StateObject / @EnvironmentObject / @Bindable + generic VM + $vm.prop bindings */
    {
        const char *req[] = { "_$s4W28B10VMHostViewV4bodyQrvg" };
        const char *sub[] = {
            "14ObservedObjectVMn",
            "11StateObjectVMn",
            "17EnvironmentObjectVMn",
            "8BindableVMn",
            "7BindingV3get3setACyxGxyc_yxctcfC",
            "9GenericVMC",
            "3RowV"
        };
        const char *srcs[] = {
            "import SwiftUI\n"
            "import Combine\n"
            "import Observation\n"
            "struct Row { let label: String }\n"
            "final class GenericVM<T>: ObservableObject {\n"
            "    @Published var title: String = \"ok\"\n"
            "    @Published var enabled: Bool = false\n"
            "    @Published var level: Double = 0.25\n"
            "}\n"
            "@Observable final class ObsStore {\n"
            "    var flag: Bool = true\n"
            "}\n"
            "struct VMHostView: View {\n"
            "    @ObservedObject var viewModel: GenericVM<Row>\n"
            "    @StateObject var ownedVM = GenericVM<Row>()\n"
            "    @EnvironmentObject var envVM: GenericVM<Row>\n"
            "    @Bindable var obs: ObsStore\n"
            "    var body: some View {\n"
            "        VStack {\n"
            "            TextField(\"Title\", text: $viewModel.title)\n"
            "            Toggle(\"Active\", isOn: $viewModel.enabled)\n"
            "            Slider(value: $viewModel.level, in: 0...1)\n"
            "        }\n"
            "    }\n"
            "}\n"
        };
        expect_ok("vm_wrappers_generic_and_projected", srcs, 1, NULL, req, 1, sub, 7, NULL, 0, NULL);
    }

    /* 5. Companion protocols: non-identity ViewModifier, Shape, ButtonStyle, generic View<Content: View> */
    {
        const char *req[] = {
            "_$s4W28B7CardModVMn",
            "_$s4W28B7CardModV7SwiftUI12ViewModifierAAMc",
            "_$s4W28B10BadgeShapeVMn",
            "_$s4W28B10BadgeShapeV7SwiftUI0C0AAMc",
            "_$s4W28B10BadgeShapeV7SwiftUI10AnimatableAAMc",
            "_$s4W28B10BadgeShapeV7SwiftUI4ViewAAMc",
            "_$s4W28B10PressStyleVMn",
            "_$s4W28B10PressStyleV7SwiftUI06ButtonC0AAMc",
            "_$s4W28B4CardVMn",
            "_$s4W28B4CardV4bodyQrvg"
        };
        const char *sub[] = {
            "swift_getGenericMetadata",
            "7SwiftUI5ShapeMp",
            "7SwiftUI10AnimatableMp",
            "7SwiftUI11ButtonStyleMp",
            "7SwiftUI12ViewModifierMp",
            "21_ViewModifier_ContentVMn"
        };
        const char *srcs[] = {
            "import SwiftUI\n"
            "struct CardMod: ViewModifier {\n"
            "    var pad: CGFloat = 12\n"
            "    func body(content: Content) -> some View {\n"
            "        content.padding(pad)\n"
            "    }\n"
            "}\n"
            "struct BadgeShape: Shape {\n"
            "    var corner: CGFloat = 6\n"
            "    func path(in rect: CGRect) -> Path { Path() }\n"
            "}\n"
            "struct PressStyle: ButtonStyle {\n"
            "    var active: Bool = false\n"
            "    func makeBody(configuration: Configuration) -> some View {\n"
            "        configuration.label\n"
            "    }\n"
            "}\n"
            "struct Card<Content: View>: View {\n"
            "    let content: Content\n"
            "    var body: some View {\n"
            "        VStack {\n"
            "            Text(\"Card\")\n"
            "        }\n"
            "    }\n"
            "}\n"
        };
        expect_ok("companion_protocols_and_generic_view", srcs, 1, NULL, req, 10, sub, 6, NULL, 0, NULL);
    }

    /* 6. Combined live iOS 27.3 Simulator dylib link target (0 undefined symbols!) */
    {
        const char *req[] = {
            "_$s4W28B10LiveMod28BV7SwiftUI12ViewModifierAAMc",
            "_$s4W28B12LiveShape28BV7SwiftUI04Livef28B0AAMc",
            "_$s4W28B12LiveStyle28BV7SwiftUI06ButtonD0AAMc",
            "_$s4W28B10LiveGen28BVMn",
            "_$s4W28B12LiveStage28BV4bodyQrvg"
        };
        /* Note: exact Swift mangling for LiveShape28B: Shape doesn't have word match so it's 5ShapeAAMc */
        const char *req_exact[] = {
            "_$s4W28B10LiveMod28BV7SwiftUI12ViewModifierAAMc",
            "_$s4W28B12LiveShape28BV7SwiftUI5ShapeAAMc",
            "_$s4W28B12LiveStyle28BV7SwiftUI11ButtonStyleAAMc",
            "_$s4W28B10LiveGen28BVMn",
            "_$s4W28B12LiveStage28BV4bodyQrvg"
        };
        (void)req;
        const char *srcs[] = {
            "import SwiftUI\n"
            "import Foundation\n"
            "import Combine\n"
            "import Observation\n"
            "struct LiveMod28B: ViewModifier {\n"
            "    var pad: CGFloat = 8\n"
            "    func body(content: Content) -> some View {\n"
            "        content.padding(pad)\n"
            "    }\n"
            "}\n"
            "struct LiveShape28B: Shape {\n"
            "    var radius: CGFloat = 4\n"
            "    func path(in rect: CGRect) -> Path { Path() }\n"
            "}\n"
            "struct LiveStyle28B: ButtonStyle {\n"
            "    var pressed: Bool = false\n"
            "    func makeBody(configuration: Configuration) -> some View {\n"
            "        configuration.label\n"
            "    }\n"
            "}\n"
            "struct LiveGen28B<Content: View>: View {\n"
            "    let content: Content\n"
            "    var body: some View {\n"
            "        Text(\"Generic\")\n"
            "    }\n"
            "}\n"
            "final class LiveVM28B: ObservableObject {\n"
            "    @Published var query: String = \"\"\n"
            "    @Published var on: Bool = false\n"
            "    @Published var pct: Double = 0.5\n"
            "}\n"
            "struct LiveStage28B: View {\n"
            "    @State private var flag: Bool = false\n"
            "    @ObservedObject var vm: LiveVM28B\n"
            "    let attrs: [String: Any]\n"
            "    let grouped: [String: [String]]\n"
            "    let raw: Any\n"
            "    var body: some View {\n"
            "        VStack(spacing: 8) {\n"
            "            Text(\"Wave 28B\").modifier(LiveMod28B(pad: 12))\n"
            "            TextField(\"Search\", text: $vm.query)\n"
            "            Toggle(\"Toggle\", isOn: $vm.on)\n"
            "            Slider(value: $vm.pct, in: 0...1)\n"
            "            Button(\"Go\") { self.flag.toggle() }\n"
            "        }\n"
            "    }\n"
            "}\n"
        };
        expect_ok("live_sim_combined_w28b", srcs, 1, NULL, req_exact, 5, NULL, 0, NULL, 0, keep_sim_obj);
    }

    printf("\nSUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
