/*
 * test_wave23j.c — Comprehensive verification for Wave-23J:
 *   @ViewBuilder & result-builder AST -> IR lowerer in swiftui/swiftui_lower.{h,c}.
 *
 * Tests 30+ real-world SwiftUI view hierarchies (nested if/else/if let/guard let/
 * if case, balanced binary switch _ConditionalContent trees, TupleView including
 * >10 children auto-chunked into nested TupleViews, Group, ForEach range /
 * Identifiable / id:, EmptyView, arbitrary modifier chains & custom ViewModifier,
 * @State / @Binding ($prop) / @Environment / @EnvironmentObject / @ObservedObject /
 * @StateObject / @Observable / @Bindable / @AppStorage / @FocusState / @ScaledMetric /
 * @Namespace property-read nodes, Button / .onTapGesture / .onAppear / .onDisappear /
 * .task / .onChange / .sheet(item:content:) / .sheet(isPresented:content:) / .alert)
 * plus clean rejections of invalid / recursive / unsupported constructs.
 */
#include "../src/arena.h"
#include "../src/ast.h"
#include "../src/parser.h"
#include "../swiftui/swiftui_lower.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        g_fail++; \
        return; \
    } \
} while (0)

#define RUN_TEST(fn) do { \
    int _before = g_fail; \
    fn(); \
    if (g_fail == _before) { \
        g_pass++; \
        printf("PASS: %s\n", #fn); \
    } \
} while (0)

static SuIrModule *parse_and_lower(const char *src, const SuIrLowerOptions *opts,
                                   Arena *arena, ParseResult *out_pr,
                                   char *err, size_t err_cap) {
    arena_init(arena, 65536);
    memset(out_pr, 0, sizeof(*out_pr));
    SourceFile *sf = parse_source_file(arena, src, (uint32_t)strlen(src), out_pr);
    if (!sf || !out_pr->ok) {
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "parse error: %s",
                     out_pr->first_error.msg ? out_pr->first_error.msg : "unknown");
        }
        return NULL;
    }
    return su_ir_lower_source_file(sf, opts, err, err_cap);
}

static bool has_diag_substr(const SuIrModule *mod, SuIrDiagSeverity sev, const char *needle) {
    if (!mod || !needle) return false;
    for (size_t i = 0; i < mod->diag_count; i++) {
        if (mod->diags[i].severity == sev && mod->diags[i].message &&
            strstr(mod->diags[i].message, needle) != NULL) {
            return true;
        }
    }
    return false;
}

static bool find_node_kind(const SuIrNode *n, SuIrNodeKind kind) {
    if (!n) return false;
    if (n->kind == kind) return true;
    for (size_t i = 0; i < n->child_count; i++) {
        if (find_node_kind(n->children[i], kind)) return true;
    }
    if (find_node_kind(n->true_branch, kind)) return true;
    if (find_node_kind(n->false_branch, kind)) return true;
    if (find_node_kind(n->body, kind)) return true;
    if (find_node_kind(n->next, kind)) return true;
    if (n->action && find_node_kind(n->action->content, kind)) return true;
    for (size_t m = 0; m < n->mod_count; m++) {
        if (find_node_kind(n->mods[m].content, kind)) return true;
        if (n->mods[m].action && find_node_kind(n->mods[m].action->content, kind)) return true;
    }
    return false;
}

static bool find_cond_kind(const SuIrNode *n, SuIrCondKind ck) {
    if (!n) return false;
    if (n->kind == SU_IR_NODE_CONDITIONAL && n->cond_kind == ck) return true;
    for (size_t i = 0; i < n->child_count; i++) {
        if (find_cond_kind(n->children[i], ck)) return true;
    }
    if (find_cond_kind(n->true_branch, ck)) return true;
    if (find_cond_kind(n->false_branch, ck)) return true;
    if (find_cond_kind(n->body, ck)) return true;
    if (find_cond_kind(n->next, ck)) return true;
    if (n->action && find_cond_kind(n->action->content, ck)) return true;
    for (size_t m = 0; m < n->mod_count; m++) {
        if (find_cond_kind(n->mods[m].content, ck)) return true;
        if (n->mods[m].action && find_cond_kind(n->mods[m].action->content, ck)) return true;
    }
    return false;
}

static bool find_foreach_kind(const SuIrNode *n, SuIrForEachKind fk) {
    if (!n) return false;
    if (n->kind == SU_IR_NODE_FOR_EACH && n->foreach_kind == fk) return true;
    for (size_t i = 0; i < n->child_count; i++) {
        if (find_foreach_kind(n->children[i], fk)) return true;
    }
    if (find_foreach_kind(n->true_branch, fk)) return true;
    if (find_foreach_kind(n->false_branch, fk)) return true;
    if (find_foreach_kind(n->body, fk)) return true;
    if (find_foreach_kind(n->next, fk)) return true;
    return false;
}

static bool find_action_kind(const SuIrNode *n, SuIrActionKind ak) {
    if (!n) return false;
    if (n->action && n->action->kind == ak) return true;
    for (size_t m = 0; m < n->mod_count; m++) {
        if (n->mods[m].action && n->mods[m].action->kind == ak) return true;
        if (find_action_kind(n->mods[m].content, ak)) return true;
        if (n->mods[m].action && find_action_kind(n->mods[m].action->content, ak)) return true;
    }
    for (size_t i = 0; i < n->child_count; i++) {
        if (find_action_kind(n->children[i], ak)) return true;
    }
    if (find_action_kind(n->true_branch, ak)) return true;
    if (find_action_kind(n->false_branch, ak)) return true;
    if (find_action_kind(n->body, ak)) return true;
    if (find_action_kind(n->next, ak)) return true;
    return false;
}

static bool find_read_kind(const SuIrNode *n, SuIrPropReadKind rk, const char *prop_name) {
    if (!n) return false;
    for (size_t r = 0; r < n->prop_read_count; r++) {
        const SuIrNode *rn = n->prop_reads[r];
        if (rn && rn->read_kind == rk &&
            (!prop_name || (rn->prop_name && strcmp(rn->prop_name, prop_name) == 0))) {
            return true;
        }
    }
    for (size_t i = 0; i < n->child_count; i++) {
        if (find_read_kind(n->children[i], rk, prop_name)) return true;
    }
    if (find_read_kind(n->true_branch, rk, prop_name)) return true;
    if (find_read_kind(n->false_branch, rk, prop_name)) return true;
    if (find_read_kind(n->body, rk, prop_name)) return true;
    if (find_read_kind(n->next, rk, prop_name)) return true;
    for (size_t m = 0; m < n->mod_count; m++) {
        if (find_read_kind(n->mods[m].content, rk, prop_name)) return true;
        if (n->mods[m].action && find_read_kind(n->mods[m].action->content, rk, prop_name)) return true;
    }
    return false;
}

static const SuIrModifier *find_mod_node(const SuIrNode *n, SuIrModKind mk) {
    if (!n) return NULL;
    for (size_t m = 0; m < n->mod_count; m++) {
        if (n->mods[m].kind == mk) return &n->mods[m];
        const SuIrModifier *r = find_mod_node(n->mods[m].content, mk);
        if (r) return r;
        if (n->mods[m].action) {
            r = find_mod_node(n->mods[m].action->content, mk);
            if (r) return r;
        }
    }
    for (size_t i = 0; i < n->child_count; i++) {
        const SuIrModifier *r = find_mod_node(n->children[i], mk);
        if (r) return r;
    }
    const SuIrModifier *r = find_mod_node(n->true_branch, mk);
    if (r) return r;
    r = find_mod_node(n->false_branch, mk);
    if (r) return r;
    r = find_mod_node(n->body, mk);
    if (r) return r;
    return find_mod_node(n->next, mk);
}

static size_t count_nodes_of_kind(const SuIrNode *n, SuIrNodeKind kind) {
    if (!n) return 0;
    size_t c = (n->kind == kind) ? 1 : 0;
    for (size_t i = 0; i < n->child_count; i++) c += count_nodes_of_kind(n->children[i], kind);
    c += count_nodes_of_kind(n->true_branch, kind);
    c += count_nodes_of_kind(n->false_branch, kind);
    c += count_nodes_of_kind(n->body, kind);
    c += count_nodes_of_kind(n->next, kind);
    return c;
}

/* =========================================================================
 * Valid complex real-world SwiftUI hierarchies (Tests 1 - 28)
 * ========================================================================= */

static void test_01_simple_and_empty_body(void) {
    const char *src =
        "struct SimpleTextView: View {\n"
        "    var body: some View { Text(\"Hello\") }\n"
        "}\n"
        "struct BlankView: View {\n"
        "    @ViewBuilder var body: some View { }\n"
        "}\n"
        "struct ExplicitEmptyView: View {\n"
        "    var body: some View { EmptyView() }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    CHECK(m->view_count == 3, "expected 3 views");
    CHECK(su_ir_find_view(m, "SimpleTextView")->body->kind == SU_IR_NODE_VIEW_CALL, "Text call");
    CHECK(su_ir_find_view(m, "BlankView")->body->kind == SU_IR_NODE_EMPTY, "blank body -> EmptyView");
    CHECK(su_ir_find_view(m, "BlankView")->has_explicit_view_builder, "@ViewBuilder recorded");
    CHECK(su_ir_find_view(m, "ExplicitEmptyView")->body->kind == SU_IR_NODE_EMPTY, "EmptyView()");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_02_if_elseif_else_chain(void) {
    const char *src =
        "struct StatusBanner: View {\n"
        "    let level: Int\n"
        "    var body: some View {\n"
        "        if level == 0 {\n"
        "            Text(\"OK\")\n"
        "        } else if level == 1 {\n"
        "            Text(\"Warn\")\n"
        "        } else if level == 2 {\n"
        "            Text(\"High\")\n"
        "        } else {\n"
        "            Text(\"Critical\")\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "StatusBanner");
    CHECK(v && v->body->kind == SU_IR_NODE_CONDITIONAL, "root conditional");
    CHECK(su_ir_conditional_depth(v->body) == 3, "if/elseif/elseif/else depth == 3");
    CHECK(count_nodes_of_kind(v->body, SU_IR_NODE_CONDITIONAL) == 3, "3 conditional nodes");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_03_optional_if_no_else(void) {
    const char *src =
        "struct HintView: View {\n"
        "    @State var showHint: Bool = false\n"
        "    var body: some View {\n"
        "        VStack {\n"
        "            Text(\"Header\")\n"
        "            if showHint {\n"
        "                Text(\"Tap to continue\")\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "HintView");
    const SuIrNode *tup = v->body->children[0];
    CHECK(tup && tup->kind == SU_IR_NODE_TUPLE && tup->child_count == 2, "2 children tuple");
    const SuIrNode *cond = tup->children[1];
    CHECK(cond->kind == SU_IR_NODE_CONDITIONAL && cond->is_optional_only, "optional-only if");
    CHECK(cond->false_branch && cond->false_branch->kind == SU_IR_NODE_EMPTY, "synthesized EmptyView else");
    CHECK(find_read_kind(v->body, SU_IR_READ_STATE, "showHint"), "reads @State showHint");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_04_switch_2_cases(void) {
    const char *src =
        "struct ToggleLabel: View {\n"
        "    let isOn: Bool\n"
        "    var body: some View {\n"
        "        switch isOn {\n"
        "        case true: Text(\"On\")\n"
        "        case false: Text(\"Off\")\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "ToggleLabel");
    CHECK(v->body->kind == SU_IR_NODE_CONDITIONAL, "switch -> conditional");
    CHECK(v->body->cond_kind == SU_IR_COND_SWITCH_SPLIT, "switch split");
    CHECK(su_ir_conditional_depth(v->body) == 1, "2 cases -> depth 1");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_05_switch_4_cases_balanced(void) {
    const char *src =
        "struct QuadView: View {\n"
        "    let tab: Int\n"
        "    var body: some View {\n"
        "        switch tab {\n"
        "        case 0: Text(\"Home\")\n"
        "        case 1: Text(\"Explore\")\n"
        "        case 2: Text(\"Inbox\")\n"
        "        default: Text(\"Profile\")\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "QuadView");
    CHECK(su_ir_conditional_depth(v->body) == 2, "4 cases balanced depth == 2");
    CHECK(count_nodes_of_kind(v->body, SU_IR_NODE_CONDITIONAL) == 3, "4 leaves -> 3 internal splits");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_06_switch_8_cases_balanced(void) {
    const char *src =
        "struct OctoView: View {\n"
        "    let code: Int\n"
        "    var body: some View {\n"
        "        switch code {\n"
        "        case 0: Text(\"C0\")\n"
        "        case 1: Text(\"C1\")\n"
        "        case 2: Text(\"C2\")\n"
        "        case 3: Text(\"C3\")\n"
        "        case 4: Text(\"C4\")\n"
        "        case 5: Text(\"C5\")\n"
        "        case 6: Text(\"C6\")\n"
        "        default: Text(\"C7\")\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "OctoView");
    CHECK(su_ir_conditional_depth(v->body) == 3, "8 cases balanced depth == 3 (not 7)");
    CHECK(count_nodes_of_kind(v->body, SU_IR_NODE_CONDITIONAL) == 7, "8 leaves -> 7 internal splits");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_07_switch_where_and_multipatern(void) {
    const char *src =
        "struct TierBadge: View {\n"
        "    let score: Int\n"
        "    var body: some View {\n"
        "        switch score {\n"
        "        case 0, 1: Text(\"Starter\")\n"
        "        case let s where s > 100: Text(\"Elite \\(s)\")\n"
        "        case 2...50: Text(\"Active\")\n"
        "        case 51...100: Text(\"Pro\")\n"
        "        default: Text(\"Member\")\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "TierBadge");
    CHECK(su_ir_conditional_depth(v->body) == 3, "5 cases balanced depth == 3");
    CHECK(v->body->case_label && strstr(v->body->case_label, "where") != NULL, "preserves where clause label");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_08_if_let_classic_and_shorthand(void) {
    const char *src =
        "struct ProfileHeader: View {\n"
        "    let username: String?\n"
        "    let bio: String?\n"
        "    var body: some View {\n"
        "        VStack {\n"
        "            if let u = username {\n"
        "                Text(u)\n"
        "            } else {\n"
        "                Text(\"Guest\")\n"
        "            }\n"
        "            if let bio {\n"
        "                Text(bio)\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "ProfileHeader");
    CHECK(find_cond_kind(v->body, SU_IR_COND_IF_LET), "has if_let");
    const SuIrNode *tup = v->body->children[0];
    CHECK(tup->children[0]->bind_name && strcmp(tup->children[0]->bind_name, "u") == 0, "bind u");
    CHECK(tup->children[1]->bind_name && strcmp(tup->children[1]->bind_name, "bio") == 0, "shorthand bind bio");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_09_if_let_multi_condition(void) {
    const char *src =
        "struct PairCard: View {\n"
        "    let first: String?\n"
        "    let second: String?\n"
        "    let enabled: Bool\n"
        "    var body: some View {\n"
        "        if let a = first, let b = second, enabled {\n"
        "            Text(\"\\(a) - \\(b)\")\n"
        "        } else {\n"
        "            Text(\"Incomplete\")\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "PairCard");
    CHECK(v->body->cond_kind == SU_IR_COND_IF_LET, "multi cond classified as if_let");
    CHECK(v->body->bind_name && strstr(v->body->bind_name, "a") && strstr(v->body->bind_name, "b"), "binds a and b");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_10_guard_let_with_return(void) {
    const char *src =
        "struct GuardedDetail: View {\n"
        "    let title: String?\n"
        "    var body: some View {\n"
        "        guard let title = title else {\n"
        "            return Text(\"Missing\")\n"
        "        }\n"
        "        VStack {\n"
        "            Text(title)\n"
        "            Divider()\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "GuardedDetail");
    CHECK(v->body->kind == SU_IR_NODE_CONDITIONAL, "guard lowers to conditional");
    CHECK(v->body->cond_kind == SU_IR_COND_GUARD_LET && v->body->is_guard, "guard_let metadata");
    CHECK(v->body->false_branch->kind == SU_IR_NODE_VIEW_CALL, "else return lowered");
    CHECK(v->body->true_branch->kind == SU_IR_NODE_VIEW_CALL, "continuation lowered");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_11_guard_let_multiple_siblings(void) {
    const char *src =
        "struct GuardSiblings: View {\n"
        "    let name: String?\n"
        "    var body: some View {\n"
        "        guard let n = name else {\n"
        "            EmptyView()\n"
        "        }\n"
        "        Text(\"Hello\")\n"
        "        Text(n)\n"
        "        Divider()\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "GuardSiblings");
    CHECK(v->body->cond_kind == SU_IR_COND_GUARD_LET, "guard_let");
    CHECK(v->body->true_branch->kind == SU_IR_NODE_TUPLE && v->body->true_branch->child_count == 3,
          "3 remaining siblings packed into TupleView");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_12_if_case_enum_pattern(void) {
    const char *src =
        "struct LoadStateView: View {\n"
        "    let state: String\n"
        "    var body: some View {\n"
        "        if case let .loaded(count) = state {\n"
        "            Text(\"Loaded \\(count)\")\n"
        "        } else {\n"
        "            ProgressView()\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "LoadStateView");
    CHECK(v->body->cond_kind == SU_IR_COND_IF_CASE, "if_case kind");
    CHECK(v->body->bind_name && strcmp(v->body->bind_name, "count") == 0, "extracted enum assoc binding");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_13_nested_switch_iflet_ifcase_guardlet(void) {
    const char *src =
        "struct ComplexDashboard: View {\n"
        "    @State var phase: Int = 0\n"
        "    let session: String?\n"
        "    let payload: String?\n"
        "    var body: some View {\n"
        "        guard let s = session else {\n"
        "            return Text(\"Sign in\")\n"
        "        }\n"
        "        switch phase {\n"
        "        case 0:\n"
        "            ProgressView()\n"
        "        case 1:\n"
        "            if let data = payload {\n"
        "                if case let .ready(msg) = data {\n"
        "                    Text(\"\\(s): \\(msg)\")\n"
        "                } else {\n"
        "                    Text(\"Pending\")\n"
        "                }\n"
        "            } else {\n"
        "                Text(\"No data\")\n"
        "            }\n"
        "        case 2:\n"
        "            Text(\"Archived\")\n"
        "        default:\n"
        "            EmptyView()\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "ComplexDashboard");
    CHECK(find_cond_kind(v->body, SU_IR_COND_GUARD_LET), "has guard_let");
    CHECK(find_cond_kind(v->body, SU_IR_COND_SWITCH_SPLIT), "has switch_split");
    CHECK(find_cond_kind(v->body, SU_IR_COND_IF_LET), "has if_let");
    CHECK(find_cond_kind(v->body, SU_IR_COND_IF_CASE), "has if_case");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_14_tuple_exact_10_children(void) {
    const char *src =
        "struct TenView: View {\n"
        "    var body: some View {\n"
        "        VStack {\n"
        "            Text(\"1\")\n Text(\"2\")\n Text(\"3\")\n Text(\"4\")\n Text(\"5\")\n"
        "            Text(\"6\")\n Text(\"7\")\n Text(\"8\")\n Text(\"9\")\n Text(\"10\")\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "TenView");
    CHECK(su_ir_max_tuple_arity(v->body) == 10, "exact flat arity 10");
    CHECK(count_nodes_of_kind(v->body, SU_IR_NODE_TUPLE) == 1, "single TupleView");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_15_tuple_11_children_nested(void) {
    const char *src =
        "struct ElevenView: View {\n"
        "    var body: some View {\n"
        "        VStack {\n"
        "            Text(\"1\")\n Text(\"2\")\n Text(\"3\")\n Text(\"4\")\n Text(\"5\")\n"
        "            Text(\"6\")\n Text(\"7\")\n Text(\"8\")\n Text(\"9\")\n Text(\"10\")\n"
        "            Text(\"11\")\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "ElevenView");
    CHECK(su_ir_max_tuple_arity(v->body) <= 10, "max arity <= 10");
    CHECK(count_nodes_of_kind(v->body, SU_IR_NODE_TUPLE) == 2, "nested 2 TupleViews (no 1-child tuple)");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_16_tuple_25_children_nested(void) {
    const char *src =
        "struct TwentyFiveView: View {\n"
        "    var body: some View {\n"
        "        VStack {\n"
        "            Text(\"1\")\n Text(\"2\")\n Text(\"3\")\n Text(\"4\")\n Text(\"5\")\n"
        "            Text(\"6\")\n Text(\"7\")\n Text(\"8\")\n Text(\"9\")\n Text(\"10\")\n"
        "            Text(\"11\")\n Text(\"12\")\n Text(\"13\")\n Text(\"14\")\n Text(\"15\")\n"
        "            Text(\"16\")\n Text(\"17\")\n Text(\"18\")\n Text(\"19\")\n Text(\"20\")\n"
        "            Text(\"21\")\n Text(\"22\")\n Text(\"23\")\n Text(\"24\")\n Text(\"25\")\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "TwentyFiveView");
    CHECK(su_ir_max_tuple_arity(v->body) <= 10, "25 children max arity <= 10");
    CHECK(count_nodes_of_kind(v->body, SU_IR_NODE_TUPLE) == 4, "3 inner + 1 outer TupleView");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_17_tuple_101_children_multilevel(void) {
    char buf[4096];
    size_t pos = (size_t)snprintf(buf, sizeof(buf), "struct HugeView: View {\n    var body: some View {\n        VStack {\n");
    for (int i = 0; i < 101; i++) {
        pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "            Text(\"%d\")\n", i);
    }
    snprintf(buf + pos, sizeof(buf) - pos, "        }\n    }\n}\n");

    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(buf, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "HugeView");
    CHECK(su_ir_max_tuple_arity(v->body) <= 10, "101 children multi-level max arity <= 10");
    CHECK(count_nodes_of_kind(v->body, SU_IR_NODE_TUPLE) >= 12, "at least 12 nested TupleViews");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_18_group_and_explicit_tupleview(void) {
    const char *src =
        "struct GroupedView: View {\n"
        "    let alt: Bool\n"
        "    var body: some View {\n"
        "        Group {\n"
        "            if alt {\n"
        "                TupleView((Text(\"A\"), Text(\"B\"), Text(\"C\")))\n"
        "            } else {\n"
        "                Text(\"Single\")\n"
        "            }\n"
        "        }\n"
        "        .padding(12)\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "GroupedView");
    CHECK(v->body->kind == SU_IR_NODE_GROUP, "root is Group");
    CHECK(v->body->mod_count == 1 && v->body->mods[0].kind == SU_IR_MOD_PADDING, "padding attached to Group");
    CHECK(find_node_kind(v->body, SU_IR_NODE_TUPLE), "explicit TupleView lowered");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_19_foreach_range_and_closed_range(void) {
    const char *src =
        "struct RangeListView: View {\n"
        "    var body: some View {\n"
        "        VStack {\n"
        "            ForEach(0..<10) { i in\n"
        "                Text(\"Row \\(i)\")\n"
        "            }\n"
        "            ForEach(1...5) { n in\n"
        "                Text(\"Closed \\(n)\")\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "RangeListView");
    CHECK(count_nodes_of_kind(v->body, SU_IR_NODE_FOR_EACH) == 2, "2 ForEach nodes");
    CHECK(find_foreach_kind(v->body, SU_IR_FOREACH_RANGE), "ForEach range kind");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_20_foreach_identifiable_and_keypath_id(void) {
    const char *src =
        "struct CollectionListView: View {\n"
        "    let entries: [String]\n"
        "    let names: [String]\n"
        "    var body: some View {\n"
        "        List {\n"
        "            ForEach(entries) { entry in\n"
        "                Text(entry)\n"
        "            }\n"
        "            ForEach(names, id: \\.self) { name in\n"
        "                Text(name)\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "CollectionListView");
    CHECK(find_foreach_kind(v->body, SU_IR_FOREACH_IDENTIFIABLE), "ForEach Identifiable");
    CHECK(find_foreach_kind(v->body, SU_IR_FOREACH_KEYPATH_ID), "ForEach keypath id:");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_21_foreach_nested_switch_iflet_button(void) {
    const char *src =
        "struct FeedListView: View {\n"
        "    @State var selectedId: Int = 0\n"
        "    let rows: [String]\n"
        "    let badge: String?\n"
        "    var body: some View {\n"
        "        ScrollView {\n"
        "            ForEach(rows, id: \\.self) { row in\n"
        "                HStack {\n"
        "                    switch selectedId {\n"
        "                    case 0: Text(row)\n"
        "                    case 1: Text(\"Pinned: \\(row)\")\n"
        "                    default: Text(\"Other\")\n"
        "                    }\n"
        "                    if let b = badge {\n"
        "                        Text(b)\n"
        "                    }\n"
        "                    Button(\"Select\") {\n"
        "                        selectedId = 1\n"
        "                    }\n"
        "                }\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "FeedListView");
    CHECK(find_foreach_kind(v->body, SU_IR_FOREACH_KEYPATH_ID), "ForEach id:");
    CHECK(find_cond_kind(v->body, SU_IR_COND_SWITCH_SPLIT), "nested switch inside ForEach");
    CHECK(find_cond_kind(v->body, SU_IR_COND_IF_LET), "nested if let inside ForEach");
    CHECK(find_action_kind(v->body, SU_IR_ACTION_BUTTON), "nested Button action inside ForEach");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_22_arbitrary_modifier_chain(void) {
    const char *src =
        "struct StyledBadgeView: View {\n"
        "    let label: String\n"
        "    var body: some View {\n"
        "        Text(label)\n"
        "            .font(.headline)\n"
        "            .fontWeight(.semibold)\n"
        "            .bold()\n"
        "            .foregroundStyle(.white)\n"
        "            .lineLimit(2)\n"
        "            .padding(10)\n"
        "            .frame(maxWidth: .infinity)\n"
        "            .background { Color.blue }\n"
        "            .clipShape(Capsule())\n"
        "            .cornerRadius(12)\n"
        "            .shadow(radius: 4)\n"
        "            .opacity(0.95)\n"
        "            .accessibilityLabel(\"Status\")\n"
        "            .ignoresSafeArea()\n"
        "            .fixedSize()\n"
        "            .layoutPriority(1)\n"
        "            .customBrandToken(42)\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "StyledBadgeView");
    CHECK(v->body->mod_count == 17, "all 17 modifiers preserved in order");
    CHECK(v->body->mods[0].kind == SU_IR_MOD_FONT, "innermost is .font");
    CHECK(v->body->mods[16].kind == SU_IR_MOD_GENERIC, "outermost is generic custom modifier");
    CHECK(strcmp(v->body->mods[16].name, "customBrandToken") == 0, "preserves arbitrary modifier name");
    CHECK(v->body->mods[7].content != NULL, ".background closure lowered");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_23_custom_view_modifier_decl_and_use(void) {
    const char *src =
        "struct CardStyle: ViewModifier {\n"
        "    let radius: Double\n"
        "    func body(content: Content) -> some View {\n"
        "        content\n"
        "            .padding(16)\n"
        "            .cornerRadius(radius)\n"
        "            .shadow(radius: 6)\n"
        "    }\n"
        "}\n"
        "struct CardHostView: View {\n"
        "    var body: some View {\n"
        "        Text(\"Card\")\n"
        "            .modifier(CardStyle(radius: 14))\n"
        "            .padding(8)\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *mod_decl = su_ir_find_view(m, "CardStyle");
    CHECK(mod_decl && mod_decl->kind == SU_IR_DECL_VIEW_MODIFIER, "CardStyle lowered as ViewModifier");
    CHECK(mod_decl->content_param_name && strcmp(mod_decl->content_param_name, "content") == 0, "content param");
    CHECK(mod_decl->body->mod_count == 3, "3 modifiers in CardStyle body");
    const SuIrView *host = su_ir_find_view(m, "CardHostView");
    const SuIrModifier *cm = find_mod_node(host->body, SU_IR_MOD_CUSTOM_MODIFIER);
    CHECK(cm != NULL, "found .modifier(...)");
    CHECK(cm->custom_modifier_type && strcmp(cm->custom_modifier_type, "CardStyle") == 0, "custom_modifier_type");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_24_all_property_wrappers_and_reads(void) {
    const char *src =
        "@Observable\n"
        "class AppStore {\n"
        "    var total: Int = 0\n"
        "}\n"
        "struct WrapperKitchenSinkView: View {\n"
        "    @State private var count: Int = 0\n"
        "    @Binding var text: String\n"
        "    @Environment(\\.dismiss) private var dismiss\n"
        "    @EnvironmentObject var session: SessionModel\n"
        "    @ObservedObject var vm: ViewModel\n"
        "    @StateObject var localVM = LocalVM()\n"
        "    @AppStorage(\"theme\") var theme: String = \"dark\"\n"
        "    @FocusState private var isFocused: Bool\n"
        "    @ScaledMetric var spacing: Double = 8\n"
        "    @Namespace var ns\n"
        "    var store: AppStore\n"
        "    var body: some View {\n"
        "        VStack(spacing: spacing) {\n"
        "            Text(\"\\(count)\")\n"
        "            TextField(\"Name\", text: $text)\n"
        "            Text(session.userName)\n"
        "            Text(vm.heading)\n"
        "            Text(\"\\(store.total)\")\n"
        "            Text(theme)\n"
        "            Toggle(\"Focus\", isOn: $count)\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    CHECK(m->observable_type_count == 1 && strcmp(m->observable_types[0], "AppStore") == 0, "@Observable detected");
    const SuIrView *v = su_ir_find_view(m, "WrapperKitchenSinkView");
    CHECK(su_ir_find_prop(v, "count")->kind == SU_IR_PROP_STATE, "@State");
    CHECK(su_ir_find_prop(v, "text")->kind == SU_IR_PROP_BINDING, "@Binding");
    CHECK(su_ir_find_prop(v, "dismiss")->kind == SU_IR_PROP_ENVIRONMENT, "@Environment");
    CHECK(su_ir_find_prop(v, "session")->kind == SU_IR_PROP_ENVIRONMENT_OBJECT, "@EnvironmentObject");
    CHECK(su_ir_find_prop(v, "vm")->kind == SU_IR_PROP_OBSERVED_OBJECT, "@ObservedObject");
    CHECK(su_ir_find_prop(v, "localVM")->kind == SU_IR_PROP_STATE_OBJECT, "@StateObject");
    CHECK(su_ir_find_prop(v, "theme")->kind == SU_IR_PROP_APP_STORAGE, "@AppStorage");
    CHECK(su_ir_find_prop(v, "isFocused")->kind == SU_IR_PROP_FOCUS_STATE, "@FocusState");
    CHECK(su_ir_find_prop(v, "spacing")->kind == SU_IR_PROP_SCALED_METRIC, "@ScaledMetric");
    CHECK(su_ir_find_prop(v, "ns")->kind == SU_IR_PROP_NAMESPACE, "@Namespace");
    CHECK(su_ir_find_prop(v, "store")->kind == SU_IR_PROP_OBSERVABLE, "@Observable inferred on store");

    CHECK(find_read_kind(v->body, SU_IR_READ_STATE, "count"), "read @State count");
    CHECK(find_read_kind(v->body, SU_IR_READ_PROJECTED_BINDING, "text"), "read $text");
    CHECK(find_read_kind(v->body, SU_IR_READ_ENV_OBJECT, "session"), "read @EnvironmentObject");
    CHECK(find_read_kind(v->body, SU_IR_READ_OBSERVED_OBJECT, "vm"), "read @ObservedObject");
    CHECK(find_read_kind(v->body, SU_IR_READ_OBSERVABLE, "store"), "read @Observable store");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_25_closure_actions_and_sheet_item(void) {
    const char *src =
        "struct ActionsView: View {\n"
        "    @State var counter: Int = 0\n"
        "    @State var selectedItem: String?\n"
        "    @State var showAlert: Bool = false\n"
        "    var body: some View {\n"
        "        VStack {\n"
        "            Button(\"Inc\") { counter += 1 }\n"
        "            Button(action: { counter = 0 }) {\n"
        "                HStack { Text(\"Reset\") }\n"
        "            }\n"
        "            Button { showAlert.toggle() } label: {\n"
        "                Text(\"Alert\")\n"
        "            }\n"
        "            Text(\"Tap me\")\n"
        "                .onTapGesture { counter += 2 }\n"
        "                .onAppear { counter = 1 }\n"
        "                .onDisappear { counter = 0 }\n"
        "                .task { let _ = await loadAsync() }\n"
        "                .onChange(of: counter) { _ = counter }\n"
        "                .sheet(item: $selectedItem) { item in\n"
        "                    Text(item)\n"
        "                }\n"
        "                .alert(\"Notice\", isPresented: $showAlert) {\n"
        "                    Button(\"OK\") { }\n"
        "                }\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    const SuIrView *v = su_ir_find_view(m, "ActionsView");
    CHECK(find_action_kind(v->body, SU_IR_ACTION_BUTTON), "Button action");
    CHECK(find_action_kind(v->body, SU_IR_ACTION_ON_TAP), ".onTapGesture");
    CHECK(find_action_kind(v->body, SU_IR_ACTION_ON_APPEAR), ".onAppear");
    CHECK(find_action_kind(v->body, SU_IR_ACTION_ON_DISAPPEAR), ".onDisappear");
    CHECK(find_action_kind(v->body, SU_IR_ACTION_TASK), ".task");
    CHECK(find_action_kind(v->body, SU_IR_ACTION_ON_CHANGE), ".onChange");
    CHECK(find_action_kind(v->body, SU_IR_ACTION_SHEET_ITEM), ".sheet(item:content:)");
    CHECK(find_action_kind(v->body, SU_IR_ACTION_ALERT), ".alert");

    const SuIrModifier *task_mod = find_mod_node(v->body, SU_IR_MOD_TASK);
    CHECK(task_mod && task_mod->action && task_mod->action->is_async, ".task is async");

    const SuIrModifier *sheet_mod = find_mod_node(v->body, SU_IR_MOD_SHEET_ITEM);
    CHECK(sheet_mod && sheet_mod->action && sheet_mod->action->binding_expr &&
          strcmp(sheet_mod->action->binding_expr, "$selectedItem") == 0, "sheet item binding");
    CHECK(sheet_mod->action->param_count == 1 &&
          strcmp(sheet_mod->action->params[0], "item") == 0, "sheet item closure param");
    CHECK(sheet_mod->action->content != NULL, "sheet content lowered");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_26_full_multi_view_app_module_and_dump(void) {
    const char *src =
        "@Observable\n"
        "class BoardStore {\n"
        "    var filter: Int = 0\n"
        "    var items: [String] = []\n"
        "}\n"
        "struct PanelModifier: ViewModifier {\n"
        "    func body(content: Content) -> some View {\n"
        "        content.padding(12).cornerRadius(10)\n"
        "    }\n"
        "}\n"
        "struct RowView: View {\n"
        "    let label: String\n"
        "    @Binding var active: String?\n"
        "    var body: some View {\n"
        "        Text(label)\n"
        "            .modifier(PanelModifier())\n"
        "            .onTapGesture { active = label }\n"
        "    }\n"
        "}\n"
        "struct HomeScreen: View {\n"
        "    var store: BoardStore\n"
        "    @State var selected: String?\n"
        "    var body: some View {\n"
        "        NavigationStack {\n"
        "            switch store.filter {\n"
        "            case 0:\n"
        "                ForEach(store.items, id: \\.self) { item in\n"
        "                    RowView(label: item, active: $selected)\n"
        "                }\n"
        "            case 1:\n"
        "                if let s = selected {\n"
        "                    Text(s)\n"
        "                } else {\n"
        "                    Text(\"Nothing selected\")\n"
        "                }\n"
        "            default:\n"
        "                EmptyView()\n"
        "            }\n"
        "        }\n"
        "        .navigationTitle(\"Board\")\n"
        "        .sheet(item: $selected) { pick in\n"
        "            Text(pick)\n"
        "        }\n"
        "        .task { await refresh() }\n"
        "    }\n"
        "}\n"
        "@main\n"
        "struct SampleApp: App {\n"
        "    var body: some Scene {\n"
        "        WindowGroup { HomeScreen(store: BoardStore()) }\n"
        "    }\n"
        "}\n";
    SuIrLowerOptions opts = su_ir_default_options("SampleModule");
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, &opts, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, err);
    CHECK(m->view_count == 4, "4 decls (PanelModifier, RowView, HomeScreen, SampleApp)");
    CHECK(su_ir_find_view(m, "SampleApp")->kind == SU_IR_DECL_APP, "@main App lowered");
    char *dump = su_ir_dump_module(m);
    CHECK(dump != NULL && strstr(dump, "SuIrModule SampleModule") != NULL, "dump header");
    CHECK(strstr(dump, "_ConditionalContent[switch_split]") != NULL, "dump switch_split");
    CHECK(strstr(dump, "ViewModifier=PanelModifier") != NULL, "dump custom ViewModifier");
    CHECK(strstr(dump, "sheet(item:)") != NULL, "dump sheet(item:)");
    free(dump);

    /* Check dump_view and dump_node as well. */
    char *vd = su_ir_dump_view(su_ir_find_view(m, "HomeScreen"));
    CHECK(vd && strstr(vd, "HomeScreen") != NULL, "dump_view ok");
    free(vd);
    char *nd = su_ir_dump_node(su_ir_find_view(m, "RowView")->body);
    CHECK(nd && strstr(nd, "onTapGesture") != NULL, "dump_node ok");
    free(nd);

    /* Verify dump_module_fp to /dev/null. */
    FILE *fp = fopen("/dev/null", "wb");
    CHECK(fp != NULL, "open /dev/null");
    CHECK(su_ir_dump_module_fp(m, fp), "dump_module_fp ok");
    fclose(fp);

    su_ir_module_free(m);
    arena_free(&a);
}

static void test_27_conditional_tree_recursion_allowed(void) {
    const char *src =
        "struct TreeNodeView: View {\n"
        "    let name: String\n"
        "    let children: [String]?\n"
        "    var body: some View {\n"
        "        VStack {\n"
        "            Text(name)\n"
        "            if let kids = children {\n"
        "                ForEach(kids, id: \\.self) { k in\n"
        "                    TreeNodeView(name: k, children: nil)\n"
        "                }\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, "guarded tree recursion must be allowed");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_28_local_let_and_navigation_link_lazy(void) {
    const char *src =
        "struct MasterView: View {\n"
        "    let title: String\n"
        "    var body: some View {\n"
        "        let upper = title\n"
        "        NavigationLink {\n"
        "            MasterView(title: upper)\n"
        "        } label: {\n"
        "            Text(upper)\n"
        "        }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && !m->has_errors, "local let + lazy NavigationLink allowed");
    const SuIrView *v = su_ir_find_view(m, "MasterView");
    CHECK(v->body->kind == SU_IR_NODE_LOCAL_LET, "local let node");
    CHECK(v->body->next && v->body->next->kind == SU_IR_NODE_VIEW_CALL, "continuation is NavigationLink");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_29_single_decl_lowering_api(void) {
    const char *src =
        "struct SoloView: View {\n"
        "    @State var x: Int = 1\n"
        "    var body: some View {\n"
        "        Button(\"Go\") { x += 1 }\n"
        "    }\n"
        "}\n";
    Arena a; arena_init(&a, 16384);
    ParseResult pr; memset(&pr, 0, sizeof(pr));
    SourceFile *sf = parse_source_file(&a, src, (uint32_t)strlen(src), &pr);
    CHECK(sf && pr.ok && sf->decl_count == 1, "parsed solo decl");
    SuIrDiag *diags = NULL; size_t nd = 0; char err[128] = {0};
    SuIrView *v = su_ir_lower_view_decl(sf->decls[0], NULL, &diags, &nd, err, sizeof(err));
    CHECK(v != NULL && nd == 0, "solo decl lowered cleanly");
    CHECK(su_ir_node_count(v->body) == 1, "1 node");
    su_ir_view_free(v);
    su_ir_diags_free(diags, nd);
    arena_free(&a);
}

/* =========================================================================
 * Rejection tests: invalid / recursive / unsupported constructs (Tests 30-42)
 * ========================================================================= */

static void test_30_reject_direct_self_recursion(void) {
    const char *src =
        "struct LoopView: View {\n"
        "    var body: some View {\n"
        "        VStack { LoopView() }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && m->has_errors, "must reject direct recursion");
    CHECK(has_diag_substr(m, SU_IR_DIAG_ERROR, "recursive view cycle"), "diag mentions recursion");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_31_reject_mutual_recursion(void) {
    const char *src =
        "struct PingView: View {\n"
        "    var body: some View { PongView() }\n"
        "}\n"
        "struct PongView: View {\n"
        "    var body: some View { PingView() }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && m->has_errors, "must reject mutual recursion");
    CHECK(has_diag_substr(m, SU_IR_DIAG_ERROR, "mutual view recursion cycle"), "diag mentions mutual cycle");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_32_reject_for_in_in_viewbuilder(void) {
    const char *src =
        "struct BadForView: View {\n"
        "    let items: [String]\n"
        "    var body: some View {\n"
        "        for x in items { Text(x) }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && m->has_errors, "must reject for-in");
    CHECK(has_diag_substr(m, SU_IR_DIAG_ERROR, "for-in"), "mentions for-in");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_33_reject_while_and_repeat(void) {
    const char *src =
        "struct BadWhileView: View {\n"
        "    var body: some View {\n"
        "        while true { Text(\"no\") }\n"
        "    }\n"
        "}\n"
        "struct BadRepeatView: View {\n"
        "    var body: some View {\n"
        "        repeat { Text(\"no\") } while false\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && m->has_errors, "must reject while and repeat-while");
    CHECK(has_diag_substr(m, SU_IR_DIAG_ERROR, "while"), "mentions while");
    CHECK(has_diag_substr(m, SU_IR_DIAG_ERROR, "repeat-while"), "mentions repeat-while");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_34_reject_do_catch_and_defer(void) {
    const char *src =
        "struct BadDoView: View {\n"
        "    var body: some View {\n"
        "        defer { Text(\"x\") }\n"
        "        do { Text(\"ok\") } catch { Text(\"err\") }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && m->has_errors, "must reject do-catch and defer");
    CHECK(has_diag_substr(m, SU_IR_DIAG_ERROR, "defer"), "mentions defer");
    CHECK(has_diag_substr(m, SU_IR_DIAG_ERROR, "do-catch"), "mentions do-catch");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_35_reject_empty_guard_else(void) {
    const char *src =
        "struct BadGuardView: View {\n"
        "    let opt: String?\n"
        "    var body: some View {\n"
        "        guard let o = opt else { }\n"
        "        Text(o)\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && m->has_errors, "must reject empty guard else");
    CHECK(has_diag_substr(m, SU_IR_DIAG_ERROR, "guard else"), "mentions guard else");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_36_reject_missing_body(void) {
    const char *src =
        "struct NoBodyView: View {\n"
        "    let label: String\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && m->has_errors, "must reject missing body");
    CHECK(has_diag_substr(m, SU_IR_DIAG_ERROR, "missing required 'body'"), "mentions missing body");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_37_reject_empty_switch(void) {
    const char *src =
        "struct EmptySwitchView: View {\n"
        "    let x: Int\n"
        "    var body: some View {\n"
        "        switch x { }\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && m->has_errors, "must reject empty switch");
    CHECK(has_diag_substr(m, SU_IR_DIAG_ERROR, "no cases"), "mentions no cases");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_38_reject_foreach_missing_closure(void) {
    const char *src =
        "struct BadForEachView: View {\n"
        "    var body: some View {\n"
        "        ForEach(0..<3)\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && m->has_errors, "must reject ForEach without closure");
    CHECK(has_diag_substr(m, SU_IR_DIAG_ERROR, "content closure"), "mentions content closure");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_39_reject_empty_custom_modifier(void) {
    const char *src =
        "struct BadModifierView: View {\n"
        "    var body: some View {\n"
        "        Text(\"Hi\").modifier()\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && m->has_errors, "must reject empty .modifier()");
    CHECK(has_diag_substr(m, SU_IR_DIAG_ERROR, ".modifier()"), "mentions .modifier()");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_40_reject_bad_binding_projection_on_let(void) {
    const char *src =
        "struct BadBindingView: View {\n"
        "    let fixedName: String\n"
        "    var body: some View {\n"
        "        TextField(\"Name\", text: $fixedName)\n"
        "    }\n"
        "}\n";
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m = parse_and_lower(src, NULL, &a, &pr, err, sizeof(err));
    CHECK(m != NULL && m->has_errors, "must reject $ on plain let");
    CHECK(has_diag_substr(m, SU_IR_DIAG_ERROR, "cannot project binding"), "mentions bad projection");
    su_ir_module_free(m);
    arena_free(&a);
}

static void test_41_reject_depth_and_node_budget(void) {
    const char *deep_src =
        "struct DeepView: View {\n"
        "    let a: Bool\n"
        "    var body: some View {\n"
        "        if a { if a { if a { if a { if a { Text(\"deep\") } } } } }\n"
        "    }\n"
        "}\n";
    SuIrLowerOptions dopt = su_ir_default_options("Budget");
    dopt.max_depth = 3;
    Arena a; ParseResult pr; char err[256] = {0};
    SuIrModule *m1 = parse_and_lower(deep_src, &dopt, &a, &pr, err, sizeof(err));
    CHECK(m1 != NULL && m1->has_errors, "must reject excessive depth");
    CHECK(has_diag_substr(m1, SU_IR_DIAG_ERROR, "depth exceeded"), "mentions depth exceeded");
    su_ir_module_free(m1);
    arena_free(&a);

    SuIrLowerOptions nopt = su_ir_default_options("Budget");
    nopt.max_nodes = 3;
    SuIrModule *m2 = parse_and_lower(deep_src, &nopt, &a, &pr, err, sizeof(err));
    CHECK(m2 != NULL && m2->has_errors, "must reject node budget exceeded");
    CHECK(has_diag_substr(m2, SU_IR_DIAG_ERROR, "node budget exceeded"), "mentions node budget");
    su_ir_module_free(m2);
    arena_free(&a);
}

static void test_42_null_safety_and_enum_names(void) {
    char err[128] = {0};
    CHECK(su_ir_lower_source_file(NULL, NULL, err, sizeof(err)) == NULL, "NULL SourceFile");
    CHECK(su_ir_lower_view_decl(NULL, NULL, NULL, NULL, err, sizeof(err)) == NULL, "NULL AstDecl");
    CHECK(!su_ir_validate_module(NULL, NULL), "NULL validate_module");
    CHECK(!su_ir_validate_view(NULL, NULL, NULL), "NULL validate_view");
    CHECK(su_ir_dump_module(NULL) == NULL, "NULL dump_module");
    CHECK(su_ir_dump_view(NULL) == NULL, "NULL dump_view");
    CHECK(su_ir_dump_node(NULL) == NULL, "NULL dump_node");
    su_ir_node_free(NULL);
    su_ir_view_free(NULL);
    su_ir_module_free(NULL);
    su_ir_diags_free(NULL, 0);
    CHECK(strcmp(su_ir_node_kind_name(SU_IR_NODE_CONDITIONAL), "_ConditionalContent") == 0, "node name");
    CHECK(strcmp(su_ir_prop_kind_name(SU_IR_PROP_OBSERVABLE), "@Observable") == 0, "prop name");
    CHECK(strcmp(su_ir_cond_kind_name(SU_IR_COND_SWITCH_SPLIT), "switch_split") == 0, "cond name");
    CHECK(strcmp(su_ir_foreach_kind_name(SU_IR_FOREACH_KEYPATH_ID), "keypath_id") == 0, "foreach name");
    CHECK(strcmp(su_ir_mod_kind_name(SU_IR_MOD_CUSTOM_MODIFIER), "modifier") == 0, "mod name");
    CHECK(strcmp(su_ir_action_kind_name(SU_IR_ACTION_SHEET_ITEM), "sheet(item:)") == 0, "action name");
    CHECK(strcmp(su_ir_read_kind_name(SU_IR_READ_PROJECTED_BINDING), "binding_projection") == 0, "read name");
}

int main(void) {
    RUN_TEST(test_01_simple_and_empty_body);
    RUN_TEST(test_02_if_elseif_else_chain);
    RUN_TEST(test_03_optional_if_no_else);
    RUN_TEST(test_04_switch_2_cases);
    RUN_TEST(test_05_switch_4_cases_balanced);
    RUN_TEST(test_06_switch_8_cases_balanced);
    RUN_TEST(test_07_switch_where_and_multipatern);
    RUN_TEST(test_08_if_let_classic_and_shorthand);
    RUN_TEST(test_09_if_let_multi_condition);
    RUN_TEST(test_10_guard_let_with_return);
    RUN_TEST(test_11_guard_let_multiple_siblings);
    RUN_TEST(test_12_if_case_enum_pattern);
    RUN_TEST(test_13_nested_switch_iflet_ifcase_guardlet);
    RUN_TEST(test_14_tuple_exact_10_children);
    RUN_TEST(test_15_tuple_11_children_nested);
    RUN_TEST(test_16_tuple_25_children_nested);
    RUN_TEST(test_17_tuple_101_children_multilevel);
    RUN_TEST(test_18_group_and_explicit_tupleview);
    RUN_TEST(test_19_foreach_range_and_closed_range);
    RUN_TEST(test_20_foreach_identifiable_and_keypath_id);
    RUN_TEST(test_21_foreach_nested_switch_iflet_button);
    RUN_TEST(test_22_arbitrary_modifier_chain);
    RUN_TEST(test_23_custom_view_modifier_decl_and_use);
    RUN_TEST(test_24_all_property_wrappers_and_reads);
    RUN_TEST(test_25_closure_actions_and_sheet_item);
    RUN_TEST(test_26_full_multi_view_app_module_and_dump);
    RUN_TEST(test_27_conditional_tree_recursion_allowed);
    RUN_TEST(test_28_local_let_and_navigation_link_lazy);
    RUN_TEST(test_29_single_decl_lowering_api);
    RUN_TEST(test_30_reject_direct_self_recursion);
    RUN_TEST(test_31_reject_mutual_recursion);
    RUN_TEST(test_32_reject_for_in_in_viewbuilder);
    RUN_TEST(test_33_reject_while_and_repeat);
    RUN_TEST(test_34_reject_do_catch_and_defer);
    RUN_TEST(test_35_reject_empty_guard_else);
    RUN_TEST(test_36_reject_missing_body);
    RUN_TEST(test_37_reject_empty_switch);
    RUN_TEST(test_38_reject_foreach_missing_closure);
    RUN_TEST(test_39_reject_empty_custom_modifier);
    RUN_TEST(test_40_reject_bad_binding_projection_on_let);
    RUN_TEST(test_41_reject_depth_and_node_budget);
    RUN_TEST(test_42_null_safety_and_enum_names);

    printf("\nWave-23J summary: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
