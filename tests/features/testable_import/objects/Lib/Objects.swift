class Shape {
    var side: Int
    required init(side: Int) { self.side = side }
    func area() -> Int { side * side }
    class func kind() -> String { "shape" }
    var half: Int { side / 2 }
}
class Base {
    var count = 0
    init() {}
    func name() -> String { "base" }
    func greet() -> String { count += 1; return "I am \(name()) \(count)" }
}
protocol Clock { func now() -> Int }
struct Stamp { let clock: any Clock; func text() -> String { "at \(clock.now())" } }
actor Vault {
    private var held = 0
    func put(_ n: Int) { held += n }
    func take() -> Int { held -= 1; return held }
}
@MainActor final class Screen {
    var title = "none"
    func show(_ text: String) { title = text }
}
func later(_ n: Int) async -> Int { await Task.yield(); return n + 1 }
