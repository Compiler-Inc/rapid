@available(macOS 26.0, iOS 26.0, *)
@_lifetime(dst: copy src)
func targetNotInout(_ dst: Span<UInt8>, _ src: Span<UInt8>) {}
