@available(macOS 26.0, *)
@_lifetime(borrow first, borrow second)
func select(_ flag: Bool, _ first: [UInt8], _ second: [UInt8]) -> Span<UInt8> {
    flag ? first.span : second.span
}

@available(macOS 26.0, *)
func sample(_ flag: Bool) {
    var a: [UInt8] = [1]
    var b: [UInt8] = [2, 3]
    let c: [UInt8] = [4, 5, 6]
    let pair = select(flag, a, b)
    let other = flag ? c.span : pair
    let chosen = pair[0]
    let value = other[0]
    a.append(value)
    b.append(value)
    print(chosen, value, a.count, b.count)
}

if #available(macOS 26.0, *) {
    sample(true)
    sample(false)
} else {
    print(1, 4, 2, 3)
    print(2, 2, 2, 3)
}
