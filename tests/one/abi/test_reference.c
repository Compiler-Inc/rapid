/* The runtime need not know the instance layout to place these inputs. */
#include "check.h"
#include "one_abi.h"

#include <stdlib.h>

static void expect(OneCx *cx, const Ty *t, const GenSig *gen, unsigned words, bool trivial, bool single) {
    const TlInfo *l = tl_info(cx, t, gen);
    if (!CHECK(l && l->is.known && l->fixed)) return;
    CHECK(l->takable && !l->is.address_only);
    CHECK(l->is.trivial == trivial && l->is.single_ref == single);
    CHECK(l->size == words * 8 && l->stride == (words ? words * 8 : 1) && l->align == (words ? 8 : 1));
    CHECK(l->extra_inhabitants == (words ? 0x7fffffffu : 0));
    const AbiPiece *pieces;
    uint32_t count;
    if (!CHECK(abi_explode(cx, t, gen, &pieces, &count) && count == words)) return;
    for (uint32_t i = 0; i < count; ++i) {
        CHECK(pieces[i].offset == i * 8 && pieces[i].size == 8 && pieces[i].cls == ABI_WORD);
    }
}

static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    char *text = size >= 0 ? calloc(1, (size_t)size + 1u) : NULL;
    rewind(f);
    if (text && fread(text, 1, (size_t)size, f) != (size_t)size) *text = 0;
    fclose(f);
    return text;
}

static const char source[] = "final class Cell {}\nactor Worker {}\nprotocol P: AnyObject {}\nprotocol Q {}\n"
                             "@_marker protocol Mark {}\n@objc protocol Foreign {}\n";

static const Dcl *named(const DclList *top, const char *name) {
    for (uint32_t i = 0; i < top->count; i++)
        if (sv_eq_cstr(top->items[i]->name, name)) return top->items[i];
    printf("%s is not declared\n", name);
    exit(1);
}

int main(void) {
    OneCx *cx = one_test_cx("Reference");
    const char *why = NULL;
    char *library = slurp("tests/one/prelude.swift");
    SourceFile *file = library && dcl_add_prelude(cx, library, strlen(library), &why)
                           ? one_parse_decls(cx, sv_from_cstr(source), &why) : NULL;
    DclList top;
    if (!file || !dcl_add_source(cx, file, 0) || !dcl_top_level(cx, 0, &top)) {
        printf("the declarations cannot be entered: %s\n", why ? why : "no reason");
        return 1;
    }
    const Dcl *cls = named(&top, "Cell"), *actor = named(&top, "Worker");
    const Ty *object = ty_nominal(cx, cls, NULL, 0);
    expect(cx, object, NULL, 1, false, true);
    expect(cx, ty_nominal(cx, actor, NULL, 0), NULL, 1, false, true);
    expect(cx, ty_metatype_as(cx, ty_metatype(cx, object), TY_META_THICK), NULL, 1, true, false);
    expect(cx, ty_metatype_as(cx, ty_metatype(cx, object), TY_META_OBJC), NULL, 1, true, false);
    expect(cx, ty_metatype_as(cx, ty_metatype(cx, ty_builtin(cx, "Int64")), TY_META_THIN), NULL, 0, true, false);
    const Ty *param = ty_param(cx, 0, 0, false);
    GenReq req = {.kind = GEN_ANY_OBJECT, .subject = param};
    const GenSig *bound = ty_sig(cx, &(uint32_t){1}, 1, &(GenParam){0}, &req, 1);
    if (CHECK(bound)) expect(cx, param, bound, 1, false, true);

    const Dcl *protos[] = {named(&top, "Mark"), named(&top, "Foreign"), named(&top, "P"), named(&top, "Q")};
    const Ty *only = ty_exist(cx, protos, 2, NULL, true, NULL, 0);
    const Ty *pair = ty_exist(cx, protos, 4, NULL, true, NULL, 0);
    if (!CHECK(ty_is(only, TY_EXIST) && ty_is(pair, TY_EXIST))) return check_done("reference and metatype layout");
    expect(cx, only, NULL, 1, false, true);
    expect(cx, pair, NULL, 3, false, false);
    expect(cx, ty_metatype_as(cx, ty_metatype(cx, pair), TY_META_THICK), NULL, 3, true, false);
    expect(cx, ty_metatype_as(cx, ty_metatype_exact(cx, pair), TY_META_THICK), NULL, 1, true, false);

    IrSlotTy self = {.ty = object, .conv = IR_IN_OWNED};
    const IrSig *method = ir_sig(cx, &(IrSig){.rep = IR_REP_METHOD, .params = &self, .param_count = 1});
    const AbiCall *call = abi_call(cx, method);
    if (CHECK(call && call->arg_count == 1 && call->args[0].count == 1))
        CHECK(call->args[0].spots[0].where == ABI_X && call->args[0].spots[0].reg == 20);
    CHECK(one_clean_since(cx, 0));
    one_test_cx_free(cx);
    free(library);
    return check_done("reference and metatype layout");
}
