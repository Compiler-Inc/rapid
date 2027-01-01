enum MySign: Equatable {
    case neg
    case pos
}

struct FixedRng: RandomNumberGenerator {
    var state: UInt64 = 0x123456789ABCDEF0
    mutating func next() -> UInt64 {
        state = state &* 6364136223846793005 &+ 1442695040888963407
        return state
    }
}

extension MySign {
    static func pickRandom<G: RandomNumberGenerator>(using g: inout G) -> MySign {
        [.pos, .neg].randomElement(using: &g)!
    }

    static func pickFirst() -> MySign {
        [.neg, .pos].first!
    }

    static func pickLast() -> MySign? {
        [.neg, .pos].last
    }
}

func checkOptionalPick() -> MySign? {
    var rng = FixedRng()
    return [.neg, .pos].randomElement(using: &rng)
}

func checkPickedSet() -> Bool {
    var rng = FixedRng()
    let a = MySign.pickRandom(using: &rng)
    let b = MySign.pickFirst()
    let c = MySign.pickLast()
    let d = checkOptionalPick()
    return (a == .pos || a == .neg) && b == .neg && c == .pos && (d == .pos || d == .neg)
}
