func fruit(_ any: Any) -> String { switch any { case let i as Int: return "i\(i)"; case let s as String where s.count > 1: let u = s.uppercased(); return u; default: let t = type(of: any); return "\(t)" } }
@main struct M { static func main() { print(fruit(1), fruit("ab"), fruit(1.5)) } }
