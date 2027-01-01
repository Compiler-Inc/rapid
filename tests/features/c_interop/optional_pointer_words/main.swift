@inline(never)
func check<T>(_ a: UnsafePointer<T>?, _ b: UnsafePointer<T>?) {
    let signed = Int(bitPattern: a)
    let unsigned = UInt(bitPattern: a)
    print(a == b, a != b, signed == 0,
          UnsafePointer<T>(bitPattern: signed) == a,
          UnsafePointer<T>(bitPattern: unsigned) == a)
}

@inline(never)
func raw(_ a: UnsafeMutableRawPointer?, _ b: UnsafeMutableRawPointer?) {
    let bits = UInt(bitPattern: a)
    let alias = UnsafeMutableRawPointer(bitPattern: bits)
    print(a == b, a != b, a == alias, Int(bitPattern: alias) == Int(bitPattern: bits))
}

func exercise() {
    let start = UnsafeMutablePointer<Int>.allocate(capacity: 2)
    defer { start.deallocate() }
    let p = UnsafePointer(start)
    check(p, p)
    check(p, p + 1)
    check(nil, p)
    check(nil as UnsafePointer<Int>?, nil)
    let r = UnsafeMutableRawPointer(start)
    raw(r, r)
    raw(r, r + 1)
    raw(nil, nil)
    raw(UnsafeMutableRawPointer(bitPattern: UInt.max), nil)
    let left: OpaquePointer? = OpaquePointer(p)
    let right: OpaquePointer? = OpaquePointer(p + 1)
    print(left == right, left == OpaquePointer(r), right != nil)
}

exercise()

// A word-sized payload can have value equality unrelated to its address.
final class Item: Equatable {
    let key: Int
    init(_ key: Int) { self.key = key }
    static func == (a: Item, b: Item) -> Bool { a.key == b.key }
}
let lhs: Item? = Item(3)
let rhs: Item? = Item(3)
print(lhs == rhs, lhs != rhs, lhs === rhs)
