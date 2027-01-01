// Distinct opens of one input and an independent input of the same protocol.
protocol Measure {
    func read() -> Int
    func offset(_ x: Int) -> Int
}

struct Start: Measure {
    var n: Int
    func read() -> Int { n }
    func offset(_ x: Int) -> Int { n + x }
}

struct End: Measure {
    var n: Int
    func read() -> Int { -n }
    func offset(_ x: Int) -> Int { n - x }
}

@inline(never)
func combine(_ a: any Measure, _ b: any Measure, _ flag: Bool) -> Int {
    var total = a.read() + b.read()
    if flag { total += b.offset(a.read()) }
    return total + a.offset(b.read())
}

@inline(never)
func mix(_ a: any Measure, _ flag: Bool) -> Int {
    combine(a, End(n: 8), flag)
}

var calls = 0
func next() -> Start {
    calls += 1
    return Start(n: calls)
}

precondition(combine(Start(n: 5), End(n: 7), true) == -2)
precondition(combine(End(n: 7), Start(n: 5), true) == -2)
precondition(combine(next(), next(), false) == 6)
precondition(calls == 2)
precondition(mix(Start(n: 4), true) == -4)
precondition(mix(End(n: 3), false) == 0)

// Keep the owner alive until both calls have completed.
var destroyed = 0
final class Owner: Measure {
    let n: Int
    init(_ n: Int) { self.n = n }
    deinit { destroyed += 1 }
    func read() -> Int { n }
    func offset(_ x: Int) -> Int { n * x }
}
precondition(combine(Owner(3), Start(n: 2), true) == 16)
precondition(destroyed == 1)

@inline(never)
func relay(_ x: any Measure, _ y: any Measure) -> Int {
    combine(y, x, false)
}
precondition(relay(Start(n: 9), End(n: 2)) == 0)
precondition(relay(End(n: 2), Start(n: 9)) == 14)

protocol Select {
    func pick<T: Comparable>(_ x: T, _ y: T) -> T
}

struct Lower: Select {
    func pick<T: Comparable>(_ x: T, _ y: T) -> T { x < y ? x : y }
}

struct Higher: Select {
    func pick<T: Comparable>(_ x: T, _ y: T) -> T { x < y ? y : x }
}

struct Pair<T: Comparable> {
    var first: T
    var second: T
    @inline(never)
    func selected(by order: any Select) -> T { order.pick(first, second) }
}

@inline(never)
func choose(_ order: any Select, _ x: Int) -> Int {
    let a = Pair(first: x, second: 4)
    let b = Pair(first: UInt8(3), second: UInt8(5))
    return a.selected(by: order) + Int(b.selected(by: order))
}
precondition(choose(Lower(), 17) == 7)
precondition(choose(Higher(), 17) == 22)
