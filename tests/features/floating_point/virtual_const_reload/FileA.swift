fileprivate struct Data {
    struct Inner {
        var k: Int
        var v: Double
    }
    var ob: Bool?
    var i0: Int
    var inner: Inner
    func describe() -> String {
        var out = "A:"
        out += "\(inner.k):\(inner.v)"
        return out
    }
}

func testVirtualConstA(_ salt: Int) -> String {
    var d = Data(ob: nil, i0: 17, inner: Data.Inner(k: 3, v: 1.5))
    d.i0 = d.i0 &+ salt &+ 21
    return d.describe()
}
