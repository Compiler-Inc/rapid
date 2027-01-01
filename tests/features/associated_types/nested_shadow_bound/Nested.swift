public enum Container {
    public enum Group {}
}

extension Container.Group {
    public struct Helper {
        public struct OptionSet: Equatable {
            public let raw: Int
            public init(raw: Int) { self.raw = raw }
        }
    }
}

struct BitMask: Swift.OptionSet {
    let rawValue: Int
    static let read = BitMask(rawValue: 1 << 0)
    static let write = BitMask(rawValue: 1 << 1)
    static let exec = BitMask(rawValue: 1 << 2)
}

struct PlainMaskSpec: FlagSpec {
    typealias Flags = BitMask
}

struct QualifiedMaskSpec: QualifiedFlagSpec {
    typealias Flags = BitMask
}

struct ExtendedMaskSpec: ExtendedFlagSpec {
    let rawValue: Int
}
