@available(macOS 26.0, iOS 26.0, *)
@_lifetime(immortal, borrow a)
func immortalWithSource(_ a: [UInt8]) -> Span<UInt8> { a.span }
