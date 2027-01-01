func appendZero(_ text: String) -> [UInt8] {
    let bytes = text.utf8 + [0]
    return bytes
}

func prependZero(_ text: String) -> [UInt8] {
    let bytes = [0] + text.utf8
    return bytes
}

func run() {
    print(appendZero("ab"))
    print(prependZero("ab"))
}
