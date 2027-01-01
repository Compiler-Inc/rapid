struct Source<T> {
    enum Step {}
}
extension Source.Step {
    typealias Rule<U> = (T, Int) -> U
    static var make: Rule<[T]> { { a, n in Array(repeating: a, count: n) } }
    static func make(times x: Int) -> Rule<[T]> {
        { a, n in Array(repeating: a, count: n * x) }
    }
    static func make(_ f: @escaping (Int) -> Int) -> Rule<[T]> {
        { a, n in Array(repeating: a, count: f(n)) }
    }
}
struct Run<T> {
    let val: T
    func apply<U>(_ rule: Source<T>.Step.Rule<U>) -> U { rule(val, 2) }
    func execute(_ n: Int) -> [T] {
        return apply(Source.Step.make(times: n))
    }
}
print(Run(val: 3).execute(2))
print(Source<Int>.Step.make(7, 2))
