class Node: Equatable {
    let name: String
    init(name: String) { self.name = name }
    static func == (lhs: Node, rhs: Node) -> Bool { lhs.name == rhs.name }
}

class LeafA: Node {}
class LeafB: Node {}

class Ref<T: Node>: Equatable {
    let key: String
    let value: T
    init(key: String, value: T) { self.key = key; self.value = value }
    static func == (lhs: Ref, rhs: Ref) -> Bool { lhs.key == rhs.key && lhs.value == rhs.value }
}

func collectAll(a: [String: LeafA], b: [String: LeafB]) -> [Ref<Node>] {
    var out: [Ref<Node>] = []
    out.append(contentsOf: a.map(Ref.init))
    out.append(contentsOf: b.map(Ref.init))
    return out
}

func findFirst(a: [String: LeafA], b: [String: LeafB], want: String) -> Ref<Node>? {
    return a.first(where: { $0.key == want }).flatMap(Ref.init) ??
           b.first(where: { $0.key == want }).flatMap(Ref.init)
}

let a: [String: LeafA] = ["a": LeafA(name: "alpha")]
let b: [String: LeafB] = ["b": LeafB(name: "beta")]
let all = collectAll(a: a, b: b)
print(all.count)
print(findFirst(a: a, b: b, want: "a")?.value.name ?? "none")
print(findFirst(a: a, b: b, want: "b")?.value.name ?? "none")
print(findFirst(a: a, b: b, want: "c")?.value.name ?? "none")
