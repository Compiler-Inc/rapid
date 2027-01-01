struct Item: ~Copyable {
    deinit { print("released") }
}
@inline(never)
func store() {
    let buffer = UnsafeMutableBufferPointer<Item>.allocate(capacity: 1)
    defer { buffer.deallocate() }
    var span = OutputSpan(buffer: buffer, initializedCount: 0)
    span.append(Item())
    print(span.count)
}
