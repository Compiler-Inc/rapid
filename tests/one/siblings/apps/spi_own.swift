// This file does not ask for what Lib offers with @_spi, so the same names of this module are the only ones.
extension Person { static func dynamic(_ n: Int) -> String { "own \(n)" }; var badge: String { "own badge" }; func label() -> String { "own label" } }
func toolName() -> String { "own tool" }
struct Gauge { let n: String; init(_ n: Int) { self.n = "own gauge \(n)" } }
func run() { let p = Person(id: 1, name: "a"); print(Person.dynamic(2), p.badge, p.label(), toolName(), Gauge(3).n) }
