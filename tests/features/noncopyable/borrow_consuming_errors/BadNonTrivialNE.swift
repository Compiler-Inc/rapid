@available(macOS 26.0, iOS 26.0, *)
struct NTNE: ~Escapable {
    var s: String
    @_lifetime(immortal)
    init(s: String) { self.s = s }
}
@available(macOS 26.0, iOS 26.0, *)
struct BadNTNE: ~Escapable {
    var x: Int
    @_lifetime(borrow t)
    init(_ t: consuming NTNE) { self.x = t.s.utf8.count }
}
