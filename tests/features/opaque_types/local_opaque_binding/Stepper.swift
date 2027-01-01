protocol Stepper<Output> {
    associatedtype Output
    mutating func step() -> Output
}

struct Counter: Stepper {
    var value: Int
    mutating func step() -> Int {
        defer { value += 1 }
        return value
    }
}

struct MappedStepper<Base: Stepper, Out>: Stepper {
    typealias Output = Out
    var base: Base
    let transform: (Base.Output) -> Out

    mutating func step() -> Out {
        transform(base.step())
    }
}

extension Stepper {
    func map<Out>(_ transform: @escaping (Self.Output) -> Out) -> some Stepper<Out> {
        MappedStepper(base: self, transform: transform)
    }
}

func runLocalOpaque() -> [Int] {
    var first: some Stepper<Int> = Counter(value: 1)
    let a = first.step()
    let b = first.step()
    var second: some Stepper<Int> = first.map { $0 * $0 }
    let c = second.step()
    let d = second.step()
    let e = first.step()
    return [a, b, c, d, e]
}
