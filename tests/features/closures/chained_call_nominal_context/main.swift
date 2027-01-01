class Obs<Element> {
    let run: (Observer<Element>) -> Void
    init(_ run: @escaping (Observer<Element>) -> Void) { self.run = run }
    static func create(_ f: @escaping (Observer<Element>) -> Void) -> Obs<Element> { Obs(f) }
    func take(until: Obs<Void>) -> Obs<Element> { self }
    func share() -> Obs<Element> { self }
}

struct Observer<Element> {
    let on: (Ev<Element>) -> Void
}

enum Ev<Element> {
    case completed
    case next(Element)
}

class Control {}

struct Rx<Base> {
    let base: Base
    func lazy(_ factory: () -> Obs<Void>) -> Obs<Void> { factory() }
    var deallocated: Obs<Void> { Obs { _ in } }
}

extension Rx where Base: Control {
    func test() -> Obs<Void> {
        return self.lazy { () -> Obs<Void> in
            Obs.create { [weak control = self.base] observer in
                _ = control
                observer.on(.completed)
            }
            .take(until: self.deallocated)
            .share()
        }
    }
}

var sawCompleted = false
let obs = Rx(base: Control()).test()
obs.run(Observer { ev in
    if case .completed = ev { sawCompleted = true }
})
print(sawCompleted)
