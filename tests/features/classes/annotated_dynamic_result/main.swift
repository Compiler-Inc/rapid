class Base: Hashable {
    let i: Int
    required init(_ i: Int) { self.i = i }
    static func == (lhs: Base, rhs: Base) -> Bool { lhs.i == rhs.i }
    func hash(into h: inout Hasher) { h.combine(i) }
    func make<T: Base>(_ n: Int) -> T? { n == 2 ? nil : T(n) }
    func read<T: Base>(_ n: Int) throws -> T { T(n) }
    func all() -> Set<Base> {
        Set([1, 2, 3].compactMap { n -> Base? in
            let item: Self? = self.make(n)
            let other: Self? = try? self.read(n)
            return item ?? other
        })
    }
}
class Child: Base {}
let items = Child(0).all()
print(items.count, items.allSatisfy { $0 is Child })
