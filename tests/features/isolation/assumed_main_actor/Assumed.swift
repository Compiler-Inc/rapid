// A closure for a parameter of the library that belongs to the main actor runs there, so that it calls without `await`.
@MainActor var total = 1

@MainActor func grow(by n: Int) -> Int {
    total += n
    return total
}

@MainActor final class Counter {
    var step = 2
    func next() -> Int { grow(by: step) }
}

func alone() -> Int { MainActor.assumeIsolated { grow(by: 3) } }

func several() -> String {
    let text = MainActor.assumeIsolated {
        let counter = Counter()
        counter.step = 5
        return "\(counter.next()) \(counter.next())"
    }
    MainActor.assumeIsolated { total = 0 }
    return text + " \(MainActor.assumeIsolated { total })"
}
