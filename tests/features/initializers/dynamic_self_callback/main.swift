class Base {
    let n: Int
    required init?(value: Int) {
        guard value >= 0 else { return nil }
        n = value
    }
    class func create(_ n: Int) -> Self? {
        let factory = Self.init(value:)
        return factory(n)
    }
    func updated(_ value: Int?) -> Self {
        if let result = value.flatMap(Self.init(value:)) {
            return result
        }
        return self
    }
}
final class Derived: Base {}
let start = Derived(value: 2)!
let other: Derived = start.updated(7)
print(type(of: other), other.n, start.updated(-1) === start)
print(Derived.create(12)!.n, Derived.create(-1) == nil)
