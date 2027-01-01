final class Owner {
    let number: Int

    init(_ number: Int) {
        self.number = number
    }
}

// The reference in it may be nil, and that is a value like any other: an Optional around it has to know the two apart.
struct Slot {
    unowned(unsafe) var owner: Owner?
}

struct AnySlot {
    unowned(unsafe) var owner: AnyObject?
    var order: Int8 = 1
}

enum Seat {
    case taken(Slot)
    case free
    case broken
}

@inline(never) func wrapped(_ slot: Slot) -> Slot? { slot }
@inline(never) func wrapped(_ slot: AnySlot) -> AnySlot?? { .some(slot) }

@inline(never) func lastOfOne() -> AnySlot {
    var all = [AnySlot(owner: nil)]
    print("slots", all.count)
    return all.removeLast()
}

func describe(_ seat: Seat?) -> String {
    switch seat {
    case .taken(let slot)?: slot.owner.map { "taken by \($0.number)" } ?? "taken by nobody"
    case .free?: "free"
    case .broken?: "broken"
    case nil: "no seat"
    }
}
