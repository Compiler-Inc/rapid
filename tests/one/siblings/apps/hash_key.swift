struct T: Hashable { let r: Key; let k: Kind }
func run() { print(Set([T(r: Key(a: 1, b: nil), k: .a), T(r: Key(a: 1, b: nil), k: .a)]).count) }
