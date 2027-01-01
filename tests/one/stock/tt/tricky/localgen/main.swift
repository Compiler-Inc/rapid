protocol Named { associatedtype ID: Hashable; var id: ID { get } }
struct A: Named { let id: Int }
class Base {}
func outer<S: Sequence>(_ s: S) -> Int where S.Element: Equatable {
    func plain<T>(_ t: T) -> T { t }
    func bound<T: Named, U>(_ t: T, _ u: [U]) -> Bool where U: Comparable, T.ID == Int { t.id == 1 && u.count > 0 }
    func deep<C: Collection>(_ c: C) -> Int where C.Element == S.Element {
        func inner<K: Base>(_ k: K, _ e: C.Element) -> Bool { c.contains(e) }
        return c.filter { inner(Base(), $0) }.count
    }
    return plain(3) + (bound(A(id: 1), ["x"]) ? 1 : 0) + deep(Array(s))
}
print(outer([1, 2]))
