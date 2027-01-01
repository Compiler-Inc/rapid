final class Wrapper<T> {
    let value: T
    init(_ value: T) { self.value = value }
}

extension Wrapper: Equatable where T: Equatable {
    static func == (lhs: Wrapper<T>, rhs: Wrapper<T>) -> Bool { lhs.value == rhs.value }
}

extension Wrapper: Hashable where T: Hashable {
    func hash(into hasher: inout Hasher) { hasher.combine(value) }
}

protocol KeyGen {
    associatedtype Key: Hashable
    func makeKey(_ n: Int) -> Key
}

struct IntGen: KeyGen {
    func makeKey(_ n: Int) -> Int { n * 2 }
}

func buildMap<G: KeyGen>(_ gen: G, count: Int) -> [Wrapper<G.Key>: Int] {
    var map: [Wrapper<G.Key>: Int] = [:]
    for i in 0..<count {
        map[Wrapper(gen.makeKey(i))] = i
    }
    return map
}

let m = buildMap(IntGen(), count: 3)
print(m.count)
print(m[Wrapper(4)] ?? -1)
