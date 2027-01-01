class Bucket<T> {}
final class Child<U>: Bucket<Any> {}
protocol Worker {
    func apply<T>(_ value: Bucket<T>)
}
struct Record: Worker {
    func apply<T>(_ value: Bucket<T>) { print(T.self) }
}
func run<T>(_ input: Child<T>, _ jobs: [Worker]) {
    jobs.forEach { $0.apply(input) }
}
run(Child<Bool>(), [Record()])
