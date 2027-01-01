final class Counter: @unchecked Sendable {
    var deinits = 0
}

struct Owned: ~Copyable {
    let counter: Counter
    let tag: Int

    init(_ counter: Counter, _ tag: Int) {
        self.counter = counter
        self.tag = tag
    }

    func value() -> Int { tag }

    deinit {
        counter.deinits += 1
    }
}

func checkClosureBorrow() -> String {
    let c = Counter()
    var inner = 0
    do {
        let item = Owned(c, 7)
        inner = ({
            let nested = Owned(c, 3)
            return item.value() + nested.value()
        })()
    }
    return "\(inner) \(c.deinits)"
}
