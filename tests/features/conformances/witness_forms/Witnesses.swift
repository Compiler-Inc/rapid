import Foundation

protocol AutoReq {
    func eval(_ x: @autoclosure () -> Int) -> Int
    func take(_ f: () -> Int) -> Int
}

struct AutoImpl: AutoReq {
    func eval(_ x: () -> Int) -> Int { x() + 1 }
    func take(_ f: @autoclosure () -> Int) -> Int { f() + 2 }
}

protocol SeqCounter {
    func total<S: Sequence>(_ s: S) -> Int
}

struct CounterImpl: SeqCounter {
    func total<S: Sequence, E>(_ s: S) -> Int where S.Element == E {
        var n = 0
        for _ in s { n += 1 }
        return n
    }
}

protocol Boxed<E> {
    associatedtype E
    var item: E { get }
}

struct IntBox: Boxed {
    let item: Int
}

protocol ExistConsumer {
    func unwrap<T>(_ x: any Boxed<T>) -> T
}

struct ExistConsumerImpl: ExistConsumer {
    func unwrap<U>(_ x: any Boxed<U>) -> U { x.item }
}

protocol GenericTag {
    associatedtype Tag
    func pair<T>(_ x: T) -> (T, Tag)
}

struct TagImpl: GenericTag {
    func pair<T>(_ x: T) -> (T, String) { (x, "ok") }
}

protocol ExistAssoc {
    associatedtype Out
    func read(_ x: any Boxed<Out>) -> Out
}

struct ExistAssocImpl: ExistAssoc {
    func read(_ x: any Boxed<Int>) -> Int { x.item * 2 }
}

@objc protocol ObjCWitnessProto {
    func accept(_ x: NSString) -> Int
    func makeOpt() -> NSString?
    func makeReq() -> NSString
    var label: NSString { get }
    @available(*, unavailable) func removed()
}

final class ObjCWitnessImpl: NSObject, ObjCWitnessProto {
    func accept(_ x: NSString?) -> Int { x?.length ?? 0 }
    func makeOpt() -> NSString { "opt" }
    func makeReq() -> NSString! { "req" }
    var label: NSString! = "lbl"
}

func runWitnesses() -> String {
    let a: any AutoReq = AutoImpl()
    let c: any SeqCounter = CounterImpl()
    let e: any ExistConsumer = ExistConsumerImpl()
    let t = TagImpl()
    let r = ExistAssocImpl()
    let o: any ObjCWitnessProto = ObjCWitnessImpl()
    return "\(a.eval(10)) \(a.take { 20 }) \(c.total([1, 2, 3, 4])) \(e.unwrap(IntBox(item: 5))) \(t.pair(1).1) \(r.read(IntBox(item: 6))) \(o.accept("abc")) \(o.makeOpt() ?? "") \(o.makeReq()) \(o.label)"
}
