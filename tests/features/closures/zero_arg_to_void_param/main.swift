final class Counter {
    var count = 0
    func bump() { count += 1 }
    func bumpThrows() throws { count += 10 }
}

final class Box<Value> {
    let value: Value
    init(_ value: Value) { self.value = value }
    func run(_ body: @escaping (Value) throws -> Void) {
        try? body(value)
    }
    func runPlain(_ body: (Value) -> Void) {
        body(value)
    }
}

func callVoid(_ body: (Void) -> Void) { body(()) }
func callVoidThrows(_ body: (Void) throws -> Void) { try? body(()) }
func callVoidInt(_ body: (Void) -> Int) -> Int { body(()) }
func callOptional(_ body: ((Void) -> Void)?) { body?(()) }
func zeroInt() -> Int { 42 }

var total = 0
func bumpGlobal() { total += 100 }

let counter = Counter()
let box = Box<Void>(())
box.run(counter.bump)
box.run(counter.bumpThrows)
box.runPlain(counter.bump)
callVoid(bumpGlobal)
callVoidThrows(bumpGlobal)
callOptional(counter.bump)
let closure: () -> Void = { total += 1 }
callVoid(closure)
callVoidThrows(closure)
box.run { total += 1000 }
print(counter.count, total, callVoidInt(zeroInt))
