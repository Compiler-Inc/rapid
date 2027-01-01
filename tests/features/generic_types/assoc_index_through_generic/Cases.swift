public struct Cursor<C: Collection> {
    public var storage: C
    public var index: C.Index
    public init(storage: C, index: C.Index) {
        self.storage = storage
        self.index = index
    }
}

public struct Holder<A: Collection, B: Collection> {
    public struct Scanner {
        public enum Phase {
            case buffered(Cursor<ContiguousArray<B.Element>>)
            case idle
        }
        public var phase: Phase
        public init(_ phase: Phase) { self.phase = phase }
    }
}

func runAssocIndexThroughGeneric() -> String {
    let storage: ContiguousArray<Int> = [10, 20, 30]
    let cursor = Cursor(storage: storage, index: storage.startIndex)
    let scanner = Holder<[String], [Int]>.Scanner(PhaseOrIdle(cursor))
    switch scanner.phase {
    case .buffered(let cur):
        return "\(cur.storage.count):\(cur.storage[cur.index])"
    case .idle:
        return "idle"
    }
}

private func PhaseOrIdle(_ c: Cursor<ContiguousArray<Int>>) -> Holder<[String], [Int]>.Scanner.Phase {
    return .buffered(c)
}
