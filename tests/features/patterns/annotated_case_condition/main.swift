struct Length: ExpressibleByIntegerLiteral {
    let value: Int
    init(integerLiteral value: Int) { self.value = value }
}
func size(_ big: Bool) -> Int {
    guard case let width: Length = big ? 4 : 2 else { return -1 }
    return width.value
}
print(size(true), size(false))
