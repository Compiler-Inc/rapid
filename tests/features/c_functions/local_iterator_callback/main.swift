func run<T>(_ tag: T, count: Int32) -> Int32 {
    func sum(_ n: Int32) -> Int32 {
        var result: Int32 = 0
        for i in 0..<n {
            result += i
        }
        return result
    }
    let first: @convention(c) (Int32) -> Int32 = sum
    let second: @convention(c) (Int32) -> Int32 = sum
    return first(count) + second(3) + sum(2)
}
print(run("tag", count: 5))
