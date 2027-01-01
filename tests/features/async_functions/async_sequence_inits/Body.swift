public struct StreamBox: Sendable {
    public let kind: String
    public let tag: String

    public init<S: Sequence>(_ seq: S, tag: String) where S.Element == ArraySlice<UInt8> {
        var total = 0
        for chunk in seq { total += chunk.count }
        self.kind = "sync:\(total)"
        self.tag = tag
    }

    public init<S: AsyncSequence>(_ seq: S, tag: String) where S.Element == ArraySlice<UInt8> {
        _ = seq
        self.kind = "async"
        self.tag = tag
    }

    public init<S: AsyncSequence & Sendable>(_ seq: S, tag: String) where S.Element == ArraySlice<UInt8> {
        _ = seq
        self.kind = "async-sendable"
        self.tag = tag
    }

    public init<S: AsyncSequence & Sendable>(_ seq: S, tag: String) where S.Element == [UInt8] {
        self.init(seq.map { ArraySlice($0) }, tag: tag)
    }

    public init<S: AsyncSequence & Sendable>(_ seq: S, tag: String) where S.Element == String {
        self.init(seq.map { ArraySlice($0.utf8) }, tag: tag)
    }

    public init<S: AsyncSequence>(_ seq: S, tag: String) where S.Element == UInt8 {
        self.init(seq.map { ArraySlice(CollectionOfOne($0)) }, tag: tag)
    }

    public init<S: AsyncSequence>(_ seq: S, tag: String, checked: Bool) where S.Element == [UInt8] {
        _ = checked
        self.init(seq.map { try Self.checkedSlice($0) }, tag: tag)
    }

    public init<S: Sequence>(_ seq: S, tag: String) where S.Element == [UInt8] {
        self.init(seq.lazy.map { ArraySlice($0) }, tag: tag)
    }

    private static func checkedSlice(_ bytes: [UInt8]) throws -> ArraySlice<UInt8> {
        ArraySlice(bytes)
    }
}

public struct ChunkWrap {
    public let label: String
    public init<S: Sequence>(_ seq: S) where S.Element == UInt8 {
        self.label = "bytes:\(Array(seq).count)"
    }
    public init<S: Sequence>(_ seq: S) where S.Element == ArraySlice<UInt8> {
        var total = 0
        for s in seq { total += s.count }
        self.label = "chunks:\(total)"
    }
    public init<S: AsyncSequence>(_ seq: S) where S.Element == ArraySlice<UInt8> {
        _ = seq
        self.label = "async-chunks"
    }
}

public func wrapMappedAsync<S: AsyncSequence>(_ seq: S) -> [ChunkWrap] where S.Element == [UInt8] {
    let items = [seq.map { ArraySlice($0) }]
    return items.map(ChunkWrap.init)
}

public func wrapByCompound<S: AsyncSequence>(_ seq: S) -> StreamBox where S.Element == [UInt8] {
    StreamBox.init(_:tag:)(seq.map { ArraySlice($0) }, "compound")
}

public func collectMapped<S: AsyncSequence>(_ seq: S) async throws -> [Int] where S.Element == [UInt8] {
    var sizes: [Int] = []
    for try await chunk in seq.map({ ArraySlice($0) }) {
        sizes.append(chunk.count)
    }
    return sizes
}
