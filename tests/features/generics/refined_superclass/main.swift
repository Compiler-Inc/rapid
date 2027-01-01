class Base {}
protocol Marked: AnyObject {}
class Counter: Base, Marked {
    var count = 2
}
struct Holder<T: Base & Marked> {
    let item: T
    typealias Update<U> = (T, U) -> Void

    func apply<U>(_ value: U, _ update: Update<U>) {
        update(item, value)
    }
}
extension Holder where T: Counter {
    func increment() -> Int {
        func add(_ counter: Counter, _ step: Int) {
            counter.count += step
        }
        apply(3, add)
        return item.count
    }
}
print(Holder(item: Counter()).increment())
