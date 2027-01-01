#include "node.h"
#include "ext.h"

int synth_base_value(synth_node *node) {
    return node ? node->value : -1;
}

int synth_ext_flags(synth_node *node) {
    return node ? node->flags : -2;
}
