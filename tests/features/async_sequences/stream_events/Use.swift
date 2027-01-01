func moves(_ e: [Event]) async -> Int {
    var n = 0
    for await case .move(let x, let y) in events(e) where x != y { n += x * 10 + y }
    return n
}
func story(_ e: [Event]) async -> String {
    var s = ""
    loop: for await ev in events(e) {
        switch ev {
        case .text(let t): s += t
        case .move(let x, y: 0): s += "<\(x)>"
        case .move: continue loop
        case .stop: break loop
        }
        s += ";"
    }
    return s
}
func present(_ v: [Int?]) async -> [Int] {
    var out: [Int] = []
    let s = AsyncStream<Int?> { c in
        for x in v { c.yield(x) }
        c.finish()
    }
    for await case let x? in s { out.append(x) }
    return out
}
