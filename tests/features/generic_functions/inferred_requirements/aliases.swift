typealias KeyList<T: Hashable> = [T]
typealias First<A, B> = A

func distinct<V>(_ v: KeyList<V>) -> Int { Set(v).count }
func first<T, K>(_ t: First<T, Set<K>>, _ k: K) -> Int { Set([k]).count }
