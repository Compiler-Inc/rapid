struct T { var v = "outer"; static func who() -> String { "outer" } }
typealias N = String

class Base {
    private struct T { var v = 1; static func who() -> String { "base" } }
    private typealias N = Int
    private struct Set<X> { var x: X }
    private var h = T()
    private var n: N = 4
    init() {}
    func own() -> String { "\(h.v) \(n) \(T.who()) \(Set(x: n).x)" }
    class Inside: Base { func make() -> String { let t: T = T(); return "\(t.v)" } }
}

class Derived: Base {
    func make() -> T { T() }
    func name() -> N { T.who() }
    func size() -> Int { MemoryLayout<N>.size }
    func count() -> Int { let s: Set<Int> = [1, 2, 2]; return s.count }
}

extension Base { func more() -> Int { T().v + (3 as N) } }

struct Host {
    private struct T { var v = "host" }
    func inner() -> String {
        struct L { func g() -> String { T().v } }
        return L().g()
    }
}

struct Beside { func inner() -> String { T().v } }

func runTypes() {
    print(Derived().make().v, Derived().name(), Derived().size(), Derived().count())
    print(Base().own(), Base().more(), Base.Inside().make())
    print(Host().inner(), Beside().inner())
}
