@available(macOS 26.0, iOS 26.0, *)
struct NTOwner {
    var s: String
    @_lifetime(borrow self)
    consuming func bad() -> Span<UInt8> { Span() }
}
