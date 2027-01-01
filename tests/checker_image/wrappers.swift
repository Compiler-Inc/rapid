@propertyWrapper struct Capped { var wrappedValue: Int; var projectedValue: Bool { true } }
@propertyWrapper struct Box<V> { var wrappedValue: V; var projectedValue: V? { nil } }
class Base { @Capped var amount = 250 }
class Mid: Base { override var amount: Int { didSet {} }; func f() -> Bool { $amount } }
class Low: Mid {}
class G<T> { @Box var held: T; init(_ t: T) { _held = Box(wrappedValue: t) } }
class S: G<String> {}
class S2<U>: G<[U]> { func f() { let q = $held; _ = q } }
struct Meter<Unit: Comparable> {
    @propertyWrapper struct Steps { var wrappedValue: [Unit] = []; var projectedValue: Unit? { wrappedValue.min() } }
    @Steps var steps: [Unit]
    func g() -> Unit? { $steps }
    var own: Steps { _steps }
}
struct Plain {
    @propertyWrapper struct Inner { var wrappedValue: [Int] = []; var projectedValue: Int? { 1 } }
    @Inner var steps: [Int]
    func g() -> Int? { $steps }
}
let a = Low().$amount
let b = S("").$held
let c = S2<Int>([1]).$held
let d = Meter<Int>().$steps
let e = Plain().$steps
let f = Meter<String>().g()
