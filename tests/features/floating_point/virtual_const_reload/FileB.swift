fileprivate struct Data {
    struct Inner {
        var k: Int
        var v: Double
    }
    var b0: Bool
    var s1: String
    var inner: Inner
    func describe() -> String {
        var out = "B:"
        out += "\(b0),"
        out += "\(s1),"
        out += "\(inner.k):\(inner.v)"
        return out
    }
}

fileprivate enum Msg {
    case a(UInt8)
    case b(Int, String)
    case c(Int?)
    case d
    func show() -> String {
        switch self {
        case .a(let x): return "a\(x)"
        case .b(let n, let s): return "b\(n)_\(s)"
        case .c(let o): return "c\(o ?? -1)"
        case .d: return "d"
        }
    }
}

func testVirtualConstB(_ salt: Int) -> String {
    let d = Data(b0: false, s1: "world", inner: Data.Inner(k: 8, v: 3.25))
    var parts: [String] = [d.describe()]
    parts.append(Msg.a(59).show())
    parts.append(Msg.b(salt, "B").show())
    parts.append(Msg.c(nil).show())
    return parts.joined(separator: ";")
}
