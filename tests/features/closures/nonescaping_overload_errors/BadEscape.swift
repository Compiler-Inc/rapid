func returnLazy(_ items: [Int], getter: (Int) -> Int?) -> LazyMapSequence<LazyFilterSequence<LazyMapSequence<[Int], Int?>>, Int> {
    return items.lazy.compactMap(getter)
}

protocol Base {}
protocol Sub: Base {}
extension Base {
    func pick(_ f: (Int) -> Int?) -> [Int] { [] }
}
extension Sub {
    func pick(_ f: @escaping (Int) -> Int?) -> Box { Box() }
}
struct Box { var first: Int? { nil } }
struct LazyBox: Sub {}

func forceSub(_ x: LazyBox, getter: (Int) -> Int?) -> Box {
    return x.pick(getter)
}

struct Picker {
    func call(_ f: @escaping (Int) -> Int) -> String { "esc" }
    func call(_ f: (Int) -> Int) -> Int { 0 }
}

func forceEscaping(_ p: Picker, _ f: (Int) -> Int) -> String {
    return p.call(f)
}

struct GenericPicker {
    func call(_ f: @escaping (Int) -> Int) -> String { "esc" }
    func call<T>(_ x: T) -> Int { 0 }
}

func genericStillRejected(_ p: GenericPicker, _ f: (Int) -> Int) -> Int {
    return p.call(f)
}
