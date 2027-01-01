final class Counter: Counting {
    var value: Int
    static var limit: Int { return 10 }
    init(start: Int) throws { value = start }
    func reset() throws { value = 0 }
}

func run<C: Counting>(_ type: C.Type) throws {
    let counter = try C(start: 5)
    counter.value += 2
    print(counter.value, C.limit)
    try counter.reset()
    print(counter.value)
}
try run(Counter.self)
let shared: any Counting = try Counter(start: 1)
shared.value += 1
print(shared.value, (shared as AnyObject) is Counter)
