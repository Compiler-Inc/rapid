import Darwin
func pack<each T>(_ v: repeat each T, n: Int) -> Int { let k = n + 1; sync(); return k }
class Gen<K: Hashable, V> { var d: [K: V] = [:]
func put(_ k: K, _ v: V) -> V? { let old = d[k]; d[k] = v; sync(); return old } }
@main struct M { static func main() { print(pack(1, "b", n: 3)); let g = Gen<String, Int>(); print(g.put("a", 1) ?? -1, g.put("a", 2) ?? -1) } }
