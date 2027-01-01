@available(macOS 26.0, iOS 26.0, *)
@_lifetime(borrow a)
func escapingLocal(_ a: [UInt8]) -> Span<UInt8> {
    let local: [UInt8] = [1, 2]
    return local.span
}
