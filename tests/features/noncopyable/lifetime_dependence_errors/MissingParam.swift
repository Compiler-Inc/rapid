@available(macOS 26.0, iOS 26.0, *)
@_lifetime(borrow missing)
func missingParam(_ a: [UInt8]) -> Span<UInt8> { a.span }
