// Nothing here says that K, V or X is Hashable: the types in the clauses and in the interfaces ask for it.
struct Groups<K, S: Sequence> where S.Element == Set<K> {
    var sets: S
    init(_ sets: S) { self.sets = sets }
    func count() -> Int {
        var all = Set<K>()
        for one in sets { all = all.union(one) }
        return all.count
    }
}

func total<K, S: Sequence>(_ sets: S) -> Int where S.Element == Set<K> {
    var n = 0
    for one in sets { n += one.count }
    return n
}

func groups<K, S: Sequence>(_ g: Groups<K, S>) -> Int { g.count() }

class Keyed<T: Hashable> {
    var key: T
    init(_ key: T) { self.key = key }
}

func keyed<T, C: Keyed<T>>(_ c: C) -> Int { Set([c.key]).count }

func primary<K, S: Sequence<Set<K>>>(_ s: S) -> Int { 3 }
