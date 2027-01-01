protocol Score {
    func value(_ input: Int32) -> Int32
}
struct Increment: Score {
    func value(_ input: Int32) -> Int32 { input + 2 }
}
func run<T>(_ tag: T) -> Int32 {
    func apply(_ input: Int32) -> Int32 {
        let scorer: any Score = Increment()
        return scorer.value(input)
    }
    let callback: @convention(c) (Int32) -> Int32 = apply
    return callback(8) + apply(2)
}
print(run("entry"))
