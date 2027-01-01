func codes(_ text: String) -> [UInt32] {
    return text.unicodeScalars.map { $0.value }
}

func byteSum(_ text: String) -> Int {
    var sum = 0
    for byte in text.utf8 { sum += Int(byte) }
    return sum
}

func withoutAccents(_ text: String) -> String {
    var scalars = String.UnicodeScalarView()
    for scalar in text.unicodeScalars where !(0x300...0x36F).contains(scalar.value) {
        scalars.append(scalar)
    }
    return String(scalars)
}

func measures(_ texts: [String]) -> [String] {
    return texts.map { Measure($0).line }
}

func rebuilt(_ bytes: [UInt8]) -> String {
    return String(decoding: bytes, as: UTF8.self)
}
