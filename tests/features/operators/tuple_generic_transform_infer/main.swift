struct Bag {}

protocol Codec {
    associatedtype Value
    func encode(_ v: Value) -> String
}

class RawCodec<T: RawRepresentable>: Codec {
    typealias Value = T
    init() {}
    func encode(_ v: T) -> String { "\(v.rawValue)" }
}

infix operator <~
func <~ <C: Codec>(left: inout C.Value, right: (Bag, C)) {
    print(right.1.encode(left))
}
func <~ <T: RawRepresentable>(left: inout T, right: Bag) {
    left <~ (right, RawCodec())
}

enum Color: String { case red }
var c: Color = .red
c <~ Bag()
