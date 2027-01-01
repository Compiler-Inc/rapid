let a = WithBidi(content: [10, 20, 30])
print(a.count, a.first ?? -1, a.last ?? -1, a.reversed().map { $0 })
let b = WithColl(content: ["x", "y"])
print(b.count, b[1], Array(b))
