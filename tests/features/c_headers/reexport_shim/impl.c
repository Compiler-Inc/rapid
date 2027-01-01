#include "ShimMod.h"

item_word_t core_box_value(const ItemBox *box) {
    return box ? box->value : 0;
}

item_word_t core_box_add(ItemBox *box, item_word_t delta) {
    box->value += delta;
    return box->value;
}

item_word_t shim_box_value(const ItemBox *box) {
    return core_box_value(box) + 1;
}

void shim_box_set(ItemBox *box, item_word_t v) {
    box->value = v;
}
