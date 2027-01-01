func invokeOptionalC(_ value: Int32, _ cb: (@convention(c) (Int32) -> Int32)?) -> Int32 {
    cb?(value) ?? -1
}

func forwardC(_ value: Int32, _ cb: @convention(c) (Int32) -> Int32) -> Int32 {
    invokeOptionalC(value, cb)
}

func forwardEscapingC(_ value: Int32, _ cb: @escaping @convention(c) (Int32) -> Int32) -> Int32 {
    invokeOptionalC(value, cb)
}

func runCConvOptional() -> String {
    let a = forwardC(20) { $0 + 1 }
    let b = forwardEscapingC(30) { $0 + 2 }
    let c = invokeOptionalC(40, nil)
    return "\(a) \(b) \(c)"
}
