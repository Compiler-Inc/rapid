final class Item {
    let value: Int
    init(_ value: Int) { self.value = value }
}

final class Slot {
    var current: Item!
    var previous: Item!
}

func read(_ item: Item) -> Int { item.value }

func update(_ slot: Slot?, enabled: Bool, doubled: Bool) {
    slot?.current = enabled ? Item(doubled ? 8 : 4) : nil
}

let slot = Slot()
update(slot, enabled: true, doubled: true)
print(read((slot.current)))
update(slot, enabled: false, doubled: false)
print(slot.current == nil)

func choose(_ slot: Slot, _ fresh: Bool, _ saved: Bool) {
    slot.current = fresh ? Item(9) : (saved ? slot.previous : .none)
    print(slot.current?.value ?? 0)
}

choose(slot, false, true)
slot.previous = Item(5)
choose(slot, false, true)
choose(slot, false, false)
choose(slot, true, false)
