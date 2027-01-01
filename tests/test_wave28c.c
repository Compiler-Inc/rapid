/*
 * test_wave28c.c — End-to-end verification for Wave-28C:
 *   1. Generic & recursive/indirect multi-payload enums (`indirect enum Expr<T>`,
 *      `indirect enum Node<T>` with mixed generic + recursive + empty case)
 *      with exact Swift 6.4.4 tagged HeapObject* layout, generic metadata
 *      descriptors, recursive destructors, and conditional Equatable / Hashable.
 *   2. Codable (Encodable + Decodable) synthesis on associated-value enums
 *      (empty, single unnamed `_0`, labeled tuples, Optionals, recursive
 *      indirect `Tree`), exact JSONEncoder/JSONDecoder parity + error unwind.
 *   3. CaseIterable (custom allCases getter) + Identifiable (Int & String ID) +
 *      Equatable + Hashable on general multi-payload & indirect enums.
 *   4. Verified live against Swift 6.4.4 (-Onone & -O) + leaks -atExit (0 bytes).
 */
#include "../src/codegen_abi.h"
#include "../src/codegen_enum.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { \
        g_pass++; \
        printf("  PASS: %s\n", (msg)); \
    } else { \
        g_fail++; \
        printf("  FAIL: %s (line %d)\n", (msg), __LINE__); \
    } \
} while (0)

static void write_file(const char *path, const char *txt) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    fwrite(txt, 1, strlen(txt), f);
    fclose(f);
}

static int run_capture(const char *cmd, char *out, size_t cap) {
    FILE *fp = popen(cmd, "r");
    if (!fp) return -1;
    size_t n = 0;
    while (n + 1 < cap) {
        size_t r = fread(out + n, 1, cap - 1 - n, fp);
        if (r == 0) break;
        n += r;
    }
    out[n] = 0;
    int st = pclose(fp);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static bool has_sym(const CgModule *mod, const char *name) {
    int idx = me_find_sym(&mod->me, name);
    return idx >= 0 && mod->me.syms[idx].sec_idx >= 0;
}

static void emit_ret_u64(CgModule *mod, const char *sym, uint64_t val) {
    cg_emit_align_text(mod);
    me_def_here(&mod->me, sym, mod->secs.text, true, false, false);
    me_emit_mov_imm64(&mod->me, mod->secs.text, 0, val);
    me_emit_u32(&mod->me, mod->secs.text, 0xD65F03C0u);
}

static void emit_badge_id_getter(CgModule *mod, const CgTupleEnumDesc *e, const char *sym) {
    /* Badge.id: Int — returns v for .num(v), count for .named(s), -1 for .pair, 0 for .none */
    MeBuilder *m = &mod->me;
    int t = mod->secs.text;
    cg_emit_align_text(mod);
    me_def_here(m, sym, t, true, false, false);
    /* Direct Badge size <= 24 -> passed in (x0, x1, x2) */
    me_emit_u32(m, t, me_sub_imm(31, 31, 48));
    me_emit_u32(m, t, 0xA9027BFDu); /* stp x29, x30, [sp, #32] */
    me_emit_u32(m, t, me_add_imm(29, 31, 32));
    me_emit_u32(m, t, me_str_x_imm(0, 31, 0));
    me_emit_u32(m, t, me_str_x_imm(1, 31, 8));
    me_emit_u32(m, t, me_str_x_imm(2, 31, 16));
    /* Load runtime tag via wug(sp) */
    me_emit_u32(m, t, me_add_imm(0, 31, 0));
    me_emit_bl(m, t, "_$s10Wave28CMod5BadgeOwug");
    /* rt_tag 0 = num, 1 = named, 2 = pair, 3 = none */
    me_emit_u32(m, t, 0x7100001Fu); /* cmp w0, #0 */
    size_t b_not0 = me_emit_bcond_ph(m, t, 0x1);
    me_emit_u32(m, t, me_ldr_x_imm(0, 31, 0));
    size_t d0 = me_emit_b_ph(m, t);
    me_patch_bcond(m, t, b_not0, m->secs[t].len);
    me_emit_u32(m, t, 0x7100041Fu); /* cmp w0, #1 */
    size_t b_not1 = me_emit_bcond_ph(m, t, 0x1);
    me_emit_u32(m, t, me_ldr_x_imm(0, 31, 0));
    me_emit_u32(m, t, me_ldr_x_imm(1, 31, 8));
    me_emit_bl(m, t, "_$sSS5countSivg");
    size_t d1 = me_emit_b_ph(m, t);
    me_patch_bcond(m, t, b_not1, m->secs[t].len);
    me_emit_u32(m, t, 0x7100081Fu); /* cmp w0, #2 */
    size_t b_not2 = me_emit_bcond_ph(m, t, 0x1);
    me_emit_mov_imm64(m, t, 0, (uint64_t)-1);
    size_t d2 = me_emit_b_ph(m, t);
    me_patch_bcond(m, t, b_not2, m->secs[t].len);
    me_emit_u32(m, t, me_movz_x(0, 0));
    size_t done = m->secs[t].len;
    me_patch_b(m, t, d0, done);
    me_patch_b(m, t, d1, done);
    me_patch_b(m, t, d2, done);
    me_emit_u32(m, t, 0xA9427BFDu);
    me_emit_u32(m, t, me_add_imm(31, 31, 48));
    me_emit_u32(m, t, 0xD65F03C0u);
    (void)e;
}

static void emit_route_id_getter(CgModule *mod, const CgTupleEnumDesc *e, const char *sym) {
    /* Route.id: String — returns "home", "profile", "settings" */
    MeBuilder *m = &mod->me;
    int t = mod->secs.text;
    cg_emit_align_text(mod);
    me_def_here(m, sym, t, true, false, false);
    me_emit_u32(m, t, me_sub_imm(31, 31, 48));
    me_emit_u32(m, t, 0xA9027BFDu);
    me_emit_u32(m, t, me_add_imm(29, 31, 32));
    me_emit_u32(m, t, me_str_x_imm(0, 31, 0));
    me_emit_u32(m, t, me_str_x_imm(1, 31, 8));
    me_emit_u32(m, t, me_str_x_imm(2, 31, 16));
    me_emit_u32(m, t, me_add_imm(0, 31, 0));
    me_emit_bl(m, t, "_$s10Wave28CMod5RouteOwug");
    /* rt_tag: 0 = profile, 1 = settings, 2 = home */
    me_emit_u32(m, t, 0x7100001Fu);
    size_t b_not0 = me_emit_bcond_ph(m, t, 0x1);
    cg_emit_load_string_lit(mod, "profile", 7);
    size_t d0 = me_emit_b_ph(m, t);
    me_patch_bcond(m, t, b_not0, m->secs[t].len);
    me_emit_u32(m, t, 0x7100041Fu);
    size_t b_not1 = me_emit_bcond_ph(m, t, 0x1);
    cg_emit_load_string_lit(mod, "settings", 8);
    size_t d1 = me_emit_b_ph(m, t);
    me_patch_bcond(m, t, b_not1, m->secs[t].len);
    cg_emit_load_string_lit(mod, "home", 4);
    size_t done = m->secs[t].len;
    me_patch_b(m, t, d0, done);
    me_patch_b(m, t, d1, done);
    me_emit_u32(m, t, 0xA9427BFDu);
    me_emit_u32(m, t, me_add_imm(31, 31, 48));
    me_emit_u32(m, t, 0xD65F03C0u);
    (void)e;
}

static void emit_badge_allcases_getter(CgModule *mod, const char *sym) {
    /* Badge.allCases: [Badge] = [.none, .num(0)] */
    MeBuilder *m = &mod->me;
    int t = mod->secs.text;
    cg_emit_align_text(mod);
    me_def_here(m, sym, t, true, false, false);
    me_emit_u32(m, t, me_sub_imm(31, 31, 48));
    me_emit_u32(m, t, 0xA9014FF4u); /* stp x20, x19, [sp, #16] */
    me_emit_u32(m, t, 0xA9027BFDu);
    me_emit_u32(m, t, me_add_imm(29, 31, 32));
    me_emit_u32(m, t, me_movz_x(0, 2));
    me_emit_adr_sym(m, t, 1, "_$s10Wave28CMod5BadgeOMf");
    me_emit_u32(m, t, me_add_imm(1, 1, 16));
    me_emit_bl(m, t, "_$ss27_allocateUninitializedArrayySayxG_BptBwlF");
    me_emit_u32(m, t, me_mov_x(19, 0)); /* array storage */
    me_emit_u32(m, t, me_mov_x(20, 1)); /* elem ptr */
    /* elem[0] = .none (rt_tag = 3) */
    me_emit_u32(m, t, me_str_x_imm(31, 20, 0));
    me_emit_u32(m, t, me_str_x_imm(31, 20, 8));
    me_emit_u32(m, t, me_str_x_imm(31, 20, 16));
    me_emit_u32(m, t, me_mov_x(0, 20));
    me_emit_u32(m, t, me_movz_w(1, 3));
    me_emit_bl(m, t, "_$s10Wave28CMod5BadgeOwui");
    /* elem[1] = .num(42) (rt_tag = 0) */
    me_emit_u32(m, t, me_add_imm(20, 20, 24));
    me_emit_u32(m, t, me_movz_x(8, 42));
    me_emit_u32(m, t, me_str_x_imm(8, 20, 0));
    me_emit_u32(m, t, me_str_x_imm(31, 20, 8));
    me_emit_u32(m, t, me_str_x_imm(31, 20, 16));
    me_emit_u32(m, t, me_mov_x(0, 20));
    me_emit_u32(m, t, me_movz_w(1, 0));
    me_emit_bl(m, t, "_$s10Wave28CMod5BadgeOwui");
    me_emit_u32(m, t, me_mov_x(0, 19));
    me_emit_u32(m, t, 0xA9427BFDu);
    me_emit_u32(m, t, 0xA9414FF4u);
    me_emit_u32(m, t, me_add_imm(31, 31, 48));
    me_emit_u32(m, t, 0xD65F03C0u);
}

static void emit_route_allcases_getter(CgModule *mod, const char *sym) {
    /* Route.allCases: [Route] = [.home, .settings(tab: 1)] */
    MeBuilder *m = &mod->me;
    int t = mod->secs.text;
    cg_emit_align_text(mod);
    me_def_here(m, sym, t, true, false, false);
    me_emit_u32(m, t, me_sub_imm(31, 31, 48));
    me_emit_u32(m, t, 0xA9014FF4u);
    me_emit_u32(m, t, 0xA9027BFDu);
    me_emit_u32(m, t, me_add_imm(29, 31, 32));
    me_emit_u32(m, t, me_movz_x(0, 2));
    me_emit_adr_sym(m, t, 1, "_$s10Wave28CMod5RouteOMf");
    me_emit_u32(m, t, me_add_imm(1, 1, 16));
    me_emit_bl(m, t, "_$ss27_allocateUninitializedArrayySayxG_BptBwlF");
    me_emit_u32(m, t, me_mov_x(19, 0));
    me_emit_u32(m, t, me_mov_x(20, 1));
    /* elem[0] = .home (rt_tag = 2), stride = 24 */
    me_emit_u32(m, t, me_str_x_imm(31, 20, 0));
    me_emit_u32(m, t, me_str_x_imm(31, 20, 8));
    me_emit_u32(m, t, me_str_x_imm(31, 20, 16));
    me_emit_u32(m, t, me_mov_x(0, 20));
    me_emit_u32(m, t, me_movz_w(1, 2));
    me_emit_bl(m, t, "_$s10Wave28CMod5RouteOwui");
    /* elem[1] = .settings(tab: 1) (rt_tag = 1) */
    me_emit_u32(m, t, me_add_imm(20, 20, 24));
    me_emit_u32(m, t, me_movz_x(8, 1));
    me_emit_u32(m, t, me_str_x_imm(8, 20, 0));
    me_emit_u32(m, t, me_str_x_imm(31, 20, 8));
    me_emit_u32(m, t, me_str_x_imm(31, 20, 16));
    me_emit_u32(m, t, me_mov_x(0, 20));
    me_emit_u32(m, t, me_movz_w(1, 1));
    me_emit_bl(m, t, "_$s10Wave28CMod5RouteOwui");
    me_emit_u32(m, t, me_mov_x(0, 19));
    me_emit_u32(m, t, 0xA9427BFDu);
    me_emit_u32(m, t, 0xA9414FF4u);
    me_emit_u32(m, t, me_add_imm(31, 31, 48));
    me_emit_u32(m, t, 0xD65F03C0u);
}

int main(void) {
    const char *work_dir = "/tmp/w28c_e2e";
    mkdir(work_dir, 0755);

    CgModule *mod = (CgModule *)calloc(1, sizeof(*mod));
    CgIndGenericEnumDesc *gd = (CgIndGenericEnumDesc *)calloc(1, sizeof(*gd));
    CgTupleEnumDesc *ed = (CgTupleEnumDesc *)calloc(1, sizeof(*ed));
    if (!mod || !gd || !ed) {
        free(mod); free(gd); free(ed);
        fprintf(stderr, "OOM\n");
        return 1;
    }
    cg_mod_init(mod, "Wave28CMod");

    printf("=== Wave-28C Unit & Codegen Checks ===\n");

    /* 1. Generic recursive indirect enum Expr<T> { case lit(T); case add(Expr<T>, Expr<T>); case neg(Expr<T>) } */
    memset(gd, 0, sizeof(*gd));
    gd->name = "Expr";
    gd->is_public = true;
    gd->is_indirect = true;
    gd->is_equatable = true;
    gd->is_hashable = true;
    gd->ncases = 3;
    gd->cases[0].name = "lit";
    gd->cases[0].nfields = 1;
    gd->cases[0].fields[0].ext_kind = CG_GEXT_GENERIC_PARAM;
    gd->cases[1].name = "add";
    gd->cases[1].nfields = 2;
    gd->cases[1].fields[0].ext_kind = CG_GEXT_SELF_ENUM;
    gd->cases[1].fields[1].ext_kind = CG_GEXT_SELF_ENUM;
    gd->cases[2].name = "neg";
    gd->cases[2].nfields = 1;
    gd->cases[2].fields[0].ext_kind = CG_GEXT_SELF_ENUM;

    cg_generic_enum_compute_layout(gd);
    CHECK(gd->size == 8 && gd->stride == 8 && gd->align == 8, "Expr<T> size=8 stride=8 align=8");
    CHECK(gd->tag_bits == 2 && gd->tag_shift == 62 && gd->xi_count == 125, "Expr<T> tag_bits=2 shift=62 xi=125");
    CHECK(cg_emit_ind_generic_enum(mod, gd), "emit generic indirect Expr<T>");
    CHECK(cg_emit_generic_enum_ctor(mod, gd, 0, "_$s10Wave28CMod7makeLityAA4ExprOyxGxlF"), "emit makeLit<T>");
    CHECK(cg_emit_generic_enum_ctor(mod, gd, 1, "_$s10Wave28CMod7makeAddyAA4ExprOyxGAE_AEtlF"), "emit makeAdd<T>");
    CHECK(cg_emit_generic_enum_ctor(mod, gd, 2, "_$s10Wave28CMod7makeNegyAA4ExprOyxGAElF"), "emit makeNeg<T>");
    CHECK(has_sym(mod, "_$s10Wave28CMod4ExprOMn"), "Expr<T> Mn defined");
    CHECK(has_sym(mod, "_$s10Wave28CMod4ExprOMa"), "Expr<T> Ma defined");
    CHECK(has_sym(mod, "_$s10Wave28CMod4ExprOMP"), "Expr<T> MP defined");
    CHECK(has_sym(mod, "_$s10Wave28CMod4ExprOMI"), "Expr<T> MI defined");
    CHECK(has_sym(mod, "_$s10Wave28CMod4ExprOyxGSQAASQRzlMc"), "Expr<T>: Equatable cond Mc");
    CHECK(has_sym(mod, "_$s10Wave28CMod4ExprOyxGSHAASHRzlMc"), "Expr<T>: Hashable cond Mc");

    /* 2. Mixed generic + recursive + empty: indirect enum Node<T> { case node(T, Node<T>, Node<T>); case empty } */
    memset(gd, 0, sizeof(*gd));
    gd->name = "Node";
    gd->is_public = true;
    gd->is_indirect = true;
    gd->is_equatable = true;
    gd->is_hashable = true;
    gd->ncases = 2;
    gd->cases[0].name = "node";
    gd->cases[0].nfields = 3;
    gd->cases[0].fields[0].ext_kind = CG_GEXT_GENERIC_PARAM;
    gd->cases[0].fields[1].ext_kind = CG_GEXT_SELF_ENUM;
    gd->cases[0].fields[2].ext_kind = CG_GEXT_SELF_ENUM;
    gd->cases[1].name = "empty";
    gd->cases[1].nfields = 0;
    CHECK(cg_emit_ind_generic_enum(mod, gd), "emit generic mixed indirect Node<T>");
    CHECK(cg_emit_generic_enum_ctor(mod, gd, 0, "_$s10Wave28CMod8makeNodeyAA0D0OyxGx_A2EtlF"), "emit makeNode<T>");
    CHECK(cg_emit_generic_enum_ctor(mod, gd, 1, "_$s10Wave28CMod9makeEmptyAA4NodeOyxGylF"), "emit makeEmpty<T>");

    /* 3. Associated-value Codable enum: Cmd */
    memset(ed, 0, sizeof(*ed));
    ed->name = "Cmd";
    ed->is_public = true;
    ed->is_equatable = true;
    ed->is_hashable = true;
    ed->ncases = 6;
    ed->cases[0].name = "quit"; ed->cases[0].nfields = 0;
    ed->cases[1].name = "move"; ed->cases[1].nfields = 1;
    ed->cases[1].fields[0].kind = CG_GFIELD_INT;
    ed->cases[2].name = "rename"; ed->cases[2].nfields = 2;
    ed->cases[2].fields[0].name = "from"; ed->cases[2].fields[0].kind = CG_GFIELD_STRING;
    ed->cases[2].fields[1].name = "to";   ed->cases[2].fields[1].kind = CG_GFIELD_STRING;
    ed->cases[3].name = "point"; ed->cases[3].nfields = 3;
    ed->cases[3].fields[0].name = "x";  ed->cases[3].fields[0].kind = CG_GFIELD_INT;
    ed->cases[3].fields[1].name = "y";  ed->cases[3].fields[1].kind = CG_GFIELD_DOUBLE;
    ed->cases[3].fields[2].name = "ok"; ed->cases[3].fields[2].kind = CG_GFIELD_BOOL;
    ed->cases[4].name = "note"; ed->cases[4].nfields = 1;
    ed->cases[4].fields[0].kind = CG_GFIELD_OPT_STRING;
    ed->cases[5].name = "optNum"; ed->cases[5].nfields = 1;
    ed->cases[5].fields[0].kind = CG_GFIELD_OPT_INT;
    CHECK(cg_emit_tuple_enum(mod, ed), "emit Cmd tuple enum");
    CHECK(cg_emit_enum_codable(mod, ed), "emit Cmd Codable (SE+Se)");
    CHECK(has_sym(mod, "_$s10Wave28CMod3CmdOSEAAMc"), "Cmd: Encodable Mc");
    CHECK(has_sym(mod, "_$s10Wave28CMod3CmdOSeAAMc"), "Cmd: Decodable Mc");

    /* 4. Recursive indirect Codable enum: Tree { case leaf(Int); case pair(Tree, Tree) } */
    memset(ed, 0, sizeof(*ed));
    ed->name = "Tree";
    ed->is_public = true;
    ed->is_indirect = true;
    ed->is_equatable = true;
    ed->is_hashable = true;
    ed->ncases = 2;
    ed->cases[0].name = "leaf"; ed->cases[0].nfields = 1;
    ed->cases[0].fields[0].kind = CG_GFIELD_INT;
    ed->cases[1].name = "pair"; ed->cases[1].nfields = 2;
    ed->cases[1].fields[0].ext_kind = CG_GEXT_SELF_ENUM;
    ed->cases[1].fields[1].ext_kind = CG_GEXT_SELF_ENUM;
    CHECK(cg_emit_tuple_enum(mod, ed), "emit Tree recursive indirect enum");
    CHECK(cg_emit_enum_codable(mod, ed), "emit Tree recursive Codable");
    CHECK(cg_emit_indirect_enum_ctor(mod, ed, 0, "_$s10Wave28CMod8treeLeafyAA4TreeOSiF"), "emit treeLeaf");
    CHECK(cg_emit_indirect_enum_ctor(mod, ed, 1, "_$s10Wave28CMod8treePairyAA4TreeOAD_ADtF"), "emit treePair");

    /* 5. General enum with CaseIterable + Identifiable(Int) + Equatable + Hashable:
     *    Badge { case num(Int); case named(String); indirect case pair(Badge, Badge); case none } */
    memset(ed, 0, sizeof(*ed));
    ed->name = "Badge";
    ed->is_public = true;
    ed->is_equatable = true;
    ed->is_hashable = true;
    ed->ncases = 4;
    ed->cases[0].name = "num"; ed->cases[0].nfields = 1;
    ed->cases[0].fields[0].kind = CG_GFIELD_INT;
    ed->cases[1].name = "named"; ed->cases[1].nfields = 1;
    ed->cases[1].fields[0].kind = CG_GFIELD_STRING;
    ed->cases[2].name = "pair"; ed->cases[2].nfields = 2;
    ed->cases[2].is_indirect = true;
    ed->cases[2].fields[0].ext_kind = CG_GEXT_SELF_ENUM;
    ed->cases[2].fields[1].ext_kind = CG_GEXT_SELF_ENUM;
    ed->cases[3].name = "none"; ed->cases[3].nfields = 0;
    CHECK(cg_emit_tuple_enum(mod, ed), "emit Badge multi-payload + indirect enum");
    emit_badge_id_getter(mod, ed, "_$s10Wave28CMod5BadgeO2idSivg");
    emit_badge_allcases_getter(mod, "_$s10Wave28CMod5BadgeO8allCasesSayACGvgZ");
    CHECK(cg_emit_enum_identifiable(mod, ed, "_$s10Wave28CMod5BadgeO2idSivg", CG_GFIELD_INT), "emit Badge Identifiable (Int)");
    CHECK(cg_emit_enum_case_iterable_custom(mod, ed, "_$s10Wave28CMod5BadgeO8allCasesSayACGvgZ"), "emit Badge CaseIterable");
    CHECK(has_sym(mod, "_$s10Wave28CMod5BadgeOs12IdentifiableAAMc"), "Badge: Identifiable Mc");
    CHECK(has_sym(mod, "_$s10Wave28CMod5BadgeOs12CaseIterableAAMc"), "Badge: CaseIterable Mc");
    emit_ret_u64(mod, "_$s10Wave28CMod9badgeMarkSiyF", 28);

    /* 6. General enum with CaseIterable + Identifiable(String) + Equatable + Hashable:
     *    Route { case home; case profile(String); case settings(tab: Int) } */
    memset(ed, 0, sizeof(*ed));
    ed->name = "Route";
    ed->is_public = true;
    ed->is_equatable = true;
    ed->is_hashable = true;
    ed->ncases = 3;
    ed->cases[0].name = "home"; ed->cases[0].nfields = 0;
    ed->cases[1].name = "profile"; ed->cases[1].nfields = 1;
    ed->cases[1].fields[0].kind = CG_GFIELD_STRING;
    ed->cases[2].name = "settings"; ed->cases[2].nfields = 1;
    ed->cases[2].fields[0].name = "tab"; ed->cases[2].fields[0].kind = CG_GFIELD_INT;
    CHECK(cg_emit_tuple_enum(mod, ed), "emit Route enum");
    emit_route_id_getter(mod, ed, "_$s10Wave28CMod5RouteO2idSSvg");
    emit_route_allcases_getter(mod, "_$s10Wave28CMod5RouteO8allCasesSayACGvgZ");
    CHECK(cg_emit_enum_identifiable(mod, ed, "_$s10Wave28CMod5RouteO2idSSvg", CG_GFIELD_STRING), "emit Route Identifiable (String)");
    CHECK(cg_emit_enum_case_iterable_custom(mod, ed, "_$s10Wave28CMod5RouteO8allCasesSayACGvgZ"), "emit Route CaseIterable");

    /* Write Wave28CMod.o */
    CHECK(cg_mod_write_obj(mod, "/tmp/w28c_e2e/Wave28CMod.o", CG_PLAT_MACOS), "write Wave28CMod.o");
    cg_mod_free(mod);
    free(mod);
    free(gd);
    free(ed);

    /* Swift interface matching emitted symbols */
    const char *iface =
        "public indirect enum Expr<T> {\n"
        "    case lit(T)\n"
        "    case add(Expr<T>, Expr<T>)\n"
        "    case neg(Expr<T>)\n"
        "}\n"
        "extension Expr: Equatable where T: Equatable {}\n"
        "extension Expr: Hashable where T: Hashable {}\n"
        "public func makeLit<T>(_ x: T) -> Expr<T> { .lit(x) }\n"
        "public func makeAdd<T>(_ a: Expr<T>, _ b: Expr<T>) -> Expr<T> { .add(a, b) }\n"
        "public func makeNeg<T>(_ a: Expr<T>) -> Expr<T> { .neg(a) }\n"
        "\n"
        "public indirect enum Node<T> {\n"
        "    case node(T, Node<T>, Node<T>)\n"
        "    case empty\n"
        "}\n"
        "extension Node: Equatable where T: Equatable {}\n"
        "extension Node: Hashable where T: Hashable {}\n"
        "public func makeNode<T>(_ v: T, _ l: Node<T>, _ r: Node<T>) -> Node<T> { .node(v, l, r) }\n"
        "public func makeEmpty<T>() -> Node<T> { .empty }\n"
        "\n"
        "public enum Cmd: Codable, Equatable, Hashable {\n"
        "    case quit\n"
        "    case move(Int)\n"
        "    case rename(from: String, to: String)\n"
        "    case point(x: Int, y: Double, ok: Bool)\n"
        "    case note(String?)\n"
        "    case optNum(Int?)\n"
        "}\n"
        "\n"
        "public indirect enum Tree: Codable, Equatable, Hashable {\n"
        "    case leaf(Int)\n"
        "    case pair(Tree, Tree)\n"
        "}\n"
        "public func treeLeaf(_ v: Int) -> Tree { .leaf(v) }\n"
        "public func treePair(_ a: Tree, _ b: Tree) -> Tree { .pair(a, b) }\n"
        "\n"
        "public enum Badge: Equatable, Hashable, Identifiable, CaseIterable {\n"
        "    case num(Int)\n"
        "    case named(String)\n"
        "    indirect case pair(Badge, Badge)\n"
        "    case none\n"
        "    public var id: Int { fatalError() }\n"
        "    public static var allCases: [Badge] { fatalError() }\n"
        "}\n"
        "public func badgeMark() -> Int { 28 }\n"
        "\n"
        "public enum Route: Equatable, Hashable, Identifiable, CaseIterable {\n"
        "    case home\n"
        "    case profile(String)\n"
        "    case settings(tab: Int)\n"
        "    public var id: String { fatalError() }\n"
        "    public static var allCases: [Route] { fatalError() }\n"
        "}\n";
    write_file("/tmp/w28c_e2e/iface.swift", iface);

    const char *caller =
        "import Foundation\n"
        "import Wave28CMod\n"
        "\n"
        "func check(_ cond: Bool, _ msg: String) {\n"
        "    if !cond { print(\"SWIFT_FAIL:\", msg); exit(1) }\n"
        "}\n"
        "@inline(never) func genEq<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }\n"
        "@inline(never) func genHash<T: Hashable>(_ a: T) -> Int { a.hashValue }\n"
        "@inline(never) func genRoundTrip<T: Codable & Equatable>(_ v: T) -> (String, T) {\n"
        "    let enc = JSONEncoder()\n"
        "    enc.outputFormatting = [.sortedKeys]\n"
        "    let data = try! enc.encode(v)\n"
        "    let json = String(data: data, encoding: .utf8)!\n"
        "    let dec = try! JSONDecoder().decode(T.self, from: data)\n"
        "    check(dec == v, \"roundtrip failed for \\(json)\")\n"
        "    return (json, dec)\n"
        "}\n"
        "@inline(never) func genIDs<T: CaseIterable & Identifiable>(_ t: T.Type) -> [T.ID] {\n"
        "    T.allCases.map { $0.id }\n"
        "}\n"
        "func evalExpr(_ e: Expr<Int>) -> Int {\n"
        "    switch e {\n"
        "    case .lit(let v): return v\n"
        "    case .add(let a, let b): return evalExpr(a) + evalExpr(b)\n"
        "    case .neg(let a): return -evalExpr(a)\n"
        "    }\n"
        "}\n"
        "func sumNode(_ n: Node<Int>) -> Int {\n"
        "    switch n {\n"
        "    case .empty: return 0\n"
        "    case .node(let v, let l, let r): return v + sumNode(l) + sumNode(r)\n"
        "    }\n"
        "}\n"
        "\n"
        "func runTests() {\n"
        "    // 1. Generic & recursive indirect Expr<T>\n"
        "    let e1 = makeAdd(makeLit(10), makeNeg(makeLit(3)))\n"
        "    let e2 = makeAdd(makeLit(10), makeNeg(makeLit(3)))\n"
        "    let e3 = makeAdd(makeLit(10), makeLit(3))\n"
        "    check(MemoryLayout<Expr<Int>>.size == 8 && MemoryLayout<Expr<String>>.size == 8, \"Expr layout\")\n"
        "    check(evalExpr(e1) == 7, \"evalExpr == 7\")\n"
        "    check(e1 == e2 && genEq(e1, e2) && e1 != e3, \"Expr<Int> Equatable\")\n"
        "    let eSet: Set<Expr<Int>> = [e1, e2, e3, makeLit(10)]\n"
        "    check(eSet.count == 3 && genHash(e1) == genHash(e2), \"Expr<Int> Hashable Set\")\n"
        "\n"
        "    let sLongA = String(repeating: \"expr-str-\", count: 4)\n"
        "    let sLongB = String(repeating: \"expr-str-\", count: 4)\n"
        "    let es1 = makeAdd(makeLit(sLongA), makeNeg(makeLit(\"tail\")))\n"
        "    let es2 = makeAdd(makeLit(sLongB), makeNeg(makeLit(\"tail\")))\n"
        "    let es3 = makeAdd(makeLit(sLongA), makeNeg(makeLit(\"diff\")))\n"
        "    check(es1 == es2 && genEq(es1, es2) && es1 != es3, \"Expr<String> Equatable\")\n"
        "    let esSet: Set<Expr<String>> = [es1, es2, es3]\n"
        "    check(esSet.count == 2, \"Expr<String> Hashable Set\")\n"
        "\n"
        "    // Nested Expr<Expr<Int>>\n"
        "    let ee1 = makeLit(e1)\n"
        "    let ee2 = makeLit(e2)\n"
        "    let ee3 = makeLit(e3)\n"
        "    check(ee1 == ee2 && ee1 != ee3, \"Expr<Expr<Int>> Equatable\")\n"
        "\n"
        "    // Mixed generic + recursive + empty Node<T>\n"
        "    let n1 = makeNode(5, makeNode(2, makeEmpty(), makeEmpty()), makeNode(3, makeEmpty(), makeEmpty()))\n"
        "    let n2 = makeNode(5, makeNode(2, makeEmpty(), makeEmpty()), makeNode(3, makeEmpty(), makeEmpty()))\n"
        "    let n3: Node<Int> = makeEmpty()\n"
        "    check(sumNode(n1) == 10, \"sumNode == 10\")\n"
        "    check(n1 == n2 && genEq(n1, n2) && n1 != n3 && n3 == makeEmpty(), \"Node<Int> Equatable\")\n"
        "    let nSet: Set<Node<Int>> = [n1, n2, n3, makeEmpty()]\n"
        "    check(nSet.count == 2, \"Node<Int> Set\")\n"
        "\n"
        "    // 2. Codable on associated-value enum Cmd\n"
        "    let fromS = String(repeating: \"alpha-\", count: 4)\n"
        "    let toS = String(repeating: \"beta-\", count: 4)\n"
        "    let (jq, _) = genRoundTrip(Cmd.quit)\n"
        "    check(jq == \"{\\\"quit\\\":{}}\", \"Cmd.quit json=\\(jq)\")\n"
        "    let (jm, _) = genRoundTrip(Cmd.move(42))\n"
        "    check(jm == \"{\\\"move\\\":{\\\"_0\\\":42}}\", \"Cmd.move json=\\(jm)\")\n"
        "    let (jr, _) = genRoundTrip(Cmd.rename(from: fromS, to: toS))\n"
        "    check(jr == \"{\\\"rename\\\":{\\\"from\\\":\\\"\\(fromS)\\\",\\\"to\\\":\\\"\\(toS)\\\"}}\", \"Cmd.rename json=\\(jr)\")\n"
        "    let (jp, _) = genRoundTrip(Cmd.point(x: 7, y: 2.5, ok: true))\n"
        "    check(jp == \"{\\\"point\\\":{\\\"ok\\\":true,\\\"x\\\":7,\\\"y\\\":2.5}}\", \"Cmd.point json=\\(jp)\")\n"
        "    let (jn1, _) = genRoundTrip(Cmd.note(fromS))\n"
        "    check(jn1 == \"{\\\"note\\\":{\\\"_0\\\":\\\"\\(fromS)\\\"}}\", \"Cmd.note some json=\\(jn1)\")\n"
        "    let (jn2, _) = genRoundTrip(Cmd.note(nil))\n"
        "    check(jn2 == \"{\\\"note\\\":{}}\", \"Cmd.note nil json=\\(jn2)\")\n"
        "    let (jo1, _) = genRoundTrip(Cmd.optNum(99))\n"
        "    check(jo1 == \"{\\\"optNum\\\":{\\\"_0\\\":99}}\", \"Cmd.optNum some json=\\(jo1)\")\n"
        "    let (jo2, _) = genRoundTrip(Cmd.optNum(nil))\n"
        "    check(jo2 == \"{\\\"optNum\\\":{}}\", \"Cmd.optNum nil json=\\(jo2)\")\n"
        "\n"
        "    // Invalid JSON throws DecodingError cleanly with zero leaks\n"
        "    for bad in [\"{}\", \"{\\\"unknown\\\":{}}\", \"{\\\"move\\\":{}}\", \"{\\\"quit\\\":{},\\\"move\\\":{\\\"_0\\\":1}}\"] {\n"
        "        var threw = false\n"
        "        do { _ = try JSONDecoder().decode(Cmd.self, from: bad.data(using: .utf8)!) } catch { threw = true }\n"
        "        check(threw, \"invalid JSON threw for \\(bad)\")\n"
        "    }\n"
        "\n"
        "    // Recursive indirect Codable Tree\n"
        "    let t1 = treePair(treeLeaf(1), treePair(treeLeaf(2), treeLeaf(3)))\n"
        "    let (jt, td) = genRoundTrip(t1)\n"
        "    check(jt == \"{\\\"pair\\\":{\\\"_0\\\":{\\\"leaf\\\":{\\\"_0\\\":1}},\\\"_1\\\":{\\\"pair\\\":{\\\"_0\\\":{\\\"leaf\\\":{\\\"_0\\\":2}},\\\"_1\\\":{\\\"leaf\\\":{\\\"_0\\\":3}}}}}}\" && td == t1, \"Tree json=\\(jt)\")\n"
        "\n"
        "    // 3. CaseIterable + Identifiable + Equatable + Hashable on general enums\n"
        "    let bIds = genIDs(Badge.self)\n"
        "    check(bIds == [0, 42] && badgeMark() == 28, \"Badge CaseIterable+Identifiable\")\n"
        "    let b1: Badge = .pair(.num(7), .named(fromS))\n"
        "    let b2: Badge = .pair(.num(7), .named(String(repeating: \"alpha-\", count: 4)))\n"
        "    let b3: Badge = .named(toS)\n"
        "    check(b1 == b2 && genEq(b1, b2) && b1 != b3 && b1.id == -1 && b3.id == toS.count, \"Badge Eq+ID\")\n"
        "    let bSet: Set<Badge> = [b1, b2, b3, .none]\n"
        "    check(bSet.count == 3, \"Badge Set\")\n"
        "\n"
        "    let rIds = genIDs(Route.self)\n"
        "    check(rIds == [\"home\", \"settings\"], \"Route CaseIterable+Identifiable(String)\")\n"
        "    let r1: Route = .profile(fromS)\n"
        "    let r2: Route = .profile(String(repeating: \"alpha-\", count: 4))\n"
        "    check(r1 == r2 && genEq(r1, r2) && r1.id == \"profile\" && Route.home.id == \"home\", \"Route Eq+ID\")\n"
        "\n"
        "    // 4. ARC stress loop (generic trees, Codable round-trips, indirect enums)\n"
        "    var acc = 0\n"
        "    for i in 0..<100 {\n"
        "        let s = \"stress-w28c-\\(i)-longer-than-15-bytes\"\n"
        "        var ex: Expr<String> = makeAdd(makeLit(s), makeNeg(makeLit(s)))\n"
        "        let ex2 = ex\n"
        "        ex = ex2\n"
        "        if ex == ex2 { acc += 1 }\n"
        "        let c = Cmd.rename(from: s, to: \"ok\")\n"
        "        let (_, cd) = genRoundTrip(c)\n"
        "        if cd == c { acc += 1 }\n"
        "        let bg: Badge = .pair(.num(i), .named(s))\n"
        "        let bg2 = bg\n"
        "        if bg == bg2 { acc += 1 }\n"
        "    }\n"
        "    check(acc == 300, \"ARC stress acc=\\(acc)\")\n"
        "    print(\"SWIFT_W28C_OK\")\n"
        "}\n"
        "runTests()\n";
    write_file("/tmp/w28c_e2e/caller.swift", caller);

    printf("=== Wave-28C Swift 6.4.4 Integration ===\n");
    char out[16384];
    char cmd[1024];
    const char *opt_flags = getenv("W28C_OPT");
    if (!opt_flags) opt_flags = "-Onone";

    snprintf(cmd, sizeof(cmd),
             "swiftc %s -parse-as-library -emit-module -module-name Wave28CMod "
             "-o /tmp/w28c_e2e/Wave28CMod.swiftmodule /tmp/w28c_e2e/iface.swift 2>&1", opt_flags);
    int rc = run_capture(cmd, out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "swiftc -emit-module Wave28CMod.swiftmodule");

    snprintf(cmd, sizeof(cmd),
             "swiftc %s -I /tmp/w28c_e2e -c /tmp/w28c_e2e/caller.swift "
             "-o /tmp/w28c_e2e/caller.o 2>&1", opt_flags);
    rc = run_capture(cmd, out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "swiftc -c caller.swift");

    rc = run_capture("swiftc -o /tmp/w28c_e2e/test_bin /tmp/w28c_e2e/caller.o "
                     "/tmp/w28c_e2e/Wave28CMod.o 2>&1", out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "link caller.o + Wave28CMod.o");

    rc = run_capture("perl -e 'alarm 10; exec @ARGV' /tmp/w28c_e2e/test_bin 2>&1", out, sizeof(out));
    if (rc != 0 || !strstr(out, "SWIFT_W28C_OK")) printf("%s\n", out);
    CHECK(rc == 0 && strstr(out, "SWIFT_W28C_OK") != NULL, "Swift runtime test_bin succeeded");

    rc = run_capture("perl -e 'alarm 60; exec @ARGV' leaks -atExit -- /tmp/w28c_e2e/test_bin 2>&1", out, sizeof(out));
    bool zero_leaks = (strstr(out, "0 leaks for 0 total leaked bytes") != NULL);
    if (rc != 0 || !zero_leaks) printf("%s\n", out);
    CHECK(rc == 0 && zero_leaks, "leaks -atExit: 0 leaks for 0 total leaked bytes");

    printf("\n=== test_wave28c (%s): %d passed, %d failed ===\n", opt_flags, g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
