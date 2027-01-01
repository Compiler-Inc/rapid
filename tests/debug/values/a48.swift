class Gen<K: Hashable, V> { var d: [K: V] = [:];
func put(_ k: K, _ v: V) -> V? { let old = d[k]; d[k] = v; return old }
struct In<Z> { var z: Z;
func both(_ k: K) -> (K, Z) { let p = (k, z); return p } } }
@main struct M { static func main() { let g = Gen<String, Int>(); print(g.put("a", 1) ?? -1, g.put("a", 2) ?? -1); print(Gen<Int, Int>.In(z: "q").both(1)) } }
