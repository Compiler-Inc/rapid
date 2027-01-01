typealias Callback = @Sendable @convention(c) (Int32) -> Int32

@c
func doubleCallback(_ x: Int32) -> Int32 {
    x * 2
}

@c
func getCallback() -> Callback? {
    doubleCallback
}

@c
func invokeCallback(_ cb: Callback, _ value: Int32) -> CBool {
    cb(value) == 84
}

func run() {
    if let cb = getCallback() {
        print(cb(21), invokeCallback(cb, 42))
    } else {
        print("none")
    }
}
