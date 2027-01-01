func read() -> Int32 {
    @Sendable func answer(_ x: Int32) -> Int32 { x + 7 }
    enum Table {
        nonisolated static let call: @convention(c) (Int32) -> Int32 = { answer($0) }
    }
    return Table.call(10)
}
print(read())
