func runEscaping(_ work: @escaping () -> Int) -> Int {
    work()
}

func forwardC(_ cb: @convention(c) (Int32) -> Int32, _ value: Int32) -> Int {
    let wrapped: () -> Int = {
        Int(cb(value))
    }
    return runEscaping(wrapped)
}

func forwardCInline(_ cb: @convention(c) (Int32) -> Int32, _ value: Int32) -> Int {
    runEscaping { Int(cb(value)) }
}

func forwardThin(_ cb: @convention(thin) (Int) -> Int, _ value: Int) -> Int {
    runEscaping { cb(value) }
}
