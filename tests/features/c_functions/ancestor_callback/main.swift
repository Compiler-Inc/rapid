func invoke(_ action: () -> Int32) -> Int32 { action() }
func run<T>(_ tag: T) -> Int32 {
    func double(_ value: Int32) -> Int32 { 2 * value }
    let outer: @convention(c) (Int32) -> Int32 = double
    let first = invoke {
        let inner: @convention(c) (Int32) -> Int32 = double
        return inner(4)
    }
    let second = invoke {
        let inner: @convention(c) (Int32) -> Int32 = double
        return inner(6)
    }
    return outer(1) + first + second
}
print(run(7))
