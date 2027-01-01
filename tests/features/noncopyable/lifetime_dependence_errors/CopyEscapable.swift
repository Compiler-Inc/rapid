@available(macOS 26.0, iOS 26.0, *)
@_lifetime(copy a)
func copyEscapable(_ a: [UInt8]) -> Span<UInt8> { a.span }
