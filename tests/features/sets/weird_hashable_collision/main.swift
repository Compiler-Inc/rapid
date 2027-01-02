// Dictionary & Set torture with forced hash collisions and mutation during access
struct Collide: Hashable {
    let id: Int
    func hash(into hasher: inout Hasher) {
        hasher.combine(id % 4)
    }
}

var d: [Collide: String] = [:]
for i in 0..<80 {
    d[Collide(id: i)] = "v\(i)"
}
print("count=\(d.count)")
for i in stride(from: 0, to: 80, by: 3) {
    d.removeValue(forKey: Collide(id: i))
}
print("afterRemove=\(d.count)")
var hits = 0
for i in 0..<80 {
    if d[Collide(id: i)] == "v\(i)" { hits += 1 }
}
print("hits=\(hits)")
d[Collide(id: 1), default: "x"] += "!"
print("def=\(d[Collide(id: 1)] ?? "-")")

var s1 = Set((0..<40).map { Collide(id: $0) })
var s2 = Set((20..<60).map { Collide(id: $0) })
print("u=\(s1.union(s2).count) i=\(s1.intersection(s2).count) d=\(s1.symmetricDifference(s2).count)")
