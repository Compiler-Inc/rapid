enum Dest: Hashable {
    case first, second, third, fourth, fifth
}

protocol ItemContent<Value> {
    associatedtype Value: Hashable
}

struct Item<Value: Hashable>: ItemContent {
    init(_ title: String, value: Value) {}
}

extension ItemContent {
    func tagged(_ n: Int) -> some ItemContent<Value> { self }
}

struct Container<Selection: Hashable> {
    init<C: ItemContent<Selection>>(selection: Selection, content: () -> C) {}
}

func check() -> Bool {
    let selected = Dest.first
    _ = Container(selection: selected) {
        Item("First", value: .first).tagged(1)
    }
    return true
}

print(check())
