struct Steps<A, B, C, D, E, F, G, H, T>: AsyncSequence, AsyncIteratorProtocol, ExpressibleByArrayLiteral {
    typealias Element = T
    let values: [T]
    var index = 0

    init(arrayLiteral values: T...) {
        self.values = values
    }

    func makeAsyncIterator() -> Self { self }

    mutating func next() async -> T? {
        guard index < values.count else { return nil }
        defer { index += 1 }
        return values[index]
    }
}

typealias StepsOfInt = Steps<Bool, Bool, Bool, Bool, Bool, Bool, Bool, Bool, Int>

func total(_ steps: StepsOfInt) async -> Int {
    var sum = 0
    for await step in steps {
        sum += step
    }
    return sum
}
