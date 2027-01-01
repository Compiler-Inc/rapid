struct Missing: Error {}

final class Log {
    var lines: [String] = []
    func add(_ s: String) { lines.append(s) }
}

func bump(_ n: inout Int) { n += 10 }
func twice(_ f: () -> Void) { f(); f() }

func computed(_ n: Int) -> [Int] {
    var stored = n
    var double: Int { stored * 2 }
    var shifted: Int {
        get { stored + 100 }
        set(value) { stored = value - 100 }
    }
    let before = double
    shifted = 105
    shifted += 1
    bump(&shifted)
    return [before, double, shifted, stored]
}

func observed(_ log: Log) -> Int {
    var count = 1 {
        willSet { log.add("will \(count) -> \(newValue)") }
        didSet { log.add("did \(oldValue) -> \(count)") }
    }
    count = 5
    count += 1
    bump(&count)
    twice { count -= 1 }
    return count
}

func clamped(_ to: Int) -> Int {
    var level = 0 {
        didSet { if level > to { level = to } }
    }
    level = 3
    let low = level
    level = 50
    return low * 1000 + level
}

func names(_ log: Log) -> [String] {
    var list: [String] = ["a"] {
        didSet { log.add("\(list.count)") }
    }
    list.append("b")
    list[0] = "c"
    return list
}

func escaping(_ n: Int) -> (() -> Int, (Int) -> Void) {
    var kept = n
    var view: Int {
        get { kept }
        set { kept = newValue * 2 }
    }
    return ({ view }, { view = $0 })
}

func checked(_ n: Int?) -> String {
    var value: Int {
        get throws { if let n { return n }; throw Missing() }
    }
    do { return "\(try value)" } catch { return "missing" }
}

func pair<T>(_ a: T, _ b: T, _ first: Bool) -> T {
    var chosen: T { first ? a : b }
    var held = a { didSet { _ = oldValue } }
    held = chosen
    return held
}

func once(_ log: Log) -> Int {
    lazy var big: Int = { log.add("made"); return 7 }()
    log.add("before")
    return big + big
}

struct Counter {
    var total = 0
    mutating func add(_ xs: [Int]) {
        var sum: Int {
            get { total }
            set { total = newValue }
        }
        for x in xs { sum += x }
        func reset(_ to: Int) { total = to + total % 10 }
        reset(100)
        twice { total += 1 }
    }
    func shown() -> String {
        var text: String { "<\(total)>" }
        func quoted() -> String { "'\(text)' \(total)" }
        return quoted()
    }
}

func caught(_ n: Int?) throws(Missing) -> Int {
    var value: Int {
        get throws(Missing) { if let n { return n }; throw Missing() }
    }
    let tried = { () throws(Missing) -> Int in try value + 1 }
    return try value + tried()
}

func later(_ n: Int) async -> Int {
    var next: Int {
        get async { await Task.yield(); return n + 1 }
    }
    return await next + next
}
