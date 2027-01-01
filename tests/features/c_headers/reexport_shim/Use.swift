import CoreMod
import ShimMod

func runReexportCheck() -> [item_word_t] {
    var box = ItemBox(value: item_word_t(CORE_TAG))
    let first = core_box_value(&box)
    let second = core_box_add(&box, 8)
    let third = shim_box_value(&box)
    shim_box_set(&box, 99)
    let fourth = core_box_value(&box)
    return [first, second, third, fourth]
}
