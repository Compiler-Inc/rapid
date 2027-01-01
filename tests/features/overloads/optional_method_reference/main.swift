protocol Operation: Sendable {
    func apply(to value: Int) -> Int
}

struct Offset: Operation {
    let amount: Int
    func apply(to value: Int) -> Int { amount + value }
    func apply(from value: Int) -> Int { value - amount }
}

func invoke(_ operation: (any Operation)?, enabled: Bool) -> Int {
    switch (enabled, operation?.apply(to:)) {
    case (true, .some(let transform)): return transform(8)
    case (_, .none): return -1
    default: return 0
    }
}

let offset: Offset? = Offset(amount: 3)
let transform = offset?.apply(from:)
print(transform?(8) ?? -1)
print(invoke(offset, enabled: true))
print(invoke(offset, enabled: false))
print(invoke(nil, enabled: true))
