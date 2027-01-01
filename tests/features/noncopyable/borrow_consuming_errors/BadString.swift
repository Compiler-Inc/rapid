@available(macOS 26.0, iOS 26.0, *)
struct BadStr: ~Escapable {
    var x: Int
    @_lifetime(borrow s)
    init(_ s: consuming String) { self.x = s.utf8.count }
}
