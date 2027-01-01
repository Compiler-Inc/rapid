public struct BigNum: Equatable {
    public let bitWidth: Int
    public let firstWord: UInt

    public init(bitWidth: Int, firstWord: UInt) {
        self.bitWidth = bitWidth
        self.firstWord = firstWord
    }
}

@available(macOS 13.3, iOS 16.4, watchOS 9.4, tvOS 16.4, macCatalyst 16.4, visionOS 1.0, *)
extension BigNum: ExpressibleByIntegerLiteral {
    public init(integerLiteral value: StaticBigInt) {
        self.init(bitWidth: value.bitWidth, firstWord: value[0])
    }
}

func run() {
    if #available(macOS 13.3, iOS 16.4, watchOS 9.4, tvOS 16.4, macCatalyst 16.4, visionOS 1.0, *) {
        let n: BigNum = 42
        print(n.firstWord, n.bitWidth > 0)
    } else {
        print("old")
    }
}
