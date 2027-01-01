actor Counter {
    var value: Int
    init(_ value: Int) { self.value = value }

    func ownValue() async -> Int { await later(self) + now(self) }
    func sum() async -> Int {
        await withTaskGroup(of: Int.self) { group in
            for i in 1...3 { group.addTask { i * 10 } }
            var all = 0
            for await one in group { all += one }
            return all
        }
    }
}

func now(_ counter: isolated Counter) -> Int {
    counter.assertIsolated()
    counter.value += 1
    return counter.value
}

func later(_ counter: isolated Counter) async -> Int {
    counter.assertIsolated()
    counter.value += 100
    return counter.value
}

func named(_ actor: isolated (any Actor)?) async -> String { actor == nil ? "nobody" : "somebody" }
func around(_ actor: isolated (any Actor)? = #isolation) async -> String { actor == nil ? "nobody" : "somebody" }
