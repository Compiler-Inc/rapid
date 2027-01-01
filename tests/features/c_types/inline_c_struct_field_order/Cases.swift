import Darwin

func checkInlineCStructFieldOrder() -> String {
    let samples: [Int32] = [0x20, 0x09, 0x41, 0x61, 0x30, 0x2d]
    return samples.map {
        "\($0):\(isspace($0) != 0),\(isalpha($0) != 0),\(isdigit($0) != 0),\(isalnum($0) != 0)"
    }.joined(separator: " ")
}
