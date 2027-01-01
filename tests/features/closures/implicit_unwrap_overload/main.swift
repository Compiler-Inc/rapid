struct Holder<T> {
    let value: T
    func map<U>(_ body: (T) -> U) -> Holder<U> {
        Holder<U>(value: body(value))
    }
}

final class Owner {
    var start: Holder<Int>!
    var finish: Holder<Void>!
    init() {
        start = Holder(value: 8)
        finish = start.map { _ in }
    }
}

print(Owner().finish != nil)
let owner = Owner()
let number: Int? = owner.start.map { $0.value }
print(number ?? -1)
owner.start = nil
let absent: Int? = owner.start.map { $0.value }
print(absent == nil)

extension Optional {
    func choose(_ text: String) -> Int { 10 }
}
extension Holder {
    func choose(_ n: Int) -> Int { n + 1 }
}
print(Owner().start.choose(4))
print(owner.start.choose("text"))
