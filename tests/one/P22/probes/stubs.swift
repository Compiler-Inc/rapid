// Inits of a superclass that a class does not inherit. stubs.tt keeps the lines, as places are compared.
class Base {
    let x: Int
    init(in x: Int, `default` y: Int, _ z: Int) { self.x = x }
    init(text: String, count: inout Int) throws { x = 1 }
    init(a: Int) async { x = a }
    init?(b: Int) async throws { x = b }
    convenience init() { self.init(in: 1, default: 2, 3) }
}
class Derived: Base {
    var extra: Int
    var first: Int = 7
    init(extra: Int) {
        self.extra = extra
        super.init(in: 1, default: 2, 3)
    }
}
@MainActor class Third {
    var more: Int
    init(more: Int) { self.more = more }
}
class Outer {
    final class Inner: Third {
        var deep: Int
        init(deep: Int) {
            self.deep = deep
            super.init(more: deep)
        }
    }
}
