// What all programs share: a log of what stock code was given, and objects that are counted.
nonisolated(unsafe) var log: [String] = []
nonisolated(unsafe) var alive = 0

public final class Counted: CustomStringConvertible {
    let n: Int
    init(_ n: Int) { self.n = n; alive += 1 }
    deinit { alive -= 1 }
    public var description: String { "Counted(\(n))" }
}

struct Three: CustomStringConvertible { var a: UInt8, b: UInt8, c: UInt8; var description: String { "\(a).\(b).\(c)" } }

@inline(never) func note<each T>(_ name: String, _ t: repeat each T) {
    var line = name
    for x in repeat each t { line += " \(type(of: x)):\(x)" }
    log.append(line)
}

@inline(never) func expect(_ what: String, _ wanted: String...) {
    if log != wanted { fatalError("\(what):\n  got    \(log)\n  wanted \(wanted)") }
    log = []
}

@inline(never) func leaves(_ what: String, _ run: () -> Void) {
    run()
    if alive != 0 { fatalError("\(what): \(alive) objects are left") }
}
