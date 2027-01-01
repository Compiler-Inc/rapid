enum SampleError: Error { case boom }

func capture<T>(_ expr: @autoclosure () throws -> T) -> String {
    do {
        _ = try expr()
        return "ok"
    } catch {
        return "caught"
    }
}

func run(_ err: any Error) -> String {
    capture(try { throw err }())
}

print(run(SampleError.boom))
