func classifyByte(_ byte: UInt8) -> String {
    switch byte {
    case .init(ascii: "\"" ):
        return "quote"
    case .init(ascii: "-"), .init(ascii: "0") ... .init(ascii: "9"):
        return "number"
    case .init(ascii: "a") ..< .init(ascii: "g"):
        return "hex-low"
    default:
        return "other"
    }
}

extension UInt8 {
    var isAsciiDigitByte: Bool {
        .init(ascii: "0") ... .init(ascii: "9") ~= self
    }

    var isHexLowerStart: Bool {
        .init(ascii: "a") ..< .init(ascii: "g") ~= self
    }
}

struct CodePoint: Comparable {
    let raw: Int
    init(code raw: Int) { self.raw = raw }
    static func < (lhs: CodePoint, rhs: CodePoint) -> Bool { lhs.raw < rhs.raw }
}

func inBand(_ value: CodePoint) -> Bool {
    .init(code: 10) ... .init(code: 20) ~= value
}

func run() {
    let samples: [UInt8] = [
        UInt8(ascii: "\""),
        UInt8(ascii: "-"),
        UInt8(ascii: "0"),
        UInt8(ascii: "5"),
        UInt8(ascii: "9"),
        UInt8(ascii: "a"),
        UInt8(ascii: "f"),
        UInt8(ascii: "g"),
        UInt8(ascii: "z"),
    ]
    for b in samples {
        print(classifyByte(b), b.isAsciiDigitByte, b.isHexLowerStart)
    }
    print(inBand(CodePoint(code: 9)), inBand(CodePoint(code: 10)), inBand(CodePoint(code: 20)), inBand(CodePoint(code: 21)))
}
