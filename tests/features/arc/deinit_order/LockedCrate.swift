final class LockedCrate: Crate {
    let key = Item("key")

    deinit {
        print("locked crate \(number) gone")
    }
}

func fill(_ number: Int, locked: Bool) -> Crate {
    let rest = [Item("c\(number)"), Item("d\(number)")]
    if locked {
        return LockedCrate(number: number, first: Item("a\(number)"), second: nil, rest: rest)
    }
    return Crate(number: number, first: Item("a\(number)"), second: Item("b\(number)"), rest: rest)
}

func swapFirst(of crate: Crate, for name: String) {
    crate.first = Item(name)
    print("swapped")
}
