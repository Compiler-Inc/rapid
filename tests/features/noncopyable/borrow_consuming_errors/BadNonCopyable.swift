struct NC: ~Copyable { var x: Int }
@available(macOS 26.0, iOS 26.0, *)
struct BadNC: ~Escapable {
    var x: Int
    @_lifetime(borrow t)
    init(_ t: consuming NC) { self.x = t.x }
}
