/* Values that cannot be sent, used by one task or actor after the other and never by two at a time. */
final class Box { var n: Int; init(_ n: Int) { self.n = n } }

actor Store {
    let kept: Box
    var seen: [Int] = []
    init(_ box: Box) { kept = box }
    init(twice box: Box) { self.init(box); box.n *= 2 }
    init(made n: Int) { let box = Box(n); self.init(box); box.n += 1 }
    func take(_ box: sending Box) { seen.append(box.n); kept.n += box.n }
    func total() -> Int { kept.n + seen.count }
}

func onlyGiven() async -> Int {
    let store = Store(Box(1))
    for n in 1...3 { let box = Box(n); box.n += 10; await store.take(box) }
    return await store.total()
}

func handedOn() async -> [Int] {
    [await Store(twice: Box(4)).total(), await Store(made: 6).total()]
}

/* The author vouches for the variable, whoever has it. */
func vouchedFor(_ box: Box) async -> Int {
    nonisolated(unsafe) let mine = box
    let task = Task { mine.n += 1; return mine.n }
    let n = await task.value
    mine.n += 100
    return n + mine.n
}

func renewed(_ store: Store) async -> Int {
    var box = Box(5)
    await store.take(box)
    box = Box(7)
    box.n += 1
    return box.n
}

func onOneWay(_ store: Store, _ gives: Bool) async -> Int {
    let box = Box(9)
    if gives { await store.take(box); return 0 }
    box.n += 1
    return box.n
}

func untilItIsDone() async -> Int {
    let box = Box(20)
    async let n = { box.n += 1; return box.n }()
    let had = await n
    box.n += had
    return box.n
}

func made(_ n: Int) -> sending Box { let box = Box(n); box.n += 1; return box }

@MainActor final class Screen {
    var box = Box(0)
    func show(_ other: sending Box) { box = other }
    func use(_ work: () -> Int) -> Int { work() + box.n }
}

func withoutActor(_ box: Box) async { box.n += 3 }

@MainActor func onScreen() async -> Int {
    let screen = Screen()
    screen.show(made(30))
    let mine = Box(2)
    await withoutActor(mine)
    return screen.use { mine.n }
}

/* Types that may be shared though nothing says so. */
struct Plain { var a = 1; var b = "b"; var more: [Plain] = [] }
enum Kind { case one(Int), two(Plain) }
struct Pair<T> { var a: T; var b: T }
extension Pair: Sendable where T: Sendable {}

func shared() async -> String {
    let plain = Plain(more: [Plain()]), kind = Kind.two(plain), pair = Pair(a: 1, b: 2)
    let other = Task { () -> String in
        if case .two(let p) = kind { return "\(plain.b)\(p.more.count)\(pair.a + pair.b)" }
        return ""
    }
    return await other.value + plain.b
}
