func where_(_ f: String = #function, line: Int = #line) -> String { "\(f) \(line)" }
func here() -> String { let f = #function; let n: Int = #line; return "\(f) \(n) " + where_() }
struct P { let name: String; init(name: String = #function) { self.name = name }; static func make() -> P { P() } }
func stat(_ s: StaticString = #function) -> Int { s.utf8CodeUnitCount }
