@available(macOS 26.0, *)
@_lifetime(immortal)
func escape(_ flag: Bool) -> Span<UInt8> {
    let a: [UInt8] = [1]
    let b: [UInt8] = [2]
    let view = flag ? a.span : b.span
    return view
}
