// Mixed alignment structs, zero-sized structs, COW uniqueness edge cases
struct Empty {}
struct Padded {
    var a: Int8
    var b: Int64
    var c: Bool
    var d: Empty
    var e: Int16
    var f: Double
    var g: UInt8
}

final class Box {
    var xs: [Int]
    init(_ xs: [Int]) { self.xs = xs }
}

struct CowBuf {
    private var box: Box
    init(_ xs: [Int]) { self.box = Box(xs) }
    mutating func set(_ i: Int, _ v: Int) {
        if !isKnownUniquelyReferenced(&box) {
            box = Box(box.xs)
        }
        box.xs[i] = v
    }
    var values: [Int] { box.xs }
}

let p = Padded(a: -5, b: 1234567890123, c: true, d: Empty(), e: -300, f: 2.5, g: 250)
print("\(p.a) \(p.b) \(p.c) \(p.e) \(p.f) \(p.g)")
var arr = [p, p]
arr[1].a = 42
arr[1].e = 999
print("\(arr[0].a),\(arr[0].e) \(arr[1].a),\(arr[1].e)")

var c1 = CowBuf([1, 2, 3])
var c2 = c1
c2.set(1, 99)
print("c1=\(c1.values) c2=\(c2.values)")
c1.set(0, 77)
print("c1=\(c1.values) c2=\(c2.values)")
var c3 = CowBuf([10, 20])
c3.set(0, 30)
print("c3=\(c3.values)")
