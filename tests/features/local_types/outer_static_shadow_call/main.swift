struct Outer {
    static let key: Int32 = -2
    static func key(of kind: Int?) -> Int32 {
        kind == nil ? key : Int32(kind!)
    }
    struct Inner {
        func test(_ k: Int?) -> Int32 {
            key(of: k)
        }
    }
}
print(Outer.Inner().test(7))
print(Outer.Inner().test(nil))
