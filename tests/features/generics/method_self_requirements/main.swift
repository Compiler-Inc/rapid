protocol Constructible { init() }
protocol Named { var name: String { get } }
protocol Editable {}
extension Editable where Self: Named {
    func replacement() -> Self where Self: Constructible {
        var copy = self
        return copy.replacement(as: Self.self)
    }

    mutating func replacement<T: Constructible & Named>(as type: T.Type) -> T {
        T()
    }
}

struct Label: Editable, Constructible, Named {
    let name = "new"
}
print(Label().replacement().name)
