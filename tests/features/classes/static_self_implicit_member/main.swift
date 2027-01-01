let direct = LeafItem.fallback
let sub = SubItem.zero
print(direct.label, sub.code)
for slot in makeSlots() {
    switch slot {
    case .leaf(let item): print("leaf", item.label)
    case .base(let item): print("base", item.code)
    }
}
