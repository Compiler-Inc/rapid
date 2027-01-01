enum E { case a, b(Int), c }
struct Stop: Error {}
func name(_ e: E) -> String {
    let s = switch e { case .a: "a"; case .b(let n): "b\(n)"; case .c: fatalError() }
    return s
}
func number(_ n: Int) -> String { let v = if n > 2 { 1 } else if n > 1 { 2 } else { 0 }; return "\(v)" }
func list(_ n: Int) -> [Int?] {
    let v = if n > 2 { [n, nil] } else { if n > 1 { [Optional(5)] } else { [Int?]() } }
    return v
}
func half(_ b: Bool) -> String { let d = if b { 1.5 } else { 2 as Double }; return "\(d)" }
func risky(_ b: Bool) throws -> Int { let v = if b { try four() } else { throw Stop() }; return v }
func four() throws -> Int { 4 }
struct Kept { var word = if CommandLine.arguments.count > 90 { "x" } else { "y" } }
