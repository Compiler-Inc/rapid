/* Every declaration of an image is named from its record, and the name is compared with that of the stock compiler. The name
 * holds the context, the labels, the types and the generic signature, so a wrong answer about any of them shows.
 * RAPIDC_SDK_IMAGE names the image, RAPIDC_SDK_MODULES the modules ("Swift Foundation", default "Swift").
 * RAPIDC_SDK_MEMBERS: prints the members of these types of the module Swift instead, as "type member". */
#include "check.h"
#include "dcl_image.h"
#include "sym_priv.h"
#include "ty.h"

#include <stdlib.h>
#include <string.h>

typedef struct Count { uint32_t same, other, unknown; } Count;

static const char *name_of(OneCx *cx, const Dcl *d) {
    SymM *m = sym_begin(cx);
    if (d->kind == DCL_VAR) sym_put_variable(m, d, "p", "", true);
    else if (dcl_is_type(d) || d->kind == DCL_PROTOCOL) sym_put_nominal(m, d);
    else sym_put_entity(m, d, d->kind == DCL_DEINIT ? TL_ENTRY_DESTROY : TL_ENTRY_INIT);
    return sym_end(m);
}

static bool is_wanted(const char *list, const char *name) {
    const size_t n = strlen(name);
    for (const char *at = strstr(list, name); at; at = strstr(at + 1, name)) {
        if ((at == list || at[-1] == ' ') && (at[n] == 0 || at[n] == ' ')) return true;
    }
    return false;
}

static const char *kind_text(DclKind kind) {
    static const char *const names[] = {
        [DCL_STRUCT] = "struct", [DCL_ENUM] = "enum", [DCL_CLASS] = "class", [DCL_ACTOR] = "actor",
        [DCL_PROTOCOL] = "protocol", [DCL_FUNC] = "func", [DCL_INIT] = "init", [DCL_DEINIT] = "deinit",
        [DCL_VAR] = "var", [DCL_SUBSCRIPT] = "subscript", [DCL_CASE] = "case",
    };
    return (size_t)kind < sizeof names / sizeof names[0] && names[kind] ? names[kind] : NULL;
}

/* What else is asked about a declaration, and why it is not known. */
static void ask_facts(OneCx *cx, const Dcl *d) {
    static const char *const facts[] = {"type", "parameters", "isolation", "storage", "semantics"};
    const DclParam *items;
    const StrView *texts;
    DclStorage storage;
    uint32_t count;
    const bool calls = d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_SUBSCRIPT;
    const bool has_type = calls || d->kind == DCL_VAR || d->kind == DCL_CASE;
    for (int i = 0; i < 5; i++) {
        const bool known = i == 0   ? !has_type || ty_known(dcl_type(cx, d))
                           : i == 1 ? !calls || dcl_params(cx, d, &items, &count)
                           : i == 2 ? dcl_isolation(cx, d).kind != DCL_ISO_UNKNOWN
                           : i == 3 ? (d->kind != DCL_VAR && d->kind != DCL_SUBSCRIPT) || dcl_storage(cx, d, &storage)
                                    : dcl_semantics(cx, d, &texts, &count);
        if (!known) printf("%s: %s \t%s %.*s\n", facts[i], dcl_why(cx, d), kind_text(d->kind), (int)d->name.len, d->name.ptr);
        for (uint32_t a = 0; !known && i == 2 && d->ast && a < d->ast->attrs.count; a++) {
            const Dcl *named;
            const DclAttr role = dcl_attr(cx, &d->ast->attrs.items[a], d, d->file, &named);
            if (role == DCL_ATTR_UNKNOWN) printf("unknown attribute %.*s\n", (int)d->ast->attrs.items[a].name.len, d->ast->attrs.items[a].name.ptr);
        }
    }
}

static void compare(OneCx *cx, SdkImage *sdk, SdkDeclId id, Count *counts) {
    const char *want = sdk_mangled(sdk, id);
    const Dcl *d = want ? dcl_image_decl(cx, id) : NULL;
    if (!d || !kind_text(d->kind)) return;
    if (getenv("RAPIDC_FACTS")) {
        ask_facts(cx, d);
        return;
    }
    Count *c = &counts[d->kind];
    const char *got = name_of(cx, d);
    static uint32_t shown;
    if (got && !strcmp(got, want)) {
        c->same++;
        return;
    }
    if (got) c->other++;
    else c->unknown++;
    if (shown++ >= (getenv("RAPIDC_SHOW") ? (uint32_t)atoi(getenv("RAPIDC_SHOW")) : 40)) return;
    printf("%s %s: want %s got %s (%s)\n", got ? "other" : "unknown", kind_text(d->kind), want, got ? got : "nothing", dcl_why(cx, d));
}

static void print_members(OneCx *cx, SdkImage *sdk, const char *types) {
    char name[64];
    for (const char *at = types; sscanf(at, "%63s", name) == 1; at += strcspn(at, " "), at += *at == ' ') {
        const Dcl *type = dcl_find_type(cx, "Swift", name);
        if (!type) {
            printf("%s is not known\n", name);
            continue;
        }
        const SdkIds exts = sdk_extensions(sdk, type->image_id);
        SymMap seen = {0};
        for (uint32_t e = 0; e <= exts.count; e++) {
            SdkDecl s;
            if (!sdk_decl(sdk, e ? exts.ids[e - 1] : type->image_id, &s)) continue;
            for (uint32_t i = 0; i < s.members.count; i++) {
                SdkDecl m;
                DclList found;
                if (!sdk_decl(sdk, s.members.ids[i], &m)) continue;
                const SymKey key = {m.name, NULL, (uint32_t)strlen(m.name), 0, true};
                if (sym_map_get(&seen, key)) continue;
                sym_map_put(cx->arena, &seen, key, type);
                if (!dcl_lookup(cx, type, sv_from_cstr(m.name), &found)) printf("%s.%s is not known\n", name, m.name);
                for (uint32_t k = 0; k < found.count; k++) {
                    const char *text = sdk_mangled(sdk, found.items[k]->image_id);
                    printf("%s\t%s\t%d\t%s\n", name, text ? text : "?", (int)found.items[k]->access,
                           ty_str(cx, dcl_type(cx, found.items[k])));
                }
            }
        }
    }
}

int main(void) {
    const char *image = getenv("RAPIDC_SDK_IMAGE"), *list = getenv("RAPIDC_SDK_MODULES"), *types = getenv("RAPIDC_SDK_MEMBERS");
    if (!image) {
        puts("no RAPIDC_SDK_IMAGE: nothing is compared");
        return 0;
    }
    if (!list) list = "Swift";
    OneCx *cx = one_test_cx("M");
    ((OneOptions *)(uintptr_t)cx->options)->sdk_image_path = image;
    char err[256];
    SdkImage *sdk = sdk_image_open(image, err, sizeof err);
    if (!CHECK(sdk && dcl_open_images(cx))) return check_done("image names");
    if (types) {
        print_members(cx, sdk, types);
    } else {
        Count counts[64] = {{0}}, all = {0};
        for (SdkDeclId id = 1; id <= sdk_decl_count(sdk); id++) {
            SdkDecl s;
            SdkModule m;
            if (sdk_decl(sdk, id, &s) && sdk_module(sdk, s.module, &m) && is_wanted(list, m.name)) compare(cx, sdk, id, counts);
            if (id % 256 == 0) arena_reset(cx->scratch);
        }
        for (uint32_t k = 0; k < 64; k++) {
            const Count *c = &counts[k];
            if (c->same + c->other + c->unknown == 0) continue;
            printf("%-10s same %6u other %5u unknown %5u\n", kind_text((DclKind)k), c->same, c->other, c->unknown);
            all.same += c->same;
            all.other += c->other;
            all.unknown += c->unknown;
        }
        printf("%-10s same %6u other %5u unknown %5u\n", "all", all.same, all.other, all.unknown);
        CHECK(all.same > 0);
    }
    sdk_image_close(sdk);
    dcl_close_images(cx->module);
    one_test_cx_free(cx);
    return types ? 0 : check_done("image names");
}
