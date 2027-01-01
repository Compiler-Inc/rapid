func build<T: An>(_ t: T.Type, _ n: Int) -> T { T(n: n) }
func again<K: Makes>(_ m: K) -> [K.O] { let k = m.kind; return [K.O(n: 1), k.init(n: 2), m.make()] }
func some<K: Makes>(_ m: K) -> String { m.perhaps("9")?.say() ?? "none" }
func none<K: Makes>(_ m: K) -> String { m.perhaps("x")?.say() ?? "none" }
