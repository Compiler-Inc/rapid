@available(macOS 26.0, iOS 26.0, *)
@_lifetime(borrow a)
func wrongParamReturn(_ a: [UInt8], _ b: [UInt8]) -> Span<UInt8> {
    b.span
}
