private func makeStream<T: Sendable>(_ values: [T]) -> AsyncStream<T> {
    AsyncStream { cont in
        for v in values { cont.yield(v) }
        cont.finish()
    }
}

public func run() async throws -> [String] {
    let a = StreamBox(makeStream([[1, 2], [3]]), tag: "arr")
    let b = StreamBox(makeStream(["hi", "ok"]), tag: "str")
    let c = StreamBox(makeStream([UInt8(7), UInt8(8)]), tag: "byte")
    let d = StreamBox(makeStream([[9, 10, 11]]), tag: "throw", checked: true)
    let e = StreamBox([[1, 2], [3, 4, 5]] as [[UInt8]], tag: "lazy")
    let f = wrapByCompound(makeStream([[1]]))
    let g = wrapMappedAsync(makeStream([[1, 2]]))
    let h = [[ArraySlice<UInt8>([1, 2]), ArraySlice<UInt8>([3])]].map(ChunkWrap.init)
    let sizes = try await collectMapped(makeStream([[1, 2], [3, 4, 5]]))
    return [
        "\(a.kind) \(a.tag)",
        "\(b.kind) \(b.tag)",
        "\(c.kind) \(c.tag)",
        "\(d.kind) \(d.tag)",
        "\(e.kind) \(e.tag)",
        "\(f.kind) \(f.tag)",
        "\(g.map(\.label)) \(h.map(\.label))",
        "\(sizes)"
    ]
}
