// Generic types declared in other files, used with several argument types.
func same<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
func isEq(_ x: Any) -> Bool { x is any Equatable }
struct NotEq {}

var b = Box(value: "one")
b.value += " two"
let bs = [b, Box(value: String(repeating: "x", count: 40))]
print(bs, Box(value: 3).value, Box<Int?>(value: nil), MemoryLayout<Box<UInt8>>.size, MemoryLayout<Box<String>?>.size)

var p = Pair(a: 1, b: "b", n: 7)
print(p, same(p, Pair(a: 1, b: "b", n: 7)), same(p, Pair(a: 1, b: "c", n: 7)), same(p, Pair(a: 1, b: "b", n: 8)))
p.b = "c"
p.a += 1
print(p.a, p.b, p.n, isEq(p), isEq(Pair(a: NotEq(), b: 1, n: 0)), MemoryLayout<Pair<Bool, UInt8>>.size)
print(Set([Optional(p.b), nil]).count, same([p], [p]))

print(same(Tagged<Int, String>(raw: "a"), Tagged<Int, String>(raw: "a")), isEq(Tagged<NotEq, Double>(raw: 1)), isEq(Tagged<Int, NotEq>(raw: NotEq())))
print(same(Lead<Int, NotEq>(a: 1, n: 2), Lead<Int, NotEq>(a: 1, n: 3)), isEq(Lead<Int, NotEq>(a: 1, n: 2)), isEq(Lead<NotEq, Int>(a: NotEq(), n: 2)))

let c = Cell(value: [1, 2])
c.value.append(3)
weak var w: Cell<[Int]>? = c
print(c.value, w != nil, type(of: c), Cell(value: 1.5).value)

func show<T>(_ l: Load<T>) -> String {
    switch l {
    case .idle: return "idle"
    case .done(let v): return "done \(v)"
    }
}
print(show(Load<Int>.idle), show(Load.done(4)), show(Load.done("text")), show(Load<String>.idle), show(Load.done(true)), show(Load<[Int]>.idle))
print([Load<Int>.idle, .done(2)], MemoryLayout<Load<String>>.size, MemoryLayout<Load<Int>>.size, MemoryLayout<Load<Int>?>.size, MemoryLayout<Load<Bool>>.size)

func side<L, R>(_ e: Either<L, R>) -> String {
    switch e {
    case .left(let l): return "left \(l)"
    case .right(let r): return "right \(r)"
    }
}
print(side(Either<Int, String>.left(1)), side(Either<Int, String>.right("r")), side(Either<String, [Int]>.right([1])), side(Either<Bool, Bool>.right(true)))
print(MemoryLayout<Either<Int, String>>.size, MemoryLayout<Either<Bool, UInt8>?>.size)

let k = Keyed(key: "k", value: 2.5)
print(k, k.key.hashValue == "k".hashValue, [k.key: k.value], MemoryLayout<Keyed<Bool, Int>>.stride)
let m = Many(a: 1, b: "z")
print(m, max(m.a, 2), Many(a: "a", b: 1.5))
