typealias Callback = @convention(c) (Int32) -> Int32

func makeSum<T>(_ value: T) -> Callback {
    return { n in
        var result: Int32 = 0
        for i in 0..<n where i % 2 == 0 {
            result += i
        }
        return result
    }
}

enum Fault: Error { case invalid }
func checked(_ value: Int32) throws -> Int32 {
    if value < 0 { throw Fault.invalid }
    return value * 2
}

func makeDouble<T>(_ value: T) -> Callback {
    return { n in
        do {
            return try checked(n)
        } catch {
            return -1
        }
    }
}

func checkExits<T>(_ value: T, early: Bool) {
    defer {
        let callback: Callback = { n in n + 17 }
        print(callback(9))
    }
    if early { return }
    print("fallthrough")
}
