final class Accumulator {
    var total = 0
    static func += (a: Accumulator, b: Int) {
        a.total += b
    }
    static func += (a: inout Accumulator, b: Accumulator) {
        a = b
    }
}

struct View {
    let field: Accumulator
    var current: Accumulator { field }
}

struct Pair {
    let first: Accumulator
    var second: Accumulator

    init(_ seed: Int) {
        self.first = Accumulator()
        self.second = Accumulator()
        self.first += seed
        self.second += self.first
    }
}

func -= (a: Accumulator, b: Int) {
    a.total -= b
}

func count(_ work: () -> Void) -> Int {
    work()
    return 2
}

func build(_ work: () -> Accumulator) -> Accumulator {
    work()
}

func make() -> Accumulator {
    build {
        let item = Accumulator()
        item += count { item += 7 }
        return item
    }
}
