final class Parcel {
    let name: String
    init(_ name: String) { print("+" + name); self.name = name }
    deinit { print("-" + name) }
    func same() -> Parcel { self }
    var weight: Int { name.count }
}

enum Refused: Error { case late }

func deliver(_ name: String, late: Bool) throws -> Parcel {
    if late { throw Refused.late }
    return Parcel(name)
}

struct Shelf<Item> {
    let item: Item
    init(_ item: Item) { self.item = item; print("shelf") }
}
