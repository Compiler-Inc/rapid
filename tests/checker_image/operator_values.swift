// An operator named as a function: infix, prefix and postfix ones, and x[...].
struct Vector: Equatable {
    var x: Int
    static func + (a: Vector, b: Vector) -> Vector { Vector(x: a.x + b.x) }
    static prefix func - (a: Vector) -> Vector { Vector(x: -a.x) }
}
func all(_ range: UnboundedRange) -> Int { 1 }
func pick(_ range: UnboundedRange) -> Int { 1 }
func pick(_ range: Range<Int>) -> String { "" }
let vectors = [Vector(x: 1)], numbers = [1, 2]
let every = all(...)
let picked = pick(...)
let sum = vectors.reduce(vectors[0], +)
let negative = vectors.map(-)
let sorted = numbers.sorted(by: >)
let closed = ([1].map { ($0, 2) }).map(...)
let from: (Int) -> PartialRangeFrom<Int> = (...)
let through: (Int) -> PartialRangeThrough<Int> = (...)
let below: (Int) -> PartialRangeUpTo<Int> = (..<)
let part = numbers[...]
