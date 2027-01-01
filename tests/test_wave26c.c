/*
 * test_wave26c.c — End-to-end verification for Wave-26C:
 *   1. Labeled & unlabeled multi-element tuple + nested-struct enum payloads
 *      (exact Swift 6.4.4 layout, tag, spare-bits, tuple labels in MF/typeref,
 *      ARC copy/destroy/assign/take, Equatable, Hashable, self-assignment safety).
 *   2. Switch pattern matching: `where` guards (Int/Bool/String.isEmpty/hasPrefix),
 *      comma multi-case patterns (`case .a(let x), .b(let x):`), and nested
 *      Optional<Enum> patterns (`case .some(.loaded(let v)):`, `case .none:`),
 *      plus indirect enum payload matching.
 *   3. OptionSet struct conformance synthesis (`rawValue`, `init(rawValue:)`,
 *      `union`, `intersection`, `contains`, `insert`, `remove`, array literal,
 *      generic `<T: OptionSet>` & `<T: SetAlgebra>` & `<T: RawRepresentable>`
 *      dispatch across UInt8, UInt32, UInt64, Int).
 *   4. RawRepresentable (`SY`) conformance synthesis for `Int`, `String`,
 *      `UInt8`, `UInt16`, `UInt32`, `UInt64` raw enums (direct + generic `<T: RawRepresentable>`).
 *   5. Verified live against Apple swiftc 6.4.4 (-Onone & -O) + leaks -atExit (0 bytes).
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

static bool typeref_contains(const CgModule *mod, const char *needle) {
    const MeSec *sec = &mod->me.secs[mod->secs.typeref];
    size_t nlen = strlen(needle);
    if (sec->len < nlen) return false;
    for (size_t i = 0; i + nlen <= sec->len; i++) {
        if (memcmp(sec->data + i, needle, nlen) == 0) return true;
    }
    return false;
}

int main(void) {
    const char *work_dir = "/tmp/w26c_e2e";
    mkdir(work_dir, 0755);

    CgModule *mod = (CgModule *)calloc(1, sizeof(*mod));
    CgTupleEnumDesc *ed = (CgTupleEnumDesc *)calloc(1, sizeof(*ed));
    if (!mod || !ed) {
        free(mod);
        free(ed);
        fprintf(stderr, "OOM\n");
        return 1;
    }

    cg_mod_init(mod, "Wave26CMod");

    printf("=== Wave-26C Unit & Codegen Checks ===\n");

    /* 1. Nested value struct Meta { var id: Int; var label: String } */
    CgGenStructDesc sd;
    memset(&sd, 0, sizeof(sd));
    sd.name = "Meta";
    sd.is_public = true;
    sd.is_equatable = true;
    sd.is_hashable = true;
    sd.nfields = 2;
    sd.fields[0].name = "id";    sd.fields[0].kind = CG_GFIELD_INT;    sd.fields[0].is_var = true;
    sd.fields[1].name = "label"; sd.fields[1].kind = CG_GFIELD_STRING; sd.fields[1].is_var = true;
    CHECK(cg_emit_general_struct_metadata(mod, &sd), "emit Meta nested struct");
    /* Meta.init(id: Int, label: String) -> (x0, x1, x2) */
    cg_emit_align_text(mod);
    me_def_here(&mod->me, "_$s10Wave26CMod4MetaV2id5labelACSi_SStcfC", mod->secs.text, true, false, false);
    me_emit_u32(&mod->me, mod->secs.text, 0xD65F03C0u); /* ret */

    /* 2. Labeled & unlabeled multi-element tuple + nested struct enum:
     *    public enum Event: Equatable, Hashable {
     *        case point(x: Int, y: Int, ok: Bool)
     *        case msg(String, Meta)
     *        case triple(Int, String, Double)
     *        case empty
     *    }
     *    Swift 6.4.4 layout: size=41, stride=48, align=8, xi=252 (verified on Mini 1). */
    memset(ed, 0, sizeof(*ed));
    ed->name = "Event";
    ed->is_public = true;
    ed->is_equatable = true;
    ed->is_hashable = true;
    {
        CgTupleEnumCase *c = &ed->cases[ed->ncases++];
        memset(c, 0, sizeof(*c));
        c->name = "point";
        c->nfields = 3;
        c->fields[0].name = "x";  c->fields[0].kind = CG_GFIELD_INT;
        c->fields[1].name = "y";  c->fields[1].kind = CG_GFIELD_INT;
        c->fields[2].name = "ok"; c->fields[2].kind = CG_GFIELD_BOOL;

        c = &ed->cases[ed->ncases++];
        memset(c, 0, sizeof(*c));
        c->name = "msg";
        c->nfields = 2;
        c->fields[0].kind = CG_GFIELD_STRING;
        c->fields[1].kind = CG_GFIELD_VALUE;
        c->fields[1].size = 24;
        c->fields[1].align = 8;
        c->fields[1].is_pod = false;
        c->fields[1].meta_sym = "_$s10Wave26CMod4MetaVN";
        c->fields[1].mn_sym = "_$s10Wave26CMod4MetaVMn";
        c->fields[1].eq_sym = "_$s10Wave26CMod4MetaVSQAASQ2eeoiySbx_xtFZTW";
        c->fields[1].hash_mc_sym = "_$s10Wave26CMod4MetaVSHAAMc";

        c = &ed->cases[ed->ncases++];
        memset(c, 0, sizeof(*c));
        c->name = "triple";
        c->nfields = 3;
        c->fields[0].kind = CG_GFIELD_INT;
        c->fields[1].kind = CG_GFIELD_STRING;
        c->fields[2].kind = CG_GFIELD_DOUBLE;

        c = &ed->cases[ed->ncases++];
        memset(c, 0, sizeof(*c));
        c->name = "empty";
        c->nfields = 0;
    }
    cg_tuple_enum_compute_layout(ed);
    CHECK(ed->size == 41 && ed->stride == 48 && ed->align == 8, "Event layout 41B/48S/8A");
    CHECK(ed->xi_count == 252u && ed->tag_offset == 40u && ed->tag_bytes == 1u, "Event tag/xi matches swiftc (40/1B/xi=252)");
    CHECK(cg_emit_tuple_enum(mod, ed), "emit Event tuple+nested-struct enum");
    CHECK(typeref_contains(mod, "Si1x_Si1ySb2okt"), "Event typeref encodes labeled tuple Si1x_Si1ySb2okt");

    /* Switch over Event (non-optional, indirect >32B):
     *   case .point(let x, let y, _) where x > 10: return x + y + 100
     *   case .point(let x, let y, _): return x + y
     *   case .msg(_, let meta) where meta.id >= 5: ... (via bound field 1? id is at +16)
     *   case .triple(let n, let s, _) where s.hasPrefix("ok"): return n + 1000
     *   case .triple(let n, _, _): return n
     *   case .empty: return -1
     */
    {
        CgSwitchDesc sw;
        memset(&sw, 0, sizeof(sw));
        sw.enum_desc = ed;
        sw.scrutinee_is_optional = false;
        sw.returns_string = false;

        /* arm 0: .point(x, y, _) where x > 10 -> x + y + 100 */
        sw.arms[sw.narms].npatterns = 1;
        sw.arms[sw.narms].patterns[0] = (CgSwitchPattern){ CG_SW_PAT_CASE, 0, 0, 1 };
        sw.arms[sw.narms].guard_kind = CG_SW_GUARD_BIND_GT;
        sw.arms[sw.narms].guard_field_idx = 0;
        sw.arms[sw.narms].guard_imm = 10;
        sw.arms[sw.narms].action = CG_SW_ACT_RET_BIND_SUM_INT;
        sw.arms[sw.narms].imm_val = 100;
        sw.narms++;

        /* arm 1: .point(x, y, _) where ok == true -> x + y + 10 */
        sw.arms[sw.narms].npatterns = 1;
        sw.arms[sw.narms].patterns[0] = (CgSwitchPattern){ CG_SW_PAT_CASE, 0, 0, 1 };
        sw.arms[sw.narms].guard_kind = CG_SW_GUARD_BIND_EQ;
        sw.arms[sw.narms].guard_field_idx = 2;
        sw.arms[sw.narms].guard_imm = 1;
        sw.arms[sw.narms].action = CG_SW_ACT_RET_BIND_SUM_INT;
        sw.arms[sw.narms].imm_val = 10;
        sw.narms++;

        /* arm 2: .point(x, y, _) -> x + y */
        sw.arms[sw.narms].npatterns = 1;
        sw.arms[sw.narms].patterns[0] = (CgSwitchPattern){ CG_SW_PAT_CASE, 0, 0, 1 };
        sw.arms[sw.narms].guard_kind = CG_SW_GUARD_NONE;
        sw.arms[sw.narms].guard_field_idx = -1;
        sw.arms[sw.narms].action = CG_SW_ACT_RET_BIND_SUM_INT;
        sw.arms[sw.narms].imm_val = 0;
        sw.narms++;

        /* arm 3: .triple(n, s, _) where s.hasPrefix("ok") -> n + 1000 */
        sw.arms[sw.narms].npatterns = 1;
        sw.arms[sw.narms].patterns[0] = (CgSwitchPattern){ CG_SW_PAT_CASE, 2, 0, -1 };
        sw.arms[sw.narms].guard_kind = CG_SW_GUARD_STR_PREFIX;
        sw.arms[sw.narms].guard_field_idx = 1;
        sw.arms[sw.narms].guard_str = "ok";
        sw.arms[sw.narms].action = CG_SW_ACT_RET_BIND_INT;
        sw.arms[sw.narms].imm_val = 1000;
        sw.narms++;

        /* arm 4: .msg(s, _), .triple(_, s, _) where !s.isEmpty -> 500 */
        sw.arms[sw.narms].npatterns = 2;
        sw.arms[sw.narms].patterns[0] = (CgSwitchPattern){ CG_SW_PAT_CASE, 1, 0, -1 };
        sw.arms[sw.narms].patterns[1] = (CgSwitchPattern){ CG_SW_PAT_CASE, 2, 1, -1 };
        sw.arms[sw.narms].guard_kind = CG_SW_GUARD_STR_NONEMPTY;
        sw.arms[sw.narms].guard_field_idx = -1;
        sw.arms[sw.narms].action = CG_SW_ACT_RET_IMM;
        sw.arms[sw.narms].imm_val = 500;
        sw.narms++;

        /* arm 5: .msg, .triple -> 7 */
        sw.arms[sw.narms].npatterns = 2;
        sw.arms[sw.narms].patterns[0] = (CgSwitchPattern){ CG_SW_PAT_CASE, 1, -1, -1 };
        sw.arms[sw.narms].patterns[1] = (CgSwitchPattern){ CG_SW_PAT_CASE, 2, -1, -1 };
        sw.arms[sw.narms].guard_kind = CG_SW_GUARD_NONE;
        sw.arms[sw.narms].action = CG_SW_ACT_RET_IMM;
        sw.arms[sw.narms].imm_val = 7;
        sw.narms++;

        /* arm 6: .empty -> -1 */
        sw.arms[sw.narms].npatterns = 1;
        sw.arms[sw.narms].patterns[0] = (CgSwitchPattern){ CG_SW_PAT_CASE, 3, -1, -1 };
        sw.arms[sw.narms].guard_kind = CG_SW_GUARD_NONE;
        sw.arms[sw.narms].action = CG_SW_ACT_RET_IMM;
        sw.arms[sw.narms].imm_val = -1;
        sw.narms++;

        CHECK(cg_emit_enum_switch(mod, "_$s10Wave26CMod10scoreEventySiAA0D0OF", &sw),
              "emit Event switch (where/comma/hasPrefix/isEmpty)");
    }

    /* 3. Spare-bit Bool multi-payload enum:
     *    public enum Flags: Equatable, Hashable { case a(Bool); case b(Bool); case c(Bool) }
     *    1B/1A, spare_mask={0xFE}, tag_bits=2, top_mask={0xC0}, xi_count=125. */
    memset(ed, 0, sizeof(*ed));
    ed->name = "TriBool";
    ed->is_public = true;
    ed->is_equatable = true;
    ed->is_hashable = true;
    for (int i = 0; i < 3; i++) {
        static const char *names[3] = { "a", "b", "c" };
        CgTupleEnumCase *c = &ed->cases[ed->ncases++];
        memset(c, 0, sizeof(*c));
        c->name = names[i];
        c->nfields = 1;
        c->fields[0].kind = CG_GFIELD_BOOL;
    }
    cg_tuple_enum_compute_layout(ed);
    CHECK(ed->size == 1 && ed->uses_spare_bits && ed->tag_bits == 2 && ed->xi_count == 125u,
          "TriBool spare-bit layout 1B/2-bit-tag/xi=125");
    CHECK(cg_emit_tuple_enum(mod, ed), "emit TriBool spare-bit enum");

    /* 4. Optional<LoadState> nested pattern matching (String payload, ARC-balanced return):
     *    public enum LoadState: Equatable, Hashable {
     *        case loaded(Int, String)
     *        case cached(Int, String)
     *        case idle
     *    }
     *    size=25, stride=32, align=8, tag at +24, xi=253. */
    memset(ed, 0, sizeof(*ed));
    ed->name = "LoadState";
    ed->is_public = true;
    ed->is_equatable = true;
    ed->is_hashable = true;
    {
        CgTupleEnumCase *c = &ed->cases[ed->ncases++];
        memset(c, 0, sizeof(*c));
        c->name = "loaded";
        c->nfields = 2;
        c->fields[0].name = "code"; c->fields[0].kind = CG_GFIELD_INT;
        c->fields[1].name = "body"; c->fields[1].kind = CG_GFIELD_STRING;

        c = &ed->cases[ed->ncases++];
        memset(c, 0, sizeof(*c));
        c->name = "cached";
        c->nfields = 2;
        c->fields[0].name = "code"; c->fields[0].kind = CG_GFIELD_INT;
        c->fields[1].name = "body"; c->fields[1].kind = CG_GFIELD_STRING;

        c = &ed->cases[ed->ncases++];
        memset(c, 0, sizeof(*c));
        c->name = "idle";
        c->nfields = 0;
    }
    cg_tuple_enum_compute_layout(ed);
    CHECK(ed->size == 25 && ed->stride == 32 && ed->xi_count == 253u, "LoadState layout 25B/32S/xi=253");
    CHECK(cg_emit_tuple_enum(mod, ed), "emit LoadState enum");

    /* matchOptState(_ s: LoadState?) -> Int */
    {
        CgSwitchDesc sw;
        memset(&sw, 0, sizeof(sw));
        sw.enum_desc = ed;
        sw.scrutinee_is_optional = true;
        sw.returns_string = false;

        /* case .some(.loaded(let v, _)) where v >= 200: return v */
        sw.arms[sw.narms].npatterns = 1;
        sw.arms[sw.narms].patterns[0] = (CgSwitchPattern){ CG_SW_PAT_OPT_SOME_CASE, 0, 0, -1 };
        sw.arms[sw.narms].guard_kind = CG_SW_GUARD_BIND_GE;
        sw.arms[sw.narms].guard_field_idx = 0;
        sw.arms[sw.narms].guard_imm = 200;
        sw.arms[sw.narms].action = CG_SW_ACT_RET_BIND_INT;
        sw.narms++;

        /* case .some(.loaded(let v, _)), .some(.cached(let v, _)) where v > 0: return v + 10 */
        sw.arms[sw.narms].npatterns = 2;
        sw.arms[sw.narms].patterns[0] = (CgSwitchPattern){ CG_SW_PAT_OPT_SOME_CASE, 0, 0, -1 };
        sw.arms[sw.narms].patterns[1] = (CgSwitchPattern){ CG_SW_PAT_OPT_SOME_CASE, 1, 0, -1 };
        sw.arms[sw.narms].guard_kind = CG_SW_GUARD_BIND_GT;
        sw.arms[sw.narms].guard_field_idx = 0;
        sw.arms[sw.narms].guard_imm = 0;
        sw.arms[sw.narms].action = CG_SW_ACT_RET_BIND_INT;
        sw.arms[sw.narms].imm_val = 10;
        sw.narms++;

        /* case .some(.idle): return -1 */
        sw.arms[sw.narms].npatterns = 1;
        sw.arms[sw.narms].patterns[0] = (CgSwitchPattern){ CG_SW_PAT_OPT_SOME_CASE, 2, -1, -1 };
        sw.arms[sw.narms].action = CG_SW_ACT_RET_IMM;
        sw.arms[sw.narms].imm_val = -1;
        sw.narms++;

        /* case .none: return -99 */
        sw.arms[sw.narms].npatterns = 1;
        sw.arms[sw.narms].patterns[0] = (CgSwitchPattern){ CG_SW_PAT_OPT_NONE, -1, -1, -1 };
        sw.arms[sw.narms].action = CG_SW_ACT_RET_IMM;
        sw.arms[sw.narms].imm_val = -99;
        sw.narms++;

        /* default: return -2 */
        sw.arms[sw.narms].npatterns = 1;
        sw.arms[sw.narms].patterns[0] = (CgSwitchPattern){ CG_SW_PAT_WILDCARD, -1, -1, -1 };
        sw.arms[sw.narms].action = CG_SW_ACT_RET_IMM;
        sw.arms[sw.narms].imm_val = -2;
        sw.narms++;

        CHECK(cg_emit_enum_switch(mod, "_$s10Wave26CMod13matchOptStateySiAA04LoadE0OSgF", &sw),
              "emit matchOptState (nested Optional<Enum> + comma + where)");
    }

    /* extractOptBody(_ s: LoadState?) -> String (ARC retain test) */
    {
        CgSwitchDesc sw;
        memset(&sw, 0, sizeof(sw));
        sw.enum_desc = ed;
        sw.scrutinee_is_optional = true;
        sw.returns_string = true;

        /* case .some(.loaded(_, let s)), .some(.cached(_, let s)) where !s.isEmpty: return s */
        sw.arms[sw.narms].npatterns = 2;
        sw.arms[sw.narms].patterns[0] = (CgSwitchPattern){ CG_SW_PAT_OPT_SOME_CASE, 0, 1, -1 };
        sw.arms[sw.narms].patterns[1] = (CgSwitchPattern){ CG_SW_PAT_OPT_SOME_CASE, 1, 1, -1 };
        sw.arms[sw.narms].guard_kind = CG_SW_GUARD_STR_NONEMPTY;
        sw.arms[sw.narms].guard_field_idx = 1;
        sw.arms[sw.narms].action = CG_SW_ACT_RET_BIND_STR;
        sw.narms++;

        /* case .some(.idle): return "idle" */
        sw.arms[sw.narms].npatterns = 1;
        sw.arms[sw.narms].patterns[0] = (CgSwitchPattern){ CG_SW_PAT_OPT_SOME_CASE, 2, -1, -1 };
        sw.arms[sw.narms].action = CG_SW_ACT_RET_BIND_STR;
        sw.arms[sw.narms].guard_str = "idle";
        sw.narms++;

        /* case .none: return "none" */
        sw.arms[sw.narms].npatterns = 1;
        sw.arms[sw.narms].patterns[0] = (CgSwitchPattern){ CG_SW_PAT_OPT_NONE, -1, -1, -1 };
        sw.arms[sw.narms].action = CG_SW_ACT_RET_BIND_STR;
        sw.arms[sw.narms].guard_str = "none";
        sw.narms++;

        /* default: return "empty" */
        sw.arms[sw.narms].npatterns = 1;
        sw.arms[sw.narms].patterns[0] = (CgSwitchPattern){ CG_SW_PAT_WILDCARD, -1, -1, -1 };
        sw.arms[sw.narms].action = CG_SW_ACT_RET_BIND_STR;
        sw.arms[sw.narms].guard_str = "empty";
        sw.narms++;

        CHECK(cg_emit_enum_switch(mod, "_$s10Wave26CMod14extractOptBodyySSAA9LoadStateOSgF", &sw),
              "emit extractOptBody (ARC-retained String return)");
    }

    /* 5. OptionSet structs: Perms (UInt32), ByteFlags (UInt8), Mask64 (UInt64), IntOpts (Int) */
    {
        CgOptionSetDesc os;
        memset(&os, 0, sizeof(os));
        os.name = "Perms";
        os.raw_kind = CG_RAW_UINT32;
        os.is_public = true;
        os.is_equatable = true;
        os.is_hashable = true;
        os.nmembers = 3;
        os.members[0] = (CgOptionSetMember){ "read",  1u << 0 };
        os.members[1] = (CgOptionSetMember){ "write", 1u << 1 };
        os.members[2] = (CgOptionSetMember){ "exec",  1u << 2 };
        CHECK(cg_emit_option_set(mod, &os), "emit Perms OptionSet (UInt32)");
        CHECK(has_sym(mod, "_$s10Wave26CMod5PermsVs9OptionSetAAMc"), "Perms s9OptionSetAAMc emitted");
        CHECK(has_sym(mod, "_$s10Wave26CMod5PermsVSYAAMc"), "Perms SYAAMc emitted");
        CHECK(has_sym(mod, "_$s10Wave26CMod5PermsVs10SetAlgebraAAMc"), "Perms s10SetAlgebraAAMc emitted");

        memset(&os, 0, sizeof(os));
        os.name = "ByteFlags";
        os.raw_kind = CG_RAW_UINT8;
        os.is_public = true;
        os.is_equatable = true;
        os.is_hashable = true;
        os.nmembers = 2;
        os.members[0] = (CgOptionSetMember){ "lo", 0x01 };
        os.members[1] = (CgOptionSetMember){ "hi", 0x80 };
        CHECK(cg_emit_option_set(mod, &os), "emit ByteFlags OptionSet (UInt8)");

        memset(&os, 0, sizeof(os));
        os.name = "Mask64";
        os.raw_kind = CG_RAW_UINT64;
        os.is_public = true;
        os.is_equatable = true;
        os.is_hashable = true;
        os.nmembers = 2;
        os.members[0] = (CgOptionSetMember){ "bit0",  1ULL };
        os.members[1] = (CgOptionSetMember){ "bit63", 1ULL << 63 };
        CHECK(cg_emit_option_set(mod, &os), "emit Mask64 OptionSet (UInt64)");

        memset(&os, 0, sizeof(os));
        os.name = "IntOpts";
        os.raw_kind = CG_RAW_INT;
        os.is_public = true;
        os.is_equatable = true;
        os.is_hashable = true;
        os.nmembers = 2;
        os.members[0] = (CgOptionSetMember){ "alpha", 1 };
        os.members[1] = (CgOptionSetMember){ "beta",  2 };
        CHECK(cg_emit_option_set(mod, &os), "emit IntOpts OptionSet (Int)");
    }

    /* 6. RawRepresentable enums: Int, String, UInt8, UInt16, UInt32, UInt64 */
    {
        CgRawEnumDesc re;

        memset(&re, 0, sizeof(re));
        re.name = "IntCode"; re.raw_kind = CG_RAW_INT;
        re.is_public = true; re.is_equatable = true; re.is_hashable = true; re.is_comparable = true;
        re.ncases = 3;
        re.case_names[0] = "ok";        re.int_raw_values[0] = 0;
        re.case_names[1] = "notFound";  re.int_raw_values[1] = 404;
        re.case_names[2] = "serverErr"; re.int_raw_values[2] = 500;
        CHECK(cg_emit_raw_enum_representable(mod, &re), "emit IntCode RawRepresentable (Int)");
        CHECK(has_sym(mod, "_$s10Wave26CMod7IntCodeOSYAAMc"), "IntCode SYAAMc emitted");

        memset(&re, 0, sizeof(re));
        re.name = "StrCode"; re.raw_kind = CG_RAW_STRING;
        re.is_public = true; re.is_equatable = true; re.is_hashable = true; re.is_comparable = true;
        re.ncases = 3;
        re.case_names[0] = "red";   re.str_raw_values[0] = "crimson-red-value";
        re.case_names[1] = "green"; re.str_raw_values[1] = "green";
        re.case_names[2] = "blue";  re.str_raw_values[2] = "blue";
        CHECK(cg_emit_raw_enum_representable(mod, &re), "emit StrCode RawRepresentable (String)");
        CHECK(has_sym(mod, "_$s10Wave26CMod7StrCodeOSYAAMc"), "StrCode SYAAMc emitted");

        memset(&re, 0, sizeof(re));
        re.name = "U8Code"; re.raw_kind = CG_RAW_UINT8;
        re.is_public = true; re.is_equatable = true; re.is_hashable = true;
        re.ncases = 3;
        re.case_names[0] = "zero"; re.uint_raw_values[0] = 0;
        re.case_names[1] = "mid";  re.uint_raw_values[1] = 128;
        re.case_names[2] = "max";  re.uint_raw_values[2] = 255;
        CHECK(cg_emit_raw_enum_representable(mod, &re), "emit U8Code RawRepresentable (UInt8)");

        memset(&re, 0, sizeof(re));
        re.name = "U16Code"; re.raw_kind = CG_RAW_UINT16;
        re.is_public = true; re.is_equatable = true; re.is_hashable = true;
        re.ncases = 2;
        re.case_names[0] = "a"; re.uint_raw_values[0] = 1000;
        re.case_names[1] = "b"; re.uint_raw_values[1] = 65535;
        CHECK(cg_emit_raw_enum_representable(mod, &re), "emit U16Code RawRepresentable (UInt16)");

        memset(&re, 0, sizeof(re));
        re.name = "U32Code"; re.raw_kind = CG_RAW_UINT32;
        re.is_public = true; re.is_equatable = true; re.is_hashable = true;
        re.ncases = 2;
        re.case_names[0] = "lo"; re.uint_raw_values[0] = 7;
        re.case_names[1] = "hi"; re.uint_raw_values[1] = 0xDEADBEEFu;
        CHECK(cg_emit_raw_enum_representable(mod, &re), "emit U32Code RawRepresentable (UInt32)");

        memset(&re, 0, sizeof(re));
        re.name = "U64Code"; re.raw_kind = CG_RAW_UINT64;
        re.is_public = true; re.is_equatable = true; re.is_hashable = true;
        re.ncases = 2;
        re.case_names[0] = "lo"; re.uint_raw_values[0] = 0;
        re.case_names[1] = "hi"; re.uint_raw_values[1] = 0xFFFFFFFFFFFFFFFFULL;
        CHECK(cg_emit_raw_enum_representable(mod, &re), "emit U64Code RawRepresentable (UInt64)");
    }

    const char *obj_path = "/tmp/w26c_e2e/Wave26CMod.o";
    CHECK(cg_mod_write_obj(mod, obj_path, CG_PLAT_MACOS), "write Wave26CMod.o");

    free(ed);
    cg_mod_free(mod);
    free(mod);

    const char *iface =
        "public struct Meta: Equatable, Hashable {\n"
        "    public var id: Int\n"
        "    public var label: String\n"
        "    public init(id: Int, label: String) { self.id = id; self.label = label }\n"
        "}\n"
        "public enum Event: Equatable, Hashable {\n"
        "    case point(x: Int, y: Int, ok: Bool)\n"
        "    case msg(String, Meta)\n"
        "    case triple(Int, String, Double)\n"
        "    case empty\n"
        "}\n"
        "public enum TriBool: Equatable, Hashable {\n"
        "    case a(Bool)\n"
        "    case b(Bool)\n"
        "    case c(Bool)\n"
        "}\n"
        "public enum LoadState: Equatable, Hashable {\n"
        "    case loaded(code: Int, body: String)\n"
        "    case cached(code: Int, body: String)\n"
        "    case idle\n"
        "}\n"
        "public func scoreEvent(_ e: Event) -> Int { fatalError() }\n"
        "public func matchOptState(_ s: LoadState?) -> Int { fatalError() }\n"
        "public func extractOptBody(_ s: LoadState?) -> String { fatalError() }\n"
        "public struct Perms: OptionSet, Equatable, Hashable {\n"
        "    public let rawValue: UInt32\n"
        "    public init(rawValue: UInt32) { self.rawValue = rawValue }\n"
        "    public static let read  = Perms(rawValue: 1 << 0)\n"
        "    public static let write = Perms(rawValue: 1 << 1)\n"
        "    public static let exec  = Perms(rawValue: 1 << 2)\n"
        "}\n"
        "public struct ByteFlags: OptionSet, Equatable, Hashable {\n"
        "    public let rawValue: UInt8\n"
        "    public init(rawValue: UInt8) { self.rawValue = rawValue }\n"
        "    public static let lo = ByteFlags(rawValue: 0x01)\n"
        "    public static let hi = ByteFlags(rawValue: 0x80)\n"
        "}\n"
        "public struct Mask64: OptionSet, Equatable, Hashable {\n"
        "    public let rawValue: UInt64\n"
        "    public init(rawValue: UInt64) { self.rawValue = rawValue }\n"
        "    public static let bit0  = Mask64(rawValue: 1)\n"
        "    public static let bit63 = Mask64(rawValue: 1 << 63)\n"
        "}\n"
        "public struct IntOpts: OptionSet, Equatable, Hashable {\n"
        "    public let rawValue: Int\n"
        "    public init(rawValue: Int) { self.rawValue = rawValue }\n"
        "    public static let alpha = IntOpts(rawValue: 1)\n"
        "    public static let beta  = IntOpts(rawValue: 2)\n"
        "}\n"
        "public enum IntCode: Int, Comparable {\n"
        "    case ok = 0\n"
        "    case notFound = 404\n"
        "    case serverErr = 500\n"
        "    public static func < (lhs: IntCode, rhs: IntCode) -> Bool { fatalError() }\n"
        "}\n"
        "public enum StrCode: String, Comparable {\n"
        "    case red = \"crimson-red-value\"\n"
        "    case green = \"green\"\n"
        "    case blue = \"blue\"\n"
        "    public static func < (lhs: StrCode, rhs: StrCode) -> Bool { fatalError() }\n"
        "}\n"
        "public enum U8Code: UInt8 { case zero = 0; case mid = 128; case max = 255 }\n"
        "public enum U16Code: UInt16 { case a = 1000; case b = 65535 }\n"
        "public enum U32Code: UInt32 { case lo = 7; case hi = 0xDEADBEEF }\n"
        "public enum U64Code: UInt64 { case lo = 0; case hi = 0xFFFFFFFFFFFFFFFF }\n";
    write_file("/tmp/w26c_e2e/iface.swift", iface);

    const char *caller =
        "import Wave26CMod\n"
        "\n"
        "func check(_ cond: Bool, _ msg: String) {\n"
        "    if !cond { print(\"SWIFT_FAIL: \\(msg)\"); fatalError(msg) }\n"
        "}\n"
        "func genEq<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }\n"
        "func genRawRoundTrip<T: RawRepresentable>(_ v: T) -> T? { T(rawValue: v.rawValue) }\n"
        "func genRawInit<T: RawRepresentable>(_ r: T.RawValue) -> T? { T(rawValue: r) }\n"
        "func genOptionOps<T: OptionSet>(_ a: T, _ b: T) -> (T, T, Bool, Bool, T?) where T.Element == T {\n"
        "    let u = a.union(b)\n"
        "    let i = u.intersection(b)\n"
        "    var m = u\n"
        "    let (ins, _) = m.insert(a)\n"
        "    let rem = m.remove(b)\n"
        "    return (u, i, u.contains(a), ins, rem)\n"
        "}\n"
        "\n"
        "func runTests() {\n"
        "    // 1. Labeled/unlabeled tuple + nested struct enum payloads\n"
        "    let long1 = String(repeating: \"payload-\", count: 5)\n"
        "    let long2 = String(repeating: \"payload-\", count: 5)\n"
        "    let ePt1: Event = .point(x: 15, y: 20, ok: true)\n"
        "    let ePt2: Event = .point(x: 15, y: 20, ok: true)\n"
        "    let ePt3: Event = .point(x: 3, y: 4, ok: true)\n"
        "    let ePt4: Event = .point(x: 3, y: 4, ok: false)\n"
        "    let eMsg1: Event = .msg(long1, Meta(id: 7, label: long1))\n"
        "    let eMsg2: Event = .msg(long2, Meta(id: 7, label: long2))\n"
        "    let eMsg3: Event = .msg(long1, Meta(id: 8, label: long1))\n"
        "    let eTri1: Event = .triple(5, \"ok-go\", 1.5)\n"
        "    let eTri2: Event = .triple(5, \"ok-go\", 1.5)\n"
        "    let eTri3: Event = .triple(5, \"no\", 1.5)\n"
        "    let eTriEmpty: Event = .triple(5, \"\", 2.5)\n"
        "    check(ePt1 == ePt2 && genEq(ePt1, ePt2), \"Event labeled tuple ==\")\n"
        "    check(ePt3 != ePt4, \"Event labeled tuple Bool !=\")\n"
        "    check(eMsg1 == eMsg2 && eMsg1 != eMsg3, \"Event nested struct ==/!=\")\n"
        "    check(eTri1 == eTri2 && eTri1 != eTri3 && eTri1 != .empty, \"Event triple ==/!=\")\n"
        "    let eSet: Set<Event> = [ePt1, ePt2, ePt3, eMsg1, eMsg2, eTri1, eTri2, .empty]\n"
        "    check(eSet.count == 5, \"Event Set count=\\(eSet.count)\")\n"
        "\n"
        "    // 2. Spare-bit TriBool\n"
        "    let tb: [TriBool] = [.a(false), .a(true), .b(false), .b(true), .c(false), .c(true)]\n"
        "    let tbSet = Set(tb)\n"
        "    check(tbSet.count == 6 && tb[0] != tb[2] && tb[1] == .a(true), \"TriBool spare-bit Set/==\")\n"
        "\n"
        "    // 3. Switch pattern matching: where, comma multi-case, hasPrefix, isEmpty, nested Optional<Enum>\n"
        "    check(scoreEvent(ePt1) == 135, \"scoreEvent point x>10 == \\(scoreEvent(ePt1))\")\n"
        "    check(scoreEvent(ePt3) == 17, \"scoreEvent point ok==true == \\(scoreEvent(ePt3))\")\n"
        "    check(scoreEvent(ePt4) == 7, \"scoreEvent point fallback == \\(scoreEvent(ePt4))\")\n"
        "    check(scoreEvent(eTri1) == 1005, \"scoreEvent triple hasPrefix ok\")\n"
        "    check(scoreEvent(eTri3) == 500, \"scoreEvent triple nonEmpty comma\")\n"
        "    check(scoreEvent(eMsg1) == 500, \"scoreEvent msg nonEmpty comma\")\n"
        "    check(scoreEvent(eTriEmpty) == 7, \"scoreEvent triple empty str fallback\")\n"
        "    check(scoreEvent(.msg(\"\", Meta(id: 1, label: long1))) == 7, \"scoreEvent msg empty str fallback\")\n"
        "    check(scoreEvent(.empty) == -1, \"scoreEvent empty\")\n"
        "\n"
        "    let ls1: LoadState? = .loaded(code: 204, body: long1)\n"
        "    let ls2: LoadState? = .loaded(code: 42, body: \"\")\n"
        "    let ls3: LoadState? = .cached(code: 5, body: long2)\n"
        "    let ls4: LoadState? = .cached(code: 0, body: \"\")\n"
        "    let lsIdle: LoadState? = .idle\n"
        "    let lsNil: LoadState? = nil\n"
        "    check(matchOptState(ls1) == 204, \"matchOptState .some(.loaded) where >=200\")\n"
        "    check(matchOptState(ls2) == 52, \"matchOptState .some(.loaded) comma >0\")\n"
        "    check(matchOptState(ls3) == 15, \"matchOptState .some(.cached) comma >0\")\n"
        "    check(matchOptState(ls4) == -2, \"matchOptState wildcard\")\n"
        "    check(matchOptState(lsIdle) == -1, \"matchOptState .some(.idle)\")\n"
        "    check(matchOptState(lsNil) == -99, \"matchOptState .none\")\n"
        "    check(extractOptBody(ls1) == long1, \"extractOptBody loaded ARC\")\n"
        "    check(extractOptBody(ls3) == long2, \"extractOptBody cached ARC\")\n"
        "    check(extractOptBody(ls2) == \"empty\", \"extractOptBody empty str\")\n"
        "    check(extractOptBody(lsIdle) == \"idle\", \"extractOptBody idle\")\n"
        "    check(extractOptBody(lsNil) == \"none\", \"extractOptBody none\")\n"
        "\n"
        "    // 4. OptionSet: Perms (UInt32), ByteFlags (UInt8), Mask64 (UInt64), IntOpts (Int)\n"
        "    let rw: Perms = [.read, .write]\n"
        "    check(rw.rawValue == 3 && rw.contains(.read) && rw.contains(.write) && !rw.contains(.exec), \"Perms literal/contains\")\n"
        "    check(Perms(rawValue: 5) == [.read, .exec], \"Perms init(rawValue:)\")\n"
        "    let (pu, pi, pcont, pins, prem) = genOptionOps(Perms.read, Perms.exec)\n"
        "    check(pu == [.read, .exec] && pi == .exec && pcont && !pins && prem == .exec, \"Perms generic OptionSet ops\")\n"
        "    var pm: Perms = []\n"
        "    let (i1, m1) = pm.insert(.write)\n"
        "    let (i2, m2) = pm.insert(.write)\n"
        "    check(i1 && m1 == .write && !i2 && m2 == .write, \"Perms insert\")\n"
        "    check(pm.remove(.write) == .write && pm.remove(.write) == nil && pm.isEmpty, \"Perms remove/isEmpty\")\n"
        "    check(Perms.read.union(.write).symmetricDifference(.read) == .write, \"Perms symDiff\")\n"
        "    check(Perms.read.isSubset(of: rw) && rw.isSuperset(of: .read) && Perms.exec.isDisjoint(with: rw), \"Perms subset/superset/disjoint\")\n"
        "    let pSet: Set<Perms> = [.read, rw, Perms(rawValue: 3)]\n"
        "    check(pSet.count == 2, \"Perms Set\")\n"
        "\n"
        "    let (bu, bi, bcont, bins, brem) = genOptionOps(ByteFlags.lo, ByteFlags.hi)\n"
        "    check(bu.rawValue == 0x81 && bi == .hi && bcont && !bins && brem == .hi, \"ByteFlags UInt8 OptionSet\")\n"
        "    let (mu, mi, mcont, mins, mrem) = genOptionOps(Mask64.bit0, Mask64.bit63)\n"
        "    check(mu.rawValue == ((1 << 63) | 1) && mi == .bit63 && mcont && !mins && mrem == .bit63, \"Mask64 UInt64 OptionSet\")\n"
        "    let (iu, ii, icont, iins, irem) = genOptionOps(IntOpts.alpha, IntOpts.beta)\n"
        "    check(iu.rawValue == 3 && ii == .beta && icont && !iins && irem == .beta, \"IntOpts Int OptionSet\")\n"
        "\n"
        "    // 5. RawRepresentable enums: Int, String, UInt8, UInt16, UInt32, UInt64\n"
        "    check(IntCode.ok.rawValue == 0 && IntCode(rawValue: 404) == .notFound && IntCode(rawValue: 999) == nil, \"IntCode direct\")\n"
        "    check(genRawRoundTrip(IntCode.serverErr) == .serverErr && IntCode.ok < .notFound, \"IntCode generic SY + Comparable\")\n"
        "    let dynRed = String(repeating: \"crimson-red-value\", count: 1)\n"
        "    check(StrCode.red.rawValue == \"crimson-red-value\" && StrCode(rawValue: dynRed) == .red && StrCode(rawValue: \"nope\") == nil, \"StrCode direct\")\n"
        "    check(genRawRoundTrip(StrCode.green) == .green && StrCode.blue < StrCode.green, \"StrCode generic SY + Comparable\")\n"
        "    check(U8Code.max.rawValue == 255 && U8Code(rawValue: 128) == .mid && U8Code(rawValue: 1) == nil, \"U8Code direct\")\n"
        "    check(genRawRoundTrip(U8Code.zero) == .zero, \"U8Code generic SY\")\n"
        "    check(U16Code.b.rawValue == 65535 && U16Code(rawValue: 1000) == .a && U16Code(rawValue: 2) == nil, \"U16Code direct\")\n"
        "    check(genRawRoundTrip(U16Code.b) == .b, \"U16Code generic SY\")\n"
        "    check(U32Code.hi.rawValue == 0xDEADBEEF && U32Code(rawValue: 7) == .lo && U32Code(rawValue: 9) == nil, \"U32Code direct\")\n"
        "    check(genRawRoundTrip(U32Code.hi) == .hi, \"U32Code generic SY\")\n"
        "    check(U64Code.hi.rawValue == 0xFFFFFFFFFFFFFFFF && U64Code(rawValue: 0) == .lo && U64Code(rawValue: 42) == nil, \"U64Code direct\")\n"
        "    check(genRawRoundTrip(U64Code.hi) == .hi, \"U64Code generic SY\")\n"
        "\n"
        "    // 6. ARC stress loop (copy/destroy/assign/self-assign/switch/String raw)\n"
        "    var acc = 0\n"
        "    for i in 0..<200 {\n"
        "        let s = \"stress-w26c-\\(i)-payload-bytes-over-15\"\n"
        "        var e1: Event = .msg(s, Meta(id: i, label: s))\n"
        "        let e2 = e1\n"
        "        e1 = e2\n"
        "        if e1 == e2 && scoreEvent(e1) == 500 { acc += 1 }\n"
        "        let ls: LoadState? = .loaded(code: i, body: s)\n"
        "        let got = extractOptBody(ls)\n"
        "        if got == s { acc += 1 }\n"
        "        if StrCode(rawValue: s) == nil && genRawInit(s) as StrCode? == nil && StrCode(rawValue: \"crimson-red-value\") == .red { acc += 1 }\n"
        "    }\n"
        "    check(acc == 600, \"ARC stress acc=\\(acc)\")\n"
        "    print(\"SWIFT_ALL_OK\")\n"
        "}\n"
        "\n"
        "runTests()\n";
    write_file("/tmp/w26c_e2e/caller.swift", caller);

    printf("=== Wave-26C Swift 6.4.4 Integration ===\n");
    char out[8192];
    int rc;
    const char *opt_flags = getenv("W26C_OPT");
    if (!opt_flags) opt_flags = "-Onone";

    char cmd[1024];
    snprintf(cmd, sizeof(cmd),
             "swiftc %s -parse-as-library -emit-module -module-name Wave26CMod "
             "-o /tmp/w26c_e2e/Wave26CMod.swiftmodule /tmp/w26c_e2e/iface.swift 2>&1", opt_flags);
    rc = run_capture(cmd, out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "swiftc -emit-module Wave26CMod.swiftmodule");

    snprintf(cmd, sizeof(cmd),
             "swiftc %s -I /tmp/w26c_e2e -c /tmp/w26c_e2e/caller.swift "
             "-o /tmp/w26c_e2e/caller.o 2>&1", opt_flags);
    rc = run_capture(cmd, out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "swiftc -c caller.swift");

    rc = run_capture("swiftc -o /tmp/w26c_e2e/test_bin /tmp/w26c_e2e/caller.o "
                     "/tmp/w26c_e2e/Wave26CMod.o 2>&1",
                     out, sizeof(out));
    if (rc != 0) printf("%s\n", out);
    CHECK(rc == 0, "link caller.o + Wave26CMod.o");

    rc = run_capture("perl -e 'alarm 10; exec @ARGV' /tmp/w26c_e2e/test_bin 2>&1",
                     out, sizeof(out));
    if (rc != 0 || !strstr(out, "SWIFT_ALL_OK")) printf("%s\n", out);
    CHECK(rc == 0 && strstr(out, "SWIFT_ALL_OK") != NULL, "Swift runtime test_bin succeeded");

    rc = run_capture("perl -e 'alarm 60; exec @ARGV' leaks -atExit -- /tmp/w26c_e2e/test_bin 2>&1",
                     out, sizeof(out));
    bool zero_leaks = (strstr(out, "0 leaks for 0 total leaked bytes") != NULL);
    if (rc != 0 || !zero_leaks) printf("%s\n", out);
    CHECK(rc == 0 && zero_leaks, "leaks -atExit: 0 leaks for 0 total leaked bytes");

    printf("\n=== test_wave26c (%s): %d passed, %d failed ===\n", opt_flags, g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
