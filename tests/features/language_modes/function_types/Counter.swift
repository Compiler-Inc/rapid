final class Counter {
    var total = 0

    func add(_ amount: Int) -> Int {
        total += amount
        return total
    }

    static func twice(_ x: Int) -> Int { x * 2 }
}

struct Step {
    var size = 1
    func next(_ x: Int) -> Int { x + size }
}

func same(_ x: Int) -> Int { x }

func name<T>(_ value: T) -> String {
    "\(T.self)"
}

func names(_ counter: Counter, _ step: Step) -> [String] {
    [name(counter.add), name(Counter.twice), name(Counter.add), name(step.next), name(Step.next), name(same), name({ (x: Int) in x }), name(Step.init(size:))]
}

func storedNames(_ counter: Counter) -> [String] {
    let bound = counter.add
    let plain = same
    return ["\(type(of: bound))", "\(type(of: plain))"]
}
