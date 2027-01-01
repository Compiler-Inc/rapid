final class Crate {
    let number: Int
    let lid: Lid
    var slot: Slot

    init(_ number: Int) {
        self.number = number
        lid = Lid(weight: number * 10)
        slot = Slot(lid: Lid(weight: number * 100), count: number)
    }

    deinit { print("crate \(number) gone") }

    static func pair(_ first: Int) -> (Crate, Crate) { (Crate(first), Crate(first + 1)) }

    static func find(_ number: Int) -> Crate? { number > 0 ? Crate(number) : nil }
}

final class Lid {
    let weight: Int

    init(weight: Int) { self.weight = weight }

    deinit { print("lid \(weight) gone") }
}

struct Slot {
    var lid: Lid
    var count: Int
}
